#pragma once
// C：设备侧 agent。连 B、认证、执行 OPEN、把字节透传给本地端口。
//
// 用法：rtunnel-agent --server HOST --port 8443 --devid PILE-000123 --allow 22 [--verbose]
// 长连接（HELLO/AUTH/心跳/重连/收帧）由 common/TunnelLink 承担。

#include "common/tunnel_link.hpp"
#include "fs_service.hpp"
#include "svc_session.hpp"
#include "proc_service.hpp"
#include "storage_jobs.hpp"
#include "cpputil/json.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

class AgentApp;

namespace rtfs {
class Session;
}

struct LocalStream {
    AgentApp* app = nullptr;
    uint32_t sid = 0;
    uint64_t opened_ms = 0; // 会话建立时间，本地页「会话」卡片用
    int target_port = 0;     // 端口转发流的目标端口（本地页会话过滤用）
    hio_t* local = nullptr;
    int connected = 0;
    int local_eof = 0;
    int remote_closed = 0;
    int paused = 0;
    int want_shutdown = 0;
    uint32_t credit = 0;
    uint32_t unacked = 0;
    rtnp::Buffer pending;
    htimer_t* close_timer = nullptr; // 半关闭 60s 超时
    pid_t child_pid = -1;            // shell 子进程（is_shell 时）
    int is_shell = 0;                // OPEN_SHELL：pty 而非 TCP socket
    int is_fs = 0;                   // OPEN_FS：文件管理协议流
    rtfs::Session* fs_session = nullptr;
    int is_svc = 0;                  // OPEN_SVC：服务管理协议流
    rtvs::Session* svc_session = nullptr;
    std::string tty_path;    // TTY 流对应设备路径
    int tty_readonly = 0;    // 只读串口流：丢弃写方向
    int is_monitor = 0;      // 只读监听流
    uint32_t monitor_of = 0; // 监听目标 sid
    int freed = 0;           // 防重复释放（close 回调与超时/断链并发）
    LocalStream* next = nullptr;
};

// 一次 OTA 安装的临时状态由函数栈持有；.new 文件仅用于原子替换

class AgentApp : public TunnelLink {
public:
    AgentApp();
    int run(int argc, char** argv);

    char devid[128] = {0};
    int allow_ports[32] = {0};
    int nallow = 0;
    int allow_all = 0;
    int allow_shell = 0;                  // 允许 OPEN_SHELL（forkpty 起 shell，默认禁用）
    char allow_tty[512] = {0};            // 逗号分隔的串口白名单
    std::string allow_exec;               // 分号分隔的命令白名单模板（空=禁用 EXEC）
    int exec_timeout_ms = 30000;          // 单次执行上限
    int exec_max_bytes = 262144;          // stdout+stderr 合计上限
    int exec_active = 0;                  // 正在执行的命令数（loop 线程读写）
    std::string config_file = "/opt/data/etc/rtunnel-agent.json"; // --config-file 可覆盖
    bool config_loaded = false;                          // 本次启动是否成功读取配置文件
    // relay 下发的地址列表（落盘到配置文件的 relay_servers）：roll 版本用于对齐
    std::string relay_servers_spec;                      // 规范化的 "h:p,..."，空=未下发
    unsigned int relay_servers_rev = 0;
    std::vector<TunnelEndpoint> bootstrap_endpoints;     // 启动参数里的 --server，兜底用
    std::string file_dir = "/opt/data/files";
    double cpu_usage = 0;
    std::vector<double> cpu_cores;
    std::vector<unsigned long long> cpu_last_tot, cpu_last_idle;
    std::string args_line;               // 启动参数（展示/排障）
    std::vector<std::string> saved_argv; // 原样 argv，OTA 重启时 execv 使用
    int allow_ota = 0;                   // 允许 relay 通知安装 file_dir 里的新版本（默认关）
    int allow_reboot = 0;                // 允许 relay 触发重启（默认关，执行时校验 root 密码）
    int allow_poweroff = 0;              // 允许 relay 触发关机（默认关，执行时校验 root 密码）
    std::string self_path;               // /proc/self/exe
    int max_idle = 0;                    // 无会话空闲多少秒后退出（0=常驻，按需 agent 用）
    uint64_t last_active_ms = 0;
    int had_stream = 0; // 是否用过（用过后无会话快速退出）
    uint64_t idle_since_ms = 0;
    LocalStream* streams = nullptr;
    std::string web_listen; // --local-web 监听地址（空=不启用本地 Web）
    int web_enabled = 0;
    std::string file_root;  // --file-root（空则用 file_dir）
    int file_rw = 0;        // --file-rw
    int file_max_mb = 512;  // --file-max-mb
    int file_enabled = 1;   // 文件服务开关（可由 relay 配置关闭）
    std::string file_token; // --file-token
    int svc_rw = 0;         // --svc-rw：允许启停/屏蔽服务
    int svc_enabled = 1;    // --no-svc 关闭
    std::string svc_token;  // --svc-token
    // 设备指纹与设备连接令牌（dtk）：一键安装时由脚本落到
    // /opt/data/etc/rtunnel-agent.token，args 里只放 --dtk-file。
    std::string fingerprint_hash;    // 64 位十六进制，空=采集失败
    std::string fingerprint_json;    // AUTH 尾部上报的分量
    std::string fingerprint_source;  // machine-id+dmi+mac
    std::string dtk;                 // 只在内存里保留，不打印
    std::string dtk_file;            // --dtk-file

    rtfs::Service& fsService() { return fs_; }
    bool fsReady() const { return fs_.ready(); }
    rtvs::Service& svcService() { return svc_; }
    bool svcReady() const { return svc_.ready(); }

    // 设备详情快照：只在 loop 线程采集，HTTP 线程读缓存字符串
    nlohmann::json buildSysinfo();
    std::string webSnapshot();
#ifdef RTUNNEL_AGENT_WEB
    void refreshWebSnapshot();
#endif

    // 本地页与 relay 共用的同步查询；会阻塞（双采样 / fork lsipc），
    // 必须在工作线程调用，不能跑在 loop 上。
    std::string procsListJson(const nlohmann::json& req);
    std::string netSnapshotJson(const nlohmann::json& req);
    std::string metricPointsJson(const nlohmann::json& q);
    std::string storageTreeJson(const nlohmann::json& req);

#ifdef RTUNNEL_AGENT_WEB
    // 本地页打开期间续期进程/服务预热（与 relay 详情的 WARM_REQ 共用缓存）。
    // 可从 HTTP 工作线程调用，事件循环操作会投递回 loop。
    void requestWarm(uint64_t ttl_ms);
#endif

    // 按需查询统一在单个 worker 上串行执行：进程扫描、网络快照都会阻塞
    // （双采样、fork lsipc），串行可以把单核设备的 CPU 峰值压住。
    // 队列满时返回 false / 空串，调用方回 busy。
    bool querySubmit(std::function<void()> fn);
#ifdef RTUNNEL_AGENT_WEB
    std::string querySync(const std::function<std::string()>& fn);
#endif

    // 分区目录占用扫描独立成一个后台任务线程：整盘遍历要几十秒到几分钟，
    // 放查询队列会让同时打开的进程/网络页一起等。请求只取当前快照，扫不完不阻塞。
    bool storageSubmit(std::function<void()> fn);
    // 把「有新快照」的扫描结果推给 relay（loop 线程每秒调一次）
    void storagePushTick();
#ifdef RTUNNEL_AGENT_WEB
    std::string storageSync(const std::function<std::string()>& fn);

    // HTTP 线程在页面请求时调用：记录活跃时间，空闲后首个请求触发一次快照重建。
    void noteWebRequest();
#endif

protected:
    uint8_t role() const override { return rtnp::ROLE_AGENT; }
    const char* identity() const override { return devid; }
    const char* logTag() const override { return "agent"; }
    std::string authExtra() const override { return fingerprint_json; }
    void onFrame(rtnp::Frame* f) override;
    void onLinkDown() override;

private:
    std::mutex web_mu_;
    // 最近一次 sysinfo 快照：本地页定时刷新，lite 用全量 SYSINFO 帧更新，诊断包直接读
    std::string web_body_;
    std::atomic<uint64_t> web_snapshot_ms_{0};
#ifdef RTUNNEL_AGENT_WEB
    std::atomic<uint64_t> web_req_ms_{0}; // 最近一次页面请求
    std::atomic<int> web_kick_pending_{0};
    static void webKickCb(hevent_t* ev);
#endif

    // 按需查询 worker：单线程 + 有限队列
    void queryStart();
    void queryStop();
    void queryLoop();
    std::thread query_thread_;
    std::mutex query_start_mu_;   // 保护按需启动：本地页 HTTP 线程也会提交
    std::mutex query_mu_;
    std::condition_variable query_cv_;
    std::deque<std::function<void()>> query_q_;
    std::atomic<bool> query_stop_{false};
    static const size_t kQueryMaxQueue = 16;

    // 命令执行 worker：单独一条线程。exec 可能跑到超时（默认 30s），
    // 放进查询队列会把进程/网络/服务页一起卡住。
    void execStart();
    void execStop();
    void execLoop();
    bool execSubmit(std::function<void()> fn);
    std::thread exec_thread_;
    std::mutex exec_start_mu_;
    std::mutex exec_mu_;
    std::condition_variable exec_cv_;
    std::deque<std::function<void()>> exec_q_;
    std::atomic<bool> exec_stop_{false};
    static const size_t kExecMaxQueue = 4;

    // nmap worker：一次扫描可能跑几分钟，单独一条线程，
    // 不占用进程/网络/存储的查询线程，也不和 exec 互相排队。
    void nmapStart();
    void nmapStop();
    void nmapLoop();
    bool nmapSubmit(std::function<void()> fn);
    std::thread nmap_thread_;
    std::mutex nmap_start_mu_;
    std::mutex nmap_mu_;
    std::condition_variable nmap_cv_;
    std::deque<std::function<void()>> nmap_q_;
    std::atomic<bool> nmap_stop_{false};
    static const size_t kNmapMaxQueue = 2;

    // 阻塞 worker：服务操作（高优先级）与目录扫描（低优先级）共用一个线程。
    // 单核设备上 systemctl 与整盘遍历串行执行即可，没必要各占一个线程。
    // 按需启动，空闲时睡在条件变量，不是周期轮询。
    void workerStart();
    void workerStop();
    void workerLoop(bool high);
    bool workerSubmit(std::function<void()> fn, bool high);
    // 高优先级（服务列表/启停/日志）两条线程：一次 systemctl show 在单核设备上要 1–3s，
    // 只有一条时后面排队的请求全部要等，界面上就是「翻页/排序很慢」。
    // 低优先级（unit-file 清单、目录扫描）单独一条，避免把服务请求堵在后面。
    static const int kWorkerHiThreads = 2;
    std::thread worker_hi_threads_[kWorkerHiThreads];
    std::thread worker_lo_thread_;
    std::mutex worker_start_mu_;
    std::mutex worker_mu_;
    std::condition_variable worker_cv_;
    std::deque<std::function<void()>> worker_hi_;
    std::deque<std::function<void()>> worker_lo_;
    std::atomic<bool> worker_stop_{false};
    static const size_t kWorkerMaxQueue = 16;

    // 大分区目录统计：后台扫描线程 + 快照缓存 + 落盘（见 storage_jobs.hpp）。
    // 同一 (mount,path,depth) 只跑一个任务，扫完的结果写 <prefix>/state/storage。
    rtstorage::Jobs storage_jobs_;

    // sysinfo 里不随运行变化的字段只取一次：uname/device-tree/cpuinfo/证书
    struct SysinfoStatic {
        bool ready = false;
        std::string kernel, machine, board, cpu_model;
        int cpu_count = 0;
        std::string cert_subject, cert_issuer, cert_serial;
        long long cert_not_after = 0; // unix 秒；0 表示没有证书
    } sys_static_;
    void fillSysinfoStatic();
    void parseCert();
    // /dev 下的串口设备名变化很慢（插拔 USB 串口），30s 扫一次即可
    std::vector<std::string> tty_dev_paths_;
    uint64_t tty_dev_ms_ = 0;

    std::mutex net_mu_;
    nlohmann::json net_ipc_cache_;   // 最近一次 IPC 采集结果
    uint64_t net_ipc_ts_ = 0;
    // 设备详情页打开期间（WARM_REQ 续期）每 30s 预采样进程与服务，供后续请求直接命中
    std::mutex proc_cache_mu_;
    rtproc::Snapshot proc_cache_;
    std::atomic<uint64_t> warm_until_ms_{0};
    std::atomic<uint64_t> warm_next_ms_{0};
    std::atomic<int> warm_inflight_{0};
    bool warm_timer_started_ = false;
    uint64_t started_ms_ = 0; // loop 启动时刻（单调时钟，算 agent 运行时长）
    rtfs::Service fs_;
    rtvs::Service svc_;

    int portAllowed(int port);
    int webPort() const;   // 本地页监听端口（0 = 未开）
    LocalStream* streamFind(uint32_t sid);
    void streamFree(LocalStream* s);
    void onCloseTimeout(LocalStream* s);
    void armCloseTimer(LocalStream* s);
    void sendOpenFail(uint32_t sid, uint16_t code, const char* msg);
    void flushPending(LocalStream* s);
    void maybeGrantWindow(LocalStream* s);
    void maybeShutdownWrite(LocalStream* s);
    void onLocalWrite(LocalStream* s);
    void onLocalClose(LocalStream* s);
    void onLocalRead(LocalStream* s, void* buf, int readbytes);
    void onLocalConnect(LocalStream* s);
    void handleOpen(const rtnp::Frame* f);
    int openShellStream(LocalStream* s);
    void killShellChild(LocalStream* s);
    void sendSysinfo(int mode = 0);
    std::string sysinfo_sig;
    void onReady() override;
    void loadConfig();
    bool saveConfig();
    bool saveRelayList();   // 只写 relay_servers / relay_servers_rev
    int applyFileConfig(const std::string& root, int rw, int max_mb, int enabled, std::string& err);
    void handleConfigSet(const rtnp::Frame* f);
    void handleRelayList(const rtnp::Frame* f);
    void handleFileFrame(const rtnp::Frame* f);
    void handleOtaApply(const rtnp::Frame* f);
    void handleNetReq(const rtnp::Frame* f);
    void handleProcReq(const rtnp::Frame* f);
    void handleSysopReq(const rtnp::Frame* f);
    void handleWarmReq(const rtnp::Frame* f);
    void handlePowerReq(const rtnp::Frame* f);
    void handleDiagReq(const rtnp::Frame* f);
    void handleStorageReq(const rtnp::Frame* f);
    void handleExecReq(const rtnp::Frame* f);
    void handleScanReq(const rtnp::Frame* f);
    void handleNmapReq(const rtnp::Frame* f);
    static void powerTimerCb(htimer_t* t);
    // 校验本机 root 密码（/etc/shadow + crypt）。失败 err 给可展示的原因。
    bool verifyRootPassword(const std::string& password, std::string& err);
    int power_fail_ = 0;                    // 连续密码错误次数
    uint64_t power_lock_until_ms_ = 0;      // 连续失败后的冷却截止时间

    // 生成诊断包（tar.gz）并读入内存；在工作线程调用，err 非空表示失败。
    std::string buildDiagBundle(const nlohmann::json& req, std::string& name, std::string& sha,
                                std::string& err);
    void onWarmTick();
    void ensureWarmTimer();
    static void warmTickCb(htimer_t* t);
#ifdef RTUNNEL_AGENT_WEB
    static void warmKickCb(hevent_t* ev);
#endif
    static bool otaProbe(const std::string& path, const std::string& expect, std::string& out);
    bool hasOtaPending();
    void clearOtaPending();
    void scheduleAgentRestart(uint32_t sid, const std::string& installed);
    void restartAgentNow();
    std::string app_prefix_;            // /opt/rtunnel/agent（由 /proc/self/exe 推导）
    std::string ota_installed_path_;    // 本次安装后的可执行文件
    uint32_t ota_restart_sid_ = 0;      // 重启失败时补发 OTA_APPLY_ACK 用
    int ota_flush_ticks_ = 0;           // ACK 写完后等 flush 的计时
    bool ota_connected_ = false;        // 本次进程是否已通过 relay 认证
    struct TtyCfg {
        int enabled = 1;
        int baud = 115200;
        int data_bits = 8;
        char parity = 'N';
        int stop_bits = 1;
    };
    std::map<std::string, TtyCfg> tty_cfgs_;
    struct SeriesCfg {
        int enabled = 1;
        int interval = 5;
        int points = 720;
    };
    std::map<std::string, SeriesCfg> series_cfgs;
    std::mutex series_mu_; // loop 写 ring，本地页 HTTP 线程读
    std::map<std::string, std::deque<std::string>> series_rings;
    std::map<std::string, long long> series_last_ms;
    // 进程级采样（proc:<pid>:cpu / proc:<pid>:mem）的 CPU 增量状态
    struct ProcSampleState {
        unsigned long long ticks = 0;      // 上次 utime+stime
        long long ts_ms = 0;               // 上次采样时刻
        unsigned long long starttime = 0;  // 进程启动时间，用于识别 PID 复用
        std::string comm;
        bool valid = false;
    };
    std::map<std::string, ProcSampleState> proc_sample_state_;
    int series_revision = 0;
    void seriesTick();
    void sampleSeries(const std::string& name, const SeriesCfg& cfg);
    std::string sha256File(const std::string& path);
    void cleanupParts(const std::string& dir, time_t cutoff);

    // libhv C 回调的薄封装（对象经 hio_context / hevent_userdata 取回）
    static void localReadCb(hio_t* io, void* buf, int n);
    static void localWriteCb(hio_t* io, const void* buf, int len);
    static void localCloseCb(hio_t* io);
    static void localConnectCb(hio_t* io);
    static void closeTimeoutCb(htimer_t* t);
};
