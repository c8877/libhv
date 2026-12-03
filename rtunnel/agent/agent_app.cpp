#include "agent_app.hpp"
#include "agent_streams.hpp"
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
#include "storage_service.hpp"
#include "exec_service.hpp"
#include "../common/net_scan.hpp"
#include "../common/nmap_run.hpp"
#include "../common/device_fp.hpp"
#include "../common/token_util.hpp"
#include "ota_pkg.hpp"
#include "ota_internal.hpp"
#ifdef RTUNNEL_AGENT_WEB
#include "agent_web.hpp"
#endif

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

// READY 后的会话级帧（连接级 HELLO/AUTH/PING 由 TunnelLink 处理）
void AgentApp::onFrame(rtnp::Frame* f) {
    switch (f->type) {
    case rtnp::SYSINFO_REQ: {
        int mode = 0;
        if (f->len > 0) {
            rtnp::Reader r(f->payload, f->len);
            mode = r.u8();
        }
        sendSysinfo(mode);
        return;
    }
    case rtnp::CONFIG_SET: handleConfigSet(f); return;
    case rtnp::RELAY_LIST: handleRelayList(f); return;
    case rtnp::FILE_BEGIN:
    case rtnp::FILE_DATA:
    case rtnp::FILE_END: handleFileFrame(f); return;
    case rtnp::OTA_APPLY:
    case rtnp::OTA_CANCEL: handleOtaApply(f); return;
    case rtnp::NET_REQ: handleNetReq(f); return;
    case rtnp::PROC_REQ: handleProcReq(f); return;
    case rtnp::SYSOP_REQ: handleSysopReq(f); return;
    case rtnp::WARM_REQ: handleWarmReq(f); return;
    case rtnp::POWER_REQ: handlePowerReq(f); return;
    case rtnp::DIAG_REQ: handleDiagReq(f); return;
    case rtnp::STORAGE_REQ: handleStorageReq(f); return;
    case rtnp::EXEC_REQ: handleExecReq(f); return;
    case rtnp::SCAN_REQ: handleScanReq(f); return;
    case rtnp::NMAP_REQ: handleNmapReq(f); return;
    case rtnp::TTY_LIST_REQ: {
        nlohmann::json arr = nlohmann::json::array();
        DIR* d = opendir("/dev");
        if (d) {
            struct dirent* e;
            while ((e = readdir(d)) != NULL) {
                std::string n = e->d_name;
                if (n.rfind("ttyUSB", 0) != 0 && n.rfind("ttyACM", 0) != 0 && n.rfind("ttyS", 0) != 0 && n.rfind("ttySTM", 0) != 0) continue;
                nlohmann::json j;
                j["path"] = "/dev/" + n;
                arr.push_back(j);
            }
            closedir(d);
        }
        DIR* b = opendir("/dev/serial/by-id");
        if (b) {
            struct dirent* e;
            while ((e = readdir(b)) != NULL) {
                std::string n = e->d_name;
                if (n == "." || n == "..") continue;
                nlohmann::json j;
                j["path"] = "/dev/serial/by-id/" + n;
                arr.push_back(j);
            }
            closedir(b);
        }
        std::string out = arr.dump();
        rtnp::Writer w;
        w.str(out.c_str());
        rtnp::send(io, rtnp::TTY_LIST_ACK, f->sid, w.data, (uint16_t)w.len);
        return;
    }
    case rtnp::TTY_CFG_SET: {
        rtnp::Reader cr(f->payload, f->len);
        static char cbuf[64 * 1024];
        cr.str(cbuf, sizeof cbuf);
        if (cr.err) return;
        auto arr = nlohmann::json::parse(cbuf, nullptr, false);
        if (arr.is_discarded() || !arr.is_array()) return;
        tty_cfgs_.clear();
        logf_d_("[agent] TTY_CFG_SET n=%zu", arr.size());
        for (auto& j : arr) {
            if (!j.is_object()) continue;
            std::string path = j.value("path", "");
            if (path.empty()) continue;
            TtyCfg c;
            c.enabled = j.value("enabled", true) ? 1 : 0;
            c.baud = j.value("baud", 115200);
            c.data_bits = j.value("data_bits", 8);
            std::string par = j.value("parity", "N");
            c.parity = par.empty() ? 'N' : par[0];
            c.stop_bits = j.value("stop_bits", 1);
            tty_cfgs_[path] = c;
            logf_d_("[agent] tty cfg %s enabled=%d", path.c_str(), c.enabled);
        }
        return;
    }
    case rtnp::METRICS_CFG: {
        rtnp::Reader mc(f->payload, f->len);
        static char mb[16384];
        mc.str(mb, sizeof mb);
        if (mc.err) return;
        auto cj = nlohmann::json::parse(mb, nullptr, false);
        if (cj.is_discarded() || !cj.is_object() || !cj.contains("series")) return;
        series_revision = cj.value("revision", 0);
        series_cfgs.clear();
        for (auto& r : cj["series"]) {
            if (!r.is_object()) continue;
            std::string name = r.value("series", "");
            if (name.empty()) continue;
            SeriesCfg c;
            c.enabled = r.value("enabled", true) ? 1 : 0;
            c.interval = r.value("interval_sec", 5);
            c.points = r.value("points", 720);
            if (c.interval < 1) c.interval = 1;
            if (c.interval > 300) c.interval = 300;
            if (c.points < 60) c.points = 60;
            if (c.points > 86400) c.points = 86400;
            series_cfgs[name] = c;
            {
                std::lock_guard<std::mutex> lk(series_mu_);
                if (!c.enabled) {
                    // 停用的指标立即归还内存：环形缓冲、采样时刻和 CPU 增量都清掉
                    series_rings.erase(name);
                }
                else {
                    auto it = series_rings.find(name);
                    if (it != series_rings.end()) {
                        while ((int)it->second.size() > c.points) it->second.pop_front();
                    }
                }
            }
        }
        // 配置里删掉或停用的指标：环形缓冲和进程增量状态一起清，避免长期占内存
        {
            std::lock_guard<std::mutex> lk(series_mu_);
            for (auto it = series_rings.begin(); it != series_rings.end();) {
                auto cfg = series_cfgs.find(it->first);
                if (cfg == series_cfgs.end() || !cfg->second.enabled) it = series_rings.erase(it);
                else ++it;
            }
        }
        for (auto it = series_last_ms.begin(); it != series_last_ms.end();) {
            auto cfg = series_cfgs.find(it->first);
            if (cfg == series_cfgs.end() || !cfg->second.enabled) it = series_last_ms.erase(it);
            else ++it;
        }
        for (auto it = proc_sample_state_.begin(); it != proc_sample_state_.end();) {
            auto cfg = series_cfgs.find(it->first);
            if (cfg == series_cfgs.end() || !cfg->second.enabled) it = proc_sample_state_.erase(it);
            else ++it;
        }
        // 采样配置属于能力配置，改完立即落盘，重启后仍生效
        bool persisted = saveConfig();
        nlohmann::json st;
        st["applied"] = true;
        st["revision"] = series_revision;
        st["series"] = (int)series_cfgs.size();
        st["persisted"] = persisted;
        std::string s2 = st.dump();
        rtnp::Writer sw;
        sw.str(s2.c_str());
        rtnp::send(io, rtnp::METRICS_STATUS, 0, sw.data, (uint16_t)sw.len);
        return;
    }
    case rtnp::METRICS_QUERY: {
        rtnp::Reader qr(f->payload, f->len);
        static char qb[4096];
        qr.str(qb, sizeof qb);
        if (qr.err) return;
        auto q = nlohmann::json::parse(qb, nullptr, false);
        if (q.is_discarded() || !q.is_object()) return;
        std::string os = metricPointsJson(q);
        if (q.value("since_ts", (long long)0) == 0) {
            std::string gz;
            if (gzipCompress(os, gz))
                os = std::string(1, '\1') + gz;
            else
                os = std::string(1, '\0') + os;
        }
        else {
            os = std::string(1, '\0') + os;
        }
        rtnp::Writer ow;
        ow.strn(os.data(), os.size());
        rtnp::send(io, rtnp::METRICS_DATA, f->sid, ow.data, (uint16_t)ow.len);
        return;
    }
    case rtnp::FILE_CHECK_REQ: {
        rtnp::Reader r(f->payload, f->len);
        char dir[256] = {0}, name[256] = {0};
        r.str(dir, sizeof(dir));
        r.str(name, sizeof(name));
        nlohmann::json j;
        j["exists"] = false;
        j["size"] = 0;
        j["sha256"] = "";
        std::string target = file_dir;
        if (dir[0]) target += "/" + std::string(dir);
        std::string path = target + "/" + name;
        bool ok = !r.err && name[0] && !strstr(name, "..") && !strchr(name, '/') && !strstr(dir, "..") && dir[0] != '/';
        struct stat st {};
        if (ok && stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            j["exists"] = true;
            j["size"] = (long long)st.st_size;
            j["sha256"] = sha256File(path);
        }
        std::string out = j.dump();
        rtnp::Writer w;
        w.str(out.c_str());
        rtnp::send(io, rtnp::FILE_CHECK_ACK, f->sid, w.data, (uint16_t)w.len);
        return;
    }
    case rtnp::OPEN: handleOpen(f); return;
    case rtnp::DATA: {
        LocalStream* s = streamFind(f->sid);
        if (s == NULL) return;
        if (s->is_svc) {
            if (f->len > 0 && s->svc_session) {
                s->svc_session->onText(std::string((const char*)f->payload + 1, (size_t)f->len - 1));
            }
            return;
        }
        if (s->is_fs) {
            if (f->len > 0 && s->fs_session) {
                bool binary = f->payload[0] != 0;
                std::string msg((const char*)f->payload + 1, (size_t)f->len - 1);
                if (binary)
                    s->fs_session->onBinary(msg);
                else
                    s->fs_session->onText(msg);
            }
            // 请求都很小，收到即回窗口
            if (io && state == 2 && f->len > 0) {
                rtnp::Writer w;
                w.u32(f->len);
                rtnp::send(io, rtnp::WINDOW, s->sid, w.data, (uint16_t)w.len);
            }
            return;
        }
        if (s->local == NULL) return;
        // 只读串口流不接受写方向：仍回窗口，避免对端窗口耗尽
        if (s->tty_readonly) {
            if (f->len > 0) {
                rtnp::Writer w;
                w.u32(f->len);
                rtnp::send(io, rtnp::WINDOW, s->sid, w.data, (uint16_t)w.len);
            }
            return;
        }
        if (f->len > 0) {
            hio_write(s->local, f->payload, f->len);
            s->unacked += f->len;
            teeToMonitors(this, s, (const char*)f->payload, f->len);
        }
        maybeGrantWindow(s);
        return;
    }
    case rtnp::WINDOW: {
        LocalStream* s = streamFind(f->sid);
        if (s == NULL) return;
        rtnp::Reader r(f->payload, f->len);
        uint32_t inc = r.u32();
        if (r.err) return;
        if (s->is_svc) return;   // 服务管理只有小 JSON，不做流控
        if (s->is_fs) {
            if (s->fs_session) s->fs_session->addCredit(inc);
            return;
        }
        s->credit += inc;
        if (s->credit > rtnp::DEFAULT_CREDIT) s->credit = rtnp::DEFAULT_CREDIT;
        flushPending(s);
        return;
    }
    case rtnp::CLOSE: {
        LocalStream* s = streamFind(f->sid);
        if (s == NULL) return;
        if (s->is_fs) {
            // 回 CLOSE，让 relay 把这条会话从 c/a 两侧的流表移除
            if (io && state == 2 && !hio_is_closed(io)) {
                rtnp::send(io, rtnp::CLOSE, s->sid, NULL, 0);
            }
            streamFree(s);
            return;
        }
        s->remote_closed = 1;
        if (s->is_shell) {
            // pty 无 SHUT_WR 语义：对端 EOF = 结束 shell 子进程
            killShellChild(s);
        }
        else if (s->local && hio_write_is_complete(s->local)) {
            shutdown(hio_fd(s->local), SHUT_WR);
            s->want_shutdown = 0;
        }
        else {
            s->want_shutdown = 1;
            if (s->local) hio_setcb_write(s->local, localWriteCb);
        }
        if (s->local_eof)
            streamFree(s);
        else
            armCloseTimer(s);
        return;
    }
    case rtnp::RESIZE: {
        LocalStream* s = streamFind(f->sid);
        if (s == NULL || !s->is_shell || s->local == NULL) return;
        rtnp::Reader r(f->payload, f->len);
        uint16_t cols = r.u16();
        uint16_t rows = r.u16();
        if (r.err || cols == 0 || rows == 0) return;
        struct winsize wsz = {(unsigned short)rows, (unsigned short)cols, 0, 0};
        ioctl(hio_fd(s->local), TIOCSWINSZ, &wsz);
        return;
    }
    case rtnp::RESET: {
        LocalStream* s = streamFind(f->sid);
        if (s) streamFree(s);
        return;
    }
    default: return;
    }
}

void AgentApp::onLinkDown() {
    // 逐个摘链后走统一回收：streamFree 会先清 hio context 再 close，
    // 避免 close 回调同步重入 onLocalClose 把同一个流释放两次；
    // 顺带删掉半关闭定时器，防止它稍后引用已释放的流。
    while (streams) {
        LocalStream* s = streams;
        streams = s->next;
        s->next = nullptr;
        streamFree(s);
    }
}
