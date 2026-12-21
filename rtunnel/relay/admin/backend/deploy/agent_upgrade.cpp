// agent 版本匹配、设备详情升级状态所需包列表、agent 主动检查触发的自更新任务。
#include "deploy/agent_upgrade.hpp"
#include "deploy/dist_plan.hpp"
#include "deploy/pkg_name.hpp"

#include "core/admin_server.hpp"
#include "core/hash_util.hpp"
#include "common/logging.hpp"
#include "cpputil/json.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;

int agentVersionCmp(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        while (i < a.size() && !isdigit((unsigned char)a[i]) && a[i] != '.' && a[i] != '-' && a[i] != '+') ++i;
        while (j < b.size() && !isdigit((unsigned char)b[j]) && b[j] != '.' && b[j] != '-' && b[j] != '+') ++j;
        size_t ia = i, jb = j;
        bool na = ia < a.size() && isdigit((unsigned char)a[ia]);
        bool nb = jb < b.size() && isdigit((unsigned char)b[jb]);
        if (na && nb) {
            long long va = 0, vb = 0;
            while (ia < a.size() && isdigit((unsigned char)a[ia])) { va = va * 10 + (a[ia] - '0'); ++ia; }
            while (jb < b.size() && isdigit((unsigned char)b[jb])) { vb = vb * 10 + (b[jb] - '0'); ++jb; }
            if (va != vb) return va < vb ? -1 : 1;
            i = ia;
            j = jb;
            continue;
        }
        // 非数字段（如 beta/rc）逐段比较
        size_t ea = i, eb = j;
        while (ea < a.size() && a[ea] != '.') ++ea;
        while (eb < b.size() && b[eb] != '.') ++eb;
        std::string pa = a.substr(i, ea - i), pb = b.substr(j, eb - j);
        int c = pa.compare(pb);
        if (c != 0) return c < 0 ? -1 : 1;
        i = ea < a.size() ? ea + 1 : a.size();
        j = eb < b.size() ? eb + 1 : b.size();
    }
    return 0;
}

bool agentUpgradeMatch(const std::string& file_dir, const std::string& arch,
                       const std::string& variant, AgentUpgradeMatch& out, std::string& err) {
    out = AgentUpgradeMatch();
    if (file_dir.empty()) { err = "文件仓库没配置"; return false; }
    std::vector<PkgInfo> all;
    if (!dListPackages(file_dir, all)) { err = "文件仓库里没有 packages/ 目录"; return false; }
    std::vector<PkgInfo> want;
    for (auto& p : all) {
        if (p.component != "agent") continue;
        if (!arch.empty() && p.arch != arch) continue;
        if (!variant.empty() && p.variant != variant) continue;
        want.push_back(p);
    }
    std::sort(want.begin(), want.end(), [](const PkgInfo& a, const PkgInfo& b) {
        int c = agentVersionCmp(a.version, b.version);
        if (c != 0) return c > 0;
        int pa = rtpkgname::pkgPreference(a.build_type, a.link_type);
        int pb = rtpkgname::pkgPreference(b.build_type, b.link_type);
        if (pa != pb) return pa > pb;   // 同版本优先 release / static
        if (a.mtime_ms != b.mtime_ms) return a.mtime_ms > b.mtime_ms;
        return a.name < b.name;
    });
    // 同一个版本/架构/变体只保留最新的一个文件，避免重复下载的包出现在列表里
    std::map<std::string, bool> seen;
    for (auto& p : want) {
        std::string k = p.version + "|" + p.arch + "|" + p.variant;
        if (seen.count(k)) continue;
        seen[k] = true;
        out.packages.push_back(p);
    }
    if (!out.packages.empty()) {
        out.found = true;
        out.pkg = out.packages.front();
    } else {
        err = "没有匹配的 agent 安装包";
    }
    return out.found;
}

bool agentUpgradeCreateTask(const AdminDeps& d, const std::string& devid,
                            const std::string& device_file_dir, const PkgInfo& pkg,
                            const std::string& actor, long long deadline_ms, long long* task_id,
                            std::string& err) {
    if (!d.cfg || d.cfg->file_dir.empty()) { err = "文件仓库没配置"; return false; }
    if (pkg.component != "agent" || pkg.version.empty() || pkg.name.empty()) {
        err = "不是 agent 安装包";
        return false;
    }
    if (pkg.size <= 0 || pkg.size > 64LL * 1024 * 1024) {
        err = "agent 安装包大小不合法";
        return false;
    }
    if (d.db->distOtaActive(devid)) { err = "该设备已有进行中的 OTA 任务"; return false; }
    std::string abs;
    if (!adminRepoPath(d.cfg->file_dir, pkg.path, abs)) { err = "安装包路径不合法"; return false; }
    std::string sha = adminSha256File(abs);
    if (sha.size() != 64) { err = "安装包 SHA256 计算失败"; return false; }
    long long slash = (long long)pkg.path.rfind('/');
    std::string sub = slash == (long long)std::string::npos ? std::string() : pkg.path.substr(0, (size_t)slash);
    std::string target = distplan::targetPath(device_file_dir, sub);
    long long now = AdminDb::nowMs();
    if (deadline_ms <= now) deadline_ms = now + 3600LL * 1000;
    std::string batch = "o" + std::to_string(now) + "-" + AdminDb::randomHex(3);
    long long id = 0;
    if (!d.db->distInsert(batch, devid, pkg.path, pkg.size, sha, sub, target, "queued",
                          now, deadline_ms, 2, actor.empty() ? std::string("agent-auto") : actor,
                          "ota", pkg.version, &id)) {
        err = "写入 OTA 任务失败";
        return false;
    }
    if (task_id) *task_id = id;
    return true;
}

void agentUpgradeSelfUpdateTick(const AdminDeps& d, long long now) {
    if (!d.core || (d.stop && d.stop->stopped())) return;
    std::vector<AgentUpdateCheck> checks;
    {
        std::lock_guard<std::mutex> lk(d.core->agent_update_mu);
        checks.swap(d.core->agent_update_checks);
    }
    if (checks.empty()) return;
    if (!d.cfg || d.cfg->file_dir.empty() || !d.db || !d.relay) return;

    // 同一设备短时间内重复检查只处理最后一条
    std::map<std::string, size_t> pos;
    std::vector<AgentUpdateCheck> uniq;
    for (auto& c : checks) {
        auto it = pos.find(c.devid);
        if (it == pos.end()) {
            pos[c.devid] = uniq.size();
            uniq.push_back(c);
        } else {
            uniq[it->second] = c;
        }
    }
    for (auto& c : uniq) {
        if (c.devid.empty() || c.version.empty() || c.arch.empty() || c.variant.empty()) continue;
        // 检查时设备必须仍在线、仍开启 OTA 且版本/架构没有变化
        std::string cur = callRelayVia(d, [&d, &c]() {
            if (!d.relay->agentOnline(c.devid.c_str())) return std::string("__offline__");
            std::string v = d.relay->agentVersion(c.devid.c_str());
            return v.empty() ? c.version : v;
        });
        if (cur == "__offline__" || cur.empty()) continue;
        int ota_cap = atoi(callRelayVia(d, [&d, &c]() {
            return std::to_string(d.relay->agentOtaCap(c.devid.c_str()));
        }).c_str());
        if (ota_cap == 0) continue;
        if (d.db->distOtaActive(c.devid)) continue;
        AgentUpgradeMatch m;
        std::string err;
        if (!agentUpgradeMatch(d.cfg->file_dir, c.arch, c.variant, m, err) || !m.found) continue;
        if (agentVersionCmp(m.pkg.version, cur) <= 0) continue;
        long long tid = 0;
        if (!agentUpgradeCreateTask(d, c.devid, c.file_dir, m.pkg, "agent-auto",
                                    now + 3600LL * 1000, &tid, err)) {
            logf_w_("[agent-update] %s auto update failed: %s", c.devid.c_str(), err.c_str());
            continue;
        }
        logf_("[agent-update] %s self update %s -> %s task=%lld", c.devid.c_str(), cur.c_str(),
              m.pkg.version.c_str(), tid);
        writeAuditAs(d, "agent", "ota.self_update",
                     c.devid + " " + cur + " -> " + m.pkg.version + " task=" + std::to_string(tid));
    }
}
