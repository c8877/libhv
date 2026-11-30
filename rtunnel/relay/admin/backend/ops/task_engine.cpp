// 任务引擎与调度线程主体（见 task_engine.hpp）。
#include "ops/task_engine.hpp"

#include "core/admin_server.hpp"
#include "common/logging.hpp"

void TaskEngine::tick(long long now) {
    // 先批次：中继下发释放新一批后，同一秒内即可开始下发
    for (auto& s : stages_) {
        if (!s.batch || !s.tick) continue;
        try {
            s.tick(now);
        } catch (...) {
            logf_e_("[task] stage %s exception", s.name.c_str());
        }
    }
    for (auto& s : stages_) {
        if (s.batch || !s.tick) continue;
        try {
            s.tick(now);
        } catch (...) {
            logf_e_("[task] stage %s exception", s.name.c_str());
        }
    }
}

void AdminServer::taskLoop() {
    while (!waitStop(1000)) task_engine_.tick(AdminDb::nowMs());
}
