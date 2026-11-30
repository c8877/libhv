// 任务调度入口：一个线程按 1s 推进所有 kind。
//
// 现在仍是「按 kind 调各自的 tick」：file/ota 的行级状态机在 distTick，中继下发的
// 批次与逐设备行在 relaySyncTick。两者原来各占一个 worker，串行化后顺序固定：
// 先批次（可能释放新一批），再行级（同一 tick 内就能推进刚释放的行）。
// 后续把行级逻辑搬进 runner 后，这里只剩 engine 的 claim/poll 循环，见 docs/design/tasks.md。
#include "core/admin_server.hpp"

#include "common/logging.hpp"

void AdminServer::taskLoop() {
    while (!waitStop(1000)) {
        try {
            relaySyncTick();
        } catch (...) {
            logf_e_("[task] relay tick exception");
        }
        try {
            distTick();
        } catch (...) {
            logf_e_("[task] dist tick exception");
        }
    }
}
