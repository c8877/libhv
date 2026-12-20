#pragma once
// 管理台后台线程的停止信号。
//
// 告警、自愈剧本、分发调度这些长跑线程都需要「睡一会儿，但停机要立刻醒」。
// 之前这段逻辑和线程容器挤在 AdminServer 里（waitStop + worker_mu_ + worker_cv_），
// 线程体拿到的是整个 AdminServer，只是为了问一句「要停了吗」。
// 拆出来之后线程体只依赖 StopFlag，join/容器仍由 AdminServer 管。
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <deque>
#include <vector>

class StopFlag {
public:
    // 等待 ms 毫秒；期间收到 requestStop() 立即返回 true
    bool wait(int ms) {
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_for(lk, std::chrono::milliseconds(ms),
                            [this]() { return stopping_.load(); });
    }

    bool stopped() const { return stopping_.load(); }

    void requestStop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stopping_.store(true);
        }
        cv_.notify_all();
    }

    // 启动前复位（同一个对象可以被 start/stop 复用）
    void reset() { stopping_.store(false); }

private:
    std::atomic<bool>       stopping_{false};
    std::mutex              mu_;
    std::condition_variable cv_;
};

// 一次性的后台作业（等设备回帧、等模型回包、推包到设备…）。
//
// 和 AdminServer 的常驻 worker 不同，这些作业是「一个请求派生一个」的，随时可能
// 和停机撞上。约定：
//   * 只经 spawn() 提交：停机后提交会被拒绝，调用方拿到 false；
//   * join() 带超时：等不到就 detach，进程正在退出，作业持有的 AdminDeps 里有
//     shared_ptr 保活，不会出现悬垂指针；
//   * 作业内访问响应前先看 stop->stopped()，停机后不再回写已关闭的连接。
class TaskGroup {
public:
    explicit TaskGroup(StopFlag* stop = nullptr) : stop_(stop) {}
    ~TaskGroup();

    // 已请求停止或队列已满时返回 false（不再新建线程/排队）
    bool spawn(std::function<void()> fn);

    // 等待全部完成，最多等 timeout_ms；超时的线程转 detach 并记日志
    void join(int timeout_ms);

    int running() const { return running_.load(); }
    int queued() const;

    // 并发与排队上限：避免高并发管理请求（AI 对话、部署、设备查询）拉起大量线程。
    static const int kMaxRunning = 4;
    static const int kMaxQueued = 64;

private:
    void workerLoop();
    StopFlag*                stop_;
    std::mutex               mu_;
    std::condition_variable  cv_;
    std::condition_variable  done_cv_;
    std::vector<std::thread> workers_;
    std::deque<std::function<void()>> queue_;
    std::atomic<int>         running_{0};
    bool                     stopping_ = false;
    bool                     joined_ = false;
};
