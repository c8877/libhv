// 任务内核实现（见 task_core.hpp）。
#include "ops/task_core.hpp"

#include "core/admin_server.hpp"

#include "cpputil/json.hpp"

#include <string>

bool taskStatusIsTerminal(const std::string& status) {
    // 统一拼写 canceled（历史行在启动迁移里已改写）
    return status == "success" || status == "failed" || status == "timeout" ||
           status == "canceled" || status == "conflict" || status == "unsupported";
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

// 失败收尾：分发、OTA、中继下发共用同一套判定。
// 顺序与原来的 distTick/finishRetry 完全一致：先看超时，再看还有没有重试余量，
// 余量够且下一次退避还在截止时间之内就排重试，否则直接失败。
bool AdminServer::taskFail(long long id, const std::string& kind, const std::string& target,
                           int attempt, int max_attempts, long long deadline_ms,
                           const std::string& err, long long sent, const TaskRetryPolicy& policy,
                           bool timeout, bool retryable, long long now) {
    const int nr = attempt + 1;
    const char* final_status = nullptr;
    if (timeout || (deadline_ms > 0 && now >= deadline_ms)) {
        core_->db.distUpdate(id, "timeout", err, sent, 0, now, 0, attempt);
        final_status = "timeout";
    } else if (!retryable) {
        // 版本不支持、快照缺失这类错误重试也没用，直接失败
        core_->db.distUpdate(id, "failed", err, sent, 0, now, 0, attempt);
        final_status = "failed";
    } else {
        long long backoff = taskRetryDelayMs(policy, nr);
        bool fits = deadline_ms <= 0 || now + backoff < deadline_ms;
        if (nr <= max_attempts && fits) {
            core_->db.distUpdate(id, "queued", err, sent, 0, 0, now + backoff, nr);
            return false;
        }
        core_->db.distUpdate(id, "failed", err, sent, 0, now, 0, nr);
        final_status = "failed";
    }

    notifyTaskFailedIn(deps(), id, target, final_status, err, kind);
    nlohmann::json ev;
    ev["task_id"] = id;
    ev["devid"] = target;
    ev["kind"] = kind;
    ev["status"] = final_status;
    if (!err.empty()) ev["error"] = err;
    emitEvent("task.failed", ev.dump());
    return true;
}

void AdminServer::taskFinishOk(long long id, const std::string& kind, const std::string& target,
                               int attempt, long long sent, long long now,
                               const std::string& version) {
    core_->db.distUpdate(id, "success", "", sent, 0, now, 0, attempt);
    nlohmann::json ev;
    ev["task_id"] = id;
    ev["devid"] = target;
    ev["kind"] = kind;
    ev["status"] = "success";
    if (!version.empty()) ev["version"] = version;
    emitEvent("task.success", ev.dump());
}
