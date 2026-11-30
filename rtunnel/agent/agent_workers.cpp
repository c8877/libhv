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

void AgentApp::nmapStart() {
    std::lock_guard<std::mutex> lk(nmap_start_mu_);
    if (nmap_stop_.load() || nmap_thread_.joinable()) return;
    nmap_thread_ = std::thread([this]() {
        agentThreadName("rtagent-nmap");
        nmapLoop();
    });
}

void AgentApp::nmapStop() {
    std::lock_guard<std::mutex> lk(nmap_start_mu_);
    nmap_stop_.store(true);
    {
        std::lock_guard<std::mutex> qlk(nmap_mu_);
        nmap_q_.clear();
    }
    nmap_cv_.notify_all();
    if (nmap_thread_.joinable()) nmap_thread_.join();
}

void AgentApp::nmapLoop() {
    for (;;) {
        std::function<void()> fn;
        {
            std::unique_lock<std::mutex> lk(nmap_mu_);
            nmap_cv_.wait(lk, [this]() { return nmap_stop_.load() || !nmap_q_.empty(); });
            if (nmap_stop_.load()) return;
            fn = std::move(nmap_q_.front());
            nmap_q_.pop_front();
        }
        fn();
    }
}

bool AgentApp::nmapSubmit(std::function<void()> fn) {
    nmapStart();
    {
        std::lock_guard<std::mutex> lk(nmap_mu_);
        if (nmap_stop_.load() || nmap_q_.size() >= kNmapMaxQueue) return false;
        nmap_q_.push_back(std::move(fn));
    }
    nmap_cv_.notify_one();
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

#ifdef RTUNNEL_AGENT_WEB
// 同步入口给本地 HTTP 用：任务仍在查询线程执行，调用线程只等结果，
// 这样 /api/v1/procs 与 relay 的 PROC_REQ 共用同一个并发上限。
std::string AgentApp::querySync(const std::function<std::string()>& fn) {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    std::string out;
    if (!querySubmit([&]() {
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
    cv.wait(lk, [&]() { return done || query_stop_.load(); });
    return out;
}
#endif

// ---------------------------------------------------------------- 阻塞任务 worker
// 服务管理（systemctl/journalctl）和目录扫描（整盘遍历）都会阻塞数秒，
// 放事件循环会卡住隧道心跳，各开一个线程又浪费。这里统一成一个线程：
// 服务请求走 high 队列优先执行，存储扫描走 low 队列，单核上串行跑即可。
// 按需启动：没人用这些功能时线程不存在；用过后保留，空闲时睡在条件变量。
void AgentApp::workerStart() {
    std::lock_guard<std::mutex> lk(worker_start_mu_);
    if (worker_stop_.load() || worker_thread_.joinable()) return;
    storage_cancel_.store(false);
    worker_thread_ = std::thread([this]() {
        agentThreadName("rtagent-work");
        workerLoop();
    });
}

void AgentApp::workerStop() {
    std::lock_guard<std::mutex> lk(worker_start_mu_);
    worker_stop_.store(true);
    storage_cancel_.store(true);
    {
        std::lock_guard<std::mutex> qlk(worker_mu_);
        worker_hi_.clear();
        worker_lo_.clear();
    }
    worker_cv_.notify_all();
    if (worker_thread_.joinable()) worker_thread_.join();
}

void AgentApp::workerLoop() {
    for (;;) {
        std::function<void()> fn;
        {
            std::unique_lock<std::mutex> lk(worker_mu_);
            worker_cv_.wait(lk, [this]() {
                return worker_stop_.load() || !worker_hi_.empty() || !worker_lo_.empty();
            });
            if (worker_stop_.load()) return;
            if (!worker_hi_.empty()) {
                fn = std::move(worker_hi_.front());
                worker_hi_.pop_front();
            }
            else {
                fn = std::move(worker_lo_.front());
                worker_lo_.pop_front();
            }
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
    worker_cv_.notify_one();
    return true;
}
