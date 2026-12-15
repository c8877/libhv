// 设备代理共用的 RTNP 帧工具
#include "device/proxy_util.hpp"
#include "rtnp/codec.hpp"
#include "cpputil/hstring.h"
#include "common/logging.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <string.h>
#include <ctype.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

std::atomic<int> g_proxy_active{0};

ProxyGuard::ProxyGuard() { ++g_proxy_active; }
ProxyGuard::~ProxyGuard() { --g_proxy_active; }





int tcpConnect(const char* host, int port, int timeout_ms) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    // 管理台到本机 relay 的这条连接也是「帧头 + 小 payload」两次写，必须关 Nagle
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1 || connect(fd, (sockaddr*)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool writeAll(int fd, const void* p, size_t n) {
    const char* c = (const char*)p;
    while (n > 0) {
        ssize_t w = send(fd, c, n, MSG_NOSIGNAL);
        if (w <= 0) return false;
        c += w; n -= (size_t)w;
    }
    return true;
}

bool readAll(int fd, void* p, size_t n) {
    char* c = (char*)p;
    while (n > 0) {
        ssize_t r = recv(fd, c, n, 0);
        if (r <= 0) return false;
        c += r; n -= (size_t)r;
    }
    return true;
}

void put16(std::string& s, uint16_t v) { s.push_back((char)(v >> 8)); s.push_back((char)v); }
void put32(std::string& s, uint32_t v) { for (int i = 3; i >= 0; --i) s.push_back((char)(v >> (8 * i))); }

void sendFrame(int fd, uint8_t type, uint32_t sid, const std::string& payload, uint16_t flags) {
    // RTNP 单帧 payload 上限 32K，超过则拆成多个同类型帧，接收端按序拼接。
    // 帧头由 rtnp::encodeHeader 写：布局与 magic/version 只在 frame.hpp 里定义。
    size_t off = 0;
    do {
        size_t n = payload.size() - off;
        if (n > rtnp::MAX_PAYLOAD) n = rtnp::MAX_PAYLOAD;
        uint8_t h[rtnp::HEADER_SIZE];
        rtnp::encodeHeader(h, type, flags, sid, (uint16_t)n);
        writeAll(fd, h, sizeof(h));
        if (n) writeAll(fd, payload.data() + off, n);
        off += n;
    } while (off < payload.size());
}

void sendData(int fd, uint32_t sid, const std::string& p) { sendFrame(fd, rtnp::DATA, sid, p); }
void sendWindow(int fd, uint32_t sid, uint32_t n) {
    std::string w; put32(w, n); sendFrame(fd, rtnp::WINDOW, sid, w);
}

bool recvFrame(int fd, uint8_t& type, uint32_t& sid, std::string& payload) {
    uint8_t h[rtnp::HEADER_SIZE];
    if (!readAll(fd, h, sizeof(h))) return false;
    uint16_t flags = 0, len = 0;
    if (!rtnp::decodeHeader(h, type, flags, sid, len)) return false;
    payload.resize(len);
    if (len && !readAll(fd, &payload[0], len)) return false;
    return true;
}

std::string rtnpStr(const std::string& s) {
    std::string o;
    put16(o, (uint16_t)s.size());
    o += s;
    return o;
}

std::string urlDecode(const std::string& in) {
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size() && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            auto hx = [](char c) { return (c <= '9') ? c - '0' : (tolower((unsigned char)c) - 'a' + 10); };
            out.push_back((char)((hx(in[i + 1]) << 4) | hx(in[i + 2])));
            i += 2;
        } else out.push_back(in[i]);
    }
    return out;
}

std::string lower(std::string s) {
    hv::tolower(s);
    return s;
}

std::string scopedForwardCookie(const std::string& cookie, const std::string& devid,
                                const std::string& port_s) {
    if (cookie.empty()) return std::string();
    std::string cprefix = "d_" + devid + "_" + port_s + "_";
    std::string out;
    size_t pos = 0;
    while (pos < cookie.size()) {
        size_t semi = cookie.find(';', pos);
        std::string item = trim(cookie.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos));
        size_t b = item.find_first_not_of(" \t");
        if (b != std::string::npos) item = item.substr(b);
        if (item.compare(0, cprefix.size(), cprefix) == 0) {
            if (!out.empty()) out += "; ";
            out += item.substr(cprefix.size());
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    return out;
}

std::string trim(const std::string& s) {
    return hv::trim(s);
}

// 日志行尾的请求 id：没有请求上下文（后台作业）时留空，不占位
static std::string ridSuffix(const ProxyDeps& deps) {
    return deps.rid.empty() ? std::string() : (" rid=" + deps.rid);
}

// 连本机 relay 并完成内部代理认证；成功返回 fd，失败返回 -1 并填 err。
// 各建流路径（端口/串口/文件/插件）共用，避免握手和请求 id 各写一份。
static int proxyConnect(const ProxyDeps& deps, const char* tag, std::string& err) {
    int fd = tcpConnect("127.0.0.1", deps.shell_relay_port, 5000);
    if (fd < 0) {
        err = "relay connect failed";
        logf_w_("[proxy] %s connect failed (relay %d)%s", tag, deps.shell_relay_port,
                ridSuffix(deps).c_str());
        return -1;
    }

    std::string hello;
    hello.push_back(2);            // ROLE_CLIENT
    hello.push_back(1);            // ver
    hello += rtnpStr(tag);
    put32(hello, 0);
    sendFrame(fd, 0x01, 0, hello);

    uint8_t t; uint32_t sid; std::string p;
    if (!recvFrame(fd, t, sid, p) || t != 0x02) {
        err = "no HELLO_ACK";
        close(fd);
        return -1;
    }

    // 管理台内部代理：auth_type=3 + 进程内密钥，relay 校验后按 console 身份放行。
    // 尾部附加请求 id，relay 侧写进 OPEN/拒绝日志，便于和访问日志对表。
    std::string auth = rtnpStr("console");
    auth.push_back(deps.proxy_secret.empty() ? 0 : 3);
    auth += rtnpStr(deps.proxy_secret);
    auth += rtnpStr(deps.rid);
    sendFrame(fd, 0x03, 0, auth);
    if (!recvFrame(fd, t, sid, p) || t != 0x04) {
        err = "auth failed";
        logf_e_("[proxy] %s auth failed (proxy secret mismatch?)%s", tag, ridSuffix(deps).c_str());
        close(fd);
        return -1;
    }
    return fd;
}

// 打开一条到本机 relay 的 RTNP 会话并 OPEN(devid, port)
int openStream(const ProxyDeps& deps, const std::string& devid, int port, std::string& err) {
    return openStreamTo(deps, devid, std::string(), port, err);
}

int openStreamTo(const ProxyDeps& deps, const std::string& devid, const std::string& host,
                 int port, std::string& err) {
    int fd = proxyConnect(deps, "admin-proxy", err);
    if (fd < 0) return -1;

    uint8_t t; uint32_t sid; std::string p;

    if (!host.empty()) {
        // 客户端→relay：devid + str host + u16 port；relay 找设备后再只把 host+port 转给 agent
        std::string open = rtnpStr(devid);
        open += rtnpStr(host);
        put16(open, (uint16_t)port);
        sendFrame(fd, rtnp::OPEN, 1, open, rtnp::OPEN_LAN);
    } else {
        std::string open = rtnpStr(devid);
        put16(open, (uint16_t)port);
        sendFrame(fd, rtnp::OPEN, 1, open);
    }
    if (!recvFrame(fd, t, sid, p) || t != rtnp::OPEN_OK) {
        if (t == rtnp::OPEN_FAIL && p.size() > 2) {
            // OPEN_FAIL: u16 code + str msg
            err = "open failed: " + p.substr(4);
        } else {
            err = "open failed";
        }
        logf_w_("[proxy] open %s:%d rejected: %s%s", devid.c_str(), port, err.c_str(),
                ridSuffix(deps).c_str());
        close(fd);
        return -1;
    }
    logf_d_("[proxy] open %s:%d ok fd=%d%s", devid.c_str(), port, fd, ridSuffix(deps).c_str());
    return fd;
}


namespace {

// 设备流 ↔ socketpair 的双向桥。libssh2 只认 fd，所以给它本端，
// 另一端由两个线程搬：本地字节 → DATA 帧；DATA 帧 → 本地字节。
struct StreamBridge {
    int relay_fd = -1;
    int local_fd = -1;
    std::mutex send_mu;
    std::atomic<bool> dead{false};
    // 发往设备的 DATA 受 credit 限制：超发会被 agent 判协议错误并断开
    std::mutex credit_mu;
    std::condition_variable credit_cv;
    uint32_t credit = rtnp::DEFAULT_CREDIT;
    // 设备→本地先入队，由独立线程写 socketpair：
    // 直接写会在 libssh2 忙于写方向时阻塞收帧，进而把 relay 的发送缓冲撑爆而断链。
    std::mutex q_mu;
    std::condition_variable q_cv;
    struct LocalChunk {
        std::string data;
        uint32_t sid = 0;
    };
    std::deque<LocalChunk> to_local;
    size_t q_bytes = 0;

    void send(uint8_t type, uint32_t sid, const std::string& payload) {
        std::lock_guard<std::mutex> lk(send_mu);
        sendFrame(relay_fd, type, sid, payload);
    }

    // 拿额度再发；返回 false 表示桥已断
    bool takeCredit(size_t want, size_t& got) {
        std::unique_lock<std::mutex> lk(credit_mu);
        credit_cv.wait(lk, [&] { return dead.load() || credit > 0; });
        if (dead.load()) return false;
        got = want < credit ? want : credit;
        credit -= (uint32_t)got;
        return true;
    }

    void addCredit(uint32_t n) {
        {
            std::lock_guard<std::mutex> lk(credit_mu);
            credit += n;
        }
        credit_cv.notify_all();
    }

    // 入队（最多 8MB，超了就让收帧线程等一等）
    void pushLocal(const char* p, size_t n, uint32_t sid) {
        std::unique_lock<std::mutex> lk(q_mu);
        q_cv.wait(lk, [&] { return dead.load() || q_bytes < 8 * 1024 * 1024; });
        if (dead.load()) return;
        LocalChunk c;
        c.data.assign(p, n);
        c.sid = sid;
        to_local.push_back(std::move(c));
        q_bytes += n;
        q_cv.notify_all();
    }

    void die() {
        if (dead.exchange(true)) return;
        credit_cv.notify_all();
        q_cv.notify_all();
        ::shutdown(local_fd, SHUT_RDWR);
        ::shutdown(relay_fd, SHUT_RDWR);
    }
};

}  // namespace

int openStreamSocket(const ProxyDeps& deps, const std::string& devid, const std::string& host,
                     int port, std::string& err) {
    int relay_fd = openStreamTo(deps, devid, host, port, err);
    if (relay_fd < 0) return -1;
    int sp[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp) != 0) {
        err = "socketpair failed";
        close(relay_fd);
        return -1;
    }
    // tcpConnect 设了 5s 收发超时，长连接必须清掉：SSH 静默超过 5s 不是断链
    struct timeval no_to{};
    setsockopt(relay_fd, SOL_SOCKET, SO_RCVTIMEO, &no_to, sizeof(no_to));
    setsockopt(relay_fd, SOL_SOCKET, SO_SNDTIMEO, &no_to, sizeof(no_to));
    auto br = std::make_shared<StreamBridge>();
    br->relay_fd = relay_fd;
    br->local_fd = sp[1];

    // 本地 → 设备：读到多少发多少；read 返回 0 说明调用方关了 fd
    std::thread([br]() {
        char buf[rtnp::MAX_PAYLOAD];
        for (;;) {
            ssize_t n = ::read(br->local_fd, buf, sizeof buf);
            if (n <= 0) break;
            size_t off = 0;
            while (off < (size_t)n) {
                size_t got = 0;
                if (!br->takeCredit((size_t)n - off, got)) return;
                br->send(rtnp::DATA, 1, std::string(buf + off, got));
                off += got;
            }
        }
        br->die();
    }).detach();

    // 设备 → 本地：DATA 原样写回，并回窗口；关闭/错误时让本地端也断掉
    std::thread([br]() {
        uint8_t t = 0;
        uint32_t sid = 0;
        std::string p;
        while (recvFrame(br->relay_fd, t, sid, p)) {
            if (t == rtnp::DATA) {
                // 窗口等本地真正写出去再回，形成端到端背压；
                // 立刻 ack 会让 relay 的发送缓冲被撑爆（16MB 上限直接断链）。
                if (!p.empty()) br->pushLocal(p.data(), p.size(), sid);
                continue;
            }
            if (t == rtnp::WINDOW && p.size() >= 4) {
                // relay/agent 给的发送额度
                uint32_t n = ((uint32_t)(uint8_t)p[0] << 24) | ((uint32_t)(uint8_t)p[1] << 16) |
                             ((uint32_t)(uint8_t)p[2] << 8) | (uint8_t)p[3];
                br->addCredit(n);
                continue;
            }
            if (t == rtnp::CLOSE || t == rtnp::RESET) break;   // CLOSE / RST
        }
        br->die();
    }).detach();

    // 本地写线程：只负责把队列写进 socketpair，不参与收帧
    std::thread([br]() {
        for (;;) {
            StreamBridge::LocalChunk one;
            bool has = false;
            {
                std::unique_lock<std::mutex> lk(br->q_mu);
                br->q_cv.wait(lk, [&] { return br->dead.load() || !br->to_local.empty(); });
                if (br->dead.load() && br->to_local.empty()) return;
                if (!br->to_local.empty()) {
                    one = std::move(br->to_local.front());
                    br->to_local.pop_front();
                    br->q_bytes -= one.data.size();
                    has = true;
                    br->q_cv.notify_all();
                }
            }
            if (!has) continue;
            if (!writeAll(br->local_fd, one.data.data(), one.data.size())) {
                br->die();
                return;
            }
            std::string w;
            put32(w, (uint32_t)one.data.size());
            br->send(rtnp::WINDOW, one.sid, w);
        }
    }).detach();

    return sp[0];
}

int openTtyStream(const ProxyDeps& deps, const std::string& devid, const std::string& path,
                  int baud, int data_bits, char parity, int stop_bits, uint16_t flags, std::string& err) {
    int fd = proxyConnect(deps, "admin-tty", err);
    if (fd < 0) return -1;

    uint8_t t; uint32_t sid; std::string p;
    std::string op = rtnpStr(devid);
    op += rtnpStr(path);
    put32(op, (uint32_t)baud);
    op.push_back((char)data_bits);
    op.push_back(parity);
    op.push_back((char)stop_bits);
    sendFrame(fd, rtnp::OPEN, 1, op, flags);
    if (!recvFrame(fd, t, sid, p) || t != rtnp::OPEN_OK) {
        err = (t == rtnp::OPEN_FAIL && p.size() > 2) ? ("open failed: " + p.substr(4)) : "open failed";
        logf_w_("[proxy] open %s rejected: %s%s", devid.c_str(), err.c_str(),
                ridSuffix(deps).c_str());
        close(fd);
        return -1;
    }
    return fd;
}

// 打开设备内建流（OPEN_FS / OPEN_PLUGIN）。payload 由调用方按各自协议拼好。
static int openBuiltinStream(const ProxyDeps& deps, const std::string& devid, uint16_t flags,
                             const std::string& payload, const char* tag, std::string& err) {
    int fd = proxyConnect(deps, tag, err);
    if (fd < 0) return -1;

    uint8_t t; uint32_t sid; std::string p;
    std::string op = rtnpStr(devid);
    op += payload;
    sendFrame(fd, rtnp::OPEN, 1, op, flags);
    if (!recvFrame(fd, t, sid, p) || t != rtnp::OPEN_OK) {
        err = (t == rtnp::OPEN_FAIL && p.size() > 2) ? ("open failed: " + p.substr(4)) : "open failed";
        logf_w_("[proxy] open %s rejected: %s%s", devid.c_str(), err.c_str(),
                ridSuffix(deps).c_str());
        close(fd);
        return -1;
    }
    // 会话可能长时间空闲，去掉握手阶段的 5s 读超时
    struct timeval tv = {0, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

int openFsStream(const ProxyDeps& deps, const std::string& devid, bool rw, std::string& err) {
    std::string op;
    op.push_back((char)(rw ? 1 : 0));
    op.push_back((char)1);   // trusted：relay 已完成用户认证
    return openBuiltinStream(deps, devid, rtnp::OPEN_FS, op, "admin-fs", err);
}

int openPluginStream(const ProxyDeps& deps, const std::string& devid, const std::string& payload,
                     std::string& err) {
    return openBuiltinStream(deps, devid, rtnp::OPEN_PLUGIN, payload, "admin-plugin", err);
}
