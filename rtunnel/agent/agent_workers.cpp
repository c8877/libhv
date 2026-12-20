// 工作线程：按需查询（进程/网络快照）、命令执行、nmap，以及共用的阻塞任务队列。
//
// 这些线程都按需启动、空闲时睡在条件变量上；拆出 agent_app.cpp 后，
// 线程生命周期和协议分发互不影响。
#include "agent_app.hpp"
#include "agent_util.hpp"

#include "common/logging.hpp"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// ---------------------------------------------------------------- 按需查询 worker
// 进程扫描（两次读 /proc）与网络快照（fork lsipc）都会阻塞，放在单个线程串行执行：
// 单核设备上不会出现多份扫描互相抢 CPU，线程数也固定为一个。
// 按需启动：没人查进程/网络时不占线程。query_stop_ 一旦置位就不再拉起，
// 避免退出阶段 HTTP 线程的迟到请求把 worker 又启动起来。
void AgentApp::queryStart() {
    std::lock_guard<std::mutex> lk(query_start_mu_);
    if (query_stop_.load() || query_thread_.joinable()) return;
    query_thread_ = std::thread([this]() {
        agentThreadName("rtagent-query");
        queryLoop();
    });
}

void AgentApp::queryStop() {
    std::lock_guard<std::mutex> lk(query_start_mu_);
    query_stop_.store(true);
    {
        std::lock_guard<std::mutex> qlk(query_mu_);
        query_q_.clear();
    }
    query_cv_.notify_all();
    if (query_thread_.joinable()) query_thread_.join();
}

void AgentApp::queryLoop() {
    for (;;) {
        std::function<void()> fn;
        {
            std::unique_lock<std::mutex> lk(query_mu_);
            query_cv_.wait(lk, [this]() { return query_stop_.load() || !query_q_.empty(); });
            if (query_stop_.load()) return;
            fn = std::move(query_q_.front());
            query_q_.pop_front();
        }
        fn();
    }
}

// ---------------------------------------------------------------- 插件/运维慢操作 worker
void AgentApp::pluginStart() {
    std::lock_guard<std::mutex> lk(plugin_start_mu_);
    if (plugin_stop_.load() || plugin_threads_[0].joinable()) return;
    for (int i = 0; i < kPluginWorkers; ++i) {
        plugin_threads_[i] = std::thread([this, i]() {
            char tname[16];
            snprintf(tname, sizeof(tname), "rtagent-plug%d", i);
            agentThreadName(tname);
            pluginLoop();
        });
    }
}

void AgentApp::pluginStop() {
    std::lock_guard<std::mutex> lk(plugin_start_mu_);
    plugin_stop_.store(true);
    {
        std::lock_guard<std::mutex> qlk(plugin_mu_);
        plugin_q_.clear();
    }
    plugin_cv_.notify_all();
    for (int i = 0; i < kPluginWorkers; ++i)
        if (plugin_threads_[i].joinable()) plugin_threads_[i].join();
}

void AgentApp::pluginLoop() {
    for (;;) {
        std::function<void()> fn;
        {
            std::unique_lock<std::mutex> lk(plugin_mu_);
            plugin_cv_.wait(lk, [this]() { return plugin_stop_.load() || !plugin_q_.empty(); });
            if (plugin_stop_.load()) return;
            fn = std::move(plugin_q_.front());
            plugin_q_.pop_front();
        }
        fn();
    }
}

bool AgentApp::pluginSubmit(std::function<void()> fn) {
    pluginStart();
    {
        std::lock_guard<std::mutex> lk(plugin_mu_);
        if (plugin_stop_.load() || plugin_q_.size() >= kPluginMaxQueue) return false;
        plugin_q_.push_back(std::move(fn));
    }
    plugin_cv_.notify_one();
    return true;
}

void AgentApp::execStart() {
    std::lock_guard<std::mutex> lk(exec_start_mu_);
    if (exec_stop_.load() || exec_thread_.joinable()) return;
    exec_thread_ = std::thread([this]() {
        agentThreadName("rtagent-exec");
        execLoop();
    });
}

void AgentApp::execStop() {
    std::lock_guard<std::mutex> lk(exec_start_mu_);
    exec_stop_.store(true);
    {
        std::lock_guard<std::mutex> qlk(exec_mu_);
        exec_q_.clear();
    }
    exec_cv_.notify_all();
    if (exec_thread_.joinable()) exec_thread_.join();
}

void AgentApp::execLoop() {
    for (;;) {
        std::function<void()> fn;
        {
            std::unique_lock<std::mutex> lk(exec_mu_);
            exec_cv_.wait(lk, [this]() { return exec_stop_.load() || !exec_q_.empty(); });
            if (exec_stop_.load()) return;
            fn = std::move(exec_q_.front());
            exec_q_.pop_front();
        }
        fn();
    }
}

bool AgentApp::execSubmit(std::function<void()> fn) {
    execStart();
    {
        std::lock_guard<std::mutex> lk(exec_mu_);
        if (exec_stop_.load() || exec_q_.size() >= kExecMaxQueue) return false;
        exec_q_.push_back(std::move(fn));
    }
    exec_cv_.notify_one();
    return true;
}

bool AgentApp::querySubmit(std::function<void()> fn) {
    queryStart();
    {
        std::lock_guard<std::mutex> lk(query_mu_);
        if (query_stop_.load() || query_q_.size() >= kQueryMaxQueue) return false;
        query_q_.push_back(std::move(fn));
    }
    query_cv_.notify_one();
    return true;
}

std::string AgentApp::submitAndWait(const std::function<bool(std::function<void()>)>& submit,
                                    const std::atomic<bool>& stop,
                                    const std::function<std::string()>& fn) {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    std::string out;
    if (!submit([&]() {
            std::string r = fn();
            {
                std::lock_guard<std::mutex> lk(m);
                out.swap(r);
                done = true;
            }
            cv.notify_one();
        })) {
        return std::string();
    }
    std::unique_lock<std::mutex> lk(m);
    cv.wait(lk, [&]() { return done || stop.load(); });
    return out;
}

#ifdef RTUNNEL_AGENT_WEB
// 同步入口给本地 HTTP 用：任务仍在查询线程执行，调用线程只等结果，
// 这样 /api/v1/procs 与 relay 的 PROC_REQ 共用同一个并发上限。
std::string AgentApp::querySync(const std::function<std::string()>& fn) {
    return submitAndWait([this](std::function<void()> f) { return querySubmit(std::move(f)); },
                         query_stop_, fn);
}
#endif

// ---------------------------------------------------------------- 阻塞任务 worker
// 服务管理（systemctl show / journalctl）和目录扫描（整盘遍历）都会阻塞数秒。
// 高优先级与低优先级分成两组线程，各取各的队列：
//   hi × 2：服务列表 / 启停 / 日志。一次 show 在单核设备上 1–3s，
//           单线程时排序、翻页、下一个动作全排在它后面，体感就是「很慢」。
//   lo × 1：unit-file 清单（约 2.8s）与目录扫描。它们本来就不着急，
//           也不能把服务请求堵在后面。
// 按需启动：没人用这些功能时线程不存在；用过后保留，空闲时睡在条件变量。
void AgentApp::workerStart() {
    std::lock_guard<std::mutex> lk(worker_start_mu_);
    if (worker_stop_.load() || worker_hi_threads_[0].joinable()) return;
    for (int i = 0; i < kWorkerHiThreads; ++i) {
        worker_hi_threads_[i] = std::thread([this]() {
            agentThreadName("rtagent-work-hi");
            workerLoop(true);
        });
    }
    worker_lo_thread_ = std::thread([this]() {
        agentThreadName("rtagent-work-lo");
        workerLoop(false);
    });
}

void AgentApp::workerStop() {
    std::lock_guard<std::mutex> lk(worker_start_mu_);
    worker_stop_.store(true);
    {
        std::lock_guard<std::mutex> qlk(worker_mu_);
        worker_hi_.clear();
        worker_lo_.clear();
    }
    worker_cv_.notify_all();
    for (int i = 0; i < kWorkerHiThreads; ++i) {
        if (worker_hi_threads_[i].joinable()) worker_hi_threads_[i].join();
    }
    if (worker_lo_thread_.joinable()) worker_lo_thread_.join();
}

void AgentApp::workerLoop(bool high) {
    for (;;) {
        std::function<void()> fn;
        {
            std::unique_lock<std::mutex> lk(worker_mu_);
            worker_cv_.wait(lk, [this, high]() {
                return worker_stop_.load() || (high ? !worker_hi_.empty() : !worker_lo_.empty());
            });
            if (worker_stop_.load()) return;
            auto& q = high ? worker_hi_ : worker_lo_;
            if (q.empty()) continue;
            fn = std::move(q.front());
            q.pop_front();
        }
        fn();
    }
}

bool AgentApp::workerSubmit(std::function<void()> fn, bool high) {
    workerStart();
    {
        std::lock_guard<std::mutex> lk(worker_mu_);
        if (worker_stop_.load()) return false;
        auto& q = high ? worker_hi_ : worker_lo_;
        if (q.size() >= kWorkerMaxQueue) return false;
        q.push_back(std::move(fn));
    }
    // hi/lo 是两个不同的等待条件：notify_one 可能唤醒 lo 线程而 hi 任务留在队列里，
    // 表现为「界面点了没反应」。notify_all 只多几次唤醒，代价可以忽略。
    worker_cv_.notify_all();
    return true;
}
