#include "client_app.hpp"
#include "client_web.hpp"
#include "client_store.hpp"
#include "common/logging.hpp"
#include "common/shell_spawn.hpp"
#include "common/token_util.hpp"
#include "common/stream_util.hpp"
#include "cpputil/json.hpp"
#include "hversion.h"

#include <sys/ioctl.h>
#include "shell_client.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <time.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>

#include "hsocket.h"

// accept 回调拿不到 hio_context（新连接尚未挂对象），用进程内单例指针
static ClientApp* g_self = nullptr;

// ---------------------------------------------------------------- 回调薄封装

void ClientApp::localReadCb(hio_t* io, void* buf, int n) {
    auto* s = (ClientStream*)hio_context(io);
    if (s) s->app->onLocalRead(s, buf, n);
}

void ClientApp::localWriteCb(hio_t* io, const void* buf, int len) {
    (void)buf; (void)len;
    auto* s = (ClientStream*)hio_context(io);
    if (s) s->app->onLocalWrite(s);
}

void ClientApp::localCloseCb(hio_t* io) {
    auto* s = (ClientStream*)hio_context(io);
    if (s) s->app->onLocalClose(s);
}

void ClientApp::acceptCb(hio_t* io) {
    if (g_self) g_self->onLocalAccept(io);
}

void ClientApp::fwdAcceptCb(hio_t* io) {
    if (g_self) g_self->onFwdAccept(io);
}

void ClientApp::closeTimeoutCb(htimer_t* t) {
    auto* s = (ClientStream*)hevent_userdata(t);
    if (s) s->app->onCloseTimeout(s);
}

void ClientApp::openTimeoutCb(htimer_t* t) {
    auto* s = (ClientStream*)hevent_userdata(t);
    if (s) s->app->onOpenTimeout(s);
}

// ---------------------------------------------------------------- 会话管理

ClientStream* ClientApp::streamFind(uint32_t sid) {
    for (ClientStream* s = streams; s; s = s->next) {
        if (s->sid == sid) return s;
    }
    return NULL;
}

void ClientApp::streamFree(ClientStream* s) {
    ClientStream** pp = &streams;
    while (*pp) {
        if (*pp == s) { *pp = s->next; break; }
        pp = &(*pp)->next;
    }
    if (s->close_timer) { htimer_del(s->close_timer); s->close_timer = NULL; }
    if (s->open_timer) { htimer_del(s->open_timer); s->open_timer = NULL; }
    if (s->local && !hio_is_closed(s->local)) {
        // 先摘掉 context，避免 close_cb 再次回到已释放的 stream
        hio_set_context(s->local, NULL);
        hio_close(s->local);
    }
    // 串口流自己的链接：删掉悬空的 symlink，否则工具会打到一个已经回收的 pts
    if (s->is_tty && s->tty_link[0]) unlink(s->tty_link);
    delete s;
}

// 半关闭 60s 未收到对端 CLOSE：RESET(CLOSE_TIMEOUT) 并回收（设计 §7.5）
void ClientApp::onCloseTimeout(ClientStream* s) {
    s->close_timer = NULL;
    if (io && state == 2 && !hio_is_closed(io)) {
        rtnp::Writer w;
        w.u16(rtnp::CLOSE_TIMEOUT);
        rtnp::send(io, rtnp::RESET, s->sid, w.data, (uint16_t)w.len);
    }
    streamFree(s);
}

void ClientApp::armCloseTimer(ClientStream* s) {
    if (s->close_timer) return;
    s->close_timer = htimer_add(loop, closeTimeoutCb, 60000, 1);
    hevent_set_userdata(s->close_timer, s);
}

void ClientApp::socksReply(hio_t* io, uint8_t rep) {
    uint8_t r[10] = { 0x05, rep, 0x00, 0x01, 0, 0, 0, 0, 0, 0 };
    logf_d_("[client] socks5 reply rep=0x%02x", rep);
    hio_write(io, r, sizeof(r));
}

int ClientApp::validDevid(const char* s) {
    if (s == NULL || s[0] == '\0') return 0;
    size_t n = 0;
    // 首字符不要求是字母：部署页允许 devid 写成 IP（192.168.1.64），一键部署的默认
    // devid 也是从主机名/IP 生成的，限制成「字母开头」会让这类设备的 SOCKS5 直接失败。
    for (const char* p = s; *p; ++p, ++n) {
        char c = *p;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return 0;
    }
    return n <= 64;
}

void ClientApp::flushPending(ClientStream* s) {
    if (s->state != CS_OPEN || state != 2) return;
    while (s->pending.len > 0 && s->credit > 0) {
        size_t n = s->pending.len;
        if (n > s->credit) n = s->credit;
        if (n > rtnp::MAX_PAYLOAD) n = rtnp::MAX_PAYLOAD;
        if (rtnp::send(io, rtnp::DATA, s->sid, s->pending.data, (uint16_t)n) != 0) return;
        s->credit -= (uint32_t)n;
        s->pending.consume(n);
    }
    if (s->pending.len > 0) {
        if (!s->paused) { hio_read_stop(s->local); s->paused = 1; }
    } else if (s->paused) {
        s->paused = 0;
        hio_read(s->local);
    }
}

void ClientApp::onOpenTimeout(ClientStream* s) {
    s->open_timer = NULL;
    if (s->state != CS_OPENING) return;
    // OPEN 15s 未决：RESET 通知 B/C 取消，释放本地，避免映射悬挂
    if (state == 2 && io && !hio_is_closed(io)) {
        rtnp::send(io, rtnp::RESET, s->sid, NULL, 0);
    }
    if (s->local && !s->is_forward) socksReply(s->local, 0x04);
    if (s->local) {
        s->state = CS_CLOSED;   // 让 onLocalClose 走 streamFree 分支
        hio_close(s->local);
    } else {
        streamFree(s);
    }
}

void ClientApp::armOpenTimer(ClientStream* s) {
    s->open_timer = htimer_add(loop, openTimeoutCb, 15000, 1);
    hevent_set_userdata(s->open_timer, s);
}

// ---------------------------------------------------------------- SOCKS5 握手

void ClientApp::trySocks(ClientStream* s) {
    for (;;) {
        if (s->state == CS_HANDSHAKE) {
            if (s->hs.len < 2) return;
            uint8_t* p = s->hs.data;
            if (p[0] != 0x05) { hio_close(s->local); return; }
            size_t need = 2 + p[1];
            if (s->hs.len < need) return;
            uint8_t reply[2] = { 0x05, 0x00 };
            hio_write(s->local, reply, 2);
            s->hs.consume(need);
            s->state = CS_REQUEST;
            continue;
        }
        if (s->state == CS_REQUEST) {
            if (s->hs.len < 4) return;
            uint8_t* p = s->hs.data;
            if (p[0] != 0x05) { hio_close(s->local); return; }
            if (p[1] != 0x01) { socksReply(s->local, 0x07); hio_close(s->local); return; }
            char devid[128] = {0};
            uint16_t port = 0;
            size_t need = 0;
            if (p[3] == 0x01) {
                // IPv4 字面量：devid 允许写成 IP，标准客户端对 IP 目标发的是 ATYP=1。
                // 以前只认 ATYP=3，curl --socks5 连 IP devid 会直接 0x08。
                if (s->hs.len < 10) return;
                snprintf(devid, sizeof(devid), "%u.%u.%u.%u", p[4], p[5], p[6], p[7]);
                port = (uint16_t)((p[8] << 8) | p[9]);
                need = 10;
            } else if (p[3] == 0x03) {
                if (s->hs.len < 5) return;
                size_t dlen = p[4];
                need = 5 + dlen + 2;
                if (s->hs.len < need) return;
                if (dlen >= sizeof(devid)) { socksReply(s->local, 0x01); hio_close(s->local); return; }
                memcpy(devid, p + 5, dlen);
                port = (uint16_t)((p[5 + dlen] << 8) | p[6 + dlen]);
            } else {
                socksReply(s->local, 0x08);
                hio_close(s->local);
                return;
            }
            if (!validDevid(devid) || port == 0) { socksReply(s->local, 0x01); hio_close(s->local); return; }
            s->hs.consume(need);

            if (state != 2 || io == NULL) {
                socksReply(s->local, 0x01);
                hio_close(s->local);
                return;
            }

            s->sid = ++next_sid;
            s->state = CS_OPENING;
            armOpenTimer(s);

            rtnp::Writer w;
            w.str(devid);
            w.u16(port);
            rtnp::send(io, rtnp::OPEN, s->sid, w.data, (uint16_t)w.len);
            logf_d_("[client] OPEN %s:%u sid=%u", devid, port, s->sid);
            return;
        }
        return;
    }
}

void ClientApp::onLocalRead(ClientStream* s, void* buf, int readbytes) {
    if (readbytes <= 0) return;

    if (s->state < CS_OPEN) {
        if (s->hs.append(buf, (size_t)readbytes) != 0) { hio_close(s->local); return; }
        if (s->state == CS_HANDSHAKE || s->state == CS_REQUEST) {
            trySocks(s);
        }
        return;
    }
    if (s->state != CS_OPEN) return;
    // 只读监听：本地工具往 pts 写的东西没有意义，不能反向灌进设备
    if (s->is_tty && s->tty_monitor) return;
    s->up_bytes += (uint64_t)readbytes;
    // 注意：remote_closed 只表示 C→A 方向已 EOF，A→C 方向仍要转发客户端数据。
    if (s->pending.append(buf, (size_t)readbytes) != 0) {
        if (io) rtnp::send(io, rtnp::RESET, s->sid, NULL, 0);
        streamFree(s);
        return;
    }
    flushPending(s);
}

void ClientApp::maybeShutdownWrite(ClientStream* s) {
    rtShutdownLocalWrite(s->local, s->want_shutdown);
}

void ClientApp::maybeGrantWindow(ClientStream* s) {
    rtMaybeGrantWindow(s->local, io, s->sid, s->unacked, s->want_shutdown, localWriteCb);
}

void ClientApp::onLocalWrite(ClientStream* s) {
    maybeShutdownWrite(s);
    maybeGrantWindow(s);
}

void ClientApp::onLocalClose(ClientStream* s) {
    s->local = NULL;
    if (s->open_timer) { htimer_del(s->open_timer); s->open_timer = NULL; }
    if (state == 2 && io && !hio_is_closed(io)) {
        if (s->state == CS_OPENING) {
            // OPEN 未决时本地断开：通知 B 取消（CANCELLED），避免 relay 侧映射悬挂
            rtnp::send(io, rtnp::RESET, s->sid, NULL, 0);
        } else if (s->state == CS_OPEN && !s->local_eof) {
            s->local_eof = 1;
            rtnp::send(io, rtnp::CLOSE, s->sid, NULL, 0);
        }
    }
    if (s->state != CS_OPEN || s->remote_closed) {
        streamFree(s);
    } else {
        armCloseTimer(s);
    }
}

ClientStream* ClientApp::streamNew(hio_t* io) {
    auto* s = new ClientStream{};
    s->app = this;
    s->local = io;
    s->opened_ms = loop ? hloop_now_ms(loop) : 0;
    s->credit = rtnp::DEFAULT_CREDIT;
    s->next = streams;
    streams = s;

    hio_set_context(io, s);
    hio_setcb_read(io, localReadCb);
    hio_setcb_close(io, localCloseCb);
    hio_set_max_write_bufsize(io, rtnp::CONN_INFLIGHT + rtnp::MAX_PAYLOAD);
    hio_read(io);
    return s;
}

void ClientApp::onReady() {
    // --tty / 旧版单串口配置：并进恢复列表，和页面打开的串口一起按顺序拉起
    if (tty_spec[0]) {
        bool tracked = false;
        for (auto& r : tty_restore_)
            if (r.first == tty_spec && r.second == 0) tracked = true;
        if (!tracked) tty_restore_.push_back({tty_spec, 0});
    }
    restoreTtyStreams();
}

void ClientApp::onAuthInfo(const char* username) {
    // 换令牌重连后要跟着更新：只在为空时赋值会让页面一直显示上一个账号。
    if (username != NULL && username[0] != '\0') snprintf(user, sizeof(user), "%s", username);
}

std::string ClientApp::ttySpecOf(const char* devid, const char* path, int baud, int db, int par, int stop,
                                 const char* link) {
    char pc = par == 1 ? 'E' : par == 2 ? 'O' : 'N';
    return std::string(devid) + ":" + path + "@" + std::to_string(baud) + "," +
           std::to_string(db) + pc + std::to_string(stop) + ":" + (link ? link : "");
}

ClientStream* ClientApp::findTty(const char* devid, const char* path, int monitor) {
    for (ClientStream* s = streams; s; s = s->next) {
        if (!s->is_tty) continue;
        if (s->tty_monitor != (monitor ? 1 : 0)) continue;
        if (strcmp(s->tty_devid, devid) == 0 && strcmp(s->tty_path, path) == 0) return s;
    }
    return NULL;
}

// 手动关闭：通知 relay 取消流，删掉本地链接，并从自动恢复列表中移除
void ClientApp::closeTtyStream(ClientStream* s) {
    if (!s) return;
    for (auto it = tty_restore_.begin(); it != tty_restore_.end(); ++it) {
        if (it->first == s->tty_spec && it->second == s->tty_monitor) {
            tty_restore_.erase(it);
            break;
        }
    }
    // 关掉的正好是 --tty / 旧配置里的那条：别让 onReady 再把 spec 加回来
    if (s->tty_spec == tty_spec) tty_spec[0] = '\0';
    if (state == 2 && io && !hio_is_closed(io)) rtnp::send(io, rtnp::RESET, s->sid, NULL, 0);
    // 先摘掉本地回调，避免 hio_close 再回到这条 stream
    if (s->local && !hio_is_closed(s->local)) hio_set_context(s->local, NULL);
    streamFree(s);
}

// devid:/dev/ttyUSB0@115200,8N1:/tmp/board01-tty（最后的 link 可为空）
int ClientApp::openTtySpec(const std::string& spec, int monitor, int takeover, std::string& err) {
    size_t c1 = spec.find(':');
    size_t at = spec.find('@', c1 == std::string::npos ? 0 : c1);
    size_t c2 = spec.rfind(':');
    if (c1 == std::string::npos || at == std::string::npos || c2 == std::string::npos || c2 <= at) {
        err = "串口格式应为 devid:/dev/ttyUSB0@115200,8N1:/tmp/link";
        return -1;
    }
    if (state != 2 || io == nullptr || hio_is_closed(io)) {
        err = "尚未连接 relay，无法打开串口";
        return -1;
    }
    std::string devid = spec.substr(0, c1);
    std::string path = spec.substr(c1 + 1, at - c1 - 1);
    std::string rest = spec.substr(at + 1, c2 - at - 1);
    std::string link = spec.substr(c2 + 1);
    if (!validDevid(devid.c_str())) { err = "设备 ID 无效"; return -1; }
    if (spec.size() >= sizeof(tty_spec)) { err = "串口参数过长"; return -1; }
    int baud = 115200, db = 8, par = 0, stop = 1;
    char ps = 'N';
    if (sscanf(rest.c_str(), "%d,%d%c%d", &baud, &db, &ps, &stop) < 3) {
        err = "串口参数应为 115200,8N1";
        return -1;
    }
    if (ps == 'E' || ps == 'e') par = 1;
    else if (ps == 'O' || ps == 'o') par = 2;
    if (path.empty() || path[0] != '/') {
        err = "串口路径必须是绝对路径";
        return -1;
    }
    // 同一串口只能有一个 owner（agent 也会拦，但本地先挡掉能给出更准确的提示）。
    // 想同时看同一串口用「只读监听」，想抢回来用「强制接管」。
    ClientStream* same = findTty(devid.c_str(), path.c_str(), monitor);
    if (!monitor) {
        ClientStream* owner = findTty(devid.c_str(), path.c_str(), 0);
        if (owner && !takeover) {
            err = "该串口已经打开（" + std::string(owner->tty_link[0] ? owner->tty_link : "另一个会话") +
                  "）；并行只读请用只读监听，需要独占请用强制接管";
            return -1;
        }
        if (owner && takeover) closeTtyStream(owner);   // 抢占前先释放本机的旧 PTY
    } else if (same) {
        err = "该串口已经有只读监听会话";
        return -1;
    }

    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) {
        err = std::string("openpty 失败：") + strerror(errno);
        if (master >= 0) close(master);
        return -1;
    }
    const char* slave = ptsname(master);
    if (!slave) { close(master); err = "ptsname 失败"; return -1; }
    if (!link.empty()) {
        unlink(link.c_str());
        if (symlink(slave, link.c_str()) != 0) {
            err = "创建链接 " + link + " 失败：" + strerror(errno);
            close(master);
            return -1;
        }
    }
    hio_t* pty = hio_get(loop, master);
    if (!pty) { close(master); err = "注册 PTY 到事件循环失败"; return -1; }

    ClientStream* s = streamNew(pty);
    s->is_forward = 1;
    s->state = CS_OPEN;
    s->sid = ++next_sid;
    s->is_tty = 1;
    s->tty_monitor = monitor ? 1 : 0;
    s->tty_spec = spec;
    snprintf(s->tty_devid, sizeof(s->tty_devid), "%s", devid.c_str());
    snprintf(s->tty_path, sizeof(s->tty_path), "%s", path.c_str());
    snprintf(s->tty_link, sizeof(s->tty_link), "%s", link.c_str());
    s->tty_baud = baud; s->tty_db = db; s->tty_par = par; s->tty_stop = stop;

    // 重连后自动恢复；用户手动关闭会从列表里移除
    bool tracked = false;
    for (auto& r : tty_restore_)
        if (r.first == spec && r.second == (monitor ? 1 : 0)) tracked = true;
    if (!tracked) tty_restore_.push_back({spec, monitor ? 1 : 0});

    rtnp::Writer w;
    w.str(devid.c_str());
    w.str(path.c_str());
    w.u32((uint32_t)baud);
    w.u8((uint8_t)db);
    w.u8((uint8_t)par);
    w.u8((uint8_t)stop);
    int flags = rtnp::OPEN_TTY;
    if (monitor) flags |= rtnp::OPEN_TTY_MONITOR;
    if (takeover) flags |= rtnp::OPEN_TTY_TAKEOVER;
    rtnp::send(this->io, rtnp::OPEN, s->sid, w.data, (uint16_t)w.len, flags);
    logf_("[client] tty%s %s:%s -> %s (%d,%d%c%d)", monitor ? "(monitor)" : "", devid.c_str(), path,
        s->tty_link[0] ? s->tty_link : slave, baud, db, par == 1 ? 'E' : par == 2 ? 'O' : 'N', stop);
    return 0;
}

// 断线重连后按记录恢复串口；先开 owner 再开 monitor，monitor 依赖 owner 存在
void ClientApp::restoreTtyStreams() {
    if (tty_restore_.empty()) return;
    for (int pass = 0; pass < 2; ++pass) {
        // openTtySpec 可能追加 tty_restore_，用下标遍历避免迭代器失效
        for (size_t i = 0; i < tty_restore_.size(); ++i) {
            const std::string spec = tty_restore_[i].first;
            const int monitor = tty_restore_[i].second;
            if ((monitor != 0) != (pass == 1)) continue;
            size_t c1 = spec.find(':');
            size_t at = spec.find('@', c1 == std::string::npos ? 0 : c1);
            size_t c2 = spec.rfind(':');
            if (c1 == std::string::npos || at == std::string::npos || c2 == std::string::npos) continue;
            std::string dv = spec.substr(0, c1);
            std::string pa = spec.substr(c1 + 1, at - c1 - 1);
            if (findTty(dv.c_str(), pa.c_str(), monitor)) continue;
            std::string err;
            if (openTtySpec(spec, monitor, 0, err) != 0)
                logf_w_("[client] 恢复串口失败 %s：%s", spec.c_str(), err.c_str());
        }
    }
}

void ClientApp::onSpawnAgent(const rtnp::Frame* f) {
    rtnp::Reader r(f->payload, f->len);
    char devid[128] = {0};
    r.str(devid, sizeof(devid));
    if (r.err || devid[0] == '\0') return;
    if (!allow_shell) {
        logf_w_("[client] SPAWN_AGENT %s ignored (--allow-shell off)", devid);
        return;
    }
    // 只允许给自己起 agent：devid 必须是 a:<本连接 user>
    if (strncmp(devid, "a:", 2) != 0 || strcmp(devid + 2, user) != 0) {
        logf_w_("[client] SPAWN_AGENT %s rejected (not self)", devid);
        return;
    }
    spawnAgent(devid);
}

void ClientApp::spawnAgent(const char* devid) {
    for (auto& c : children) {
        if (strcmp(c.devid, devid) == 0 && c.pid > 0 && kill(c.pid, 0) == 0) {
            return;   // 已在运行
        }
    }
    int slot = -1;
    for (int i = 0; i < 8; ++i) {
        if (children[i].pid <= 0 || kill(children[i].pid, 0) != 0) { slot = i; break; }
    }
    if (slot < 0) { logf_e_("[client] spawn %s: too many agents", devid); return; }

    char path[600];
    if (agent_path[0]) {
        snprintf(path, sizeof(path), "%s", agent_path);
    } else {
        char exe[512] = {0};
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (n <= 0) { logf_e_("[client] readlink /proc/self/exe failed"); return; }
        exe[n] = '\0';
        char* slash = strrchr(exe, '/');
        if (slash) *slash = '\0'; else snprintf(exe, sizeof(exe), ".");
        snprintf(path, sizeof(path), "%s/rtunnel-agent", exe);
    }

    char port_s[16], idle_s[16];
    snprintf(port_s, sizeof(port_s), "%d", port);
    snprintf(idle_s, sizeof(idle_s), "%d", agent_idle);

    // 把完整 relay 列表传给子 agent，让它也能故障切换
    char ep_buf[8][300];
    const char* ep_arg[8] = {0};
    int nep = (int)endpoints.size();
    if (nep > 8) nep = 8;
    for (int i = 0; i < nep; ++i) {
        const TunnelEndpoint& ep = endpoints[i];
        if (ep.host.find(':') != std::string::npos) {
            snprintf(ep_buf[i], sizeof(ep_buf[i]), "[%s]:%d", ep.host.c_str(), ep.port);
        } else {
            snprintf(ep_buf[i], sizeof(ep_buf[i]), "%s:%d", ep.host.c_str(), ep.port);
        }
        ep_arg[i] = ep_buf[i];
    }

    const char* argv[64];
    int argc = 0;
    argv[argc++] = path;
    for (int i = 0; i < nep; ++i) {
        argv[argc++] = "--server"; argv[argc++] = ep_arg[i];
    }
    if (nep == 0) { argv[argc++] = "--server"; argv[argc++] = host; }
    argv[argc++] = "--port";   argv[argc++] = port_s;
    argv[argc++] = "--devid";  argv[argc++] = devid;
    argv[argc++] = "--allow-shell";
    argv[argc++] = "--max-idle"; argv[argc++] = idle_s;
    if (!agent_config.empty()) { argv[argc++] = "--config-file"; argv[argc++] = agent_config.c_str(); }
    if (tls_ca[0])   { argv[argc++] = "--tls-ca";   argv[argc++] = tls_ca; }
    if (tls_cert[0]) { argv[argc++] = "--tls-cert"; argv[argc++] = tls_cert; }
    if (tls_key[0])  { argv[argc++] = "--tls-key";  argv[argc++] = tls_key; }
    if (tls_sni[0])  { argv[argc++] = "--tls-sni";  argv[argc++] = tls_sni; }
    if (logEnabled(RTLOG_DEBUG)) argv[argc++] = "--verbose";
    argv[argc] = NULL;

    pid_t pid = fork();
    if (pid < 0) { logf_e_("[client] fork agent failed"); return; }
    if (pid == 0) {
        setsid();
        int fd = open("/tmp/rtunnel-agent.log", O_CREAT | O_WRONLY | O_APPEND, 0600);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); }
        int nullfd = open("/dev/null", O_RDONLY);
        if (nullfd >= 0) dup2(nullfd, 0);
        execv(path, (char* const*)argv);
        _exit(127);
    }
    snprintf(children[slot].devid, sizeof(children[slot].devid), "%s", devid);
    children[slot].pid = pid;
    logf_("[client] spawn agent %s pid=%d", devid, (int)pid);
}

void ClientApp::onLocalAccept(hio_t* io) {
    streamNew(io);   // 初始状态 CS_HANDSHAKE
}

// 端口映射模式：本地端口直接对应 devid:target_port，跳过 SOCKS5 握手
void ClientApp::onFwdAccept(hio_t* io) {
    struct sockaddr* la = hio_localaddr(io);
    int lport = la ? sockaddr_port((sockaddr_u*)la) : 0;
    int idx = -1;
    for (int i = 0; i < nfwd; ++i) {
        if (fwd[i].listen_port == lport) { idx = i; break; }
    }
    if (idx < 0 || state != 2 || io == NULL) {
        hio_close(io);
        return;
    }
    ClientStream* s = streamNew(io);
    s->is_forward = 1;
    s->fwd_port = fwd[idx].listen_port;
    s->state = CS_OPENING;
    s->sid = ++next_sid;
    armOpenTimer(s);

    rtnp::Writer w;
    w.str(fwd[idx].devid);
    w.u16((uint16_t)fwd[idx].target_port);
    rtnp::send(this->io, rtnp::OPEN, s->sid, w.data, (uint16_t)w.len);
    logf_d_("[client] forward %s:%d -> %s:%d sid=%u",
                       fwd[idx].listen_host, lport,
                       fwd[idx].devid, fwd[idx].target_port, s->sid);
}

// READY 后的会话级帧（连接级 HELLO/AUTH/PING 由 TunnelLink 处理）
void ClientApp::onFrame(rtnp::Frame* f) {
    if (f->type == rtnp::SPAWN_AGENT) { onSpawnAgent(f); return; }
    if (f->type == rtnp::DEVICE_LIST) { onDeviceList(f); return; }
    if (f->type == rtnp::DEVICE_INFO) { onDeviceInfo(f); return; }
    ClientStream* s = streamFind(f->sid);
    logf_d_("[client] frame type=0x%02x sid=%u found=%d", f->type, f->sid, s ? 1 : 0);
    if (s == NULL) return;

    switch (f->type) {
    case rtnp::OPEN_OK:
        if (s->open_timer) { htimer_del(s->open_timer); s->open_timer = NULL; }
        if (s->state != CS_OPENING) return;
        s->state = CS_OPEN;
        if (!s->is_forward) socksReply(s->local, 0x00);
        // 客户端可能在收到 SOCKS5 应答前就发了数据（pipelining）
        if (s->hs.len > 0) {
            s->pending.append(s->hs.data, s->hs.len);
            s->hs.clear();
        }
        flushPending(s);
        return;
    case rtnp::OPEN_FAIL: {
        if (s->open_timer) { htimer_del(s->open_timer); s->open_timer = NULL; }
        rtnp::Reader r(f->payload, f->len);
        uint16_t code = r.u16();
        logf_w_("[client] OPEN_FAIL sid=%u code=%u", s->sid, code);
        if (s->is_tty && f->len > 2) {
            tty_error_.assign((const char*)f->payload + 2, (size_t)(f->len - 2));
            tty_error_ms_ = loop ? hloop_now_ms(loop) : 1;
            logf_w_("[client] tty open failed: %s", tty_error_.c_str());
        }
        uint8_t rep = 0x01;
        if (code == rtnp::DEVICE_OFFLINE || code == rtnp::TIMEOUT) rep = 0x04;
        else if (code == rtnp::TARGET_REFUSED) rep = 0x05;
        else if (code == rtnp::ACL_DENIED || code == rtnp::TARGET_NOT_ALLOWED ||
                 code == rtnp::QUOTA_EXCEEDED || code == rtnp::SESSION_LIMIT) rep = 0x02;
        else if (code == rtnp::RATE_LIMITED) rep = 0x01;
        if (!s->is_forward) socksReply(s->local, rep);
        s->state = CS_CLOSED;   // relay 侧已删映射，防止 onLocalClose 再发 RESET
        hio_close(s->local);
        return;
    }
    case rtnp::DATA:
        if (s->state != CS_OPEN || s->local == NULL) return;
        if (f->len > 0) {
            int wr = hio_write(s->local, f->payload, f->len);
            if (s->is_tty) logf_d_("[client] tty write %d -> %d", f->len, wr);
            s->unacked += f->len;
            s->down_bytes += (uint64_t)f->len;
        }
        maybeGrantWindow(s);
        return;
    case rtnp::WINDOW: {
        rtnp::Reader r(f->payload, f->len);
        uint32_t inc = r.u32();
        if (r.err) return;
        s->credit += inc;
        if (s->credit > rtnp::DEFAULT_CREDIT) s->credit = rtnp::DEFAULT_CREDIT;
        flushPending(s);
        return;
    }
    case rtnp::CLOSE:
        // owner 关闭时 agent 会连坐关闭监听流；监听不会自己恢复，从重连列表里摘掉
        if (s->is_tty && s->tty_monitor) {
            for (auto it = tty_restore_.begin(); it != tty_restore_.end(); ++it) {
                if (it->first == s->tty_spec && it->second == 1) {
                    tty_restore_.erase(it);
                    break;
                }
            }
        }
        s->remote_closed = 1;
        if (s->is_tty) {
            // 串口没有半关闭语义：对端关掉（owner 关闭或接管）后本地 PTY 直接回收
            streamFree(s);
            return;
        }
        if (s->local == NULL) { streamFree(s); return; }
        if (hio_write_is_complete(s->local)) {
            shutdown(hio_fd(s->local), SHUT_WR);
            s->want_shutdown = 0;
        } else {
            s->want_shutdown = 1;
            hio_setcb_write(s->local, localWriteCb);
        }
        if (s->local_eof) streamFree(s);
        else armCloseTimer(s);
        return;
    case rtnp::RESET:
        streamFree(s);
        return;
    default:
        return;
    }
}

void ClientApp::onLinkDown() {
    resetDeviceCache();
    // tty_restore_ 保留：重连后 onReady() 会按原参数重新拉起
    while (streams) streamFree(streams);
}

// 换了 relay：随需 agent 仍绑在旧 relay 上，杀掉让新 relay 重新触发拉起
void ClientApp::onEndpointChange(size_t from, size_t to) {
    (void)from; (void)to;
    for (auto& c : children) {
        if (c.pid > 0) {
            kill(c.pid, SIGTERM);
            logf_("[client] spawn agent %s stopped (relay switched)", c.devid);
            c.pid = -1;
        }
    }
}

// ---------------------------------------------------------------- 本地 Web 控制台

namespace {

std::string epText(const TunnelEndpoint& ep) {
    if (ep.host.find(':') != std::string::npos) return "[" + ep.host + "]:" + std::to_string(ep.port);
    return ep.host + ":" + std::to_string(ep.port);
}

std::string addrText(struct sockaddr* sa) {
    if (!sa) return std::string();
    char ip[64] = {0};
    sockaddr_ip((sockaddr_u*)sa, ip, sizeof(ip));
    int port = sockaddr_port((sockaddr_u*)sa);
    std::string s = ip;
    if (s.find(':') != std::string::npos) s = "[" + s + "]";
    return s + ":" + std::to_string(port);
}

const char* streamStateText(int st) {
    switch (st) {
    case CS_HANDSHAKE: return "handshake";
    case CS_REQUEST:   return "request";
    case CS_OPENING:   return "opening";
    case CS_OPEN:      return "open";
    default:           return "closed";
    }
}

std::string wallText(long long ts) {
    if (ts <= 0) return std::string();
    struct tm tmv;
    time_t t = (time_t)ts;
    if (localtime_r(&t, &tmv) == nullptr) return std::string();
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmv);
    return std::string(buf);
}

struct WebPost {
    hevent_t             ev;
    std::function<void()> fn;
};

void webPostCb(hevent_t* ev) {
    auto* p = (WebPost*)hevent_userdata(ev);
    if (p) {
        if (p->fn) p->fn();
        delete p;
    }
}

struct WebResult {
    std::mutex              mu;
    std::condition_variable cv;
    bool                    done = false;
    std::string             out;
};

} // namespace

bool ClientApp::webPost(std::function<void()> fn) {
    if (!loop) return false;
    auto* p = new WebPost;
    memset(&p->ev, 0, sizeof p->ev);
    p->ev.cb = webPostCb;
    p->ev.userdata = p;
    p->fn = std::move(fn);
    hloop_post_event(loop, &p->ev);
    return true;
}

std::string ClientApp::webCall(const std::function<std::string()>& fn, int timeout_ms) {
    auto r = std::make_shared<WebResult>();
    if (!webPost([fn, r]() {
            std::string s;
            try {
                s = fn();
            } catch (...) {
                s = "{\"ok\":false,\"error\":\"内部错误\"}";
            }
            {
                std::lock_guard<std::mutex> lk(r->mu);
                r->out = std::move(s);
                r->done = true;
            }
            r->cv.notify_all();
        })) {
        return std::string();
    }
    std::unique_lock<std::mutex> lk(r->mu);
    if (!r->cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&]() { return r->done; }))
        return std::string();
    return r->out;
}

int ClientApp::startSocks(std::string& err) {
    if (socks_io) return 0;
    hio_t* lio = nullptr;
#ifdef ENABLE_UDS
    if (socks_uds[0]) {
        unlink(socks_uds);
        lio = hio_create_socket(loop, socks_uds, -1, HIO_TYPE_TCP, HIO_SERVER_SIDE);
        if (lio) {
            hio_setcb_accept(lio, acceptCb);
            if (hio_accept(lio) != 0) { hio_close(lio); lio = nullptr; }
        }
        if (!lio) { err = std::string("监听 unix:") + socks_uds + " 失败"; return -1; }
        chmod(socks_uds, 0600);
        logf_("[client] socks5 listening on unix:%s", socks_uds);
    }
    else
#endif
    {
        lio = hloop_create_tcp_server(loop, socks_host, socks_port, acceptCb);
        if (!lio) {
            err = std::string("监听 ") + socks_host + ":" + std::to_string(socks_port) + " 失败";
            return -1;
        }
        logf_("[client] socks5 listening on %s:%d", socks_host, socks_port);
    }
    socks_io = lio;
    socks_since_ms_ = loop ? hloop_now_ms(loop) : 0;
    return 0;
}

void ClientApp::stopSocks() {
    if (socks_io) {
        hio_close(socks_io);
        socks_io = nullptr;
    }
#ifdef ENABLE_UDS
    if (socks_uds[0]) unlink(socks_uds);
#endif
    socks_enabled = 0;
}

int ClientApp::addForward(const char* host, int listen_port, const char* devid,
                          int target_port, std::string& err) {
    if (nfwd >= 8) { err = "端口映射最多 8 条"; return -1; }
    if (!host || !host[0]) host = "127.0.0.1";
    if (listen_port <= 0 || listen_port > 65535) { err = "监听端口无效"; return -1; }
    if (target_port <= 0 || target_port > 65535) { err = "目标端口无效"; return -1; }
    if (!validDevid(devid)) { err = "设备 ID 无效"; return -1; }
    for (int i = 0; i < nfwd; ++i) {
        if (fwd[i].listen_port == listen_port) { err = "监听端口已在映射中"; return -1; }
    }
    hio_t* lio = hloop_create_tcp_server(loop, host, listen_port, fwdAcceptCb);
    if (!lio) { err = "监听 " + std::string(host) + ":" + std::to_string(listen_port) + " 失败"; return -1; }
    Forward& f = fwd[nfwd++];
    snprintf(f.listen_host, sizeof(f.listen_host), "%s", host);
    f.listen_port = listen_port;
    snprintf(f.devid, sizeof(f.devid), "%s", devid);
    f.target_port = target_port;
    f.listen_io = lio;
    f.created_ms = loop ? hloop_now_ms(loop) : 0;
    logf_("[client] forward listening on %s:%d -> %s:%d", host, listen_port, devid, target_port);
    return 0;
}

int ClientApp::delForward(int listen_port, std::string& err) {
    for (int i = 0; i < nfwd; ++i) {
        if (fwd[i].listen_port != listen_port) continue;
        if (fwd[i].listen_io) hio_close(fwd[i].listen_io);
        for (int j = i; j + 1 < nfwd; ++j) fwd[j] = fwd[j + 1];
        nfwd--;
        fwd[nfwd] = Forward{};
        logf_("[client] forward removed on port %d", listen_port);
        return 0;
    }
    err = "没有该监听端口的映射";
    return -1;
}

bool ClientApp::saveForwardsDb(std::string& err) {
    if (!store_) {
        err = "配置库未打开";
        return false;
    }
    std::vector<ClientStoredForward> list;
    for (int i = 0; i < nfwd; ++i) {
        ClientStoredForward f;
        f.host = fwd[i].listen_host;
        f.listen_port = fwd[i].listen_port;
        f.devid = fwd[i].devid;
        f.target_port = fwd[i].target_port;
        list.push_back(std::move(f));
    }
    return store_->saveForwards(list, err);
}

// 串口恢复列表存到 settings.tty：JSON 数组，旧版本是单个 spec 字符串，读取时兼容
bool ClientApp::saveTtyDb(std::string& err) {
    if (!store_) {
        err = "配置库未打开";
        return false;
    }
    nlohmann::json arr = nlohmann::json::array();
    for (auto& r : tty_restore_) arr.push_back({{"spec", r.first}, {"monitor", r.second}});
    return store_->set("tty", arr.dump(), err);
}

// ---------------------------------------------------------------- 设备目录

void ClientApp::resetDeviceCache() {
    relay_devices_.clear();
    relay_devices_next_.clear();
    relay_devices_total_ = 0;
    relay_devices_ms_ = 0;
    relay_devices_loading_ = false;
    dev_list_req_ms_ = 0;
    relay_devices_error_.clear();
    dev_list_sid_ = 0;
    dev_list_next_offset_ = 0;
    dev_info_.clear();
    dev_info_ms_.clear();
    dev_info_req_ms_.clear();
    dev_info_pending_.clear();
}

void ClientApp::requestDeviceList(int offset) {
    if (!ready()) return;
    // relay 不认识的新帧会回 ERROR，而 ERROR 在 TunnelLink 里会断链。先按握手版本挡掉：
    // 旧 relay（或没上报版本的老版本）直接给页面一个明确提示，而不是把连接打掉。
    if (relay_proto < 2) {
        relay_devices_loading_ = false;
        relay_devices_error_ = relay_proto == 0
            ? "relay 未上报协议版本，无法获取设备列表（请升级 relay）"
            : "relay 协议 v" + std::to_string(relay_proto) + " 不支持设备列表（请升级 relay）";
        relay_devices_ms_ = loop ? hloop_now_ms(loop) : 0;
        return;
    }
    using nlohmann::json;
    json q;
    q["offset"] = offset > 0 ? offset : 0;
    q["limit"] = 40;
    if (offset <= 0) relay_devices_next_.clear();
    dev_list_sid_ = next_ctl_sid_++;
    dev_list_next_offset_ = offset > 0 ? offset : 0;
    dev_list_req_ms_ = hloop_now_ms(loop);
    relay_devices_loading_ = true;
    relay_devices_error_.clear();
    rtnp::Writer w;
    w.str(q.dump().c_str());
    if (w.err) {
        relay_devices_loading_ = false;
        return;
    }
    rtnp::send(io, rtnp::DEVICE_LIST_REQ, dev_list_sid_, w.data, (uint16_t)w.len);
}

void ClientApp::requestDeviceInfo(const std::string& devid) {
    if (!ready() || devid.empty()) return;
    uint64_t now = hloop_now_ms(loop);
    uint32_t sid = next_ctl_sid_++;
    dev_info_pending_[sid] = devid;
    dev_info_req_ms_[devid] = now;
    // 页面反复刷新时最多同时挂 8 个，旧的直接丢掉（迟到的回复按 sid 找不到就忽略）
    while (dev_info_pending_.size() > 8) dev_info_pending_.erase(dev_info_pending_.begin());
    rtnp::Writer w;
    w.str(devid.c_str());
    rtnp::send(io, rtnp::DEVICE_INFO_REQ, sid, w.data, (uint16_t)w.len);
}

void ClientApp::onDeviceList(rtnp::Frame* f) {
    using nlohmann::json;
    if (!relay_devices_loading_ || f->sid != dev_list_sid_) return;
    rtnp::Reader r(f->payload, f->len);
    std::string body = r.strBytes();
    auto j = json::parse(body, nullptr, false);
    if (r.err || j.is_discarded() || !j.is_object()) {
        relay_devices_loading_ = false;
        relay_devices_error_ = "设备列表解析失败";
        relay_devices_ms_ = hloop_now_ms(loop);
        return;
    }
    if (!(j.contains("ok") && j["ok"].is_boolean() && j["ok"].get<bool>())) {
        relay_devices_loading_ = false;
        relay_devices_error_ = j.contains("error") && j["error"].is_string() ? j["error"].get<std::string>()
                                                                            : "relay 拒绝设备列表请求";
        relay_devices_ms_ = hloop_now_ms(loop);
        return;
    }
    json items = j.contains("items") && j["items"].is_array() ? j["items"] : json::array();
    int total = j.contains("total") && j["total"].is_number_integer() ? j["total"].get<int>() : (int)items.size();
    int next = j.contains("next_offset") && j["next_offset"].is_number_integer()
                   ? j["next_offset"].get<int>()
                   : dev_list_next_offset_ + (int)items.size();
    if (!items.empty()) {
        std::string arr = items.dump();
        if (relay_devices_next_.empty()) relay_devices_next_ = arr;
        else if (arr.size() > 2)
            relay_devices_next_.insert(relay_devices_next_.size() - 1, "," + arr.substr(1, arr.size() - 2));
    }
    // 单帧装不下时 relay 会少给几台，next_offset 是它实际给到的位置；必须前进才继续，
    // 否则空页会变成死循环。
    if (next > dev_list_next_offset_ && next < total && relay_devices_next_.size() < 4 * 1024 * 1024) {
        requestDeviceList(next);
        return;
    }
    // 整轮拉完再替换：中途刷新失败或还在加载时，页面继续显示上一轮列表。
    relay_devices_ = relay_devices_next_.empty() ? std::string("[]") : relay_devices_next_;
    relay_devices_next_.clear();
    relay_devices_total_ = total;
    relay_devices_loading_ = false;
    dev_list_req_ms_ = 0;
    relay_devices_ms_ = hloop_now_ms(loop);
    logf_("[client] device list: %d/%d", (int)json::parse(relay_devices_, nullptr, false).size(), total);
}

void ClientApp::onDeviceInfo(rtnp::Frame* f) {
    using nlohmann::json;
    auto it = dev_info_pending_.find(f->sid);
    if (it == dev_info_pending_.end()) return;
    std::string devid = it->second;
    dev_info_pending_.erase(it);
    rtnp::Reader r(f->payload, f->len);
    std::string body = r.strBytes();
    auto j = json::parse(body, nullptr, false);
    if (r.err || j.is_discarded() || !j.is_object()) j = json::object();
    dev_info_[devid] = j.dump();
    dev_info_ms_[devid] = hloop_now_ms(loop);
}

void ClientApp::maybeRefreshDevices() {
    if (!ready()) return;
    uint64_t now = hloop_now_ms(loop);
    if (relay_devices_loading_) {
        // 回复丢一帧就永久卡在「刷新中」；超过 5 秒当失败，允许下一轮重发。
        if (dev_list_req_ms_ == 0 || now - dev_list_req_ms_ < 5000) return;
        relay_devices_loading_ = false;
        relay_devices_error_ = "设备列表请求超时，正在重试";
    }
    if (relay_devices_ms_ != 0 && now - relay_devices_ms_ < 10000) return;
    requestDeviceList(0);
}

std::string ClientApp::localDeviceJson(const std::string& devid) {
    using nlohmann::json;
    json out = json::object();
    if (!store_ || devid.empty()) return out.dump();
    std::vector<ClientStoredDevice> list;
    std::string err;
    if (!store_->loadDevices(list, err)) return out.dump();
    for (auto& d : list) {
        if (d.devid != devid) continue;
        out["devid"] = d.devid;
        out["name"] = d.name;
        out["note"] = d.note;
        out["last_seen"] = d.last_seen;
        out["last_ip"] = d.last_ip;
        out["saved_at"] = d.saved_at;
        auto p = json::parse(d.prefs, nullptr, false);
        out["prefs"] = p.is_discarded() || !p.is_object() ? json::object() : p;
        return out.dump();
    }
    return out.dump();
}

std::string ClientApp::webDevicesJson() {
    using nlohmann::json;
    maybeRefreshDevices();

    json relay = json::parse(relay_devices_.empty() ? "[]" : relay_devices_, nullptr, false);
    if (relay.is_discarded() || !relay.is_array()) relay = json::array();

    std::vector<ClientStoredDevice> saved;
    std::string db_err;
    if (store_) store_->loadDevices(saved, db_err);
    std::map<std::string, const ClientStoredDevice*> saved_of;
    for (auto& d : saved) saved_of[d.devid] = &d;

    json items = json::array();
    std::set<std::string> seen;
    for (auto& raw : relay) {
        if (!raw.is_object()) continue;
        std::string devid = raw.contains("devid") && raw["devid"].is_string() ? raw["devid"].get<std::string>()
                                                                             : std::string();
        if (devid.empty()) continue;
        seen.insert(devid);
        json o = raw;
        auto si = saved_of.find(devid);
        o["saved"] = si != saved_of.end();
        if (si != saved_of.end()) {
            o["name"] = si->second->name;
            o["note"] = si->second->note;
            auto p = json::parse(si->second->prefs, nullptr, false);
            o["prefs"] = p.is_discarded() || !p.is_object() ? json::object() : p;
            o["last_seen"] = si->second->last_seen;
        } else {
            o["name"] = std::string();
            o["note"] = std::string();
            o["prefs"] = json::object();
        }
        items.push_back(std::move(o));
    }
    // 收藏但当前不在 relay 列表里的设备也要能进页面（离线设备仍然可以预填操作参数）
    for (auto& d : saved) {
        if (seen.count(d.devid)) continue;
        json o;
        o["devid"] = d.devid;
        o["online"] = false;
        o["saved"] = true;
        o["name"] = d.name;
        o["note"] = d.note;
        o["last_seen"] = d.last_seen;
        o["last_ip"] = d.last_ip;
        o["version"] = std::string();
        o["caps"] = json::object();
        o["acl"] = json::object();
        auto p = json::parse(d.prefs, nullptr, false);
        o["prefs"] = p.is_discarded() || !p.is_object() ? json::object() : p;
        items.push_back(std::move(o));
    }
    for (auto& o : items) {
        std::string devid = o.value("devid", std::string());
        int n = 0;
        for (int i = 0; i < nfwd; ++i)
            if (devid == fwd[i].devid) ++n;
        o["forward_count"] = n;
        int tn = 0;
        for (ClientStream* s = streams; s; s = s->next) {
            if (s->is_tty && !s->tty_monitor && devid == s->tty_devid) ++tn;
        }
        o["tty_open"] = tn > 0;
        o["tty_count"] = tn;
    }

    uint64_t now = loop ? hloop_now_ms(loop) : 0;
    json out;
    out["ok"] = true;
    out["online"] = ready();
    out["loading"] = relay_devices_loading_;
    out["error"] = relay_devices_error_;
    out["total"] = relay_devices_total_;
    out["age_ms"] = relay_devices_ms_ != 0 && now > relay_devices_ms_ ? now - relay_devices_ms_ : 0;
    out["items"] = std::move(items);
    return out.dump();
}

std::string ClientApp::webDeviceJson(const std::string& devid) {
    using nlohmann::json;
    json out;
    out["ok"] = false;
    if (devid.empty() || devid.size() > 127) {
        out["error"] = "设备 ID 无效";
        return out.dump();
    }
    maybeRefreshDevices();
    out["ok"] = true;
    out["devid"] = devid;
    out["online"] = ready();
    out["item"] = nullptr;
    out["saved_device"] = json::parse(localDeviceJson(devid), nullptr, false);
    out["detail"] = nullptr;
    out["error"] = std::string();
    out["loading"] = false;

    json relay = json::parse(relay_devices_.empty() ? "[]" : relay_devices_, nullptr, false);
    if (relay.is_array()) {
        for (auto& it : relay) {
            if (!it.is_object()) continue;
            if (it.value("devid", std::string()) == devid) {
                out["item"] = it;
                break;
            }
        }
    }

    uint64_t now = loop ? hloop_now_ms(loop) : 0;
    auto di = dev_info_.find(devid);
    if (di != dev_info_.end()) {
        auto d = json::parse(di->second, nullptr, false);
        if (!d.is_discarded() && d.is_object()) {
            if (d.contains("ok") && d["ok"].is_boolean() && d["ok"].get<bool>()) {
                out["detail"] = d;
            } else if (d.contains("error") && d["error"].is_string()) {
                out["error"] = d["error"];
            }
        }
    }
    if (ready()) {
        uint64_t last = 0;
        auto lm = dev_info_ms_.find(devid);
        if (lm != dev_info_ms_.end()) last = lm->second;
        bool stale = last == 0 || (now > last && now - last > 30000);
        uint64_t req_at = 0;
        auto rm = dev_info_req_ms_.find(devid);
        if (rm != dev_info_req_ms_.end()) req_at = rm->second;
        bool inflight = req_at != 0 && now >= req_at && now - req_at < 5000;
        if (stale && !inflight) {
            requestDeviceInfo(devid);
            out["loading"] = true;
        }
    }
    return out.dump();
}

std::string ClientApp::webStatusJson() {
    using nlohmann::json;
    json j;
    j["ok"] = true;
    j["version"] = hv_version();
    j["user"] = user;
    j["online"] = ready();
    j["auth_configured"] = auth_token[0] != '\0';
    j["db"] = store_ ? store_->path() : std::string();
    j["server"] = endpoints.empty() ? std::string() : tunnel_format_endpoints(endpoints);
    j["port"] = port;
    j["state"] = (auth_token[0] == '\0' || endpoints.empty()) ? "idle"
                 : state == 2     ? "ready"
                 : state == 1     ? "authing"
                                  : "connecting";
    j["last_error"] = last_error;
    j["uptime"] = start_time > 0 ? (long long)(time(NULL) - start_time) : 0;
    if (!endpoints.empty()) j["endpoint"] = epText(currentEndpoint());
    json eps = json::array();
    for (auto& e : endpoints) eps.push_back(epText(e));
    j["endpoints"] = std::move(eps);

    json socks;
    socks["enabled"] = socks_io != nullptr;
    socks["host"] = socks_host;
    socks["port"] = socks_port;
    socks["uds"] = socks_uds;
    j["socks"] = std::move(socks);

    json fwds = json::array();
    for (int i = 0; i < nfwd; ++i) {
        json f;
        f["listen"] = std::string(fwd[i].listen_host) + ":" + std::to_string(fwd[i].listen_port);
        f["host"] = fwd[i].listen_host;
        f["port"] = fwd[i].listen_port;
        f["devid"] = fwd[i].devid;
        f["target"] = fwd[i].target_port;
        fwds.push_back(std::move(f));
    }
    j["forwards"] = std::move(fwds);

    // 串口可以同时开多条（不同设备/不同路径，或同一条的只读监听）。
    // tty 保留为第一条，兼容旧页面；新页面用 ttys 数组。
    json ttys = json::array();
    json tty;
    bool tty_first = true;
    for (ClientStream* s = this->streams; s; s = s->next) {
        if (!s->is_tty) continue;
        json t;
        t["sid"] = s->sid;
        t["devid"] = s->tty_devid;
        t["path"] = s->tty_path;
        t["link"] = s->tty_link;
        t["baud"] = s->tty_baud;
        t["data_bits"] = s->tty_db;
        t["parity"] = s->tty_par;
        t["stop_bits"] = s->tty_stop;
        t["monitor"] = s->tty_monitor != 0;
        t["state"] = streamStateText(s->state);
        t["up"] = s->up_bytes;
        t["down"] = s->down_bytes;
        if (s->tty_link[0]) {
            char buf[256] = {0};
            ssize_t n = readlink(s->tty_link, buf, sizeof(buf) - 1);
            if (n > 0) t["pts"] = std::string(buf, (size_t)n);
        }
        if (tty_first) {
            t["open"] = true;
            tty = t;
            tty_first = false;
        }
        ttys.push_back(std::move(t));
    }
    if (tty_first) {
        tty["open"] = false;
        tty["devid"] = std::string();
        tty["path"] = std::string();
        tty["link"] = std::string();
    }
    j["tty"] = std::move(tty);
    j["ttys"] = std::move(ttys);
    j["tty_error"] = tty_error_;
    j["tty_error_ms"] = tty_error_ms_;

    // 通道 = 本地端点 ↔ 设备资源。页面按这个列表展示，不再让用户自己拼
    // 「监听端口 / 串口路径 / SOCKS」三套模型。
    json chans = json::array();
    for (int i = 0; i < nfwd; ++i) {
        json c;
        c["id"] = std::string("port:") + fwd[i].devid + ":" + std::to_string(fwd[i].target_port) +
                  ":" + std::to_string(fwd[i].listen_port);
        c["kind"] = "port";
        c["devid"] = fwd[i].devid;
        c["resource"] = std::to_string(fwd[i].target_port);
        c["resource_label"] = "TCP " + std::to_string(fwd[i].target_port);
        c["local"] = std::string(fwd[i].listen_host) + ":" + std::to_string(fwd[i].listen_port);
        c["listen_port"] = fwd[i].listen_port;
        c["state"] = fwd[i].listen_io ? "listening" : "closed";
        c["since_ms"] = fwd[i].created_ms;
        int active = 0;
        uint64_t up = 0, down = 0;
        for (ClientStream* st = streams; st; st = st->next) {
            if (st->fwd_port != fwd[i].listen_port) continue;
            active++;
            up += st->up_bytes;
            down += st->down_bytes;
        }
        c["active"] = active;
        c["up"] = up;
        c["down"] = down;
        chans.push_back(std::move(c));
    }
    for (ClientStream* st = streams; st; st = st->next) {
        if (!st->is_tty) continue;
        json c;
        c["id"] = std::string("serial:") + st->tty_devid + ":" + st->tty_path + ":" +
                  (st->tty_monitor ? "monitor" : "rw");
        c["kind"] = "serial";
        c["devid"] = st->tty_devid;
        c["resource"] = st->tty_path;
        c["resource_label"] = st->tty_path;
        c["local"] = st->tty_link[0] ? st->tty_link : st->tty_path;
        c["state"] = streamStateText(st->state);
        c["since_ms"] = st->opened_ms;
        c["monitor"] = st->tty_monitor != 0;
        c["sid"] = st->sid;
        c["active"] = st->state == CS_OPEN ? 1 : 0;
        c["up"] = st->up_bytes;
        c["down"] = st->down_bytes;
        c["baud"] = st->tty_baud;
        c["data_bits"] = st->tty_db;
        c["parity"] = st->tty_par;
        c["stop_bits"] = st->tty_stop;
        if (st->tty_link[0]) {
            char buf[256] = {0};
            ssize_t n = readlink(st->tty_link, buf, sizeof(buf) - 1);
            if (n > 0) c["pts"] = std::string(buf, (size_t)n);
        }
        chans.push_back(std::move(c));
    }
    if (socks_io) {
        json c;
        c["id"] = "net:socks";
        c["kind"] = "net";
        c["devid"] = "*";
        c["resource"] = "*";
        c["resource_label"] = "任意设备的端口";
        c["local"] = socks_uds[0] ? std::string("unix:") + socks_uds
                                  : std::string(socks_host) + ":" + std::to_string(socks_port);
        c["state"] = "listening";
        c["since_ms"] = socks_since_ms_;
        int active = 0;
        uint64_t up = 0, down = 0;
        for (ClientStream* st = streams; st; st = st->next) {
            if (st->is_tty || st->is_forward) continue;
            active++;
            up += st->up_bytes;
            down += st->down_bytes;
        }
        c["active"] = active;
        c["up"] = up;
        c["down"] = down;
        chans.push_back(std::move(c));
    }
    j["channels"] = std::move(chans);

    json sarr = json::array();
    for (ClientStream* s = this->streams; s; s = s->next) {
        json o;
        o["sid"] = s->sid;
        o["kind"] = s->is_tty ? "tty" : s->is_forward ? "forward" : "socks";
        o["state"] = streamStateText(s->state);
        if (s->local && !hio_is_closed(s->local))
            o["peer"] = addrText(hio_peeraddr(s->local));
        o["up"] = s->up_bytes;
        o["down"] = s->down_bytes;
        sarr.push_back(std::move(o));
    }
    j["streams"] = std::move(sarr);

    json kids = json::array();
    for (auto& c : children) {
        if (c.pid <= 0) continue;
        json o;
        o["devid"] = c.devid;
        o["pid"] = (int)c.pid;
        kids.push_back(std::move(o));
    }
    j["children"] = std::move(kids);
    return j.dump();
}

std::string ClientApp::webCommand(const std::string& op, const std::string& body) {
    using nlohmann::json;
    json out;
    out["ok"] = false;
    json b = json::parse(body, nullptr, false);
    if (b.is_discarded() || !b.is_object()) {
        out["error"] = "参数必须是 JSON 对象";
        return out.dump();
    }
    std::string err;

    if (op == "connection") {
        std::string token = b.value("token", std::string());
        int new_port = b.value("port", port);
        if (new_port <= 0 || new_port > 65535) { out["error"] = "relay 端口无效"; return out.dump(); }
        if (!token.empty() &&
            (token.size() >= sizeof(auth_token) || !rtutil::isClientToken(token))) {
            out["error"] = "令牌需要 rtk- 接入令牌";
            return out.dump();
        }
        std::string server = b.value("server", std::string());
        if (server.empty()) server = tunnel_format_endpoints(endpoints);
        if (server.empty()) {
            out["error"] = "请填写 relay 地址：host:port，例如 192.168.1.133:18443";
            return out.dump();
        }
        std::vector<TunnelEndpoint> eps;
        std::string perr;
        if (!tunnel_parse_endpoints(server, new_port, eps, perr)) {
            out["error"] = "relay 地址: " + perr;
            return out.dump();
        }
        if (token.empty() && auth_token[0] == '\0') {
            out["error"] = "请填写 rtk- 接入令牌";
            return out.dump();
        }
        port = new_port;
        applyConfig(token, eps);

        std::vector<std::pair<std::string, std::string>> kv;
        if (!token.empty()) kv.push_back(std::make_pair(std::string("token"), token));
        kv.push_back(std::make_pair(std::string("server"), tunnel_format_endpoints(eps)));
        kv.push_back(std::make_pair(std::string("port"), std::to_string(new_port)));
        if (store_) {
            std::string se;
            if (!store_->setMany(kv, se)) out["warning"] = "配置已生效，但保存失败：" + se;
        }
        out["ok"] = true;
        return out.dump();
    }

    if (op == "socks") {
        bool enable = b.value("enabled", true);
        if (!enable) {
            stopSocks();
            if (store_) {
                std::string se;
                if (!store_->set("socks", "", se)) out["warning"] = "已停止，但保存失败：" + se;
            }
            out["ok"] = true;
            return out.dump();
        }
        std::string host = b.value("host", std::string(socks_host));
        int port = b.value("port", socks_port);
        if (host.empty() || host.size() >= sizeof(socks_host)) { out["error"] = "监听地址无效"; return out.dump(); }
        if (port <= 0 || port > 65535) { out["error"] = "监听端口无效"; return out.dump(); }
        bool same = socks_io && host == socks_host && port == socks_port && !socks_uds[0];
        if (!same) {
            stopSocks();
            snprintf(socks_host, sizeof(socks_host), "%s", host.c_str());
            socks_port = port;
            socks_uds[0] = '\0';
            if (startSocks(err) != 0) { out["error"] = err; return out.dump(); }
            socks_enabled = 1;
        }
        if (store_) {
            std::string se;
            std::string val = socks_uds[0] ? std::string("unix:") + socks_uds
                                           : host + ":" + std::to_string(socks_port);
            if (!store_->set("socks", val, se)) out["warning"] = "已生效，但保存失败：" + se;
        }
        out["ok"] = true;
        return out.dump();
    }

    if (op == "forward") {
        std::string action = b.value("action", std::string("add"));
        if (action == "del") {
            int lport = b.value("port", 0);
            if (delForward(lport, err) != 0) { out["error"] = err; return out.dump(); }
            std::string se;
            if (!saveForwardsDb(se)) out["warning"] = "已删除，但保存失败：" + se;
            out["ok"] = true;
            return out.dump();
        }
        std::string listen = b.value("listen", std::string());
        std::string devid = b.value("devid", std::string());
        int target = b.value("port", 0);
        std::string host = "127.0.0.1";
        int lport = 0;
        size_t colon = listen.rfind(':');
        if (colon == std::string::npos) {
            lport = atoi(listen.c_str());
        } else {
            host = listen.substr(0, colon);
            if (host.empty()) host = "127.0.0.1";
            lport = atoi(listen.c_str() + colon + 1);
        }
        int rc = addForward(host.c_str(), lport, devid.c_str(), target, err);
        if (rc != 0) { out["error"] = err; return out.dump(); }
        std::string se;
        if (!saveForwardsDb(se)) out["warning"] = "已添加，但保存失败：" + se;
        out["ok"] = true;
        return out.dump();
    }

    if (op == "tty.open") {
        std::string devid = b.value("devid", std::string());
        std::string path = b.value("path", std::string());
        std::string link = b.value("link", std::string());
        int baud = b.value("baud", 115200);
        int db = b.value("data_bits", 8);
        int stop = b.value("stop_bits", 1);
        bool monitor = b.value("monitor", false);
        bool takeover = b.value("takeover", false);
        if (takeover) monitor = false;
        int par = 0;
        if (b.contains("parity")) {
            if (b["parity"].is_number()) par = b["parity"].get<int>();
            else {
                std::string p = b.value("parity", std::string("N"));
                if (!p.empty() && (p[0] == 'E' || p[0] == 'e')) par = 1;
                else if (!p.empty() && (p[0] == 'O' || p[0] == 'o')) par = 2;
            }
        }
        std::string spec = ttySpecOf(devid.c_str(), path.c_str(), baud, db, par, stop, link.c_str());
        if (openTtySpec(spec, monitor, takeover, err) != 0) { out["error"] = err; return out.dump(); }
        std::string se;
        if (!saveTtyDb(se)) out["warning"] = "已打开，但保存失败：" + se;
        out["ok"] = true;
        return out.dump();
    }

    if (op == "tty.close") {
        ClientStream* target = NULL;
        if (b.contains("sid") && b["sid"].is_number()) {
            long long sid = b["sid"].get<long long>();
            for (ClientStream* s = streams; s; s = s->next)
                if (s->is_tty && (long long)s->sid == sid) { target = s; break; }
        } else {
            std::string devid = b.value("devid", std::string());
            std::string path = b.value("path", std::string());
            bool monitor = b.value("monitor", false);
            target = findTty(devid.c_str(), path.c_str(), monitor ? 1 : 0);
        }
        if (!target) { out["error"] = "没有这条串口会话"; return out.dump(); }
        closeTtyStream(target);
        std::string se;
        if (!saveTtyDb(se)) out["warning"] = "已关闭，但保存失败：" + se;
        out["ok"] = true;
        return out.dump();
    }

    // 统一关闭入口：页面按「通道」展示，不需要知道底层是端口/串口/SOCKS
    if (op == "channel.close") {
        std::string kind = b.value("kind", std::string());
        if (kind == "port") {
            int lport = b.value("listen_port", 0);
            if (delForward(lport, err) != 0) { out["error"] = err; return out.dump(); }
            std::string se;
            if (!saveForwardsDb(se)) out["warning"] = "已删除，但保存失败：" + se;
            out["ok"] = true;
            return out.dump();
        }
        if (kind == "serial") {
            ClientStream* target = NULL;
            if (b.contains("sid") && b["sid"].is_number()) {
                long long sid = b["sid"].get<long long>();
                for (ClientStream* st = streams; st; st = st->next)
                    if (st->is_tty && (long long)st->sid == sid) { target = st; break; }
            } else {
                std::string devid = b.value("devid", std::string());
                std::string path = b.value("path", std::string());
                bool monitor = b.value("monitor", false);
                target = findTty(devid.c_str(), path.c_str(), monitor ? 1 : 0);
            }
            if (!target) { out["error"] = "没有这条串口通道"; return out.dump(); }
            closeTtyStream(target);
            std::string se;
            if (!saveTtyDb(se)) out["warning"] = "已关闭，但保存失败：" + se;
            out["ok"] = true;
            return out.dump();
        }
        if (kind == "net") {
            stopSocks();
            if (store_) {
                std::string se;
                if (!store_->set("socks", "", se)) out["warning"] = "已停止，但保存失败：" + se;
            }
            out["ok"] = true;
            return out.dump();
        }
        out["error"] = "未知通道类型";
        return out.dump();
    }

    if (op == "child.stop") {
        std::string devid = b.value("devid", std::string());
        for (auto& c : children) {
            if (c.pid <= 0 || devid != c.devid) continue;
            kill(c.pid, SIGTERM);
            c.pid = -1;
            out["ok"] = true;
            return out.dump();
        }
        out["error"] = "没有该按需 agent";
        return out.dump();
    }

    if (op == "devices") {
        std::string action = b.value("action", std::string("save"));
        std::string devid = b.value("devid", std::string());
        if (action == "refresh") {
            if (!ready()) {
                out["error"] = "尚未连接 relay，无法刷新设备列表";
                return out.dump();
            }
            requestDeviceList(0);
            out["ok"] = true;
            return out.dump();
        }
        if (devid.empty()) {
            out["error"] = "请指定设备 ID";
            return out.dump();
        }
        if (!validDevid(devid.c_str())) {
            out["error"] = "设备 ID 无效（只能字母、数字、点、下划线、短横线，最长 64）";
            return out.dump();
        }
        if (!store_) {
            out["error"] = "配置库未打开";
            return out.dump();
        }
        if (action == "delete") {
            if (!store_->deleteDevice(devid, err)) {
                out["error"] = "删除失败：" + err;
                return out.dump();
            }
            out["ok"] = true;
            return out.dump();
        }
        if (action == "save" || action == "prefs") {
            ClientStoredDevice d;
            d.devid = devid;
            std::vector<ClientStoredDevice> list;
            std::string le;
            long long saved_at = 0;
            if (store_->loadDevices(list, le)) {
                for (auto& x : list) {
                    if (x.devid != devid) continue;
                    d = x;
                    saved_at = x.saved_at;
                    break;
                }
            }
            d.devid = devid;
            if (action == "save") {
                if (b.contains("name") && b["name"].is_string()) {
                    d.name = b["name"].get<std::string>();
                    if (d.name.size() > 64) d.name.resize(64);
                }
                if (b.contains("note") && b["note"].is_string()) {
                    d.note = b["note"].get<std::string>();
                    if (d.note.size() > 512) d.note.resize(512);
                }
            }
            if (b.contains("prefs") && b["prefs"].is_object()) {
                auto merged = json::parse(d.prefs, nullptr, false);
                if (merged.is_discarded() || !merged.is_object()) merged = json::object();
                for (auto it = b["prefs"].begin(); it != b["prefs"].end(); ++it) merged[it.key()] = it.value();
                d.prefs = merged.dump();
                if (d.prefs.size() > 4096) {
                    out["error"] = "设备参数过大";
                    return out.dump();
                }
            }
            d.saved_at = saved_at;
            // 收藏时顺手记下最近一次在线信息，离线后页面还能看到上次的地址
            auto relay = json::parse(relay_devices_.empty() ? "[]" : relay_devices_, nullptr, false);
            if (relay.is_array()) {
                for (auto& it : relay) {
                    if (!it.is_object() || it.value("devid", std::string()) != devid) continue;
                    if (it.contains("online") && it["online"].is_boolean() && it["online"].get<bool>()) {
                        d.last_seen = wallText((long long)time(NULL));
                        if (it.contains("ip") && it["ip"].is_string()) d.last_ip = it["ip"].get<std::string>();
                    }
                    break;
                }
            }
            if (!store_->saveDevice(d, err)) {
                out["error"] = "保存失败：" + err;
                return out.dump();
            }
            out["ok"] = true;
            out["device"] = json::parse(localDeviceJson(devid), nullptr, false);
            return out.dump();
        }
        out["error"] = "未知的设备操作";
        return out.dump();
    }

    out["error"] = "未知操作";
    return out.dump();
}

// ---------------------------------------------------------------- 入口

int ClientApp::run(int argc, char** argv) {
    g_self = this;
    start_time = (long long)time(NULL);
    port = 18443;   // 部署包的 relay 隧道端口；管理台 HTTPS 是 9443，两者别混用

    std::vector<std::string> servers;

    // 配置库先于命令行解析：--db 可以换位置，其余参数以命令行显式值为准。
    std::string db_path = clientDefaultDbPath();
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--db") == 0) db_path = argv[i + 1];
    }
    ClientStore store;
    ClientStoredConfig saved;
    std::string db_err;
    if (!store.open(db_path, db_err)) {
        fprintf(stderr, "配置库: %s\n", db_err.c_str());
        return 1;
    }
    if (!store.load(saved, db_err)) {
        fprintf(stderr, "配置库: %s\n", db_err.c_str());
        return 1;
    }
    store_ = &store;
    if (!saved.token.empty())
        snprintf(auth_token, sizeof(auth_token), "%s", saved.token.c_str());
    if (!saved.server.empty()) servers.push_back(saved.server);
    if (saved.port > 0) port = saved.port;
    if (!saved.socks.empty()) {
        const std::string& ss = saved.socks;
        if (ss.compare(0, 5, "unix:") == 0) {
            socks_enabled = 1;
            snprintf(socks_uds, sizeof(socks_uds), "%s", ss.c_str() + 5);
        } else {
            size_t c = ss.rfind(':');
            if (c != std::string::npos && c > 0) {
                snprintf(socks_host, sizeof(socks_host), "%s", ss.substr(0, c).c_str());
                socks_port = atoi(ss.c_str() + c + 1);
                socks_uds[0] = '\0';
                socks_enabled = socks_port > 0 && socks_port <= 65535;
            }
        }
    }
    if (!saved.tty.empty()) {
        if (saved.tty[0] == '[') {
            // 多串口：{"spec","monitor"} 数组
            auto arr = nlohmann::json::parse(saved.tty, nullptr, false);
            if (arr.is_array()) {
                for (auto& e : arr) {
                    if (!e.is_object()) continue;
                    std::string sp = e.value("spec", std::string());
                    if (!sp.empty()) tty_restore_.push_back({sp, e.value("monitor", false) ? 1 : 0});
                }
            }
        } else {
            snprintf(tty_spec, sizeof(tty_spec), "%s", saved.tty.c_str());
        }
    }
    for (const auto& f : saved.forwards) {
        if (nfwd >= 8) break;
        if (!validDevid(f.devid.c_str())) continue;
        snprintf(fwd[nfwd].listen_host, sizeof(fwd[nfwd].listen_host), "%s", f.host.c_str());
        fwd[nfwd].listen_port = f.listen_port;
        snprintf(fwd[nfwd].devid, sizeof(fwd[nfwd].devid), "%s", f.devid.c_str());
        fwd[nfwd].target_port = f.target_port;
        nfwd++;
    }
    if (!saved.token.empty() || !saved.server.empty() || !saved.socks.empty() || !saved.tty.empty())
        logf_("[client] 已加载配置 %s", db_path.c_str());

    const char* shell_devid = NULL;
    std::string log_file;
    unsigned    log_max_mb = 32;
    bool        log_json = false;
    bool        cli_servers = false;
    bool        cli_forward = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "shell") == 0 && i + 1 < argc) {
            shell_devid = argv[++i];
        } else if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) {
            ++i;   // 预扫描已经处理
        } else if (strcmp(argv[i], "--server") == 0 && i + 1 < argc) {
            if (!cli_servers) {
                servers.clear();
                cli_servers = true;
            }
            servers.push_back(argv[++i]);
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--tty") == 0 && i + 1 < argc) {
            snprintf(tty_spec, sizeof(tty_spec), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--web") == 0 && i + 1 < argc) {
            snprintf(web_spec, sizeof(web_spec), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--web-token") == 0 && i + 1 < argc) {
            snprintf(web_token, sizeof(web_token), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--socks5") == 0 && i + 1 < argc) {
            socks_enabled = 1;
            char buf[256];
            snprintf(buf, sizeof(buf), "%s", argv[++i]);
            char* colon = strrchr(buf, ':');
            if (strncmp(buf, "unix:", 5) == 0) {
                snprintf(socks_uds, sizeof(socks_uds), "%s", buf + 5);
            } else if (colon) {
                *colon = '\0';
                if (strlen(buf) >= sizeof(socks_host)) {
                    fprintf(stderr, "--socks5 地址过长\n");
                    return 1;
                }
                snprintf(socks_host, sizeof(socks_host), "%s", buf);
                socks_port = atoi(colon + 1);
                socks_uds[0] = '\0';
            }
        } else if (strcmp(argv[i], "--forward") == 0 && i + 1 < argc) {
            if (!cli_forward) {
                nfwd = 0;
                cli_forward = true;
            }
            if (nfwd >= 8) {
                fprintf(stderr, "--forward 最多 8 条\n");
                return 1;
            }
            char buf[384];
            snprintf(buf, sizeof(buf), "%s", argv[++i]);
            char* eq = strchr(buf, '=');
            char* colon = eq ? strchr(eq + 1, ':') : NULL;
            char* lcolon = NULL;
            if (eq && colon) {
                *eq = '\0';
                *colon = '\0';
                lcolon = strrchr(buf, ':');   // 只在 "listen_host:port" 里找
            }
            if (lcolon) {
                *lcolon = '\0';
                if (strlen(buf) >= sizeof(fwd[nfwd].listen_host) ||
                    strlen(eq + 1) >= sizeof(fwd[nfwd].devid)) {
                    fprintf(stderr, "--forward 监听地址或设备 ID 过长\n");
                    return 1;
                }
                snprintf(fwd[nfwd].listen_host, sizeof(fwd[nfwd].listen_host), "%s", buf);
                fwd[nfwd].listen_port = atoi(lcolon + 1);
                snprintf(fwd[nfwd].devid, sizeof(fwd[nfwd].devid), "%s", eq + 1);
                fwd[nfwd].target_port = atoi(colon + 1);
                nfwd++;
            } else {
                fprintf(stderr, "--forward 格式: 127.0.0.1:16022=devid:22\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--allow-shell") == 0) {
            allow_shell = 1;
        } else if (strcmp(argv[i], "--agent-path") == 0 && i + 1 < argc) {
            snprintf(agent_path, sizeof(agent_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--agent-idle") == 0 && i + 1 < argc) {
            agent_idle = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--agent-config") == 0 && i + 1 < argc) {
            agent_config = argv[++i];
        } else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) {
            snprintf(auth_token, sizeof(auth_token), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--tls-ca") == 0 && i + 1 < argc) {
            snprintf(tls_ca, sizeof(tls_ca), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--tls-cert") == 0 && i + 1 < argc) {
            snprintf(tls_cert, sizeof(tls_cert), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--tls-key") == 0 && i + 1 < argc) {
            snprintf(tls_key, sizeof(tls_key), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--tls-sni") == 0 && i + 1 < argc) {
            snprintf(tls_sni, sizeof(tls_sni), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--log-level") == 0) {
            const char* v = i + 1 < argc ? argv[++i] : nullptr;
            int level = v ? logParseLevel(v) : -1;
            if (level < 0) {
                fprintf(stderr, "--log-level 需要 debug|info|warn|error|off\n");
                return 1;
            }
            logSetLevel(level);
        } else if (strcmp(argv[i], "--verbose") == 0) {
            logSetLevel(RTLOG_DEBUG);
        } else if (strcmp(argv[i], "--log-json") == 0) {
            log_json = true;
        } else if (strcmp(argv[i], "--log-file") == 0 && i + 1 < argc) {
            log_file = argv[++i];
        } else if (strcmp(argv[i], "--log-max-mb") == 0 && i + 1 < argc) {
            int n = atoi(argv[++i]);
            log_max_mb = n < 0 ? 0u : (unsigned)n;
        } else {
            fprintf(stderr,
                "Usage: %s [--token rtk-...] [--server H[:P] ...] [--port P] [--socks5 HOST:PORT]\n"
                "          [--forward 127.0.0.1:16022=devid:22 ...]\n"
                "          [--web 127.0.0.1:8081 [--web-token TOKEN]] [--db PATH]\n"
                "          [--allow-shell [--agent-path P] [--agent-idle S] [--agent-config F]]\n"
                "          [--log-level LEVEL] [--verbose] [--log-file PREFIX [--log-max-mb N]] [--log-json]\n"
                "          shell <devid>   # 直连设备免密 shell\n"
                "       --server 可重复或逗号分隔，故障时按顺序自动切换（最多 8 个）\n"
                "       --port 是 relay 隧道端口，默认 18443；管理台 HTTPS 的 9443 不能用于隧道\n"
                "       --token 是管理台「权限 → 接入账号」签发的接入令牌（rtk- 前缀）；\n"
                "               未传时读取 --db 配置（默认 ~/.rtunnel/client.db）\n",
                argv[0]);
            return 1;
        }
    }

    logSetJson(log_json);
    if (!log_file.empty()) logSetFile(log_file.c_str(), log_max_mb);
    {
        std::string spec, err;
        for (auto& s : servers) {
            if (!spec.empty()) spec += ",";
            spec += s;
        }
        // 没给地址就保持空：控制台里等用户填，不能悄悄退回 127.0.0.1
        // （用户只改端口时会以为连的是 relay，实际连的是本机）。
        if (!spec.empty() && !tunnel_parse_endpoints(spec, port, endpoints, err)) {
            fprintf(stderr, "--server: %s\n", err.c_str());
            return 1;
        }
        if (!endpoints.empty()) host = endpoints[0].host.c_str();
    }
    // 接入令牌自带身份，不再接受用户名登录。没有令牌时先允许启动本地控制台。
    bool has_token = auth_token[0] != '\0';
    if (has_token && !rtutil::isClientToken(auth_token)) {
        fprintf(stderr, "令牌需要 rtk- 接入令牌（管理台「权限 → 接入账号」签发）\n");
        return 1;
    }
    if (!has_token && !web_spec[0]) {
        fprintf(stderr, "尚未配置接入令牌：用 --web 打开本地控制台配置，或传 --token\n");
        return 1;
    }
    if (shell_devid && !has_token) {
        fprintf(stderr, "shell 需要 --token 或先在配置库中保存令牌\n");
        return 1;
    }
    if (shell_devid && endpoints.empty()) {
        fprintf(stderr, "shell 需要 relay 地址：传 --server HOST:PORT 或先在控制台配置\n");
        return 1;
    }
    if (!shell_devid && !socks_enabled && nfwd == 0 && !tty_spec[0] && !web_spec[0]) {
        fprintf(stderr, "need --socks5, --forward, --tty, --web or 'shell <devid>'\n");
        return 1;
    }

    // shell 子命令：本机终端直连设备免密 shell（不启动 SOCKS5/forward 入口）
    if (shell_devid) {
        ShellClient sc;
        sc.host = host;
        sc.port = port;
        sc.endpoints = endpoints;
        snprintf(sc.user, sizeof(sc.user), "%s", user);
        snprintf(sc.auth_token, sizeof(sc.auth_token), "%s", auth_token);
        snprintf(sc.tls_ca, sizeof(sc.tls_ca), "%s", tls_ca);
        snprintf(sc.tls_cert, sizeof(sc.tls_cert), "%s", tls_cert);
        snprintf(sc.tls_key, sizeof(sc.tls_key), "%s", tls_key);
        snprintf(sc.tls_sni, sizeof(sc.tls_sni), "%s", tls_sni);
        return sc.run(shell_devid);
    }

    signal(SIGCHLD, SIG_IGN);   // 子 agent 退出自动回收
    if (has_token && endpoints.empty()) {
        logf_w_("[client] 未配置 relay 地址：在本地控制台里填写 host:port（隧道端口，部署默认 18443）");
    }
    hloop_t* lp = hloop_new(0);
    init(lp, has_token);   // 先绑定 loop；没令牌时只起控制台，保存后再连

    std::string sock_err;
    if (socks_enabled && startSocks(sock_err) != 0) {
        fprintf(stderr, "%s\n", sock_err.c_str());
        return 2;
    }

    for (int i = 0; i < nfwd; ++i) {
        hio_t* lio = hloop_create_tcp_server(lp, fwd[i].listen_host,
                                             fwd[i].listen_port, fwdAcceptCb);
        if (lio == NULL) {
            fprintf(stderr, "forward listen %s:%d failed\n",
                    fwd[i].listen_host, fwd[i].listen_port);
            return 2;
        }
        fwd[i].listen_io = lio;
        logf_("[client] forward listening on %s:%d -> %s:%d",
              fwd[i].listen_host, fwd[i].listen_port,
              fwd[i].devid, fwd[i].target_port);
    }

    if (web_spec[0]) {
        std::string werr;
        if (clientWebStart(this, web_spec, web_token, werr) != 0) {
            fprintf(stderr, "%s\n", werr.c_str());
            return 2;
        }
    }

    hloop_run(lp);
    clientWebStop();
    for (auto& c : children) {
        if (c.pid > 0) kill(c.pid, SIGTERM);
    }
    store_ = nullptr;
    hloop_free(&lp);
    return 0;
}
