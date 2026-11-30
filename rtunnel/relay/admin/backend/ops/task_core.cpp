// 任务内核实现（见 task_core.hpp）。
#include "ops/task_core.hpp"

bool taskStatusIsTerminal(const std::string& status) {
    // 两种拼写都算终态：分发用 canceled，中继批次历史数据里有 cancelled，迁移时再统一
    return status == "success" || status == "failed" || status == "timeout" ||
           status == "canceled" || status == "cancelled" || status == "conflict" ||
           status == "unsupported";
}

long long taskRetryDelayMs(const TaskRetryPolicy& p, int next_attempt) {
    if (next_attempt < 1) next_attempt = 1;
    const int last = (int)(sizeof(p.delays_ms) / sizeof(p.delays_ms[0])) - 1;
    if (next_attempt - 1 > last) next_attempt = last + 1;
    return p.delays_ms[next_attempt - 1];
}

void TaskCancelSet::add(long long id) {
    std::lock_guard<std::mutex> lk(mu_);
    ids_.insert(id);
}

void TaskCancelSet::clear(long long id) {
    std::lock_guard<std::mutex> lk(mu_);
    ids_.erase(id);
}

bool TaskCancelSet::contains(long long id) const {
    std::lock_guard<std::mutex> lk(mu_);
    return ids_.count(id) > 0;
}
