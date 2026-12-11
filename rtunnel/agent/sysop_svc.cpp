#include "sysop_common.hpp"

namespace {

// 业务实现只有一份：插件的 .cpp 与 helper 的合并入口都 include 这个 .inc，
// 避免改了一处、另一处还是旧逻辑。
#include "sysop_svc.inc"

} // namespace

namespace rtsysop {

json runGroupSvc(const std::string& op, const json& params) {
    return runGuarded(op, params, [&]() -> json {
        if (op == "svc_action") return opSvcAction(params);
        if (op == "svc_logs") return opSvcLogs(params);
        if (op == "svc_list") return opSvcList(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    });
}

} // namespace rtsysop
