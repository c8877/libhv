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
    case rtnp::OTA_CHECK_ACK: {
        rtnp::Reader r(f->payload, f->len);
        std::string body = r.strBytes();
        if (!r.err) logf_("[agent] ota check ack: %s", body.c_str());
        return;
    }
    case rtnp::NET_REQ: handleNetReq(f); return;
    case rtnp::PROC_REQ: handleProcReq(f); return;
    case rtnp::SYSOP_REQ: handleSysopReq(f); return;
    case rtnp::WARM_REQ: handleWarmReq(f); return;
    case rtnp::PLUGIN_LEASE: handlePluginLease(f); return;
    case rtnp::POWER_REQ: handlePowerReq(f); return;
    case rtnp::DIAG_REQ: handleDiagReq(f); return;
    case rtnp::EXEC_REQ: handleExecReq(f); return;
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
