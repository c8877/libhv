// TaskGroup：一次性后台作业的登记与收尾（见 admin_runtime.hpp 的约定）。
#include "core/admin_runtime.hpp"

#include "common/logging.hpp"

#include <algorithm>
#include <deque>

TaskGroup::~TaskGroup() {
    join(0);   // 兜底：析构时不再等，仍在跑的线程已 detach
}

bool TaskGroup::spawn(std::function<void()> fn) {
    if (fn == nullptr) return false;
    if (stop_ != nullptr && stop_->stopped()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    if (stopping_) return false;
    if ((int)queue_.size() >= kMaxQueued) return false;
    if (workers_.empty()) {
        for (int i = 0; i < kMaxRunning; ++i)
            workers_.emplace_back([this]() { workerLoop(); });
    }
    queue_.push_back(std::move(fn));
    cv_.notify_one();
    return true;
}

int TaskGroup::queued() const {
    std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(mu_));
    return (int)queue_.size();
}

void TaskGroup::workerLoop() {
    for (;;) {
        std::function<void()> fn;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this]() { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                if (stopping_) return;
                continue;
            }
            fn = std::move(queue_.front());
            queue_.pop_front();
            running_.fetch_add(1);
        }
        try {
            fn();
        } catch (...) {
            logf_e_("[admin] 后台作业抛异常");
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            running_.fetch_sub(1);
        }
        done_cv_.notify_all();
    }
}

void TaskGroup::join(int timeout_ms) {
    std::unique_lock<std::mutex> lk(mu_);
    if (joined_) return;
    // 不再接受新作业，等已排队/在跑的作业收尾
    stopping_ = true;
    cv_.notify_all();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    auto idle = [this]() { return queue_.empty() && running_.load() == 0; };
    if (timeout_ms <= 0) {
        done_cv_.wait_for(lk, std::chrono::milliseconds(50), idle);
    } else {
        if (!done_cv_.wait_until(lk, deadline, idle)) {
            logf_("[admin] 后台作业未在 %d ms 内结束，转为 detach 退出", timeout_ms);
        }
    }
    // 释放 worker：超时情况下直接 detach，避免 stop() 卡死
    bool timed_out = !idle();
    auto ws = std::move(workers_);
    workers_.clear();
    lk.unlock();
    for (auto& t : ws) {
        if (!t.joinable()) continue;
        if (timed_out) t.detach();
        else t.join();
    }
    lk.lock();
    joined_ = true;
}
