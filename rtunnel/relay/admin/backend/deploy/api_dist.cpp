// 分发任务：创建、查询、重试、取消、延长 + 后台调度
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "core/api_input.hpp"
#include "deploy/dist_plan.hpp"
#include "core/hash_util.hpp"
#include "common/logging.hpp"
#include "cpputil/json.hpp"

#include <sys/stat.h>
#include <unistd.h>
#include <ctype.h>
#include <thread>
#include <chrono>


using nlohmann::json;


static bool otaVersionValid(const std::string& v) {
    if (v.empty() || v.size() > 40) return false;
    for (char c : v) {
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == '+')) return false;
    }
    return true;
}

static void handleDistCreate(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    json req;
    if (!reqObj(ctx, req)) return;
    std::string file = req.value("file", "");
    std::string sub = req.value("dir", "");
    std::string kind = req.value("kind", "file");
    std::string version = req.value("version", "");
    int force = req.value("force", false) ? 1 : 0;
    std::vector<std::string> devids;
    std::string err;
    long long now = AdminDb::nowMs();
    long long start = 0, deadline = 0;
    int max_retries = 0;
    if (kind != "file" && kind != "ota") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "kind must be file|ota");
        return;
    }
    if (kind == "ota" && !otaVersionValid(version)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad version");
        return;
    }
    if (file.empty() || !adminValidRepoPath(file) ||
        sub.size() > 128 || sub.find("..") != std::string::npos || (!sub.empty() && sub[0] == '/')) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad file or dir");
        return;
    }
    if (!parseDevids(req, devids, err)) {
        apiBad(ctx, err);
        return;
    }
    if (!ownsAllDevids(d, devids, err)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden device: " + err);
        return;
    }
    if (!parseTimeWindow(req, now, start, deadline, err) ||
        !parseRetries(req, max_retries, err)) {
        apiBad(ctx, err);
        return;
    }
    std::string path;
    struct stat st{};
    if (d.cfg->file_dir.empty() || !adminRepoPath(d.cfg->file_dir, file, path) ||
        stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "file not found");
        return;
    }
    if (kind == "ota" && (long long)st.st_size > 64LL * 1024 * 1024) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "agent binary too large (max 64MB)");
        return;
    }
    std::string sha = adminSha256File(path);
    // 仓库路径可能带子目录（如 agent/xxx.tar.gz）：传输只带文件名，子目录作为设备侧目标目录
    size_t slash = file.rfind('/');
    if (slash != std::string::npos && sub.empty()) sub = file.substr(0, slash);
    std::string batch = (kind == "ota" ? "o" : "b") + std::to_string(now) + "-" + AdminDb::randomHex(3);
    distplan::Params pp;
    pp.kind = kind;
    pp.sub = sub;
    pp.version = version;
    pp.start = start;
    pp.now = now;
    pp.force = force != 0;
    std::vector<long long> ids;
    std::string bad;
    for (auto& devid : devids) {
        // 事实：在线状态、设备接收目录、OTA 能力/版本、是否已推过。
        // 这里只做查询，判定全部交给 distplan::plan（纯函数，可单测）。
        distplan::Facts f;
        f.devid = devid;
        f.online = callRelayVia(d, [d, &devid]() {
            return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
        }) == "1";
        // 离线且非 OTA 的行会被 plan 判成 skip，不必再去问设备目录
        if (f.online || kind == "ota") {
            f.file_dir = callRelayVia(d, [d, &devid]() { return d.relay->fileDirOf(devid.c_str()); });
        }
        if (kind == "ota") {
            f.ota_cap = f.online ? atoi(callRelayVia(d, [d, &devid]() {
                return std::to_string(d.relay->agentOtaCap(devid.c_str()));
            }).c_str()) : -1;
            if (f.online) {
                f.agent_version = callRelayVia(d, [d, &devid]() { return d.relay->agentVersion(devid.c_str()); });
            }
            // 与原来的短路顺序一致：force 时不查「已升级过」，但「另一个 OTA 在跑」始终查
            if (!pp.force && f.agent_version != version) f.ota_succeeded = d.db->distOtaSucceeded(devid, version);
            f.ota_active = d.db->distOtaActive(devid);
        } else if (f.online) {
            // 离线会被判 skip，这一行不会插，不必查重
            f.file_pushed = d.db->distAlreadyPushed(devid, sha);
        }

        distplan::Row row = distplan::plan(pp, f);
        if (row.skip) { bad += (bad.empty() ? "" : ",") + devid; continue; }

        long long id = 0;
        if (!d.db->distInsert(batch, devid, file, (long long)st.st_size, sha, sub, row.target,
                            row.status, start, deadline, max_retries, actor.username,
                            kind, version, &id)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
            return;
        }
        if (!row.note.empty()) d.db->distUpdate(id, row.status, row.note, 0, 0, 0, 0, 0);
        ids.push_back(id);
    }
    if (ids.empty()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "all devices offline: " + bad);
        return;
    }
    writeAudit(d, actor.username, kind == "ota" ? "ota.create" : "distribution.create",
          batch + " file=" + file + " n=" + std::to_string(ids.size()));
    json out;
    out["batch_id"] = batch;
    out["kind"] = kind;
    out["tasks"] = ids;
    out["size"] = (long long)st.st_size;
    if (!bad.empty()) out["skipped_offline"] = bad;
    if (kind == "ota") out["version"] = version;
    int conflicts = 0;
    for (auto id : ids) {
        std::string tj;
        if (d.db->distGet(id, tj)) {
            auto tjx = json::parse(tj, nullptr, false);
            if (!tjx.is_discarded() && tjx.value("status", "") == "conflict") conflicts++;
        }
    }
    out["conflicts"] = conflicts;
    ctx->response->status_code = HTTP_STATUS_ACCEPTED;
    ctx->send(out.dump());
}


static void handleDistList(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string status = ctx->param("status");
    std::string q = ctx->param("q");
    std::string batch = ctx->param("batch");
    std::string kind = ctx->param("kind");
    std::string sort = ctx->param("sort");
    if (sort.size() > 32) sort.clear();
    int dir = atoi(ctx->param("dir").c_str());
    dir = dir > 0 ? 1 : (dir < 0 ? -1 : 0);
    int page = atoi(ctx->param("page").c_str());
    int per = atoi(ctx->param("per_page").c_str());
    if (page < 1) page = 1;
    if (per < 1 || per > 100) per = 20;
    std::string arr;
    int total = 0;
    std::vector<std::string> devs;
    if (devScopeRestricted()) {
        devs = myDevidsOf(d);
        if (devs.empty()) {
            ctx->send("{\"total\":0,\"page\":" + std::to_string(page) +
                      ",\"per_page\":" + std::to_string(per) + ",\"items\":[]}");
            return;
        }
    }
    d.db->distList(status, q, batch, kind, devs, sort, dir, page, per, arr, total);
    ctx->send("{\"total\":" + std::to_string(total) + ",\"page\":" + std::to_string(page) +
              ",\"per_page\":" + std::to_string(per) + ",\"items\":" + arr + "}");
}


static void handleDistSummary(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::vector<std::string> devs;
    if (devScopeRestricted()) {
        devs = myDevidsOf(d);
        if (devs.empty()) {
            ctx->send("{\"all\":0,\"active\":0,\"done\":0,\"failed\":0,\"conflict\":0}");
            return;
        }
    }
    std::string j;
    if (!d.db->distSummary(devs, j)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
        return;
    }
    ctx->send(j);
}


static void handleDistGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string j;
    if (!d.db->distGet(id, j)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "not found");
        return;
    }
    auto task = json::parse(j, nullptr, false);
    if (task.is_discarded() || !ownsDevidIn(d, task.value("devid", std::string()))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    ctx->send(j);
}


static void handleDistRetry(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    std::string js;
    if (!d.db->distGet(id, js)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "not found");
        return;
    }
    auto j = json::parse(js);
    if (!ownsDevidIn(d, j.value("devid", std::string()))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    long long now = AdminDb::nowMs();
    std::string st = j.value("status", "");
    std::string kind = j.value("kind", std::string("file"));
    bool can = (st == "failed") ||
               (kind == "ota" && (st == "timeout" || st == "conflict" ||
                                  st == "unsupported" || st == "canceled"));
    if (!can) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "task status not retryable");
        return;
    }
    if (now >= j.value("deadline_at_ms", 0LL)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "deadline passed, extend not available for failed");
        return;
    }
    int retry = j.value("retry_count", 0) + 1;
    d.db->distUpdate(id, "queued", "", j.value("sent", 0LL), 0, 0, 0, retry);
    writeAudit(d, actor.username, "distribution.retry", std::to_string(id));
    ctx->send("{\"ok\":true,\"retry_count\":" + std::to_string(retry) + "}");
}


static void handleDistCancel(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    std::string js;
    if (!d.db->distGet(id, js)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "not found");
        return;
    }
    auto j = json::parse(js);
    if (!ownsDevidIn(d, j.value("devid", std::string()))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    std::string st = j.value("status", "");
    bool active = (st == "running");
    if (!active && st != "scheduled" && st != "queued") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "task status not cancelable");
        return;
    }
    uint32_t tid = (uint32_t)j.value("relay_tid", 0);
    std::string phase = j.value("phase", std::string());
    // 传输中和 OTA 安装用的是两套 tid：除了 transfer，其余阶段都要走 cancelOtaApply，
    // 否则取消一个 OTA 会拿推送的 tid 去解一个不存在的传输（返回 false、什么也没停）。
    if (st == "running" && tid) {
        if (phase.empty()) {
            callRelayVia(d, [d, tid]() { return d.relay->cancelFilePush(tid) ? "1" : "0"; });
        } else {
            callRelayVia(d, [d, tid]() { return d.relay->cancelOtaApply(tid) ? "1" : "0"; });
        }
    }
    d.db->taskSetCanceled(id, "canceled");
    writeAudit(d, actor.username, "distribution.cancel",
               std::to_string(id) + (phase.empty() ? "" : " phase=" + phase));
    // 安装一旦开始（installing/confirming），agent 侧已无法中止：这里只能把任务置终态、
    // 停止继续跟踪，设备仍可能完成这次升级并重启。如实回给调用方，别让人以为升级被取消了。
    if (phase == "installing" || phase == "confirming") {
        logf_e_("[dist] task %lld 在 %s 阶段被取消，设备可能仍会完成本次升级", id, phase.c_str());
        ctx->send("{\"ok\":true,\"note\":\"安装已开始，设备可能仍会完成本次升级\"}");
        return;
    }
    ctx->send("{\"ok\":true}");
}


static void handleDistVerify(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    std::string js;
    if (!d.db->distGet(id, js)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "not found");
        return;
    }
    auto j = json::parse(js);
    if (!ownsDevidIn(d, j.value("devid", std::string()))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    if (j.value("status", "") != "conflict") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "only conflict tasks can verify/force");
        return;
    }
    std::string devid = j.value("devid", std::string());
    std::string dir = j.value("sub_dir", std::string());
    std::string name = j.value("file_name", std::string());
    std::string want = j.value("file_sha", std::string());
    uint32_t cid = 0;
    std::string err;
    std::string started = callRelayVia(d, [d, &devid, &dir, &name, &err, &cid]() {
        return d.relay->startFileCheck(devid.c_str(), dir.c_str(), name.c_str(), cid, err) ? "1" : "0";
    });
    if (started != "1") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, err);
        return;
    }
    std::string acc;
    for (int i = 0; i < 30 && acc.empty(); ++i) {
        usleep(100000);
        acc = callRelayVia(d, [d, cid]() { return d.relay->takeCheckResult(cid); });
    }
    if (acc.empty()) {
        apiError(ctx, HTTP_STATUS_GATEWAY_TIMEOUT, "device check timeout");
        return;
    }
    auto a = json::parse(acc, nullptr, false);
    bool exists = !a.is_discarded() && a.value("exists", false);
    std::string got = a.is_discarded() ? std::string() : a.value("sha256", std::string());
    long long now = AdminDb::nowMs();
    if (exists && !want.empty() && got == want) {
        d.db->distUpdate(id, "success", "", j.value("file_size", 0LL), 0, now, 0,
                       j.value("retry_count", 0));
        writeAudit(d, actor.username, "distribution.verify_same", std::to_string(id));
        ctx->send("{\"ok\":true,\"same\":true,\"status\":\"success\"}");
        return;
    }
    d.db->distUpdate(id, "queued", "device file differs; queued", 0, 0, 0, 0,
                   j.value("retry_count", 0));
    writeAudit(d, actor.username, "distribution.verify_diff", std::to_string(id) + " exists=" +
          (exists ? "1" : "0"));
    ctx->send("{\"ok\":true,\"same\":false,\"exists\":" + std::string(exists ? "true" : "false") +
              ",\"status\":\"queued\"}");
}


static void handleDistExtend(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    std::string js;
    if (!d.db->distGet(id, js)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "not found");
        return;
    }
    auto j = json::parse(js);
    if (!ownsDevidIn(d, j.value("devid", std::string()))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    json req = reqBodyObj(ctx);
    long long nd = req.is_discarded() ? 0 : req.value("deadline_at_ms", 0LL);
    long long now = AdminDb::nowMs();
    long long old = j.value("deadline_at_ms", 0LL);
    long long start = j.value("start_at_ms", 0LL);
    if (j.value("status", "") != "timeout" || j.value("extend_count", 0) != 0) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "only timeout tasks can extend once");
        return;
    }
    if (nd <= now || nd > old + 24LL * 3600 * 1000 || nd > start + 30LL * 86400 * 1000) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad new deadline");
        return;
    }
    d.db->distExtend(id, nd);
    writeAudit(d, actor.username, "distribution.extend", std::to_string(id) + " -> " + std::to_string(nd));
    ctx->send("{\"ok\":true,\"deadline_at_ms\":" + std::to_string(nd) + "}");
}



// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerDistRoutes() {
    AdminDeps d = deps();
    onRoute(d, "dist.read", "GET", "/api/v1/distributions", handleDistList);
    onRoute(d, "dist.read", "GET", "/api/v1/distributions/summary", handleDistSummary);
    onRoute(d, "dist.read", "GET", "/api/v1/distributions/:id", handleDistGet);

    onActorRoute(d, "dist.write", "POST", "/api/v1/distributions", handleDistCreate);
    onActorRoute(d, "dist.write", "POST", "/api/v1/distributions/:id/retry", handleDistRetry);
    onActorRoute(d, "dist.write", "POST", "/api/v1/distributions/:id/cancel", handleDistCancel);
    onActorRoute(d, "dist.write", "POST", "/api/v1/distributions/:id/verify", handleDistVerify);
    onActorRoute(d, "dist.write", "POST", "/api/v1/distributions/:id/force", handleDistVerify);
    onActorRoute(d, "dist.write", "POST", "/api/v1/distributions/:id/extend", handleDistExtend);
}
