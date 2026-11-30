// 任务内核：状态词表、退避策略、取消集合。
//
// 分发（file/ota）、中继列表下发（relay）逐设备行已经共用 distribution_tasks 与同一个 tick，
// 但它们各写各的状态判断、退避算式和取消机制。这里先把这三样收敛成一份，
// 调度器本身（engine）与表结构在后续阶段再统一，见 docs/design/tasks.md。
#pragma once

#include <mutex>
#include <set>
#include <string>

// 终态：进入后不再自动推进，只能人工重试/取消
bool taskStatusIsTerminal(const std::string& status);

// 一次重试策略。各 kind 的间隔不同（分发 30/60/120s，中继下发 5/15/30s），
// 所以不要写成全局常量，由调用方按 kind 各持一份。
struct TaskRetryPolicy {
    long long delays_ms[4] = {30000, 60000, 120000, 120000};
    int       max_attempts = 3;

    TaskRetryPolicy() = default;
    // C++11 里带默认成员初始化的结构不是聚合，用构造函数显式传各档间隔
    TaskRetryPolicy(long long d1, long long d2, long long d3, long long d4, int maxa = 3)
        : delays_ms{d1, d2, d3, d4}, max_attempts(maxa) {}
};

// next_attempt 从 1 开始（第一次重试）；超出数组长度按最后一档
long long taskRetryDelayMs(const TaskRetryPolicy& p, int next_attempt);

// 取消标记：接口线程写，执行线程在读循环里查。进程内有效，按任务 id 记录。
// 分发/中继的取消落库状态，只有线程自驱动的作业（部署）需要这份内存标记。
class TaskCancelSet {
public:
    void add(long long id);
    void clear(long long id);
    bool contains(long long id) const;

private:
    mutable std::mutex  mu_;
    std::set<long long> ids_;
};
