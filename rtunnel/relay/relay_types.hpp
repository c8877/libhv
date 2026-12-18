#pragma once
// 数据面与管理面之间的只读数据类型。
//
// 这些结构是「快照」：管理面通过 callRelay 在 relay 线程里拷一份出来，
// 之后随便用，不再持有连接指针。所以它们不带任何数据面内部类型
// （hio_t / RelayConn / RelayStream），只依赖 STL —— 管理面 include 这个头
// 不会把整个数据面拖进来。

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// 设备状态快照（纯数据，不含 JSON）：数据面唯一的「读设备状态」出口。
// 管理面通过 deviceBriefs()/deviceStatesFor()/deviceState() 取走副本，不再自己遍历连接表与
// caps 表，新增一个能力位只改这里 + 控制面的一处序列化。
// 设备最近一次上报的 CPU/内存摘要（来自 SYSINFO 帧）：列表页直接读它，
// 不需要为每一行解析完整 sysinfo JSON。cpu_usage < 0 表示还没采到。
struct DeviceMetrics {
    std::string devid;
    double      cpu_usage = -1;
    uint64_t    mem_total_kb = 0;
    uint64_t    mem_available_kb = 0;
    uint64_t    ts = 0;            // 采样入库时间（relay 时钟，ms）
};

struct DeviceState {
    std::string devid;
    std::string version;
    std::string arch;
    std::string local_web;
    std::string remote_addr;
    std::vector<int> ports;
    int         caps_shell = -1;   // -1 未知 0 不支持 1 支持
    int         caps_ota = -1;
    int         caps_net = -1;
    int         caps_proc = -1;
    int         caps_sysop = -1;
    uint64_t    boot_ms = 0;
    uint64_t    connected_at_ms = 0;
    uint64_t    last_seen_ms = 0;
    uint64_t    bytes_in = 0;
    uint64_t    bytes_out = 0;
    int         streams = 0;
    int         peer_proto = 0;    // 对端协议版本（排障用）
    double      cpu_usage = -1;    // 无采样时为 -1
    uint64_t    mem_total_kb = 0;
    uint64_t    mem_available_kb = 0;
    uint64_t    metrics_ts = 0;
};

// 设备简报：列表、告警、总览这类「每台都要看」的场景只需要少数字段。
// 完整 DeviceState 还要拼 arch / ports / local_web / nmap 版本等，
// 10 万在线时构造一次要几十毫秒，这段时间 relay 线程不转发任何帧。
// 需要详情的（列表当前页、详情页）再用 deviceStatesFor 按 devid 单独取。
struct DeviceBrief {
    std::string devid;
    std::string version;
    std::string remote_addr;
    uint64_t    last_seen_ms = 0;
    uint64_t    bytes_in = 0;
    uint64_t    bytes_out = 0;
    int         streams = 0;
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

// agent 主动推来的目录树快照。大分区整盘遍历要几分钟，扫描期间每 1.2 秒推一份
// 「截至目前」的结果，扫完再推一份 done=1；relay 按设备缓存，页面读缓存不等设备。
struct StorageSnap {
    std::string devid;
    std::string key;      // mount + "\n" + path + "\n" + depth
    std::string body;     // '\1'+gzip(JSON) 或 '\0'+JSON（与 STORAGE_DATA 的约定一致）
    bool        done = false;
    uint32_t    gen = 0;  // 重扫代数：管理面据此丢弃上一轮的半截结果
    uint64_t    ts_ms = 0;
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

// 每设备缓存的条目数：容量评估与 /metrics 观测用。
// sysinfo_live 只对在线连接有意义（增量合并、实时详情），设备下线即清；
// sysinfo_last 是「离线设备的最后一次快照」，有上限，不会随历史上线设备无限增长。
struct RelayCacheStats {
    size_t sysinfo_live = 0;
    size_t sysinfo_last = 0;
    size_t caps_devices = 0;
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
