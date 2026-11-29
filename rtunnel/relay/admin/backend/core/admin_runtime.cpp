// TaskGroup：一次性后台作业的登记与收尾（见 admin_runtime.hpp 的约定）。
#include "core/admin_runtime.hpp"

#include "common/logging.hpp"

#include <algorithm>

TaskGroup::~TaskGroup() {
    join(0);   // 兜底：析构时不再等，仍在跑的线程已 detach
}

bool TaskGroup::spawn(std::function<void()> fn) {
    if (fn == nullptr) return false;
    if (stop_ != nullptr && stop_->stopped()) return false;

    std::lock_guard<std::mutex> lk(mu_);
    // 回收已经结束的线程句柄，避免长跑进程里越堆越多
    ths_.erase(std::remove_if(ths_.begin(), ths_.end(),
                              [](std::thread& t) { return !t.joinable(); }),
               ths_.end());
    running_.fetch_add(1);
    // 项目编译标准是 C++11，不能用初始化捕获（[fn = std::move(fn)]）；
    // 这里先接住再按值捕获，多一次 std::function 拷贝，代价可忽略。
    std::function<void()> task(std::move(fn));
    ths_.emplace_back([this, task]() {
        task();
        running_.fetch_sub(1);
    });
    return true;
}

void TaskGroup::join(int timeout_ms) {
    std::vector<std::thread> pending;
    {
        std::lock_guard<std::mutex> lk(mu_);
        pending.swap(ths_);
    }
    // 逐线程等待剩余预算；预算用尽后的线程只能 detach（进程正在退出）
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (auto& t : pending) {
        if (!t.joinable()) continue;
        if (timeout_ms <= 0) {
            t.detach();
            continue;
        }
        while (running_.load() > 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (running_.load() > 0 && std::chrono::steady_clock::now() >= deadline) {
            logf_("[admin] 后台作业未在 %d ms 内结束，转为 detach 退出", timeout_ms);
            t.detach();
            continue;
        }
        t.join();
    }
}
