// 插件批量部署调度：逐设备把包推到设备，再走 sysop 的 plugin_* 动作。
//
// 传输复用 relay 的文件推送（断点续传、sha 校验都在 relay 侧），安装/加载/回滚
// 复用设备上的插件运行时；relay 不解析 .so，只记录每台设备的结果。
#include "core/admin_server.hpp"
#include "core/hash_util.hpp"
#include "common/logging.hpp"
#include "plugins/plugin_repo.hpp"
#include "plugins/plugin_signer.hpp"

#include "cpputil/json.hpp"

#include <cstdio>
#include <string>

using nlohmann::json;

namespace {

// 动作 → 设备侧 op。install 走文件推送，其余直接下发。
const char* opOfAction(const std::string& action) {
    if (action == "install") return "plugin_install";
    if (action == "load") return "plugin_load";
    if (action == "enable") return "plugin_enable";
    if (action == "unload") return "plugin_unload";
    if (action == "uninstall") return "plugin_uninstall";
    if (action == "reload") return "plugin_reload";
    if (action == "delete") return "plugin_delete";
    if (action == "delete_version") return "plugin_delete_version";
    if (action == "rollback") return "plugin_rollback";
    if (action == "activate") return "plugin_activate";
    return nullptr;
}

bool needsFilePush(const std::string& action) { return action == "install"; }

std::string baseName(const std::string& p) {
    size_t i = p.find_last_of('/');
    return i == std::string::npos ? p : p.substr(i + 1);
}

} // namespace

void AdminServer::pluginTick(long long now) {
    std::string js;
    if (!core_->db.pluginDue(js)) return;
    json arr = json::parse(js, nullptr, false);
    if (arr.is_discarded() || !arr.is_array()) return;

    for (auto& j : arr) {
        long long id = j.value("id", 0LL);
        std::string devid = j.value("devid", std::string());
        std::string plugin = j.value("plugin", std::string());
        std::string version = j.value("version", std::string());
        std::string arch = j.value("arch", std::string());
        std::string action = j.value("action", std::string());
        std::string phase = j.value("phase", std::string());
        std::string status = j.value("status", std::string());
        int last_pct = j.value("pct", -1);
        long long deadline = j.value("deadline_ms", 0LL);
        long long tid = j.value("relay_tid", 0LL);
        auto finishTask = [&](const char* status, const std::string& error) {
            if (action == "install" && !plugin.empty())
                core_->db.pluginRecordMetric("agent", plugin,
                                             std::string(status) == "success" ? "install" : "install_fail");
            core_->db.pluginFinish(id, status, error, now);
        };

        if (deadline > 0 && now > deadline) {
            finishTask("timeout", "部署超时");
            logf_w_("[plugin] job %lld timeout dev=%s plugin=%s", id, devid.c_str(), plugin.c_str());
            continue;
        }

        if (status == "queued") {
            bool online = callRelay([this, &devid]() {
                              return relay_->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                          }) == "1";
            if (!online) {
                finishTask("failed", "设备离线");
                continue;
            }
            if (needsFilePush(action)) {
                // relay 仓库里的包路径 + 设备侧落点
                std::string local;
                std::string rel = j.value("file", std::string());
                if (rel.empty() || !adminRepoPath(core_->cfg.file_dir, rel, local)) {
                    finishTask("failed", "仓库里找不到插件包");
                    continue;
                }
                std::string dev_root = callRelay([this, &devid]() { return relay_->fileDirOf(devid.c_str()); });
                if (dev_root.empty()) {
                    finishTask("failed", "设备没有上报文件目录");
                    continue;
                }
                std::string sub = j.value("sub", std::string("plugins/stage"));
                if (sub.empty()) sub = "plugins/stage";
                std::string name = baseName(j.value("file", std::string()));
                if (name.empty()) name = plugin + "-" + version + "-" + arch + ".so";
                uint32_t ptid = 0;
                std::string err;
                std::string ok = callRelay([this, &devid, &local, &sub, &name, &j, &err, &ptid]() {
                    return relay_->startFilePush(devid.c_str(), local.c_str(), sub.c_str(), name.c_str(),
                                                 (uint64_t)j.value("size", 0LL),
                                                 j.value("sha", std::string()), err, ptid)
                               ? "1"
                               : "0";
                });
                if (ok != "1") {
                    finishTask("failed", err.empty() ? "开始推送失败" : err);
                    continue;
                }
                core_->db.pluginSetPhase(id, "running", "pushing", ptid, "", now);
                continue;
            }

            // 非安装动作：直接下发 sysop
            json params;
            params["id"] = plugin;
            if (!version.empty()) params["version"] = version;
            json payload;
            payload["op"] = opOfAction(action);
            payload["params"] = params;
            uint32_t rid = 0;
            std::string err;
            std::string ok = callRelay([this, &devid, &payload, &err, &rid]() {
                return relay_->startSysopQuery(devid.c_str(), payload.dump(), rid, err) ? "1" : "0";
            });
            if (ok != "1") {
                finishTask("failed", err.empty() ? "设备离线" : err);
                continue;
            }
            core_->db.pluginSetPhase(id, "running", "installing", rid, "", now);
            continue;
        }

        if (status != "running") continue;

        if (phase == "pushing") {
            std::string p = callRelay([this, tid]() { return relay_->pushProgress((uint32_t)tid); });
            json pg = json::parse(p, nullptr, false);
            if (pg.is_discarded()) continue;
            // 传输中的百分比给设备页的行内进度条用；done 之后 size 会改成 received，
            // 所以只在未完成时写，避免出现 100% 抖动。
            if (!pg.value("done", false)) {
                auto sent = pg.value("sent", (uint64_t)0);
                auto size = pg.value("size", (uint64_t)0);
                int pct = size > 0 ? (int)(sent * 100 / size) : -1;
                // 每 1s 一次 tick，百分比没变就不写库，批量部署时避免整表更新
                if (pct >= 0 && pct != last_pct) core_->db.pluginSetPct(id, pct);
                continue;
            }
            if (!pg.value("ok", false)) {
                std::string perr = pg.value("error", std::string("推送失败"));
                // 保留原始原因：mkdir failed 多半是 /opt/data/files 不存在或属主不是
                // rtunnel，和 --file-rw 无关，笼统报「没开文件写入」会误导排查。
                if (perr == "mkdir failed")
                    perr = "设备无法创建暂存目录：检查 /opt/data/files 是否存在且属主为 rtunnel（重装 agent 包可自动创建）";
                else if (perr == "open failed")
                    perr = "设备无法写入暂存文件：/opt/data/files 不可写（属主应为 rtunnel）";
                finishTask("failed", perr);
                continue;
            }
            std::string dev_root = callRelay([this, &devid]() { return relay_->fileDirOf(devid.c_str()); });
            std::string sub = j.value("sub", std::string("plugins/stage"));
            if (sub.empty()) sub = "plugins/stage";
            std::string name = baseName(j.value("file", std::string()));
            if (name.empty()) name = plugin + "-" + version + "-" + arch + ".so";
            std::string path = dev_root + "/" + sub + "/" + name;
            json params;
            params["id"] = plugin;
            params["path"] = path;
            // 用 relay 插件签名私钥对包原始字节签名：设备端用安装期信任公钥校验，
            // 防止仓库里的包被整包替换后仍能装上。签名失败不继续安装。
            std::string local_pkg;
            if (!adminRepoPath(core_->cfg.file_dir, j.value("file", std::string()), local_pkg)) {
                finishTask("failed", "仓库里找不到插件包，无法签名");
                continue;
            }
            std::string pkg_data;
            {
                FILE* fp = fopen(local_pkg.c_str(), "rb");
                if (!fp) {
                    finishTask("failed", "读取插件包失败，无法签名");
                    continue;
                }
                char buf[65536];
                size_t n;
                bool too_big = false;
                while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
                    pkg_data.append(buf, n);
                    if (pkg_data.size() > 32 * 1024 * 1024) { too_big = true; break; }
                }
                fclose(fp);
                if (too_big || pkg_data.empty()) {
                    finishTask("failed", too_big ? "插件包过大，无法签名" : "插件包为空");
                    continue;
                }
            }
            std::string sig, sign_err;
            if (!pluginsign::signPackage(core_->cfg, pkg_data, sig, sign_err)) {
                finishTask("failed", "插件签名失败: " + sign_err);
                continue;
            }
            params["signature"] = sig;
            // 设备端复验推送包的 sha256（与推送阶段的大小/哈希校验形成双重保证）
            std::string want_sha = j.value("sha", std::string());
            if (!want_sha.empty()) params["sha256"] = want_sha;
            // 安装完删除设备上的暂存包，避免插件包在设备上无限堆积
            params["cleanup"] = true;
            json payload;
            payload["op"] = "plugin_install";
            payload["params"] = params;
            uint32_t rid = 0;
            std::string err;
            std::string ok = callRelay([this, &devid, &payload, &err, &rid]() {
                return relay_->startSysopQuery(devid.c_str(), payload.dump(), rid, err) ? "1" : "0";
            });
            if (ok != "1") {
                finishTask("failed", err.empty() ? "安装请求下发失败" : err);
                continue;
            }
            core_->db.pluginSetPhase(id, "running", "installing", rid, "", now);
            logf_("[plugin] install %s %s -> %s rid=%u", plugin.c_str(), version.c_str(), devid.c_str(), rid);
            continue;
        }

        if (phase == "installing") {
            std::string out = callRelay([this, tid]() { return relay_->takeSysopResult((uint32_t)tid); });
            if (out.empty()) continue;
            json r = json::parse(out, nullptr, false);
            bool ok = r.is_object() && r.value("ok", false);
            if (!ok) {
                std::string err = r.is_object() ? r.value("error", std::string("执行失败")) : std::string("设备返回异常");
                finishTask("failed", err);
            } else {
                finishTask("success", "");
            }
            logf_("[plugin] %s %s %s -> %s", action.c_str(), plugin.c_str(), version.c_str(), devid.c_str());
            continue;
        }
    }
}
