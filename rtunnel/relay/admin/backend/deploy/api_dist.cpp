// 分发任务：创建、查询、重试、取消、延长 + 后台调度
#include "core/admin_server.hpp"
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
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return;
    }
    std::string file = req.value("file", "");
    std::string sub = req.value("dir", "");
    std::string kind = req.value("kind", "file");
    std::string version = req.value("version", "");
    int force = req.value("force", false) ? 1 : 0;
    std::vector<std::string> devids;
    if (req.contains("devids") && req["devids"].is_array()) {
        for (auto& v : req["devids"]) if (v.is_string()) devids.push_back(v.get<std::string>());
    }
    long long now = AdminDb::nowMs();
    long long start = req.value("start_at_ms", now);
    long long deadline = req.value("deadline_at_ms", start + 24LL * 3600 * 1000);
    int max_retries = req.value("max_retries", 3);
    if (kind != "file" && kind != "ota") {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"kind must be file|ota\"}");
        return;
    }
    if (kind == "ota" && !otaVersionValid(version)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad version\"}");
        return;
    }
    if (file.empty() || !adminValidRepoPath(file) ||
        sub.size() > 128 || sub.find("..") != std::string::npos || (!sub.empty() && sub[0] == '/')) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad file or dir\"}");
        return;
    }
    if (devids.empty() || devids.size() > 200) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"devids required (1-200)\"}");
        return;
    }
    for (const auto& devid : devids) {
        if (!ownsDevidIn(d, devid)) {
            ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
            ctx->send("{\"error\":\"forbidden device: " + devid + "\"}");
            return;
        }
    }
    if (deadline <= start || deadline - start > 30LL * 86400 * 1000) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad time window (max 30 days)\"}");
        return;
    }
    if (max_retries < 0 || max_retries > 10) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"max_retries 0-10\"}");
        return;
    }
    std::string path;
    struct stat st{};
    if (d.cfg->file_dir.empty() || !adminRepoPath(d.cfg->file_dir, file, path) ||
        stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"file not found\"}");
        return;
    }
    if (kind == "ota" && (long long)st.st_size > 64LL * 1024 * 1024) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"agent binary too large (max 64MB)\"}");
        return;
    }
    std::string sha = adminSha256File(path);
    // 仓库路径可能带子目录（如 agent/xxx.tar.gz）：传输只带文件名，子目录作为设备侧目标目录
    size_t slash = file.rfind('/');
    if (slash != std::string::npos && sub.empty()) sub = file.substr(0, slash);
    std::string batch = (kind == "ota" ? "o" : "b") + std::to_string(now) + "-" + AdminDb::randomHex(3);
    std::vector<long long> ids;
    std::string bad;
    for (auto& devid : devids) {
        bool online = callRelayVia(d, [d, &devid]() {
            return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
        }) == "1";
        // 普通分发保持原语义：离线设备直接跳过；OTA 允许先入队等上线
        if (!online && kind == "file") { bad += (bad.empty() ? "" : ",") + devid; continue; }
        std::string base = callRelayVia(d, [d, &devid]() { return d.relay->fileDirOf(devid.c_str()); });
        std::string target = base.empty() ? ("/" + sub) : (base + (sub.empty() ? "" : "/" + sub));
        std::string status;
        std::string note;
        if (kind == "ota") {
            int cap = online ? atoi(callRelayVia(d, [d, &devid]() {
                return std::to_string(d.relay->agentOtaCap(devid.c_str()));
            }).c_str()) : -1;
            std::string cur = online ? callRelayVia(d, [d, &devid]() {
                return d.relay->agentVersion(devid.c_str());
            }) : std::string();
            if (cap == 0) {
                status = "unsupported";
                note = "agent does not support ota";
            } else if (!force && !cur.empty() && cur == version) {
                status = "conflict";
                note = "already at version " + version;
            } else if (!force && d.db->distOtaSucceeded(devid, version)) {
                status = "conflict";
                note = "already upgraded to " + version;
            } else if (d.db->distOtaActive(devid)) {
                status = "conflict";
                note = "another ota task is active";
            } else {
                status = (start <= now) ? "queued" : "scheduled";
            }
        } else {
            bool dup = d.db->distAlreadyPushed(devid, sha);
            status = dup ? "conflict" : ((start <= now) ? "queued" : "scheduled");
            if (dup) note = "file already pushed";
        }
        long long id = 0;
        if (!d.db->distInsert(batch, devid, file, (long long)st.st_size, sha, sub, target,
                            status, start, deadline, max_retries, actor.username,
                            kind, version, &id)) {
            ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
            ctx->send("{\"error\":\"db error\"}");
            return;
        }
        if (!note.empty()) d.db->distUpdate(id, status, note, 0, 0, 0, 0, 0);
        ids.push_back(id);
    }
    if (ids.empty()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"all devices offline: " + bad + "\"}");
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
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"db error\"}");
        return;
    }
    ctx->send(j);
}


static void handleDistGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string j;
    if (!d.db->distGet(id, j)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"not found\"}");
        return;
    }
    auto task = json::parse(j, nullptr, false);
    if (task.is_discarded() || !ownsDevidIn(d, task.value("devid", std::string()))) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    ctx->send(j);
}


static void handleDistRetry(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    std::string js;
    if (!d.db->distGet(id, js)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"not found\"}");
        return;
    }
    auto j = json::parse(js);
    if (!ownsDevidIn(d, j.value("devid", std::string()))) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    long long now = AdminDb::nowMs();
    std::string st = j.value("status", "");
    std::string kind = j.value("kind", std::string("file"));
    bool can = (st == "failed") ||
               (kind == "ota" && (st == "timeout" || st == "conflict" ||
                                  st == "unsupported" || st == "canceled"));
    if (!can) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"task status not retryable\"}");
        return;
    }
    if (now >= j.value("deadline_at_ms", 0LL)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"deadline passed, extend not available for failed\"}");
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
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"not found\"}");
        return;
    }
    auto j = json::parse(js);
    if (!ownsDevidIn(d, j.value("devid", std::string()))) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    std::string st = j.value("status", "");
    bool active = (st == "running");
    if (!active && st != "scheduled" && st != "queued") {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"task status not cancelable\"}");
        return;
    }
    uint32_t tid = (uint32_t)j.value("relay_tid", 0);
    if (st == "running" && tid) {
        callRelayVia(d, [d, tid]() { return d.relay->cancelFilePush(tid) ? "1" : "0"; });
    }
    d.db->distUpdate(id, "canceled", "canceled", j.value("sent", 0LL), 0, AdminDb::nowMs(), 0,
                   j.value("retry_count", 0));
    writeAudit(d, actor.username, "distribution.cancel", std::to_string(id));
    ctx->send("{\"ok\":true}");
}


static void handleDistVerify(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    std::string js;
    if (!d.db->distGet(id, js)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"not found\"}");
        return;
    }
    auto j = json::parse(js);
    if (!ownsDevidIn(d, j.value("devid", std::string()))) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    if (j.value("status", "") != "conflict") {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"only conflict tasks can verify/force\"}");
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
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"" + err + "\"}");
        return;
    }
    std::string acc;
    for (int i = 0; i < 30 && acc.empty(); ++i) {
        usleep(100000);
        acc = callRelayVia(d, [d, cid]() { return d.relay->takeCheckResult(cid); });
    }
    if (acc.empty()) {
        ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
        ctx->send("{\"error\":\"device check timeout\"}");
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
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"not found\"}");
        return;
    }
    auto j = json::parse(js);
    if (!ownsDevidIn(d, j.value("devid", std::string()))) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    auto req = json::parse(ctx->body(), nullptr, false);
    long long nd = req.is_discarded() ? 0 : req.value("deadline_at_ms", 0LL);
    long long now = AdminDb::nowMs();
    long long old = j.value("deadline_at_ms", 0LL);
    long long start = j.value("start_at_ms", 0LL);
    if (j.value("status", "") != "timeout" || j.value("extend_count", 0) != 0) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"only timeout tasks can extend once\"}");
        return;
    }
    if (nd <= now || nd > old + 24LL * 3600 * 1000 || nd > start + 30LL * 86400 * 1000) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad new deadline\"}");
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
