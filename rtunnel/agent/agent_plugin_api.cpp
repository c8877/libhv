#include "agent_plugin_api.hpp"

#include "plugin/plugin_manager.hpp"

#include <cstdio>
#include <cstring>
#include <string>

#include <limits.h>
#include <stdlib.h>

using nlohmann::json;

namespace rtplugapi {
namespace {

bool startsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

json itemJson(const rtplug::PluginInfo& i) {
    json o;
    o["id"] = i.id;
    o["name"] = i.name;
    o["version"] = i.version;
    o["description"] = i.description;
    o["enabled"] = i.enabled;
    o["loaded"] = i.loaded;
    o["builtin"] = i.builtin;
    o["error"] = i.error;
    o["has_ui"] = !i.ui_json.empty();
    json ops = json::array();
    for (auto& op : i.ops) {
        json x;
        x["name"] = op.name;
        x["title"] = op.title;
        x["write"] = op.write;
        ops.push_back(x);
    }
    o["ops"] = ops;
    return o;
}

json fail(const std::string& err) {
    return json{{"ok", false}, {"error", err}};
}

std::string realPath(const std::string& path) {
    char buf[PATH_MAX];
    if (!realpath(path.c_str(), buf)) return "";
    return buf;
}

bool underRoot(const std::string& path, const std::string& root) {
    if (root.empty()) return false;
    std::string r = realPath(root);
    if (r.empty()) return false;
    if (r.back() != '/') r += "/";
    return startsWith(path, r);
}

} // namespace

bool isPluginOp(const std::string& op) {
    return startsWith(op, "plugin_");
}

json handle(const std::string& op, const json& params, const std::vector<std::string>& staging_roots,
            bool local) {
    if (local && op != "plugin_list" && op != "plugin_schema" && op != "plugin_call")
        return fail("该操作只能在管理台执行");

    if (op == "plugin_list") {
        json items = json::array();
        for (auto& i : rtplug::list()) items.push_back(itemJson(i));
        return json{{"ok", true}, {"data", json{{"items", items}}}};
    }

    std::string id = params.value("id", std::string());
    if (op == "plugin_schema" || op == "plugin_call" || op == "plugin_call_write" || op == "plugin_load" ||
        op == "plugin_unload" || op == "plugin_reload" || op == "plugin_delete") {
        if (!rtplug::validId(id)) return fail("插件 id 不合法");
    }

    if (op == "plugin_schema") {
        rtplug::PluginInfo info;
        if (!rtplug::get(id, info)) return fail("插件不存在");
        json ui = json::parse(info.ui_json, nullptr, false);
        if (ui.is_discarded()) ui = json::object();
        return json{{"ok", true}, {"data", json{{"id", id}, {"schema", ui}}}};
    }

    if (op == "plugin_call" || op == "plugin_call_write") {
        std::string pop = params.value("op", std::string());
        if (pop.empty()) return fail("缺少 op");
        const bool want_write = op == "plugin_call_write";
        if (local && want_write) return fail("该操作只能在管理台执行");
        rtplug::OpInfo oi;
        if (!rtplug::opInfo(id, pop, oi)) return fail("插件未声明该操作: " + pop);
        // 读入口不能调写 op；写入口由 relay 先校验 device.plugin.write。
        if (oi.write && !want_write)
            return fail("该操作需要 device.plugin.write 权限");
        json p = params.contains("params") && params["params"].is_object() ? params["params"] : json::object();
        rtplug::CallResult r = rtplug::call(id, pop, p.dump());
        json out = json::parse(r.body, nullptr, false);
        return out.is_object() ? out : fail("插件返回了非法 JSON");
    }

    if (op == "plugin_install") {
        std::string path = params.value("path", std::string());
        std::string rp = realPath(path);
        if (rp.empty()) return fail("文件不存在");
        bool ok_root = false;
        for (auto& r : staging_roots) ok_root = ok_root || underRoot(rp, r);
        if (!ok_root) return fail("只允许安装 file_dir 或 /tmp 下的文件");
        FILE* fp = fopen(rp.c_str(), "rb");
        if (!fp) return fail("打不开文件");
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (sz <= 0 || sz > 16 * 1024 * 1024) {
            fclose(fp);
            return fail("文件大小不合法");
        }
        std::string data((size_t)sz, '\0');
        size_t got = fread(&data[0], 1, (size_t)sz, fp);
        fclose(fp);
        if (got != (size_t)sz) return fail("读取文件失败");
        std::string base = rp.substr(rp.find_last_of('/') + 1);
        std::string err;
        if (!rtplug::install(base, data, err)) return fail(err);
        return json{{"ok", true}, {"data", json{{"id", base.substr(3, base.size() - 6)}}}};
    }

    if (op == "plugin_load" || op == "plugin_unload" || op == "plugin_reload" || op == "plugin_delete") {
        std::string err;
        bool ok = false;
        if (op == "plugin_load") ok = rtplug::load(id, err);
        else if (op == "plugin_unload") ok = rtplug::unload(id, err);
        else if (op == "plugin_reload") ok = rtplug::reload(id, err);
        else ok = rtplug::remove(id, err);
        if (!ok) return fail(err);
        return json{{"ok", true}, {"data", json{{"id", id}}}};
    }

    return fail("不支持的插件操作");
}

} // namespace rtplugapi
