#pragma once
// B：中继服务器。设备注册表 + ACL + c_sid 分配 + 帧转发。
//
// 用法：rtunnel-relay --port 8443 [--host 0.0.0.0] [--acl user=devid1,devid2] [--allow-all]

#include "rtnp/codec.hpp"

#include "relay_acl.hpp"
#include "relay_list.hpp"
#include "relay_ota.hpp"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>
#include <map>
#include <set>

class RelayServer;
struct RelayConn;

struct SysinfoEntry {
    std::string json;
    uint64_t    ts = 0;
};

// 设备状态快照（纯数据，不含 JSON）：数据面唯一的「读设备状态」出口。
// 管理面通过 deviceStates()/deviceState() 取走副本，不再自己遍历连接表与 caps 表，
// 新增一个能力位只改这里 + 控制面的一处序列化。
struct DeviceState {
    std::string devid;
    std::string version;
    std::string arch;
    std::string local_web;
    std::string nmap_version;
    std::string remote_addr;
    std::vector<int> ports;
    int         caps_shell = -1;   // -1 未知 0 不支持 1 支持
    int         caps_ota = -1;
    int         caps_net = -1;
    int         caps_proc = -1;
    int         caps_nmap = -1;
    uint64_t    boot_ms = 0;
    uint64_t    connected_at_ms = 0;
    uint64_t    last_seen_ms = 0;
    uint64_t    bytes_in = 0;
    uint64_t    bytes_out = 0;
    int         streams = 0;
    int         peer_proto = 0;    // 对端协议版本（排障用）
};

// 客户端（rtk- 接入账号）连接快照
struct ClientState {
    std::string user;
    std::string remote_addr;
    uint64_t    connected_at_ms = 0;
    uint64_t    last_seen_ms = 0;
    uint64_t    bytes_in = 0;
    uint64_t    bytes_out = 0;
    int         streams = 0;
    bool        internal = false;          // 管理台内部代理连接，不在列表里出现
    std::vector<std::string> devids;       // 当前会话关联的设备（去重、仅已认证）
};

// 一条转发流的只读快照
struct StreamState {
    std::string c_devid;
    uint32_t    c_sid = 0;
    std::string a_user;
    uint32_t    a_sid = 0;
    std::string state;                     // OPENING / OPEN / HALF_CLOSED
    bool        opened = false;
    bool        a_closed = false;
    bool        c_closed = false;
    uint64_t    opened_at_ms = 0;
    uint64_t    last_active_ms = 0;
    uint64_t    bytes_up = 0;
    uint64_t    bytes_down = 0;
};

// 全局汇总（概览 / Prometheus 共用），避免管理面各自再遍历一遍
// 每设备缓存的条目数：容量评估与 /metrics 观测用。
// sysinfo_live 只对在线连接有意义（增量合并、实时详情），设备下线即清；
// sysinfo_last 是「离线设备的最后一次快照」，有上限，不会随历史上线设备无限增长。
struct RelayCacheStats {
    size_t sysinfo_live = 0;
    size_t sysinfo_last = 0;
    size_t metric_subs = 0;
    size_t caps_devices = 0;
};

struct RelayTotals {
    int      agents = 0;
    int      clients = 0;
    int      streams = 0;
    int      pending_opens = 0;
    uint64_t bytes_in = 0;
    uint64_t bytes_out = 0;
    uint64_t uptime_ms = 0;
    int      mtls = 0;
    int      allow_all = 0;
    size_t   revoked = 0;
};

struct FilePush {
    FILE*       fp = nullptr;
    uint64_t    size = 0;
    uint64_t    sent = 0;
    uint64_t    received = 0;
    int         phase = 0;         // 0=等 BEGIN ACK，1=传数据，2=等 END ACK
    std::string devid;
    std::string name;
    std::string sha;
};

struct ConfigAck {
    uint32_t    sid = 0;
    std::string json;
    uint64_t    ts = 0;
};

struct RelayStream {
    uint32_t     a_sid = 0;
    uint32_t     c_sid = 0;
    RelayConn*   a = nullptr;
    RelayConn*   c = nullptr;
    int          a_closed = 0;
    int          c_closed = 0;
    int          opened = 0;             // OPEN_OK 经过 relay 时置位
    int          a_readonly = 0;         // 只读串口流：relay 侧也丢弃 client 方向的 DATA
    uint16_t     port = 0;               // OPEN 目标端口，用量上报用
    const char*  kind = nullptr;         // shell/tty/fs/svc/port，事件用
    uint64_t     opened_at_ms = 0;       // 建流时间（管理台展示）
    uint64_t     last_active_ms = 0;     // 最近一次转发帧，空闲回收用
    uint64_t     bytes_up = 0;           // A→C 载荷字节（用量）
    uint64_t     bytes_down = 0;         // C→A 载荷字节（用量）
    RelayStream* next_a = nullptr;   // a->streams
    RelayStream* next_c = nullptr;   // c->streams
};

struct RelayConn {
    RelayServer* server = nullptr;
    hio_t*       io = nullptr;
    int          role = 0;           // rtnp::ROLE_*
    int          authed = 0;
    int          internal = 0;   // 管理台内部链路（终端/代理），不在客户端列表展示
    int          admin_proxy = 0; // 通过进程内代理密钥认证，跳过分组鉴权
    std::string  rid;             // 管理面请求 id（admin_proxy 连接才有），日志关联用
    char         devid[128] = {0};
    char         user[128] = {0};
    rtnp::Decoder in;
    RelayStream* streams = nullptr;
    uint32_t     next_c_sid = 0;
    RelayConn*   next_all = nullptr; // 全局链表
    RelayConn*   reg_next = nullptr; // 注册表链表（仅 agent）
    uint64_t     bytes_in = 0;
    uint64_t     bytes_out = 0;
    htimer_t*    hs_timer = nullptr; // 握手+认证超时（AUTH_OK 后摘除）
    uint64_t     connected_at_ms = 0;
    uint64_t     last_seen_ms = 0;
    char         remote_addr[64] = {0};
    long long    token_id = 0;           // auth_type=2 通过后填
    long long    account_id = 0;         // 令牌归属账号（用量归属）
    long long    tenant_id = 0;          // 令牌归属租户（用量归属）
    char         token_prefix[24] = {0};
    int          peer_proto = 0;         // HELLO 里的语义版本，0 表示未握手
    uint64_t     usage_online_ms = 0;    // 上次计入在线时长的单调时钟
    uint64_t     rate_paused_until = 0;  // 限速暂停读的到期时间（单调时钟），0 = 未暂停
};

// OPEN_SHELL 到 a:<user> 但 agent 尚未注册时挂起，等 A 侧 agent 上线后继续
struct PendingOpen {
    RelayConn*  a = nullptr;
    uint32_t    a_sid = 0;
    char        devid[128] = {0};
    uint16_t    port = 0;
    uint16_t    flags = 0;
    uint64_t    deadline_ms = 0;
    PendingOpen* next = nullptr;
};

// 接入账号 Token 的运行时策略（admin 推送，relay 线程只读）
struct TokenPolicy {
    long long   id = 0;
    long long   account_id = 0;
    std::string username;
    std::string hash;
    std::string prefix;
    std::string name;
    int         status = 0;              // 0 active, 1 disabled, 2 revoked
    int         account_active = 1;
    int64_t     expires_at_ms = 0;       // 0 = 永久
    int64_t     quota_bytes = 0;         // 0 = 不限
    int         quota_period = 0;        // 0 total, 1 daily, 2 monthly
    int64_t     period_start_ms = 0;
    int64_t     used_base = 0;           // DB 中已落库用量
    int         rate_per_min = 0;
    int         burst = 0;
    int         max_sessions = 0;
    int         quota_action = 0;        // 0 cut, 1 block
    long long   tenant_id = 1;           // 归属租户（用量归属）
    long long   rate_bps = 0;            // 带宽上限，字节/秒；0 = 不限
};

struct TokenUsage {
    int64_t  used_bytes = 0;
    int64_t  period_start_ms = 0;
    double   bucket = 0;
    uint64_t refill_ms = 0;
    int      active_sessions = 0;
    uint64_t last_used_ms = 0;
    int64_t  reported_bytes = 0;   // 已推给管理面的字节，增量上报用
    int64_t  last_report_ms = 0;   // 上次上报时间（墙钟）：按量/按时节流
    long long tenant_id = 0;       // 归属租户，随策略下发
    double    rate_tokens = 0;     // 带宽令牌桶余额（字节）
    uint64_t  rate_last_ms = 0;    // 上次补充时间（单调时钟）
    char     last_ip[64] = {0};
};

// 租户套餐：0 表示不限。设备数按已登记设备计（默认租户不受限），
// 并发与流量在数据面强制（流量按月，统计成员令牌当前周期用量之和）。
struct TenantLimit {
    int       max_devices = 0;
    int       max_sessions = 0;
    long long quota_bytes = 0;
};

struct TenantUsage {
    long long used_bytes = 0;
    long long period_start_ms = 0;
};

// relay 自身累计计数（只在 relay 线程读写，管理台经 callRelay 取快照）
struct RelayCounters {
    uint64_t conns_agent_total = 0;
    uint64_t conns_client_total = 0;
    uint64_t auth_failed_total = 0;
    uint64_t frames_in_total = 0;          // 从对端收到的完整帧
    uint64_t frames_forwarded_total = 0;   // 成功转发给对端的帧
    uint64_t frame_errors_total = 0;       // 坏帧 / 未知 sid / 协议错
    uint64_t bytes_in_total = 0;
    uint64_t bytes_forwarded_total = 0;
    uint64_t streams_opened_total = 0;
    uint64_t streams_open_failed_total = 0;
    uint64_t streams_idle_reset_total = 0;
};

class RelayServer {
public:
    // 数据面启动：建事件循环、监听、定时器。参数已由调用方解析（见 relay_options.hpp）。
    // 返回 0 成功，2 监听失败，3 TLS 初始化失败。
    int  start(const struct RelayOptions& opts);
    // 阻塞跑事件循环；返回后由调用方先停管理面，再调用 releaseLoop()。
    void runLoop();
    void releaseLoop();
    // 管理台内部代理用的一次性密钥（进程内生成，不落盘）
    const std::string& adminSecret() const { return admin_proxy_secret; }
    // 在 relay 线程投递一次回调；返回 false 表示事件循环还没起/已停。
    // 管理面所有跨线程调用都走这里，不直接碰 hloop_t。
    bool postToLoop(std::function<void()> fn);
    uint64_t nowMs();
    void setGroupAcl(std::vector<GroupAclRule> rules, std::set<std::string> users,
                     std::set<long long> scoped_tokens,
                     std::map<std::string, long long> device_tenants);
    // 认证策略全量替换（relay 线程）；JSON 由 admin 的 clientAuthPolicies 生成
    void setAuthPolicies(const std::string& json);
    // 设备状态快照（relay 线程；管理面通过 callRelay 取副本）。
    // 这是管理面读取设备状态的唯一入口，避免它自己遍历连接表与 caps 表。
    std::vector<DeviceState> deviceStates();
    bool         deviceState(const char* devid, DeviceState& out);
    // 客户端连接快照（同上，只读副本）
    std::vector<ClientState> clientStates();
    // 流转发快照；devid 非空时只取该设备下的流
    std::vector<StreamState> streamStates(const char* only_devid = NULL);
    // 按 a_sid 找流所属设备（踢流前的归属校验）
    bool         streamOwnerDevid(uint32_t a_sid, std::string& devid);
    // 全局汇总与累计计数副本
    RelayCacheStats cacheStats() const;   // 每设备缓存条目数（容量观测）
    RelayTotals  totals();
    RelayCounters counters();
    // 用量快照（relay 线程），JSON 数组
    std::string tokenUsageSnapshot();
    // 取走待落库的用量事件（relay 线程），JSON 数组；含 token 字节增量与设备在线时长
    std::string takeUsageEvents();

    // 事件流与分钟级指标 sampling（都在 relay 线程）
    // 事件：一行一条 JSON {"type":..,"ts":..,...}，管理面取走后广播给 SSE 并与审计合并
    std::string takeEvents();
    // 指标采样：{"ts","devid","cpu","mem","mem_total","load1","rx","tx"}
    std::string takeMetricSamples();
    // 指标订阅：只有「有人正在看图表」的设备才按 60s 主动拉 sysinfo。
    // 没人订阅就不采样，10 万台在线时也不会每 30s 扫全表发帧。
    // ttl_ms 由管理面按 metrics.subscribe_min 传入；重复订阅是续期。
    void subscribeMetrics(const char* devid, long long ttl_ms);
    // 兼容旧行为：true 时回到「所有在线设备都采」。管理面按 metrics.sample_all 推送。
    void setMetricsSampleAll(bool on);
    // 采样间隔（默认 60s）。设备多时可以调大，测试时可以调小。
    void setMetricsSampleIntervalMs(long long ms);

    // 更新下发给 agent 的地址列表（relay 线程）。servers 为空表示停用下发。
    // 内容变化时更新 rev 并清空旧 ACK；只改期望状态，设备上线在 AUTH_OK 后自动对齐。
    bool setRelayList(const std::string& servers, bool allow_leave, std::string& err);

    // 设备签到校验：devid + dtk + 指纹分量 JSON。
    // 由管理台注入（同进程，直接查 SQLite）；返回 false 时 err 会回给设备。
    // 未注入时一律拒绝——没有账号库的 relay 不再接受任何设备。
    using AgentAuthHook = std::function<bool(const std::string& devid, const std::string& dtk,
                                             const std::string& fp_json, const std::string& peer_ip,
                                             std::string& err)>;
    void setAgentAuthHook(AgentAuthHook fn) { agent_auth_hook_ = std::move(fn); }
    std::string relayListStatus();    // JSON：配置 + 在线 agent 的采纳情况
    // 按任务快照下行（同步任务用，内容可与当前运行时列表不同）
    bool sendRelayListJson(const char* devid, const std::string& json);
    std::string relayListAcksJson();                 // JSON 对象：devid -> 最近 ACK
    std::string onlineAgentDevids();                 // JSON 数组，relay 线程

private:
    // ---- 以下都是数据面内部状态：外部只能通过上面的快照/控制方法访问 ----
    hloop_t*    loop = nullptr;
    uint64_t    started_at_ms = 0;
    RelayCounters stats;              // 自身累计指标（relay 线程）
    std::string cert_dir;             // 证书台账目录（--admin-cert-dir）
    std::vector<std::string> revoked_sans;  // 已吊销身份（cert_dir/revoked.txt 持久化）
    RelayConn*  conns = nullptr;      // 全局连接表
    RelayConn*  agents = nullptr;     // devid 注册表（遍历用：指标采样、设备列表、席位统计）
    // devid -> 连接，findAgent 的唯一实现。链表遍历是 O(N)：10 万设备时
    // 每次 AUTH/OPEN/设备操作扫一遍，重连风暴会把 loop 线程堵死几十秒。
    std::unordered_map<std::string, RelayConn*> agents_by_devid;
    // 租户在线设备数：AUTH 的席位判断不能遍历整张设备表（10 万重连时是 O(N²)）
    std::map<long long, int> tenant_online;
    void registryAdd(RelayConn* c);
    // 设备下线时清掉只对在线连接有意义的缓存（sysinfo 实时值、采样节流、订阅）
    void forgetLiveState(const char* devid);
    std::unordered_map<std::string, SysinfoEntry> sysinfo_cache;
    struct SysinfoLast { std::string json; bool full = true; uint64_t ts = 0; };
    std::unordered_map<std::string, SysinfoLast> sysinfo_last;
    std::unordered_map<std::string, ConfigAck> config_acks;
    std::unordered_map<std::string, int> caps_shell;   // devid -> 0/1，用于设备列表隐藏 Shell
    std::unordered_map<std::string, std::string> caps_file_dir;
    std::unordered_map<std::string, int> caps_ota;      // devid -> 0/1（未知时无条目）
    std::unordered_map<std::string, std::string> caps_arch; // devid -> uname -m
    std::unordered_map<std::string, std::vector<int>> caps_ports; // devid -> 允许转发端口
    std::unordered_map<std::string, std::string> caps_local_web;  // devid -> 本地页监听地址
    std::unordered_map<std::string, int> caps_net;                 // devid -> 支持 NET_REQ
    std::unordered_map<std::string, int> caps_proc;                // devid -> 支持 PROC_REQ
    std::unordered_map<std::string, int> caps_exec;                // devid -> 支持 EXEC_REQ
    std::unordered_map<std::string, int> caps_scan;                // devid -> 支持 SCAN_REQ
    std::unordered_map<std::string, int> caps_nmap;                // devid -> 设备上有 nmap
    AgentAuthHook agent_auth_hook_;
    std::unordered_map<std::string, std::string> caps_nmap_ver;    // devid -> nmap 版本行
    // 事件与分钟级指标：relay 线程写，管理面 worker 通过 takeXxx 取走（同一线程执行）
    std::vector<std::string> event_pending;
    std::vector<std::string> metric_pending;
    std::unordered_map<std::string, uint64_t> metric_sampled_ms;
    // 订阅到期时刻（relay 时钟毫秒）。过期条目在 metricsTick 里顺手清掉。
    std::unordered_map<std::string, uint64_t> metric_subscribed_until;
    bool     metric_sample_all = false;
    long long metric_interval_ms = 60000;   // 一台设备多久采一个点（metrics.sample_interval_s）
    uint64_t  metric_tick_ms = 0;           // 上次 metricsTick 的时刻（调度用）
    uint64_t event_dropped = 0;
    uint64_t metric_dropped = 0;
    std::string admin_proxy_secret;   // 进程内生成的随机密钥，仅供 AdminServer 代理连接 relay
    std::unordered_map<std::string, std::string> agent_versions;
    std::unordered_map<std::string, uint64_t> agent_boot_ms;   // devid -> 系统开机时间（epoch ms）
    std::unordered_map<uint32_t, FilePush> pushes;
    std::unordered_map<uint32_t, std::string> push_results;
    uint32_t push_seq = 0;
    OtaTracker   ota_;   // agent OTA 安装跟踪（只在 relay 线程读写）
    std::unordered_map<uint32_t, std::string> check_results;
    uint32_t check_seq = 0;
    std::unordered_map<uint32_t, std::string> tty_list_results;
    std::unordered_map<uint32_t, std::string> net_results;
    std::unordered_map<uint32_t, std::string> scan_results;
    struct NmapParts {
        uint16_t total = 0;
        uint16_t got = 0;
        std::string data;
    };
    std::unordered_map<uint32_t, NmapParts> nmap_parts;
    std::unordered_map<uint32_t, std::string> nmap_results;
    uint32_t net_seq = 0;
    uint32_t scan_seq = 0;
    uint32_t nmap_seq = 0;
    std::unordered_map<uint32_t, std::string> proc_results;
    uint32_t proc_seq = 0;
    std::unordered_map<uint32_t, std::string> power_results;
    uint32_t power_seq = 0;
    // 分块结果（诊断包 / 目录树）：meta 是 INFO 帧的 json，body 是原始字节
    struct ChunkAcc {
        std::string meta;
        std::string body;
    };
    std::unordered_map<uint32_t, ChunkAcc> diag_acc;      // 分块接收中
    std::unordered_map<uint32_t, ChunkAcc> diag_results;  // 已收完，等管理台取走
    uint32_t diag_seq = 0;
    std::unordered_map<uint32_t, ChunkAcc> storage_acc;
    std::unordered_map<uint32_t, ChunkAcc> storage_results;
    uint32_t storage_seq = 0;
    std::unordered_map<uint32_t, ChunkAcc> exec_acc;
    std::unordered_map<uint32_t, ChunkAcc> exec_results;
    uint32_t exec_seq = 0;
    std::unordered_map<std::string, uint64_t> warm_sent_ms; // devid -> 上次下发预热的时间
    struct NetCache { std::string json; uint64_t ts = 0; };
    std::unordered_map<std::string, NetCache> net_cache;
    std::unordered_map<uint32_t, std::string> metric_data_results;
    std::unordered_map<std::string, std::string> metric_status;
    uint32_t metric_query_seq = 0;
    uint32_t tty_list_seq = 0;
    int         allow_all = 0;   // --allow-all 测试开关：跳过分组鉴权
    int         require_mtls = 0;
    GroupAcl                  acl_;   // 管理台分组授权（relay 线程只读）
    std::unordered_map<std::string, TokenPolicy> token_cache;  // sha256 hex -> policy
    std::unordered_map<std::string, int> account_active;       // username -> 1/0
    std::unordered_map<long long, TokenUsage>    token_usage;  // token id -> usage
    std::map<long long, TenantLimit>             tenant_limit; // 租户套餐（随策略下发）
    std::map<long long, TenantUsage>             tenant_usage; // 租户当月流量与并发
    long long                                    tenant_period_start = 0; // 当月起点（本地月，随 tick 滚动）
    // 待管理面取走的用量事件（JSON 行）与设备在线时长累加（relay 线程）
    std::vector<std::string> usage_pending;
    struct OnlineAcc { std::string day; long long ms = 0; };
    std::unordered_map<std::string, OnlineAcc> usage_online;
    uint64_t usage_dropped = 0;      // 队列满丢弃的事件数（管理面长期不可用时）
    std::set<long long> pending_token_cuts;       // 流量到顶待断开（帧处理内不能直接 close）
    std::set<long long> pending_tenant_cuts;      // 租户流量到顶，待断开其全部令牌
    PendingOpen* pending = nullptr;   // 等待 A 侧 agent 上线的 OPEN_SHELL
    // relay 下发的地址列表（只在 relay 线程读写）
    RelayList   relay_list_;
    hio_t*      listenio = nullptr;
    int         draining = 0;
    uint64_t    drain_deadline = 0;
    uint32_t    drain_timeout_ms = 10000;
    uint32_t    stream_idle_timeout_ms = 1800000;  // 流空闲回收（0 = 关闭）

private:
    bool         groupAclDevice(const char* user, long long token_id, const char* devid);
    bool         groupAclCheck(const char* user, long long token_id, const char* devid, uint16_t port,
                               int is_shell, const char* tty_path, int tty_write, int is_fs, int fs_rw,
                               int is_svc);
    RelayConn*   findClientByUser(const char* user);
    void         addPending(RelayConn* a, uint32_t a_sid, const char* devid, uint16_t port, uint16_t flags);
    void         completePending(const char* devid);
    void         sweepPending();
    void         sweepStreams();          // 回收长时间无数据的已建流
    void         sweepIdleAgents();       // 回收长时间没有帧的 agent 控制连接
    void         dropPendingFor(RelayConn* a);
    RelayConn*   findAgent(const char* devid);
    DeviceState  snapshotOf(RelayConn* c);
    ClientState  snapshotClient(RelayConn* c);
    StreamState  snapshotStream(RelayConn* a, RelayStream* s);
    RelayStream* findStreamByA(RelayConn* a, uint32_t sid, RelayStream** prev);
    RelayStream* findStreamByC(RelayConn* c, uint32_t sid, RelayStream** prev);
    void         streamRemove(RelayStream* s);
    void         sendErr(hio_t* io, uint8_t type, uint32_t sid, uint16_t code, const char* msg);
    void         forward(RelayConn* to, uint8_t type, uint32_t sid, const uint8_t* payload, uint16_t len, uint16_t flags = 0);
    int          checkPeerSan(RelayConn* c, const char* claimed, const char* what, const char* id_name);
    void         registryRemove(RelayConn* c);
    void         connCloseAllStreams(RelayConn* c, uint16_t code);
public:
    // ---- 设备控制与查询（控制面调用）----
    // 管理台通过 callRelay 在本对象的线程里调用这些方法：它们会直接改连接表、
    // 写 caps 缓存、给设备发帧。不要在其他线程直接调用。
    bool         kickStream(uint32_t a_sid);          // 双侧 RESET + 回收映射
    bool         kickAgent(const char* devid);        // 强制下线（agent 会退避重连）
    // 撤权联动：关闭接入账号的活跃会话（含控制连接）。
    // token_id>0 时只关该令牌建立的连接；返回关闭的连接数。
    int          kickClientSessions(const std::vector<std::string>& users, long long token_id,
                                    const char* reason);
    bool         isRevoked(const std::string& san) const;
    bool         revokeSan(const std::string& san);   // 写黑名单 + 踢在线连接
    void         loadRevoked();                       // 启动时读 revoked.txt
    bool         sendSysinfoReq(const char* devid, int mode = 0);   // 要求 agent 立即上报
    bool         sendRelayList(RelayConn* c);                       // 给单条 agent 连接下发
    std::string  sysinfoOf(const char* devid, uint64_t* ts);
    std::string  sysinfoLastOf(const char* devid, bool* full, uint64_t* ts);
    bool         sendConfig(const char* devid, uint32_t sid, const std::string& json);
    std::string  configAck(const char* devid, uint32_t sid, uint64_t* ts);
    bool         startFilePush(const char* devid, const char* path, const char* dir,
                               const char* name, uint64_t size, const std::string& sha,
                               std::string& err, uint32_t& tid);
    std::string  pushProgress(uint32_t tid);
    bool         cancelFilePush(uint32_t tid);
    bool         startOtaApply(const char* devid, const char* path, const std::string& version,
                               uint64_t size, const std::string& sha, std::string& err, uint32_t& tid);
    std::string  otaApplyProgress(uint32_t tid);
    bool         cancelOtaApply(uint32_t tid);
    std::string  agentVersion(const char* devid);
    std::string  agentArch(const char* devid);
    std::vector<int> agentPorts(const char* devid); // 允许转发的端口，未知时为空
    std::string  agentLocalWeb(const char* devid);
    int          agentOtaCap(const char* devid);   // -1 未知 0 不支持 1 支持
    int          agentNetCap(const char* devid);   // -1 未知 0 不支持 1 支持
    int          agentProcCap(const char* devid);  // -1 未知 0 不支持 1 支持
    int          agentExecCap(const char* devid);  // -1 未知 0 不支持 1 支持
    int          agentScanCap(const char* devid);  // -1 未知 0 不支持 1 支持
    int          agentNmapCap(const char* devid);
    std::string  agentNmapVersion(const char* devid);
    bool         startExec(const char* devid, const std::string& json, uint32_t& rid, std::string& err);
    // 取走执行结果；meta 是 EXEC_END 的 json，body 是带流标记的输出块。
    bool         takeExecResult(uint32_t rid, std::string& meta, std::string& body);
    bool         startPowerAction(const char* devid, const std::string& json, uint32_t& rid, std::string& err);
    std::string  takePowerResult(uint32_t rid);
    bool         startDiag(const char* devid, const std::string& json, uint32_t& rid, std::string& err);
    // 取走诊断包；meta 是 DIAG_INFO 的 json，body 是 tar.gz 内容。没有结果返回 false。
    bool         takeDiag(uint32_t rid, std::string& meta, std::string& body);
    bool         startStorageQuery(const char* devid, const std::string& json, uint32_t& rid,
                                   std::string& err);
    // 取走目录树；meta 是 STORAGE_INFO 的 json，body 是 nodes 数组 JSON。
    bool         takeStorageResult(uint32_t rid, std::string& meta, std::string& body);
    uint64_t     agentBootMs(const char* devid);   // 系统开机时间（epoch ms），0 未知
    bool         startFileCheck(const char* devid, const char* dir, const char* name,
                                uint32_t& cid, std::string& err);
    std::string  takeCheckResult(uint32_t cid);
    bool         startTtyList(const char* devid, uint32_t& rid, std::string& err);
    std::string  takeTtyListResult(uint32_t rid);
    bool         startNetQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err);
    std::string  takeNetResult(uint32_t rid);
    // 让设备扫它所在子网（私网/单端口），结果里已经有 items
    bool         startScanQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err);
    std::string  takeScanResult(uint32_t rid);
    // 场景化 nmap：结果按 24KB 分块回传，这里拼好后再交给管理端
    bool         startNmapQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err);
    std::string  takeNmapResult(uint32_t rid);
    bool         netCacheGet(const std::string& key, uint64_t max_age_ms, std::string& out, uint64_t& ts);
    void         netCachePut(const std::string& key, const std::string& json);
    bool         startProcQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err);
    std::string  takeProcResult(uint32_t rid);
    // 详情页打开期间让 agent 每 30s 预采样（同一设备 15s 内只下发一次）
    void         warmDevice(const char* devid, uint32_t ttl_ms = 120000);
    bool         pushTtyCfg(const char* devid, const std::string& json);
    bool         pushMetricCfg(const char* devid, const std::string& json);
    bool         startMetricQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err);
    std::string  takeMetricData(uint32_t rid);
    std::string  takeMetricStatus(const std::string& devid);
    bool         hasAgent(const char* devid);
    bool         agentOnline(const char* devid) { return findAgent(devid) != nullptr; }
    std::string  fileDirOf(const char* devid);   // 设备文件仓库的根目录（分发用）
    // 证书台账目录（由管理面配置注入）与中继下发列表的只读视图
    void         setCertDir(const std::string& dir) { cert_dir = dir; }
    std::string  certDir() const { return cert_dir; }
    std::string  relayListJson() const { return relay_list_.payload(); }
    uint32_t     relayListRev() const { return relay_list_.rev(); }

private:
    void         onFileAck(RelayConn* c, const rtnp::Frame* f);
    void         onOtaAck(RelayConn* c, const rtnp::Frame* f);    void         onHsTimeout(RelayConn* c);
    void         handleFrame(RelayConn* c, rtnp::Frame* f);
    void         handleAuthFrame(RelayConn* c, rtnp::Frame* f);
    void         handleClientOpen(RelayConn* c, rtnp::Frame* f);
    void         handleClientStream(RelayConn* c, rtnp::Frame* f);
    void         handleAgentStream(RelayConn* c, rtnp::Frame* f);
    void         onRead(RelayConn* c, void* buf, int readbytes);
    void         onClose(RelayConn* c);
    void         onAccept(hio_t* io);
    void         onStats();
    void         onDrain(htimer_t* timer);

public:
    // 停机请求（信号处理与「系统 → 关机」共用）；可在管理台线程调用
    void         onShutdown(int signo);

private:
    void         tokenSweep();
    const TokenPolicy* tokenById(long long id) const;
    TokenPolicy* tokenById(long long id);
    void         tokenAddBytes(RelayConn* c, uint32_t n);
    bool         tokenRateAllow(RelayConn* c, uint32_t* retry_after_ms);
    void         tokenDropConnections(long long token_id, uint16_t code, const char* msg);
    void         tokenApplyCuts();
    void         pushEvent(const char* type, const std::string& extra_json);
    void         metricsTick();                  // 30s：给到点的在线设备要一次 sysinfo
    void         sampleMetrics(const char* devid);   // sysinfo 更新后按 60s 节流落一条
    int          tenantSessions(long long tenant_id) const;
    void         tokenSessionAdd(RelayConn* c);
    void         tokenSessionRemove(RelayConn* c);
    // 用量（relay 线程）：流关闭记一次会话，设备断开冲掉剩余在线时长
    void         usagePushRaw(const char* subject_type, const std::string& subject_id,
                              const char* metric, long long qty, const std::string& meta,
                              const std::string& day, long long tenant_id);
    // 带宽整形：tokenConn 带令牌（取限额），src 是被暂停读取的那一侧连接
    void         rateCheck(RelayConn* tokenConn, RelayConn* src, uint32_t n);
    void         rateSweep();
    void         usageFlushTokenBytes(long long token_id, bool force);
    void         usageOnStreamClose(RelayStream* s);
    void         usageOnAgentClose(RelayConn* c);
    void         usageFlushOnline(const std::string& devid, bool erase);
    std::string  usageLocalDay(long long ts_ms) const;

    // libhv C 回调的薄封装
    static void readCb(hio_t* io, void* buf, int n);
    static void closeCb(hio_t* io);
    static void acceptCb(hio_t* io);
    static void hsTimeoutCb(htimer_t* t);
    static void statsCb(htimer_t* t);
    static void tokenCb(htimer_t* t);
    static void tokenCutCb(htimer_t* t);
    static void drainCb(htimer_t* t);
    static void shutdownCb(hsignal_t* sig);
};
