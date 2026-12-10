// 系统运维的合并入口：root helper 需要能执行全部 op，所以把所有功能模块的
// 实现合到一个 TU 里编译。agent 本身不再链接这里——它通过 sysop 系列插件调用。
//
// 各功能模块的代码在 sysop_<group>.inc，插件目标只包含自己那份。
#include "sysop_common.hpp"
#include "sysop_groups.hpp"

// 各功能模块在 sysop_<group>.cpp 里，通过 runGroup* 进入。

namespace rtsysop {

json run(const std::string& op, const json& params) {
    const char* g = groupOfOp(op);
    if (g == nullptr) return fail(op.empty() ? std::string("unknown") : op, "不支持的操作");
    std::string group(g);
    if (group == "host") return runGroupHost(op, params);
    if (group == "proc") return runGroupProc(op, params);
    if (group == "svc") return runGroupSvc(op, params);
    if (group == "sec") return runGroupSec(op, params);
    if (group == "net") return runGroupNet(op, params);
    return runGroupDev(op, params);
}

} // namespace rtsysop
