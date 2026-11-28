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
#include <mutex>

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
