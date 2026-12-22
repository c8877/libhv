#pragma once
// 插件状态信息的 JSON 形状：relay 管理面与 client 本地控制台共用一份，
// 字段与设备插件列表保持一致，前端可以直接复用同一套渲染。
#include "plugin/plugin_host.hpp"
#include "cpputil/json.hpp"

namespace rtplug {

inline nlohmann::json versionJson(const PluginVersion& v, const std::string& active) {
    nlohmann::json o;
    o["version"] = v.version;
    o["sha256"] = v.sha256;
    o["installed_at"] = v.installed_at;
    o["builtin"] = v.builtin;
    o["active"] = v.version == active;
    if (!v.changelog.empty()) o["changelog"] = v.changelog;
    return o;
}

inline nlohmann::json infoJson(const PluginInfo& i, const std::string& default_kind,
                               bool with_versions = true) {
    nlohmann::json o;
    o["id"] = i.id;
    o["kind"] = i.kind.empty() ? default_kind : i.kind;
    o["name"] = i.name;
    o["version"] = i.version;
    o["active_version"] = i.active_version;
    o["previous_version"] = i.previous_version;
    o["arch"] = i.arch;
    o["description"] = i.description;
    o["enabled"] = i.enabled;
    o["loaded"] = i.loaded;
    o["idle_ms"] = i.idle_ms;
    o["builtin"] = i.builtin;
    o["error"] = i.error;
    o["has_ui"] = !i.ui_json.empty();
    o["schema_version"] = i.ui_schema;
    o["has_doc"] = i.has_doc;
    nlohmann::json ops = nlohmann::json::array();
    for (auto& op : i.ops) {
        nlohmann::json x;
        x["name"] = op.name;
        x["title"] = op.title;
        x["write"] = op.write;
        x["timeout_ms"] = op.timeout_ms;
        if (!op.perm.empty()) x["perm"] = op.perm;
        ops.push_back(x);
    }
    o["ops"] = ops;
    o["version_count"] = (int)i.versions.size();
    o["order"] = i.ui_order;
    if (!i.ui_category.empty()) o["category"] = i.ui_category;
    if (with_versions) {
        nlohmann::json vs = nlohmann::json::array();
        for (auto& v : i.versions) vs.push_back(versionJson(v, i.active_version));
        o["versions"] = vs;
    }
    return o;
}

} // namespace rtplug
