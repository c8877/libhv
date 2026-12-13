#pragma once
// 大分区目录统计的后台任务。
//
// 为什么要它：整盘遍历在 800G/百万文件的分区上要几十秒到几分钟，而 relay 的
// 请求最多等 30s、前端也只有一个 loading。原来的做法是「限时 20s 扫一小段」，
// 结果是数字偏低 + 一条「结果可能偏低」的警告，用户看到的还不如 du 准。
//
// 现在：请求只取「当前快照」立即返回，扫描在独立线程里继续，每 progress_ms
// 刷新一次快照；agent 通过 STORAGE_SNAP 定时把快照推给 relay，页面轮询 relay
// 拿进度。扫描完把结果写到 <state>/storage/*.json，重启后不必重扫。
//
// 同一时间只跑一个扫描（单核设备 + 机械盘/闪存都扛不住并发整盘遍历），
// 其它请求排队；没人再问的任务 2 分钟后自动取消。

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace rtstorage {

// 插件宿主注入的日志出口：插件不链接 libhv，拿不到 common/logging.hpp 的实现。
// level 与 RTLOG_* 一致（0=error 1=warn 2=info 3=debug）。
void setLogSink(void (*fn)(int level, const char* msg));

class Jobs {
public:
    struct Snapshot {
        std::string body;    // 快照 JSON（明文）
        std::string state;   // starting / queued / running / done / error
        long long ts_ms = 0;
        bool has = false;    // false 表示还没有任何快照（刚开始扫）
    };

    Jobs() = default;
    ~Jobs();
    Jobs(const Jobs&) = delete;
    Jobs& operator=(const Jobs&) = delete;

    // state_dir 为空时只用内存缓存（单元测试/无前缀场景）。
    void configure(const std::string& state_dir);

    // 取当前快照；没有就发起或续跑后台扫描。force=true 丢掉已有结果重扫。
    // push_now=true（relay 的 ensure 请求）时，把已有结果立刻再推一次：
    // relay 刚重启/agent 刚升级时它那边缓存是空的，不能只回「starting」死等。
    // 结果超过 5 分钟视为过期，下次请求自动重扫（页面仍先看到上一轮的数字）。
    // 返回 false 表示参数不合法或队列已满，err 带原因。
    bool acquire(const std::string& mount, const std::string& path, int depth, bool force,
                 bool push_now, Snapshot& out, std::string& err);

    // 取消正在跑或排队的扫描，回到「没扫过」：页面点「取消」时用。
    // 返回 false 表示没有这个任务或它已经结束（error 带原因）。
    bool cancel(const std::string& mount, const std::string& path, int depth, std::string& err);

    // 取一份待推送的快照（只在 loop 线程调用）。key 是 mount\npath\ndepth，
    // gen 每次重扫递增（relay 据此丢弃上一轮的半截分片），done 表示这是完整结果。
    // body 是明文 JSON：压缩与分片由核心负责，插件只提供数据
    // （插件 ABI 只传文本，二进制会破坏 JSON 编码）。
    bool takePush(std::string& key, uint32_t& gen, bool& done, std::string& body);

    void stop();

private:
    struct Entry;
    void ensureThread();
    void workerLoop();
    void runJob(const std::shared_ptr<Entry>& e);
    void pruneLocked();
    bool loadDisk(const std::shared_ptr<Entry>& e);
    void saveDisk(const std::shared_ptr<Entry>& e);
    std::string diskPath(const std::shared_ptr<Entry>& e, const char* ext);

    std::mutex mu_;
    std::condition_variable cv_;
    std::unordered_map<std::string, std::shared_ptr<Entry>> entries_;
    std::deque<std::shared_ptr<Entry>> queue_;
    std::thread th_;
    std::mutex start_mu_;
    bool stop_ = false;
    // relay 用 ensure 请求过才开推送（老 relay 不认识 STORAGE_SNAP）
    std::atomic<bool> push_on_{false};
    std::string state_dir_;
    static const size_t kMaxEntries = 8;    // 同时保留的快照数（含落盘）
};

} // namespace rtstorage
