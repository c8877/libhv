#include "sysop_common.hpp"

namespace {

// 业务实现只有一份：插件的 .cpp 与 helper 的合并入口都 include 这个 .inc，
// 避免改了一处、另一处还是旧逻辑。
#include "sysop_host.inc"

} // namespace

namespace rtsysop {

json runGroupHost(const std::string& op, const json& params) {
    return runGuarded(op, params, [&]() -> json {
        if (op == "info") return opInfo();
        if (op == "host") return opHost();
        if (op == "host_set") return opHostSet(params);
        if (op == "time_set") return opTimeSet(params);
        if (op == "limits") return opLimits(params);
        if (op == "rlimit_set") return opRlimitSet(params);
        if (op == "coredump") return opCoredump(params);
        if (op == "core_set") return opCoreSet(params);
        if (op == "rtc") return opRtc(params);
        if (op == "rtc_sync") return opRtcSync(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    });
}

} // namespace rtsysop
