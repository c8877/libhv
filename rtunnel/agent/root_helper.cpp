// root 辅助进程的客户端与服务端。
//
// 这里只做 socket 连接、协议帧与探测；具体 op 由 sysop 实现（helper 静态链接，
// agent 侧经插件提供）。抽出来是为了让核心、helper、sysop 插件共用一份。
#include "root_helper.hpp"
#include "agent/plugin/rt_plugin.h"
#include <cstddef>

#include "sysop_service.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <pwd.h>
#include <set>
#include <vector>

using nlohmann::json;

namespace rtsysop {

#ifndef RTUNNEL_HELPER_ID
#error "RTUNNEL_HELPER_ID must be provided by the build"
#endif
static const char* const kHelperId = RTUNNEL_HELPER_ID;
// 宿主注入的期望指纹；插件与 agent 分开构建时以宿主为准
static std::string g_hostHelperId;
static bool g_rootHelper = false;   // 当前进程是 root 辅助进程


std::string defaultRootSocket() {
    const char* p = getenv("RTUNNEL_SYSOP_SOCKET");
    if (p != NULL && p[0] != 0) return std::string(p);
    return std::string("/run/rtunnel-agent/sysop.sock");
}

bool inRootHelper() { return g_rootHelper; }
const char* rootHelperId() { return kHelperId; }

void setHostHelperId(const char* id) {
    g_hostHelperId = (id == nullptr) ? std::string() : std::string(id);
}

void pluginInitHost(const ::rt_host_api* host) {
    if (host && host->helper_id &&
        host->size >= (int)(offsetof(rt_host_api, helper_id) + sizeof(host->helper_id))) {
        const char* id = host->helper_id();
        if (id && *id) setHostHelperId(id);
    }
}

// ---------------------------------------------------------------- socket 工具

static int64_t monoMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int unixConnect(const std::string& path, int timeout_ms) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof(a.sun_path)) {
        close(fd);
        return -1;
    }
    strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int rc = connect(fd, (struct sockaddr*)&a, sizeof a);
    if (rc == 0) {
        rc = 1;
    } else if (errno == EINPROGRESS) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        rc = poll(&pfd, 1, timeout_ms);
        if (rc > 0) {
            int e = 0;
            socklen_t l = sizeof e;
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) != 0 || e != 0) rc = -1;
        }
    } else {
        rc = -1;
    }
    fcntl(fd, F_SETFL, fl);
    if (rc <= 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool fdWriteAll(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

static bool fdReadLine(int fd, std::string& out, int timeout_ms) {
    out.clear();
    char buf[4096];
    while (out.size() < 65536) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, timeout_ms);
        if (rc <= 0) return false;
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) return false;
        out.append(buf, (size_t)n);
        size_t nl = out.find('\n');
        if (nl != std::string::npos) {
            out.resize(nl);
            return true;
        }
    }
    return false;
}

static json helperRequest(const std::string& path, const json& req, int timeout_ms, std::string& err) {
    int fd = unixConnect(path, 800);
    if (fd < 0) {
        err = "root 辅助服务未运行（rtunnel-agent-root）";
        return json();
    }
    if (!fdWriteAll(fd, req.dump() + "\n")) {
        close(fd);
        err = "写入 root 辅助服务失败";
        return json();
    }
    std::string line;
    if (!fdReadLine(fd, line, timeout_ms)) {
        close(fd);
        err = "root 辅助服务无响应";
        return json();
    }
    close(fd);
    json r = json::parse(line, nullptr, false);
    if (r.is_discarded()) {
        err = "root 辅助服务返回了非法 JSON";
        return json();
    }
    return r;
}

// 串口句柄请求：helper 以 root 打开 tty，用 SCM_RIGHTS 把 fd 交给 agent。
// agent 侧仍是普通用户，但之后的 termios/读写都在自己进程里，流控不变。
int rootSerialOpen(const std::string& path, int timeout_ms, std::string& err) {
    if (!rootHelperReady(err)) return -1;
    int fd = unixConnect(defaultRootSocket(), 800);
    if (fd < 0) {
        err = "root 辅助服务未运行（rtunnel-agent-root）";
        return -1;
    }
    json req;
    req["op"] = "serial_open";
    req["params"] = json{{"path", path}};
    if (!fdWriteAll(fd, req.dump() + "\n")) {
        close(fd);
        err = "写入 root 辅助服务失败";
        return -1;
    }

    int out = -1;
    std::string line;
    char buf[2048];
    while (line.find('\n') == std::string::npos) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, timeout_ms) <= 0) break;

        struct iovec iov;
        iov.iov_base = buf;
        iov.iov_len = sizeof(buf);
        char cbuf[CMSG_SPACE(sizeof(int))];
        struct msghdr msg;
        memset(&msg, 0, sizeof msg);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof(cbuf);
        ssize_t n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
        if (n <= 0) break;
        for (struct cmsghdr* cm = CMSG_FIRSTHDR(&msg); cm != NULL; cm = CMSG_NXTHDR(&msg, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                int got = -1;
                memcpy(&got, CMSG_DATA(cm), sizeof(int));
                if (got >= 0) {
                    if (out >= 0) close(out);
                    out = got;
                }
            }
        }
        line.append(buf, (size_t)n);
    }
    close(fd);

    size_t nl = line.find('\n');
    if (nl != std::string::npos) line.resize(nl);
    json r = json::parse(line, nullptr, false);
    if (r.is_discarded() || !r.is_object() || !r.value("ok", false)) {
        if (out >= 0) close(out);
        err = r.is_object() ? r.value("error", std::string("root 辅助服务拒绝打开串口"))
                            : std::string("root 辅助服务返回异常");
        return -1;
    }
    if (out < 0) {
        err = "root 辅助服务没有返回串口句柄";
        return -1;
    }
    return out;
}

static bool rootHelperCheck(std::string& err, bool fresh) {
    static std::mutex mu;
    static int64_t ok_ms = 0;
    // 只缓存成功：辅助服务刚装好/刚重启时，下一次调用就应该能连上，
    // 不能被失败缓存挡住（否则界面要等半分钟才从「非 root」变回 root）。
    std::lock_guard<std::mutex> lk(mu);
    if (!fresh && ok_ms != 0 && monoMs() - ok_ms < 30000) return true;
    err.clear();
    json r = helperRequest(defaultRootSocket(), json{{"op", "__ping"}}, 800, err);
    if (!r.is_object() || r.value("ok", false) != true) {
        ok_ms = 0;
        return false;
    }
    std::string helper_id;
    if (r.contains("data") && r["data"].is_object())
        helper_id = r["data"].value("helper_id", std::string());
    const std::string& expect = g_hostHelperId.empty() ? std::string(kHelperId) : g_hostHelperId;
    if (helper_id != expect || !r.contains("data") || !r["data"].is_object() ||
        r["data"].value("uid", -1LL) != 0) {
        // 不能让低权限进程通过 __quit 触发 root 服务加载任何可写路径。
        err = "root 辅助程序不兼容，请通过部署页以 root 重装";
        ok_ms = 0;
        return false;
    }
    ok_ms = monoMs();
    return true;
}

bool rootHelperReady(std::string& err) { return rootHelperCheck(err, false); }
bool rootHelperProbe(std::string& err) { return rootHelperCheck(err, true); }

json callRootHelper(const std::string& op, const json& params, std::string& err) {
    if (!rootHelperReady(err)) return json();
    json req;
    req["op"] = op;
    req["params"] = params;
    int timeout_ms = 20000;
    // nmcli con up / networkctl reconfigure 可能等 DHCP 超时，给足 60 秒
    if (op == "net_static" || op == "net_dhcp" || op == "net_rollback") timeout_ms = 60000;
    else if (op == "diag") timeout_ms = 30000;
    json r = helperRequest(defaultRootSocket(), req, timeout_ms, err);
    if (!r.is_object()) return json();
    return r;
}

#ifndef RTUNNEL_PLUGIN_ONLY
int runRootHelper(const std::string& socket_path) {
    if (geteuid() != 0) {
        fprintf(stderr, "[sysop-root] 必须以 root 运行（当前 uid=%d）\n", (int)geteuid());
        return 2;
    }
    g_rootHelper = true;
    size_t slash = socket_path.find_last_of('/');
    if (slash != std::string::npos && slash > 0)
        mkdir(socket_path.substr(0, slash).c_str(), 0750);

    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) {
        perror("[sysop-root] socket");
        return 1;
    }
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (socket_path.size() >= sizeof(a.sun_path)) {
        fprintf(stderr, "[sysop-root] socket 路径过长\n");
        close(s);
        return 1;
    }
    strncpy(a.sun_path, socket_path.c_str(), sizeof(a.sun_path) - 1);
    unlink(socket_path.c_str());
    if (bind(s, (struct sockaddr*)&a, sizeof a) != 0) {
        fprintf(stderr, "[sysop-root] bind %s: %s\n", socket_path.c_str(), strerror(errno));
        close(s);
        return 1;
    }
    chmod(socket_path.c_str(), 0660);
    if (listen(s, 8) != 0) {
        fprintf(stderr, "[sysop-root] listen: %s\n", strerror(errno));
        close(s);
        return 1;
    }
    // 允许的对端：root（安装期探活）与运行 agent 的 rtunnel 账号；
    // 可用 RTUNNEL_HELPER_ALLOW_UID 追加（逗号分隔，测试/定制部署用）。
    std::vector<uid_t> allow_uids;
    allow_uids.push_back(0);
    if (struct passwd* pw = getpwnam("rtunnel")) allow_uids.push_back(pw->pw_uid);
    if (const char* extra = getenv("RTUNNEL_HELPER_ALLOW_UID")) {
        std::string list(extra);
        size_t pos = 0;
        while (pos < list.size()) {
            size_t e = list.find(',', pos);
            std::string one = list.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
            if (!one.empty()) allow_uids.push_back((uid_t)strtoul(one.c_str(), nullptr, 10));
            if (e == std::string::npos) break;
            pos = e + 1;
        }
    }
    // 高危 op 在辅助进程侧留一条访问日志（journald），便于审计谁触发过。
    static const std::set<std::string> kAuditOps = {
        "core_set", "user_lock", "net_static", "net_dhcp", "net_rollback",
        "net_config", "route_add", "route_del", "fw_add", "fw_del",
        "rlimit_set", "time_set", "host_set", "svc_action",
    };
    fprintf(stderr, "[sysop-root] listening on %s (uid=%d)\n", socket_path.c_str(), (int)geteuid());

    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR) continue;
            break;
        }
        fcntl(c, F_SETFD, FD_CLOEXEC);
        struct ucred cred;
        socklen_t cred_len = sizeof(cred);
        memset(&cred, 0, sizeof(cred));
        if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) != 0 ||
            cred_len != sizeof(cred)) {
            fprintf(stderr, "[sysop-root] reject peer: SO_PEERCRED failed\n");
            close(c);
            continue;
        }
        bool peer_ok = false;
        for (uid_t u : allow_uids) {
            if (cred.uid == u) {
                peer_ok = true;
                break;
            }
        }
        if (!peer_ok) {
            fprintf(stderr, "[sysop-root] reject peer uid=%d pid=%d: not allowed\n",
                    (int)cred.uid, (int)cred.pid);
            close(c);
            continue;
        }
        std::string line;
        while (fdReadLine(c, line, 120000)) {
            json req = json::parse(line, nullptr, false);
            if (req.is_discarded() || !req.is_object()) {
                fdWriteAll(c, "{\"ok\":false,\"error\":\"bad request\"}\n");
                continue;
            }
            std::string op = req.value("op", std::string());
            if (kAuditOps.count(op)) {
                fprintf(stderr, "[sysop-root] audit uid=%u pid=%d op=%s result=pending\n",
                        (unsigned)cred.uid, (int)cred.pid, op.c_str());
            }
            if (op == "__ping") {
                json d;
                d["pid"] = (long long)getpid();
                d["uid"] = (long long)geteuid();
                d["helper_id"] = std::string(kHelperId);
                json r;
                r["ok"] = true;
                r["op"] = "__ping";
                r["data"] = d;
                fdWriteAll(c, r.dump() + "\n");
                continue;
            }
            json params = (req.contains("params") && req["params"].is_object()) ? req["params"] : json::object();
            if (op == "serial_open") {
                // 只开设备节点并把 fd 交给 agent；termios 与流由 agent 管理。
                std::string path = params.value("path", std::string());
                bool okPath = path.rfind("/dev/tty", 0) == 0 || path.rfind("/dev/serial/", 0) == 0 ||
                              path.rfind("/dev/rfcomm", 0) == 0;
                if (!okPath || path.size() > 128 || path.find("..") != std::string::npos) {
                    fdWriteAll(c, json{{"ok", false}, {"error", "tty path not allowed"}}.dump() + "\n");
                    continue;
                }
                int tfd = open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
                if (tfd < 0) {
                    json e;
                    e["ok"] = false;
                    e["error"] = std::string("open tty failed: ") + strerror(errno);
                    fdWriteAll(c, e.dump() + "\n");
                    continue;
                }
                std::string body = json{{"ok", true}}.dump() + "\n";
                struct iovec iov;
                iov.iov_base = (void*)body.data();
                iov.iov_len = body.size();
                char cbuf[CMSG_SPACE(sizeof(int))];
                memset(cbuf, 0, sizeof cbuf);
                struct msghdr msg;
                memset(&msg, 0, sizeof msg);
                msg.msg_iov = &iov;
                msg.msg_iovlen = 1;
                msg.msg_control = cbuf;
                msg.msg_controllen = sizeof(cbuf);
                struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
                cm->cmsg_level = SOL_SOCKET;
                cm->cmsg_type = SCM_RIGHTS;
                cm->cmsg_len = CMSG_LEN(sizeof(int));
                memcpy(CMSG_DATA(cm), &tfd, sizeof(int));
                sendmsg(c, &msg, MSG_NOSIGNAL);
                close(tfd);
                continue;
            }
            fdWriteAll(c, run(op, params).dump() + "\n");
        }
        close(c);
    }
    close(s);
    unlink(socket_path.c_str());
    return 0;
}
#endif  // RTUNNEL_PLUGIN_ONLY
} // namespace rtsysop
