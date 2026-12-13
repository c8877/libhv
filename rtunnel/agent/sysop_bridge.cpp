// 核心侧的系统运维入口：按 op 归属转发到对应的功能插件。
//
// 服务启停、电源、进程信号、本地页和管理台的 sysop 调用都走这里，
// 保证「插件没加载」时所有入口行为一致，也避免核心再链接一份 sysop 实现。
#include "sysop_service.hpp"
#include "sysop_groups.hpp"

#include "plugin/plugin_manager.hpp"

#include <string>

using nlohmann::json;

namespace rtsysop {

json run(const std::string& op, const json& params) {
    const char* group = groupOfOp(op);
    if (group == nullptr)
        return json{{"ok", false}, {"op", op}, {"error", "不支持的操作"}};
    const std::string id = pluginIdOfGroup(group);

    rtplug::CallResult r = rtplug::call(id, op, params.is_object() ? params.dump() : std::string("{}"));
    json out = json::parse(r.body, nullptr, false);
    if (out.is_discarded() || !out.is_object())
        return json{{"ok", false}, {"op", op}, {"error", "系统运维插件返回异常"}};
    if (!r.ok) {
        std::string err = out.value("error", std::string("系统运维插件执行失败"));
        if (err.rfind("插件不存在", 0) == 0 || err.rfind("插件未加载", 0) == 0)
            err = "系统运维插件（" + id + "）未加载，请在设备插件页安装或加载";
        out["error"] = err;
    }
    return out;
}

} // namespace rtsysop
