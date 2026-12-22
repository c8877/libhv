#pragma once
// A：开发者侧客户端。连 B，并在本地起 SOCKS5 入口；CONNECT devid:port -> OPEN。
//
// 用法：rtunnel-client --token rtk-... --server HOST --port 18443 --socks5 127.0.0.1:1080 [--verbose]
// 身份由接入令牌决定，无需用户名。
// 长连接（HELLO/AUTH/心跳/重连/收帧）由 common/TunnelLink 承担。

#include "common/tunnel_link.hpp"
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

enum ClientStreamState {
    CS_HANDSHAKE = 0,
    CS_REQUEST,
    CS_OPENING,
    CS_OPEN,
    CS_CLOSED,
};

class ClientApp;
class ClientStore;

struct ClientStream {
    ClientApp*    app = nullptr;
    uint32_t      sid = 0;
    hio_t*        local = nullptr;
    int           state = CS_HANDSHAKE;
    int           is_forward = 0;   // 端口映射会话（跳过 SOCKS5 应答）
    int           fwd_port = 0;     // 该会话来自哪条本地监听（0 = SOCKS5 动态端口）
    int           local_eof = 0;
    int           remote_closed = 0;
    int           paused = 0;
    int           want_shutdown = 0;
    uint32_t      credit = 0;
    uint32_t      unacked = 0;      // 已写入 local 但尚未回 WINDOW 的字节数
    uint64_t      opened_ms = 0;    // 会话建立时刻
    uint64_t      up_bytes = 0;     // 本地 -> 设备
    uint64_t      down_bytes = 0;   // 设备 -> 本地
    rtnp::Buffer  hs;               // SOCKS5 握手缓冲 / 未发送数据
    rtnp::Buffer  pending;          // 受 credit 限制的待发数据
    // 串口流：一条流一个本地 PTY，彼此独立；devid+path 才是流身份
    int           is_tty = 0;
    int           tty_monitor = 0;
    std::string   tty_spec;           // 打开时的 spec，用于关闭/重连恢复时精确匹配
    char          tty_devid[128] = {0};
    char          tty_path[256] = {0};
    char          tty_link[256] = {0};
    int           tty_baud = 115200, tty_db = 8, tty_par = 0, tty_stop = 1;
    htimer_t*     open_timer = nullptr;
    htimer_t*     close_timer = nullptr;  // 半关闭 60s 超时
    ClientStream* next = nullptr;
};

class ClientApp : public TunnelLink {
public:
    int run(int argc, char** argv);

protected:
    // 地址由用户在控制台或 --server 显式给出；没有地址就保持空，不去连本机 127.0.0.1。
    bool seedEndpoint() const override { return false; }

public:
    char        user[128] = {0};   // 令牌所属账号，AUTH_OK 回填（仅用于按需 agent 归属判断）
    char        socks_host[128] = "127.0.0.1";
    char        socks_uds[256] = {0};
    struct Forward {
        char    listen_host[64] = {0};
        int     listen_port = 0;
        char    devid[128] = {0};
        int     target_port = 0;
        hio_t*  listen_io = nullptr;
        uint64_t created_ms = 0;    // 通道建立时刻，页面显示存活时间
    } fwd[8];
    int         nfwd = 0;
    int         socks_port = 1080;
    int         socks_enabled = 0;
    int         allow_shell = 0;            // 允许 B 通知本机按需拉起 agent（默认关）
    char        agent_path[512] = {0};      // rtunnel-agent 路径（默认同目录）
    int         agent_idle = 15;           // 按需子 agent 空闲多少秒自退
    std::string agent_config;              // 传递给按需 agent 的配置文件
    struct AgentChild {
        char  devid[128] = {0};
        pid_t pid = -1;
    } children[8];
    char        tty_spec[512] = {0};   // --tty / 首条串口，重连后自动恢复
    // 打开过的串口（spec, monitor）：断线重连后按顺序恢复；手动关闭会移除
    std::vector<std::pair<std::string, int>> tty_restore_;
    ClientStream* streams = nullptr;
    uint32_t    next_sid = 0;

    // relay 设备目录缓存（只在 loop 线程读写）。控制面帧用独立 sid 段，避免和流 sid 撞。
    std::string relay_devices_;              // JSON 数组文本，逐页追加
    std::string relay_devices_next_;         // 新一轮拉取的半成品，完成后整体替换，避免列表闪烁
    int         relay_devices_total_ = 0;
    uint64_t    relay_devices_ms_ = 0;       // 最近一次完整拉取的时刻（单调）
    bool        relay_devices_loading_ = false;
    uint64_t    dev_list_req_ms_ = 0;        // 本次请求发出的时刻，用于超时重试
    std::string relay_devices_error_;
    uint32_t    dev_list_sid_ = 0;
    int         dev_list_next_offset_ = 0;
    std::unordered_map<std::string, std::string> dev_info_;     // devid -> DEVICE_INFO 的 device 对象
    std::unordered_map<std::string, uint64_t>    dev_info_ms_;  // 成功时刻（单调）
    std::unordered_map<std::string, uint64_t>    dev_info_req_ms_;
    std::map<uint32_t, std::string>              dev_info_pending_;  // sid -> devid
    uint32_t    next_ctl_sid_ = 0x40000000;

    // OPEN 是异步的：串口被别的会话占用时 agent 会立刻回 OPEN_FAIL，
    // 页面已经拿到 ok，只能把失败原因放进状态里让下一次轮询提示出来。
    std::string tty_error_;
    uint64_t    tty_error_ms_ = 0;

    // 本地 Web 控制台（--web）。只监听回环地址；非回环必须配 --web-token。
    char        web_spec[256] = {0};
    char        web_token[128] = {0};
    std::string plugin_dir;            // --plugin-dir：客户端插件目录（缺省 ~/.rtunnel/plugins）
    hio_t*      socks_io = nullptr;    // socks5 监听句柄（运行时可开关）
    uint64_t    socks_since_ms_ = 0;
    long long   start_time = 0;
    ClientStore* store_ = nullptr;     // ~/.rtunnel/client.db（run() 栈上对象）

    // 以下接口都必须在 loop 线程调用；client_web.cpp 负责从 HTTP 线程投递并等待。
    std::string webStatusJson();
    std::string webDevicesJson();
    std::string webDeviceJson(const std::string& devid);
    std::string webCommand(const std::string& op, const std::string& body);
    // HTTP 线程调用：把 fn 投递到 loop 线程执行，超时返回空串。
    std::string webCall(const std::function<std::string()>& fn, int timeout_ms = 3000);
    bool        webPost(std::function<void()> fn);

protected:
    uint8_t     role() const override { return rtnp::ROLE_CLIENT; }
    const char* identity() const override { return user; }
    const char* logTag() const override { return "client"; }
    void        onFrame(rtnp::Frame* f) override;
    void        onReady() override;
    void        onAuthInfo(const char* username) override;
    void        onLinkDown() override;
    void        onEndpointChange(size_t from, size_t to) override;

private:
    ClientStream* streamFind(uint32_t sid);
    void          streamFree(ClientStream* s);
    void          onCloseTimeout(ClientStream* s);
    void          armCloseTimer(ClientStream* s);
    void          socksReply(hio_t* io, uint8_t rep);
    int           validDevid(const char* s);
    void          flushPending(ClientStream* s);
    void          onOpenTimeout(ClientStream* s);
    void          armOpenTimer(ClientStream* s);
    void          trySocks(ClientStream* s);
    void          onLocalRead(ClientStream* s, void* buf, int readbytes);
    void          maybeShutdownWrite(ClientStream* s);
    void          maybeGrantWindow(ClientStream* s);
    void          onLocalWrite(ClientStream* s);
    void          onLocalClose(ClientStream* s);
    ClientStream* streamNew(hio_t* io);
    int           openTtySpec(const std::string& spec, int monitor, int takeover, std::string& err);
    ClientStream* findTty(const char* devid, const char* path, int monitor);
    void          closeTtyStream(ClientStream* s);
    void          restoreTtyStreams();
    static std::string ttySpecOf(const char* devid, const char* path, int baud, int db, int par, int stop,
                                 const char* link);
    int           startSocks(std::string& err);
    void          stopSocks();
    int           addForward(const char* host, int listen_port, const char* devid,
                             int target_port, std::string& err);
    int           delForward(int listen_port, std::string& err);
    bool          saveForwardsDb(std::string& err);
    bool          saveTtyDb(std::string& err);
    void          onLocalAccept(hio_t* io);
    void          onFwdAccept(hio_t* io);
    void          onSpawnAgent(const rtnp::Frame* f);
    void          spawnAgent(const char* devid);

    // 设备目录（relay 控制面）：异步请求 + 缓存，页面轮询读缓存，不在 HTTP 线程等帧。
    void          requestDeviceList(int offset);
    void          requestDeviceInfo(const std::string& devid);
    void          onDeviceList(rtnp::Frame* f);
    void          onDeviceInfo(rtnp::Frame* f);
    void          maybeRefreshDevices();
    void          resetDeviceCache();
    std::string   localDeviceJson(const std::string& devid);   // client.db 里的收藏记录

    // libhv C 回调的薄封装（对象经 hio_context / hevent_userdata 取回）
    static void localReadCb(hio_t* io, void* buf, int n);
    static void localWriteCb(hio_t* io, const void* buf, int len);
    static void localCloseCb(hio_t* io);
    static void acceptCb(hio_t* io);
    static void fwdAcceptCb(hio_t* io);
    static void closeTimeoutCb(htimer_t* t);
    static void openTimeoutCb(htimer_t* t);
};
