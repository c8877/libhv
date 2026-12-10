#include "sysop_common.hpp"

namespace {

// 业务实现只有一份：插件的 .cpp 与 helper 的合并入口都 include 这个 .inc，
// 避免改了一处、另一处还是旧逻辑。
#include "sysop_net.inc"

} // namespace

namespace rtsysop {

json runGroupNet(const std::string& op, const json& params) {
    return runGuarded(op, params, [&]() -> json {
        if (op == "ip") return opIp(params);
        if (op == "ping") return opPing(params);
        if (op == "net_link") return opNetLink(params);
        if (op == "net_rename") return opNetRename(params);
        if (op == "net_addr_add") return opNetAddr(params, true);
        if (op == "net_addr_del") return opNetAddr(params, false);
        if (op == "net_config") return opNetConfig(params);
        if (op == "net_static") return opNetStatic(params);
        if (op == "net_dhcp") return opNetDhcp(params);
        if (op == "net_confirm") return opNetConfirm(params);
        if (op == "net_rollback") return opNetRollback(params);
        if (op == "route_add") return opRouteAdd(params);
        if (op == "route_del") return opRouteDel(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    });
}

} // namespace rtsysop
