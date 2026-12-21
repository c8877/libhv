#include "agent_plugin_api.hpp"

#include "plugin/plugin_manager.hpp"
#include "common/sha256.hpp"
#include "common/plugin_sign.hpp"

#include <cstdio>
#include <cstring>
#include <string>

#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

using nlohmann::json;

namespace rtplugapi {
namespace {

bool startsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

json versionJson(const rtplug::PluginVersion& v, const std::string& active) {
    json o;
    o["version"] = v.version;
    o["sha256"] = v.sha256;
    o["installed_at"] = v.installed_at;
    o["builtin"] = v.builtin;
    o["active"] = v.version == active;
    if (!v.changelog.empty()) o["changelog"] = v.changelog;
    return o;
}

// 列表只带「当前版本 + 有几个版本」；完整版本表（含每版 sha256）由
// plugin_versions 按插件取。12 个插件 × 每版 64 字节哈希很容易顶到 30KB 帧上限。
json itemJson(const rtplug::PluginInfo& i, bool with_versions = true) {
    json o;
    o["id"] = i.id;
    o["name"] = i.name;
    o["version"] = i.version;
    o["active_version"] = i.active_version;
    o["previous_version"] = i.previous_version;
    o["arch"] = i.arch;
    o["description"] = i.description;
    o["enabled"] = i.enabled;
    o["loaded"] = i.loaded;
    // 按需加载下 enabled && !loaded 是正常态（空闲待命），界面用它显示「已空闲卸载」
    o["idle_ms"] = i.idle_ms;
    o["builtin"] = i.builtin;
    o["error"] = i.error;
    o["has_ui"] = !i.ui_json.empty();
    o["schema_version"] = i.ui_schema;
    o["has_doc"] = i.has_doc;
    json ops = json::array();
    for (auto& op : i.ops) {
        json x;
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
        json vs = json::array();
        for (auto& v : i.versions) vs.push_back(versionJson(v, i.active_version));
        o["versions"] = vs;
    }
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

// 一次生命周期动作，安装与批量共用。
bool runLifecycle(const std::string& action, const std::string& id, const std::string& version,
                  std::string& err) {
    if (action == "load" || action == "enable") return rtplug::enable(id, err);
    if (action == "unload" || action == "uninstall") return rtplug::unload(id, err);
    if (action == "reload") return rtplug::reload(id, err);
    if (action == "delete") return rtplug::remove(id, err);
    if (action == "delete_version") return rtplug::removeVersion(id, version, err);
    if (action == "rollback") return rtplug::rollback(id, version, err);
    if (action == "activate") return rtplug::activate(id, version, err);
    err = "不支持的动作: " + action;
    return false;
}

bool validAction(const std::string& a) {
    static const char* k[] = {"load", "unload", "reload", "enable", "uninstall",
                              "delete", "delete_version", "rollback", "activate"};
    for (auto* x : k)
        if (a == x) return true;
    return false;
}

std::string stripPrefix(const std::string& op) {
    return startsWith(op, "plugin_") ? op.substr(7) : op;
}

} // namespace

bool isPluginOp(const std::string& op) {
    return startsWith(op, "plugin_");
}

json handle(const std::string& op, const json& params, const std::vector<std::string>& staging_roots,
            bool local, const std::string& verify_pubkey) {
    const bool read_only = op == "plugin_list" || op == "plugin_schema" || op == "plugin_doc" ||
                           op == "plugin_versions" || op == "plugin_call";
    // 本地页是「人就在设备旁边」的控制台：设备能力（服务启停、GPIO、Wi-Fi…）必须能用，
    // 否则插件化就是砍功能。插件包本身的管理（安装/卸载/回滚）仍只在管理台做，
    // 那需要 relay 的仓库与部署作业。
    if (local && !read_only && op != "plugin_call_write") return fail("该操作只能在管理台执行");

    if (op == "plugin_list") {
        json items = json::array();
        for (auto& i : rtplug::list()) items.push_back(itemJson(i, false));
        return json{{"ok", true}, {"data", json{{"items", items}}}};
    }

    std::string id = params.value("id", std::string());
    if (op == "plugin_schema" || op == "plugin_doc" || op == "plugin_versions" || op == "plugin_call" ||
        op == "plugin_call_write" || op == "plugin_install" || op == "plugin_load" ||
        op == "plugin_unload" || op == "plugin_reload" || op == "plugin_enable" ||
        op == "plugin_uninstall" || op == "plugin_delete" || op == "plugin_delete_version" ||
        op == "plugin_rollback" || op == "plugin_activate") {
        if (op != "plugin_install" && !rtplug::validId(id)) return fail("插件 id 不合法");
    }

    if (op == "plugin_schema") {
        rtplug::PluginInfo info;
        if (!rtplug::get(id, info)) return fail("插件不存在");
        json ui = json::parse(info.ui_json, nullptr, false);
        if (ui.is_discarded()) ui = json::object();
        return json{{"ok", true},
                    {"data", json{{"id", id}, {"schema_version", info.ui_schema}, {"schema", ui}}}};
    }

    if (op == "plugin_doc") {
        rtplug::PluginInfo info;
        if (!rtplug::get(id, info)) return fail("插件不存在");
        return json{{"ok", true},
                    {"data", json{{"id", id},
                                  {"version", info.active_version},
                                  {"doc", rtplug::doc(id)}}}};
    }

    if (op == "plugin_versions") {
        rtplug::PluginInfo info;
        if (!rtplug::get(id, info)) return fail("插件不存在");
        return json{{"ok", true},
                    {"data", json{{"id", id},
                                  {"active_version", info.active_version},
                                  {"previous_version", info.previous_version},
                                  {"items", itemJson(info)["versions"]}}}};
    }

    if (op == "plugin_call" || op == "plugin_call_write") {
        std::string pop = params.value("op", std::string());
        if (pop.empty()) return fail("缺少 op");
        const bool want_write = op == "plugin_call_write";
        rtplug::OpInfo oi;
        if (!rtplug::opInfo(id, pop, oi)) return fail("插件未声明该操作: " + pop);
        // 读入口不能调写 op；写入口由 relay 先校验 device.plugin.write。
        if (oi.write && !want_write) {
            std::string need = oi.perm.empty() ? "device.plugin.write" : oi.perm;
            return fail("该操作需要 " + need + " 权限");
        }
        json p = params.contains("params") && params["params"].is_object() ? params["params"] : json::object();
        bool timed_out = false;
        rtplug::CallResult r = rtplug::call(id, pop, p.dump(), oi.timeout_ms, &timed_out);
        if (timed_out) return fail("插件调用超时（" + pop + "）");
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
        if (sz <= 0 || sz > 32 * 1024 * 1024) {
            fclose(fp);
            return fail("文件大小不合法（最大 32MB）");
        }
        std::string data((size_t)sz, '\0');
        size_t got = fread(&data[0], 1, (size_t)sz, fp);
        fclose(fp);
        if (got != (size_t)sz) return fail("读取文件失败");
        std::string want_sha = params.value("sha256", std::string());
        if (!want_sha.empty() && rtutil::sha256Hex(data) != want_sha)
            return fail("插件包校验失败（sha256 不一致）");
        // 信任公钥来自安装期落盘（不由 relay 下发）：配置了公钥就必须带合法 Ed25519 签名
        if (!verify_pubkey.empty()) {
            std::string sig = params.value("signature", std::string());
            if (sig.empty()) return fail("插件包缺少签名，拒绝安装");
            std::string verr;
            if (!rtutil::ed25519VerifyHex(verify_pubkey, sig, data, verr))
                return fail("插件包签名校验失败（" + verr + "）");
        }
        std::string base = rp.substr(rp.find_last_of('/') + 1);
        std::string err;
        std::string new_id;
        std::string new_ver;
        bool ok = rtplug::install(base, data, err, &new_id, &new_ver);
        // 批量部署推到 plugins/stage/<id>/<ver>/ 的包只用于本次安装：
        // 读完就删，成功或失败都不留；随后清掉变空的版本/插件目录。
        if (params.value("cleanup", false)) {
            ::unlink(rp.c_str());
            size_t sp = rp.find("/plugins/stage/");
            if (sp != std::string::npos) {
                std::string cut = rp;
                std::string stop = rp.substr(0, sp) + "/plugins/stage";
                for (int i = 0; i < 2; ++i) {
                    size_t sl = cut.find_last_of('/');
                    if (sl == std::string::npos) break;
                    cut.resize(sl);
                    if (cut.size() <= stop.size()) break;
                    ::rmdir(cut.c_str());
                }
            }
        }
        // 安装成功但加载失败时也会返回 false；此时把已安装的版本信息带回去，
        // 界面上仍能选中这个插件、看到它的 schema 与错误原因。
        if (!ok && new_id.empty()) return fail(err.empty() ? "安装失败" : err);
        json d = json{{"id", new_id}, {"version", new_ver}, {"active_version", new_ver}};
        if (ok) return json{{"ok", true}, {"data", d}};
        d["error"] = err;
        return json{{"ok", false}, {"error", err}, {"data", d}};
    }

    if (op == "plugin_batch") {
        std::string action = stripPrefix(params.value("op", std::string()));
        if (!validAction(action)) return fail("不支持的批量动作");
        if (!params.contains("ids") || !params["ids"].is_array() || params["ids"].empty())
            return fail("ids 不能为空");
        if (params["ids"].size() > 64) return fail("一次最多 64 个插件");
        std::string version = params.value("version", std::string());
        json results = json::array();
        int okn = 0;
        for (auto& it : params["ids"]) {
            if (!it.is_string()) continue;
            std::string pid = it.get<std::string>();
            json r;
            r["id"] = pid;
            if (!rtplug::validId(pid)) {
                r["ok"] = false;
                r["error"] = "插件 id 不合法";
                results.push_back(r);
                continue;
            }
            std::string err;
            bool ok = runLifecycle(action, pid, version, err);
            r["ok"] = ok;
            if (!ok) r["error"] = err;
            else ++okn;
            results.push_back(r);
        }
        return json{{"ok", true},
                    {"data", json{{"action", action}, {"total", (int)results.size()}, {"ok_count", okn},
                                  {"items", results}}}};
    }

    if (op == "plugin_load" || op == "plugin_unload" || op == "plugin_reload" || op == "plugin_enable" ||
        op == "plugin_uninstall" || op == "plugin_delete" || op == "plugin_delete_version" ||
        op == "plugin_rollback" || op == "plugin_activate") {
        std::string err;
        std::string version = params.value("version", std::string());
        bool ok = runLifecycle(stripPrefix(op), id, version, err);
        if (!ok) return fail(err);
        rtplug::PluginInfo info;
        rtplug::get(id, info);
        return json{{"ok", true},
                    {"data", json{{"id", id}, {"version", info.active_version}, {"loaded", info.loaded}}}};
    }

    return fail("不支持的插件操作");
}

} // namespace rtplugapi
