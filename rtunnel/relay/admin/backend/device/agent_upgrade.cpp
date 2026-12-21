// 设备详情「Agent 升级」状态：当前版本、架构/变体、仓库匹配包与最近一次 OTA 任务。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "deploy/agent_upgrade.hpp"
#include "device/agents_internal.hpp"
#include "cpputil/json.hpp"

#include <string>

using nlohmann::json;

namespace {

std::string strField(const json& j, const char* key) {
    if (!j.is_object()) return std::string();
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool boolField(const json& j, const char* key, bool defv) {
    if (!j.is_object()) return defv;
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() ? it->get<bool>() : defv;
}

json pkgJson(const PkgInfo& p) {
    json j;
    j["name"] = p.name;
    j["path"] = p.path;
    j["version"] = p.version;
    j["arch"] = p.arch;
    j["variant"] = p.variant;
    j["build_type"] = p.build_type;
    j["link_type"] = p.link_type;
    j["size"] = p.size;
    j["mtime_ms"] = p.mtime_ms;
    return j;
}

}  // namespace

void handleAgentUpgrade(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }

    bool online = false;
    DeviceState st;
    callRelayVia(d, [&]() {
        if (d.relay && d.relay->deviceState(devid.c_str(), st)) online = true;
        return std::string("1");
    });

    std::string si_str = callRelayVia(d, [&]() {
        if (!d.relay) return std::string();
        uint64_t ts = 0;
        std::string s = d.relay->sysinfoOf(devid.c_str(), &ts);
        if (s.empty()) {
            bool full = true;
            s = d.relay->sysinfoLastOf(devid.c_str(), &full, &ts);
        }
        return s;
    });
    json si = json::parse(si_str, nullptr, false);
    if (si.is_discarded() || !si.is_object()) si = json::object();
    json caps = si.contains("caps") && si["caps"].is_object() ? si["caps"] : json::object();

    std::string meta;
    json meta_j = json::object();
    if (d.db->resDeviceGet(devid, meta)) {
        auto mj = json::parse(meta, nullptr, false);
        if (mj.is_object()) meta_j = mj;
    }
    std::string cred;
    json cred_j = json::object();
    if (d.db->deviceCredGet(devid, cred)) {
        auto cj = json::parse(cred, nullptr, false);
        if (cj.is_object()) cred_j = cj;
    }

    std::string version = strField(si, "version");
    if (version.empty() && online) version = st.version;
    if (version.empty()) version = strField(meta_j, "version");
    std::string arch = strField(caps, "arch");
    if (arch.empty() && online) arch = st.arch;
    if (arch.empty()) arch = strField(cred_j, "fp_arch");
    std::string variant = strField(caps, "variant");

    int ota_cap = -1;
    if (online) ota_cap = st.caps_ota;
    if (ota_cap < 0 && caps.is_object() && caps.contains("ota") && caps["ota"].is_boolean()) {
        ota_cap = caps["ota"].get<bool>() ? 1 : 0;
    }
    bool auto_update = boolField(caps, "auto_update", false);

    AgentUpgradeMatch match;
    std::string match_err;
    if (!arch.empty() && d.cfg && !d.cfg->file_dir.empty()) {
        agentUpgradeMatch(d.cfg->file_dir, arch, variant, match, match_err);
    }

    json out;
    out["devid"] = devid;
    out["online"] = online;
    out["version"] = version;
    out["arch"] = arch;
    out["variant"] = variant;
    out["ota_cap"] = ota_cap;
    out["ota_enabled"] = ota_cap == 1;
    out["auto_update"] = auto_update;
    out["latest"] = match.found ? match.pkg.version : std::string();
    out["update_available"] =
        match.found && !version.empty() && agentVersionCmp(match.pkg.version, version) > 0;
    if (match.found) {
        json cand = pkgJson(match.pkg);
        out["candidate"] = cand;
    } else {
        out["candidate"] = nullptr;
    }
    json pkgs = json::array();
    for (size_t i = 0; i < match.packages.size(); ++i) {
        const auto& p = match.packages[i];
        json pj = pkgJson(p);
        pj["current"] = !version.empty() && p.version == version;
        pj["latest"] = i == 0;
        pj["newer"] = !version.empty() && agentVersionCmp(p.version, version) > 0;
        pkgs.push_back(std::move(pj));
    }
    out["packages"] = std::move(pkgs);

    std::string task;
    if (d.db->distOtaLatest(devid, task)) {
        auto tj = json::parse(task, nullptr, false);
        if (tj.is_object()) {
            out["task"] = tj;
            std::string ts = tj.value("status", std::string());
            out["task_active"] = (ts == "scheduled" || ts == "queued" || ts == "running");
        } else {
            out["task"] = nullptr;
            out["task_active"] = false;
        }
    } else {
        out["task"] = nullptr;
        out["task_active"] = false;
    }
    if (!match_err.empty() && !match.found) out["match_note"] = match_err;

    apiJson(ctx, out);
}
