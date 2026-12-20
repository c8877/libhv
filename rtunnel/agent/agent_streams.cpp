// 流会话：本机连接回调、sid 表、窗口与关闭、OPEN 建流（TCP / shell / 文件 / 服务）。
//
// 这是 agent 里最长的一条链路，但边界清楚：所有 LocalStream 的生命周期都在这，
// 协议分发（onFrame）只负责把帧转进来。
#include "agent_app.hpp"
#include "agent_util.hpp"
#include "common/gzip_util.hpp"
#include "common/stream_util.hpp"
#include "common/sha256.hpp"
#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/logging.hpp"
#include "common/shell_spawn.hpp"
#include "fs_session.hpp"
#include "net_service.hpp"
#include "proc_service.hpp"
#include "exec_service.hpp"
#include "plugin/plugin_manager.hpp"
#include "root_helper.hpp"
#include "../common/net_scan.hpp"
#include "../common/nmap_run.hpp"
#include "../common/device_fp.hpp"
#include "../common/token_util.hpp"
#include "ota_pkg.hpp"
#include "ota_internal.hpp"
#ifdef RTUNNEL_AGENT_WEB
#include "agent_web.hpp"
#endif
#include "agent_streams.hpp"
#include "agent_post.hpp"

#include <stdio.h>
#include <sys/utsname.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/sysinfo.h>
#include <sys/reboot.h>
#include <shadow.h>
#include <crypt.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <string.h>
#include <unistd.h>
#include <fstream>
#include <chrono>
#include <pthread.h>
#include <set>
#include <sstream>
#include <thread>
#include <vector>
#if defined(WITH_OPENSSL)
#include "openssl/evp.h"
#include "openssl/x509.h"
#include "openssl/pem.h"
#include "openssl/bio.h"
#endif

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <pty.h>

namespace {

// 把 FsSession 的输出装进 RTNP DATA：u8 kind + WebSocket 原始消息
class FsTunnelSink : public rtfs::Sink {
public:
    FsTunnelSink(AgentApp* app, uint32_t sid) : app_(app), sid_(sid) {}
    void send(bool binary, const std::string& msg) override {
        if (!app_->ready()) return;
        std::string p;
        p.reserve(msg.size() + 1);
        p.push_back(binary ? (char)1 : (char)0);
        p.append(msg);
        rtnp::send(app_->io, rtnp::DATA, sid_, p.data(), (uint16_t)p.size());
    }

private:
    AgentApp* app_;
    uint32_t sid_;
};

} // namespace


void AgentApp::localReadCb(hio_t* io, void* buf, int n) {
    auto* s = (LocalStream*)hio_context(io);
    if (s) s->app->onLocalRead(s, buf, n);
}

void AgentApp::localWriteCb(hio_t* io, const void* buf, int len) {
    (void)buf;
    (void)len;
    auto* s = (LocalStream*)hio_context(io);
    if (s) s->app->onLocalWrite(s);
}

void AgentApp::localCloseCb(hio_t* io) {
    auto* s = (LocalStream*)hio_context(io);
    if (s) s->app->onLocalClose(s);
}

void AgentApp::localConnectCb(hio_t* io) {
    auto* s = (LocalStream*)hio_context(io);
    if (s) s->app->onLocalConnect(s);
}

void AgentApp::closeTimeoutCb(htimer_t* t) {
    auto* s = (LocalStream*)hevent_userdata(t);
    if (s) s->app->onCloseTimeout(s);
}

// ---------------------------------------------------------------- 会话管理

int AgentApp::portAllowed(int port) {
    if (allow_all) return 1;
    for (int i = 0; i < 32 && allow_ports[i] > 0; ++i) {
        if (allow_ports[i] == port) return 1;
    }
    return 0;
}

// 本地页端口：管理台按 /device/<devid>/<port>/ 代开时，relay 会向它开一条 TCP 流。
// --allow 管的是设备上的远端目标，本进程自己的监听不该要求现场再写一遍。
int AgentApp::webPort() const {
    if (web_listen.empty()) return 0;
    size_t p = web_listen.rfind(':');
    const char* s = (p == std::string::npos) ? web_listen.c_str() : web_listen.c_str() + p + 1;
    return atoi(s);
}

LocalStream* AgentApp::streamFind(uint32_t sid) {
    for (LocalStream* s = streams; s; s = s->next) {
        if (s->sid == sid) return s;
    }
    return NULL;
}

void AgentApp::streamFree(LocalStream* s) {
    if (s == NULL || s->freed) return;
    s->freed = 1;
    LocalStream** pp = &streams;
    while (*pp) {
        if (*pp == s) {
            *pp = s->next;
            break;
        }
        pp = &(*pp)->next;
    }
    if (s->close_timer) {
        htimer_del(s->close_timer);
        s->close_timer = NULL;
    }
    // owner 没了，监听它的流不会再有数据：发 CLOSE 让对方收尾，并直接回收监听流
    if (!s->is_monitor && !s->tty_path.empty() && io && !hio_is_closed(io)) {
        LocalStream* m = streams;
        while (m) {
            LocalStream* nx = m->next;
            if (m->is_monitor && m->monitor_of == s->sid) {
                rtnp::send(io, rtnp::CLOSE, m->sid, NULL, 0);
                streamFree(m);
            }
            m = nx;
        }
    }
    killShellChild(s);
    if (s->fs_session) {
        s->fs_session->onClose();
        delete s->fs_session;
        s->fs_session = NULL;
    }
    if (s->fs_own) {
        delete s->fs_own;
        s->fs_own = NULL;
    }
    if (s->local && !hio_is_closed(s->local)) {
        hio_set_context(s->local, NULL);
        hio_close(s->local);
    }
    delete s;
}

// 半关闭 60s 未收到对端 CLOSE：RESET(CLOSE_TIMEOUT) 并回收（设计 §7.5）
void AgentApp::onCloseTimeout(LocalStream* s) {
    s->close_timer = NULL;
    if (io && state == 2 && !hio_is_closed(io)) {
        rtnp::Writer w;
        w.u16(rtnp::CLOSE_TIMEOUT);
        rtnp::send(io, rtnp::RESET, s->sid, w.data, (uint16_t)w.len);
    }
    streamFree(s);
}

void AgentApp::armCloseTimer(LocalStream* s) {
    if (s->close_timer) return;
    s->close_timer = htimer_add(loop, closeTimeoutCb, 60000, 1);
    hevent_set_userdata(s->close_timer, s);
}

// 配置串口 termios。旧串口页签与插件流共用同一份参数处理，
// 避免两套实现对 7/8 位、校验、停止位的行为不一致；fd 由调用方负责关闭。
static int configureSerialFd(int fd, uint32_t baud, int db, int par, int stop, std::string& err) {
    struct termios tio {};
    if (tcgetattr(fd, &tio) != 0) {
        err = "termios failed";
        return -1;
    }
    cfmakeraw(&tio);
    speed_t sp = B115200;
    switch (baud) {
    case 1200: sp = B1200; break;
    case 2400: sp = B2400; break;
    case 4800: sp = B4800; break;
    case 9600: sp = B9600; break;
    case 19200: sp = B19200; break;
    case 38400: sp = B38400; break;
    case 57600: sp = B57600; break;
    case 115200: sp = B115200; break;
    case 230400: sp = B230400; break;
    case 460800: sp = B460800; break;
    case 921600: sp = B921600; break;
    default: sp = B115200; break;
    }
    cfsetispeed(&tio, sp);
    cfsetospeed(&tio, sp);
    tio.c_cflag &= ~CSIZE;
    tio.c_cflag |= (db == 5 ? CS5 : db == 6 ? CS6 : db == 7 ? CS7 : CS8);
    if (par == 1) {
        tio.c_cflag |= PARENB;
        tio.c_cflag &= ~PARODD;
    }
    else if (par == 2) {
        tio.c_cflag |= PARENB | PARODD;
    }
    else {
        tio.c_cflag &= ~PARENB;
    }
    if (stop == 2)
        tio.c_cflag |= CSTOPB;
    else
        tio.c_cflag &= ~CSTOPB;
    tio.c_cflag |= CLOCAL | CREAD;
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSANOW, &tio) != 0) {
        err = "termios set failed";
        return -1;
    }
    return 0;
}

// 直接打开串口（同一进程有权限时）。
static int openSerialFd(const std::string& path, uint32_t baud, int db, int par, int stop,
                        bool readonly, std::string& err) {
    int fd = open(path.c_str(), (readonly ? O_RDONLY : O_RDWR) | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        err = "open tty failed: " + std::string(strerror(errno));
        return -1;
    }
    if (configureSerialFd(fd, baud, db, par, stop, err) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void AgentApp::sendOpenFail(uint32_t sid, uint16_t code, const char* msg) {
    rtnp::Writer w;
    w.u16(code);
    w.str(msg ? msg : "");
    rtnp::send(io, rtnp::OPEN_FAIL, sid, w.data, (uint16_t)w.len);
}

void teeToMonitors(AgentApp* app, LocalStream* s, const char* p, size_t n) {
    for (LocalStream* m = app->streams; m; m = m->next) {
        if (!m->is_monitor || m->monitor_of != s->sid) continue;
        if (m->credit == 0) continue;
        size_t k = n < m->credit ? n : m->credit;
        if (rtnp::send(app->io, rtnp::DATA, m->sid, (const char*)p, (uint16_t)k) == 0) m->credit -= (uint32_t)k;
    }
}

void AgentApp::flushPending(LocalStream* s) {
    // remote_closed 只表示 A→C 方向 EOF，不影响 C→A 的数据回传
    if (!s->connected) return;
    while (s->pending.len > 0 && s->credit > 0) {
        size_t n = s->pending.len;
        if (n > s->credit) n = s->credit;
        if (n > rtnp::MAX_PAYLOAD) n = rtnp::MAX_PAYLOAD;
        if (rtnp::send(io, rtnp::DATA, s->sid, s->pending.data, (uint16_t)n) != 0) {
            return;
        }
        teeToMonitors(this, s, (const char*)s->pending.data, n);
        s->credit -= (uint32_t)n;
        s->pending.consume(n);
    }
    if (s->pending.len > 0) {
        if (!s->paused) {
            hio_read_stop(s->local);
            s->paused = 1;
        }
    }
    else if (s->paused) {
        s->paused = 0;
        hio_read(s->local);
    }
}

void AgentApp::maybeGrantWindow(LocalStream* s) {
    rtMaybeGrantWindow(s->local, io, s->sid, s->unacked, s->want_shutdown, localWriteCb);
}

void AgentApp::maybeShutdownWrite(LocalStream* s) {
    rtShutdownLocalWrite(s->local, s->want_shutdown);
}

void AgentApp::onLocalWrite(LocalStream* s) {
    maybeShutdownWrite(s);
    maybeGrantWindow(s);
}

void AgentApp::onLocalClose(LocalStream* s) {
    logf_d_("[agent] local close sid=%u", s->sid);
    killShellChild(s);
    if (!s->connected) {
        // 本地 connect 失败
        sendOpenFail(s->sid, rtnp::TARGET_REFUSED, "connect refused");
        s->local = NULL;
        streamFree(s);
        return;
    }
    if (!s->local_eof) {
        s->local_eof = 1;
        if (state == 2 && io && !hio_is_closed(io)) {
            rtnp::send(io, rtnp::CLOSE, s->sid, NULL, 0);
        }
    }
    s->local = NULL;
    if (s->remote_closed) {
        streamFree(s);
    }
    else {
        armCloseTimer(s);
    }
}

void AgentApp::onLocalRead(LocalStream* s, void* buf, int readbytes) {
    logf_d_("[agent] local read sid=%u len=%d", s->sid, readbytes);
    if (readbytes <= 0) {
        // pty 的 io_type 不是 socket，libhv 不会自动 close；read==0 视为 EOF
        if (s->local && !hio_is_closed(s->local)) hio_close(s->local);
        return;
    }
    // 注意：remote_closed 只表示 A→C 方向已 EOF，C→A 方向仍要把数据发回去。
    if (s->pending.append(buf, (size_t)readbytes) != 0) {
        rtnp::send(io, rtnp::RESET, s->sid, NULL, 0);
        streamFree(s);
        return;
    }
    flushPending(s);
}

void AgentApp::onLocalConnect(LocalStream* s) {
    int err = hio_error(s->local);
    if (err != 0) {
        sendOpenFail(s->sid, rtnp::TARGET_REFUSED, "connect failed");
        s->local = NULL;
        streamFree(s);
        return;
    }
    s->connected = 1;
    rtnp::Writer w;
    w.str("127.0.0.1");
    w.u16(0);
    rtnp::send(io, rtnp::OPEN_OK, s->sid, w.data, (uint16_t)w.len);
    hio_setcb_read(s->local, localReadCb);
    hio_read(s->local);
    logf_d_("[agent] stream %u -> local fd=%d ok", s->sid, hio_fd(s->local));
}

void AgentApp::handleOpen(const rtnp::Frame* f) {
    logf_d_("[agent] OPEN sid=%u flags=0x%04x", f->sid, f->flags);
    // OPEN_FS：设备文件管理协议，payload = u8 want_rw + u8 trusted
    if (f->flags & rtnp::OPEN_FS) {
        if (!fs_.ready()) {
            sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, "file service disabled");
            return;
        }
        if (streamFind(f->sid) != NULL) {
            sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "sid in use");
            return;
        }
        bool want_rw = f->len >= 1 && f->payload[0] != 0;
        bool trusted = f->len >= 2 && f->payload[1] != 0;
        // 可选根目录覆盖（str）：如插件「存储」要点击任意挂载点切目录，用 "/" 打开整个文件系统；
        // 设备详情「文件」页签不传，仍以 fs_root 为沙箱根。
        std::string root_override;
        if (f->len > 2) {
            rtnp::Reader rr(f->payload + 2, f->len - 2);
            root_override = rr.strBytes();
            if (rr.err || root_override.empty() || root_override[0] != '/' ||
                root_override.find("..") != std::string::npos)
                root_override.clear();
        }
        rtfs::Service* svc = &fs_;
        rtfs::Service* own = nullptr;
        if (!root_override.empty() && root_override != fs_.root()) {
            rtfs::Config cfg = fs_.config();
            cfg.root = root_override;
            own = new rtfs::Service();
            std::string oerr;
            if (own->open(cfg, oerr) != 0) {
                delete own;
                sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, "open fs root failed");
                return;
            }
            svc = own;
        }
        auto* s = new LocalStream{};
        s->app = this;
        s->sid = f->sid;
        s->credit = rtnp::DEFAULT_CREDIT;
        s->connected = 1;
        s->is_fs = 1;
        had_stream = 1;
        s->opened_ms = wallMs();
        s->next = streams;
        streams = s;
        auto* sink = new FsTunnelSink(this, f->sid);
        s->fs_session = new rtfs::Session(svc, sink, devid, trusted, want_rw);
        s->fs_own = own;
        s->fs_session->setCredit(rtnp::DEFAULT_CREDIT);
        rtnp::Writer w;
        w.str("fs");
        w.u16(0);
        rtnp::send(io, rtnp::OPEN_OK, f->sid, w.data, (uint16_t)w.len);
        logf_d_("[agent] fs stream %u rw=%d trusted=%d", f->sid, (int)want_rw, (int)trusted);
        return;
    }
    // OPEN_PLUGIN：插件流。payload = JSON {"id","op","params"}，
    // 插件返回执行描述（cmd/tty），由 agent 建流并管理生命周期。
    if (f->flags & rtnp::OPEN_PLUGIN) {
        nlohmann::json req = nlohmann::json::parse(
            std::string((const char*)f->payload, f->len), nullptr, false);
        if (req.is_discarded() || !req.is_object()) {
            sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "bad plugin stream payload");
            return;
        }
        std::string id = req.value("id", std::string());
        std::string op = req.value("op", std::string());
        nlohmann::json params = req.contains("params") ? req["params"] : nlohmann::json::object();
        if (id.empty() || op.empty() || !params.is_object()) {
            sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "bad plugin stream payload");
            return;
        }
        if (streamFind(f->sid) != NULL) {
            sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "sid in use");
            return;
        }
        std::string spec, serr;
        if (!rtplug::streamSpec(id, op, params.dump(), spec, serr)) {
            sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, serr.c_str());
            return;
        }
        nlohmann::json sj = nlohmann::json::parse(spec, nullptr, false);
        std::string kind = sj.is_object() ? sj.value("kind", std::string()) : std::string();

        if (kind == "cmd") {
            std::vector<std::string> argv;
            if (sj.contains("argv") && sj["argv"].is_array()) {
                for (auto& a : sj["argv"]) {
                    if (!a.is_string()) { argv.clear(); break; }
                    std::string one = a.get<std::string>();
                    if (one.empty() || one.size() > 512 || one.find('\0') != std::string::npos) {
                        argv.clear();
                        break;
                    }
                    argv.push_back(one);
                }
            }
            if (argv.empty() || argv.size() > 16) {
                sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "bad stream argv");
                return;
            }
            auto* s = new LocalStream{};
            s->app = this;
            s->sid = f->sid;
            s->credit = rtnp::DEFAULT_CREDIT;
            s->is_plugin_cmd = 1;
            had_stream = 1;
            s->opened_ms = wallMs();
            s->next = streams;
            streams = s;
            pid_t pid = -1;
            hio_t* pio = cmdSpawnPipe(loop, s, argv, localReadCb, localCloseCb, &pid);
            if (pio == NULL) {
                sendOpenFail(f->sid, rtnp::TARGET_REFUSED, "command spawn failed");
                streamFree(s);
                return;
            }
            s->child_pid = pid;
            s->local = pio;
            s->connected = 1;
            rtnp::Writer w;
            w.str("plugin");
            w.u16(0);
            rtnp::send(io, rtnp::OPEN_OK, f->sid, w.data, (uint16_t)w.len);
            logf_d_("[agent] plugin cmd stream %u %s pid=%d", f->sid, argv[0].c_str(), (int)pid);
            return;
        }

        if (kind == "tty") {
            auto jint = [&](const char* k, long long def) -> long long {
                auto it = sj.find(k);
                if (it == sj.end()) return def;
                if (it->is_number_integer()) return it->get<long long>();
                if (it->is_number_unsigned()) return (long long)it->get<unsigned long long>();
                return def;
            };
            auto jbool = [&](const char* k, bool def) -> bool {
                auto it = sj.find(k);
                return (it != sj.end() && it->is_boolean()) ? it->get<bool>() : def;
            };
            auto jstr = [&](const char* k, const char* def) -> std::string {
                auto it = sj.find(k);
                return (it != sj.end() && it->is_string()) ? it->get<std::string>() : std::string(def);
            };
            std::string path = jstr("path", "");
            long long baud = jint("baud", 115200LL);
            int db = (int)jint("data_bits", 8);
            std::string ps = jstr("parity", "N");
            int stop = (int)jint("stop_bits", 1);
            bool monitor = jbool("monitor", false);
            bool takeover = jbool("takeover", false);
            bool readonly = jbool("readonly", false);
            int par = (ps == "E" || ps == "e") ? 1 : (ps == "O" || ps == "o") ? 2 : 0;
            if ((ps != "N" && ps != "E" && ps != "O") || db < 5 || db > 8 || (stop != 1 && stop != 2) ||
                monitor && takeover) {
                sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "bad tty parameters");
                return;
            }
            // 只允许真实串口设备，避免插件把 /dev/mem 之类当“串口”打开
            bool okPath = path.rfind("/dev/tty", 0) == 0 || path.rfind("/dev/serial/", 0) == 0 ||
                          path.rfind("/dev/rfcomm", 0) == 0 || path.rfind("/dev/pts/", 0) == 0;
            if (!okPath || path.size() > 128 || path.find("..") != std::string::npos) {
                sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, "tty path not allowed");
                return;
            }
            if (streamFind(f->sid) != NULL) {
                sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "sid in use");
                return;
            }
            if (monitor) {
                LocalStream* target = nullptr;
                for (LocalStream* it = streams; it; it = it->next) {
                    if (!it->is_monitor && it->tty_path == path) {
                        target = it;
                        break;
                    }
                }
                if (!target) {
                    sendOpenFail(f->sid, rtnp::TARGET_REFUSED, "tty not open");
                    return;
                }
                auto* m = new LocalStream{};
                m->app = this;
                m->sid = f->sid;
                m->credit = rtnp::DEFAULT_CREDIT;
                m->connected = 1;
                m->is_monitor = 1;
                m->monitor_of = target->sid;
                m->tty_path = path;
                m->tty_readonly = 1;
                m->opened_ms = wallMs();
                m->next = streams;
                streams = m;
                rtnp::Writer w;
                w.str("tty");
                w.u16(1);
                rtnp::send(io, rtnp::OPEN_OK, f->sid, w.data, (uint16_t)w.len);
                logf_d_("[agent] plugin tty monitor %u %s of sid=%u", f->sid, path.c_str(), target->sid);
                return;
            }
            if (takeover) {
                std::vector<LocalStream*> owners;
                for (LocalStream* it = streams; it; it = it->next) {
                    if (!it->is_monitor && it->tty_path == path) owners.push_back(it);
                }
                for (LocalStream* it : owners) {
                    rtnp::send(io, rtnp::CLOSE, it->sid, NULL, 0);
                    if (it->local) hio_close(it->local);
                    streamFree(it);
                }
            }
            // 同一串口只能有一个 owner：两个 fd 同时读会把字节拆散、写会交错，
            // termios 又是设备级共享（后开的波特率会改掉前一条）。
            for (LocalStream* it = streams; it; it = it->next) {
                if (!it->is_monitor && it->tty_path == path) {
                    sendOpenFail(f->sid, rtnp::TARGET_REFUSED,
                                 "tty busy: another session owns this port (use monitor or takeover)");
                    return;
                }
            }
            std::string terr;
            int fd = -1;
            // 设备上 /dev/tty* 通常是 root:dialout 660，agent 以 rtunnel 跑时打不开。
            // 先让 root 辅助服务把 fd 递过来（SCM_RIGHTS），拿不到再退回本进程打开。
            if (geteuid() != 0) fd = rtsysop::rootSerialOpen(path, 3000, terr);
            if (fd < 0) {
                terr.clear();
                fd = openSerialFd(path, (uint32_t)baud, db, par, stop, readonly, terr);
            } else if (configureSerialFd(fd, (uint32_t)baud, db, par, stop, terr) != 0) {
                close(fd);
                fd = -1;
            }
            if (fd < 0) {
                sendOpenFail(f->sid, rtnp::TARGET_REFUSED, terr.c_str());
                return;
            }
            auto* s = new LocalStream{};
            s->app = this;
            s->sid = f->sid;
            s->credit = rtnp::DEFAULT_CREDIT;
            had_stream = 1;
            s->opened_ms = wallMs();
            s->next = streams;
            streams = s;
            hio_t* tio = hio_get(loop, fd);
            if (tio == NULL) {
                close(fd);
                streamFree(s);
                sendOpenFail(f->sid, rtnp::TARGET_REFUSED, "hio failed");
                return;
            }
            s->local = tio;
            s->connected = 1;
            s->tty_path = path;
            s->tty_readonly = readonly ? 1 : 0;
            hio_set_context(tio, s);
            hio_setcb_read(tio, localReadCb);
            hio_setcb_close(tio, localCloseCb);
            hio_set_max_write_bufsize(tio, rtnp::CONN_INFLIGHT + rtnp::MAX_PAYLOAD);
            rtnp::Writer w;
            w.str("tty");
            w.u16(readonly ? 1 : 0);
            rtnp::send(io, rtnp::OPEN_OK, f->sid, w.data, (uint16_t)w.len);
            hio_read(tio);
            logf_d_("[agent] plugin tty stream %u %s fd=%d", f->sid, path.c_str(), fd);
            return;
        }

        sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "unknown stream kind");
        return;
    }
    // OPEN_SHELL：设备侧直接起 shell（forkpty），独立于端口白名单，须 --allow-shell 显式开启
    if (f->flags & rtnp::OPEN_TTY) {
        rtnp::Reader tr(f->payload, f->len);
        char tdev[128] = {0};
        char path[256] = {0};
        tr.str(tdev, sizeof(tdev));
        tr.str(path, sizeof(path));
        uint32_t baud = tr.u32();
        uint8_t db = tr.u8(), par = tr.u8(), stop = tr.u8();
        if (tr.err || path[0] != '/') {
            sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "bad tty");
            return;
        }
        logf_d_("[agent] tty req path=%s allow=%s baud=%u", path, allow_tty, baud);
        bool allowed = false;
        for (const auto& one : agentSplitList(allow_tty, ',')) {
            if (one == path) { allowed = true; break; }
        }
        if (!allowed) {
            sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, "tty not allowed");
            return;
        }
        if (streamFind(f->sid) != NULL) {
            sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "sid in use");
            return;
        }
        bool want_monitor = (f->flags & rtnp::OPEN_TTY_MONITOR) != 0;
        bool want_takeover = (f->flags & rtnp::OPEN_TTY_TAKEOVER) != 0;
        bool want_readonly = (f->flags & rtnp::OPEN_TTY_RDONLY) != 0;
        if (want_monitor) {
            LocalStream* target = nullptr;
            for (LocalStream* it = streams; it; it = it->next) {
                if (!it->is_monitor && it->tty_path == path) {
                    target = it;
                    break;
                }
            }
            if (!target) {
                sendOpenFail(f->sid, rtnp::TARGET_REFUSED, "tty not open");
                return;
            }
            auto* m = new LocalStream{};
            m->app = this;
            m->sid = f->sid;
            m->credit = rtnp::DEFAULT_CREDIT;
            m->connected = 1;
            m->is_monitor = 1;
            m->monitor_of = target->sid;
            m->tty_path = path;
            m->opened_ms = wallMs();
            m->next = streams;
            streams = m;
            rtnp::Writer w;
            w.str("monitor");
            w.u16(0);
            rtnp::send(io, rtnp::OPEN_OK, f->sid, w.data, (uint16_t)w.len);
            return;
        }
        if (want_takeover) {
            LocalStream* it = streams;
            while (it) {
                LocalStream* nx = it->next;
                if (!it->is_monitor && it->tty_path == path) {
                    rtnp::send(io, rtnp::CLOSE, it->sid, NULL, 0);
                    if (it->local) hio_close(it->local);
                    streamFree(it);
                }
                it = nx;
            }
        }
        // 同一串口只能有一个 owner：两个 fd 同时读会把字节拆散、写会交错，
        // termios 又是设备级共享（后开的波特率会改掉前一条）。
        // 想并行只读用 MONITOR，想抢回来用 TAKEOVER。
        for (LocalStream* it = streams; it; it = it->next) {
            if (!it->is_monitor && it->tty_path == path) {
                sendOpenFail(f->sid, rtnp::TARGET_REFUSED,
                             "tty busy: another session owns this port (use monitor or takeover)");
                return;
            }
        }
        std::string terr;
        int fd = openSerialFd(path, baud, db, par, stop, want_readonly, terr);
        if (fd < 0) {
            sendOpenFail(f->sid, rtnp::TARGET_REFUSED, terr.c_str());
            return;
        }

        auto* s = new LocalStream{};
        s->app = this;
        s->sid = f->sid;
        s->credit = rtnp::DEFAULT_CREDIT;
        had_stream = 1;
        s->opened_ms = wallMs();
        s->next = streams;
        streams = s;
        hio_t* io = hio_get(loop, fd);
        if (!io) {
            close(fd);
            streamFree(s);
            sendOpenFail(f->sid, rtnp::TARGET_REFUSED, "hio failed");
            return;
        }
        s->local = io;
        s->connected = 1;
        s->tty_path = path;
        s->tty_readonly = want_readonly ? 1 : 0;
        hio_set_context(io, s);
        hio_setcb_read(io, localReadCb);
        hio_setcb_close(io, localCloseCb);
        hio_set_max_write_bufsize(io, rtnp::CONN_INFLIGHT + rtnp::MAX_PAYLOAD);
        rtnp::Writer w;
        w.str("tty");
        w.u16(0);
        rtnp::send(io == NULL ? NULL : this->io, rtnp::OPEN_OK, f->sid, w.data, (uint16_t)w.len);
        hio_read(io);
        logf_d_("[agent] tty %s opened fd=%d", path, fd);
        return;
    }
    if (f->flags & rtnp::OPEN_SHELL) {
        if (!allow_shell) {
            sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, "shell disabled");
            return;
        }
        auto* s = new LocalStream{};
        s->app = this;
        s->sid = f->sid;
        s->credit = rtnp::DEFAULT_CREDIT;
        s->is_shell = 1;
        had_stream = 1;
        s->opened_ms = wallMs();
        s->next = streams;
        streams = s;
        if (openShellStream(s) != 0) {
            sendOpenFail(f->sid, rtnp::TARGET_REFUSED, "shell spawn failed");
            streamFree(s);
        }
        return;
    }

    rtnp::Reader r(f->payload, f->len);
    std::string host = "127.0.0.1";
    uint16_t port = 0;
    if (f->flags & rtnp::OPEN_LAN) {
        // 子网跳板：payload = str host + u16 port，只允许私有 IPv4
        std::string h = r.strBytes();
        port = r.u16();
        if (r.err || h.empty() || port == 0) {
            sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "bad open");
            return;
        }
        if (!netScanPrivateV4(h)) {
            sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, "host not allowed");
            return;
        }
        // 部署只需要 22；其它端口仍按 allow_ports 放行
        if (port != 22 && !portAllowed(port)) {
            sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, "port not allowed");
            return;
        }
        host = h;
    }
    else {
        port = r.u16();
        if (r.err || port == 0) {
            sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "bad open");
            return;
        }
        if (!portAllowed(port) && port != webPort()) {
            sendOpenFail(f->sid, rtnp::TARGET_NOT_ALLOWED, "port not allowed");
            return;
        }
    }
    if (streamFind(f->sid) != NULL) {
        sendOpenFail(f->sid, rtnp::PROTOCOL_ERROR, "sid in use");
        return;
    }

    auto* s = new LocalStream{};
    s->app = this;
    s->sid = f->sid;
    s->target_port = port;
    had_stream = 1;
    s->credit = rtnp::DEFAULT_CREDIT;
    s->opened_ms = wallMs();
    s->next = streams;
    streams = s;

    hio_t* io = hio_create_socket(loop, host.c_str(), port, HIO_TYPE_TCP, HIO_CLIENT_SIDE);
    if (io == NULL) {
        sendOpenFail(f->sid, rtnp::TARGET_REFUSED, "socket failed");
        streamFree(s);
        return;
    }
    s->local = io;
    hio_set_context(io, s);
    hio_setcb_connect(io, localConnectCb);
    hio_setcb_close(io, localCloseCb);
    hio_set_max_write_bufsize(io, rtnp::CONN_INFLIGHT + rtnp::MAX_PAYLOAD);
    if (hio_connect(io) != 0) {
        sendOpenFail(f->sid, rtnp::TARGET_REFUSED, "connect failed");
        s->local = NULL;
        streamFree(s);
    }
}

// OPEN_SHELL：forkpty 起交互 shell，pty 挂进事件循环，复用现有 DATA/流控逻辑
int AgentApp::openShellStream(LocalStream* s) {
    pid_t pid = -1;
    hio_t* pty = shellSpawnPty(loop, s, localReadCb, localCloseCb, &pid);
    if (pty == NULL) return -1;
    s->child_pid = pid;
    s->local = pty;
    s->connected = 1;
    rtnp::Writer w;
    w.str("127.0.0.1");
    w.u16(0);
    rtnp::send(io, rtnp::OPEN_OK, s->sid, w.data, (uint16_t)w.len);
    logf_d_("[agent] shell stream %u spawned pid=%d", s->sid, (int)pid);
    return 0;
}

void AgentApp::killShellChild(LocalStream* s) {
    if (s->child_pid > 0) {
        // 插件命令流是 setsid 起的独立进程组，按组发信号才能带走它 fork 出来的子进程
        if (s->is_plugin_cmd)
            kill(-s->child_pid, SIGTERM);
        else
            kill(s->child_pid, SIGHUP);
        waitpid(s->child_pid, NULL, WNOHANG);
        s->child_pid = -1;
    }
}
