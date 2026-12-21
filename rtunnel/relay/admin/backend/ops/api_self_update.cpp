// relay 自更新：从本机文件仓库 packages/relay 选包、校验并安装，随后收尾重启。
//
// 只在版本化安装布局 + 运行用户可写安装目录时可用；权限点是 system.update
// （默认只有超级管理员）。解包/校验/安装细节在 relay/relay_update.cpp。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "core/hash_util.hpp"
#include "deploy/deploy_internal.hpp"
#include "deploy/pkg_name.hpp"
#include "relay/relay_update.hpp"

#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/logging.hpp"

#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

std::atomic<bool> g_update_busy{false};

int verCmp(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        long long av = 0, bv = 0;
        bool ad = false, bd = false;
        while (i < a.size() && !isdigit((unsigned char)a[i])) ++i;
        while (i < a.size() && isdigit((unsigned char)a[i])) {
            ad = true;
            av = av * 10 + (a[i] - '0');
            ++i;
        }
        while (j < b.size() && !isdigit((unsigned char)b[j])) ++j;
        while (j < b.size() && isdigit((unsigned char)b[j])) {
            bd = true;
            bv = bv * 10 + (b[j] - '0');
            ++j;
        }
        if (av != bv) return av < bv ? -1 : 1;
        if (!ad && !bd) break;
    }
    return 0;
}

bool safeVersion(const std::string& v) {
    if (v.empty() || v.size() > 40) return false;
    for (char c : v)
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == '+')) return false;
    return true;
}

}  // namespace

void handleRelaySelfUpdateStatus(const AdminDeps& d, const HttpContextPtr& ctx) {
    const std::string cur = hv_version();
    const std::string arch = relayHostArch();
    const std::string prefix = relaySelfPrefix();

    json out;
    out["version"] = cur;
    out["arch"] = arch;
    out["prefix"] = prefix;
    std::string why;
    bool manageable = relaySelfWritable(prefix, why);
    out["manageable"] = manageable;
    if (!manageable) out["reason"] = why;

    json items = json::array();
    std::vector<PkgInfo> pkgs;
    if (d.cfg != nullptr && !d.cfg->file_dir.empty() && dListPackages(d.cfg->file_dir, pkgs)) {
        std::vector<PkgInfo> rel;
        for (const auto& p : pkgs) {
            if (p.component == "relay" && p.arch == arch) rel.push_back(p);
        }
        std::sort(rel.begin(), rel.end(), [](const PkgInfo& a, const PkgInfo& b) {
            int c = verCmp(a.version, b.version);
            if (c != 0) return c > 0;
            int pa = rtpkgname::pkgPreference(a.build_type, a.link_type);
            int pb = rtpkgname::pkgPreference(b.build_type, b.link_type);
            if (pa != pb) return pa > pb;   // 同版本优先 release / static
            return a.mtime_ms > b.mtime_ms;
        });
        for (size_t i = 0; i < rel.size(); ++i) {
            const auto& p = rel[i];
            bool dup = false;
            for (const auto& it : items)
                if (it.value("version", std::string()) == p.version) dup = true;
            if (dup) continue;
            json j;
            j["version"] = p.version;
            j["arch"] = p.arch;
            j["name"] = p.name;
            j["path"] = p.path;
            j["build_type"] = p.build_type;
            j["link_type"] = p.link_type;
            j["size"] = p.size;
            j["mtime_ms"] = p.mtime_ms;
            j["current"] = (p.version == cur);
            j["latest"] = items.empty();
            j["newer"] = verCmp(p.version, cur) > 0;
            items.push_back(j);
        }
    }
    out["packages"] = items;
    if (!items.empty()) {
        out["latest"] = items[0].value("version", std::string());
        out["update_available"] = verCmp(out["latest"].get<std::string>(), cur) > 0;
    } else {
        out["latest"] = "";
        out["update_available"] = false;
    }
    apiJson(ctx, out);
}

void handleRelaySelfUpdateApply(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req;
    if (!reqObj(ctx, req)) return;
    const std::string version = reqStr(req, "version");
    if (!safeVersion(version)) {
        apiBad(ctx, "版本号不合法");
        return;
    }

    if (g_update_busy.exchange(true)) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "relay 正在更新或重启，请稍后再试");
        return;
    }
    auto fail = [&](int status, const std::string& msg) {
        g_update_busy.store(false);
        writeAuditEx(d, "relay.self_update", "relay", version, "error", msg);
        apiError(ctx, status, msg);
    };

    const std::string cur = hv_version();
    const std::string prefix = relaySelfPrefix();
    std::string why;
    if (!relaySelfWritable(prefix, why)) {
        fail(HTTP_STATUS_CONFLICT, why);
        return;
    }
    if (d.cfg == nullptr || d.cfg->file_dir.empty()) {
        fail(HTTP_STATUS_BAD_REQUEST, "没有配置文件仓库（--admin-file-dir），无法找到 relay 安装包");
        return;
    }
    bool force = reqBool(req, "force", false);
    if (!force && verCmp(version, cur) < 0) {
        fail(HTTP_STATUS_BAD_REQUEST, "拒绝降级到 " + version + "（当前 " + cur + "）；需要降级请传 force=true");
        return;
    }

    std::vector<PkgInfo> pkgs;
    PkgInfo chosen;
    bool found = false;
    if (dListPackages(d.cfg->file_dir, pkgs)) {
        const std::string arch = relayHostArch();
        for (const auto& p : pkgs) {
            if (p.component != "relay" || p.arch != arch || p.version != version) continue;
            if (!found ||
                rtpkgname::pkgPreference(p.build_type, p.link_type) >
                    rtpkgname::pkgPreference(chosen.build_type, chosen.link_type)) {
                chosen = p;
                found = true;
            }
        }
    }
    if (!found) {
        fail(HTTP_STATUS_NOT_FOUND,
             "文件仓库里没有 relay " + version + "（架构 " + relayHostArch() + "）的安装包");
        return;
    }
    std::string pkg_abs;
    if (!adminRepoPath(d.cfg->file_dir, chosen.path, pkg_abs)) {
        fail(HTTP_STATUS_BAD_REQUEST, "安装包路径不合法");
        return;
    }

    std::string installed, err;
    if (!relayInstallSelf(pkg_abs, version, prefix, installed, err)) {
        fail(HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }

    writeAuditEx(d, "relay.self_update", "relay", version, "ok",
                 "from " + cur + " to " + version + " exe=" + installed);

    json out;
    out["ok"] = true;
    out["version"] = version;
    out["installed"] = installed;
    out["restarting"] = true;
    out["message"] = "已安装 relay " + version + "，正在重启";
    apiJson(ctx, out);

    // 等响应写回后 drain 当前连接并退出进程；systemd Restart=always（或看护脚本）
    // 会按软链重新拉起，此时 rtunnel-relay 已经指向新槽。
    AdminDeps deps = d;
    if (!d.spawn([deps]() {
        usleep(800 * 1000);
        relayMarkUpdateExit();
        callRelayVia(deps, [deps]() {
            deps.relay->onShutdown(SIGTERM);
            return std::string();
        });
    })) {
        logf_e_("[admin] 自更新重启作业提交失败（后台作业繁忙），需手工重启 relay");
    }
}
