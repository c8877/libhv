#include "sysop_common.hpp"

namespace {

// 业务实现只有一份：插件的 .cpp 与 helper 的合并入口都 include 这个 .inc，
// 避免改了一处、另一处还是旧逻辑。
#include "sysop_sec.inc"

} // namespace

namespace rtsysop {

json runGroupSec(const std::string& op, const json& params) {
    return runGuarded(op, params, [&]() -> json {
        if (op == "firewall") return opFirewall(params);
        if (op == "fw") return opFirewall(params);
        if (op == "fw_add") return opFwAdd(params);
        if (op == "fw_del") return opFwDel(params);
        if (op == "users") return opUsers(params);
        if (op == "user_lock") return opUserLock(params);
        if (op == "check_password") return opCheckPassword(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    });
}

} // namespace rtsysop
