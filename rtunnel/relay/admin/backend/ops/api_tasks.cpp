// 统一任务接口：/api/v1/tasks 跨 kind 列出、查看详情与事件。
//
// 逐 kind 的写接口仍保留（/api/v1/distributions、/api/v1/relay-sync/tasks、
// /api/v1/deploy/jobs），这里只读。权限按 kind 映射到各自的读权限点：
// file/ota -> file.read，relay -> relay.read，deploy -> deploy.read；
// 设备类任务再套设备范围，部署作业是主机维度，不套。
#include "core/admin_server.hpp"

#include "cpputil/json.hpp"

#include <string>
#include <vector>

using nlohmann::json;

namespace {

bool kindIsDevice(const std::string& kind) {
    return kind == "file" || kind == "ota" || kind == "relay";
}

bool kindReadable(const AdminDeps& d, const std::string& kind) {
    if (kind == "file" || kind == "ota") return hasPermIn(d, "file.read");
    if (kind == "relay") return hasPermIn(d, "relay.read");
    if (kind == "deploy") return hasPermIn(d, "deploy.read");
    return false;
}

std::vector<std::string> readableKinds(const AdminDeps& d) {
    std::vector<std::string> kinds;
    if (hasPermIn(d, "file.read")) {
        kinds.push_back("file");
        kinds.push_back("ota");
    }
    if (hasPermIn(d, "relay.read")) kinds.push_back("relay");
    if (hasPermIn(d, "deploy.read")) kinds.push_back("deploy");
    return kinds;
}

bool inDevScope(const std::vector<std::string>& devids, const std::string& devid) {
    for (const auto& x : devids)
        if (x == devid) return true;
    return false;
}

void handleTaskList(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::vector<std::string> kinds = readableKinds(d);
    std::string kind = ctx->param("kind");
    if (!kind.empty()) {
        std::vector<std::string> one;
        for (const auto& k : kinds)
            if (k == kind) one.push_back(k);
        kinds.swap(one);
    }
    std::vector<std::string> devids;
    bool scoped = devScopeRestricted();
    if (scoped) devids = myDevidsOf(d);
    int page = atoi(ctx->param("page").c_str());
    int per_page = atoi(ctx->param("per_page").c_str());
    TaskQuery tq;
    tq.kinds = kinds;
    tq.status = ctx->param("status");
    tq.q = ctx->param("q");
    tq.batch = ctx->param("batch");
    tq.sort = ctx->param("sort");
    // 与旧的 /distributions 一致：dir=1 升序，其余降序
    tq.dir = ctx->param("dir") == "1" ? 1 : -1;
    tq.devids = devids;
    tq.dev_scoped = scoped;
    std::string out;
    int total = 0;
    if (!d.db->taskList(tq, page, per_page, out, total)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"db error\"}");
        return;
    }
    json j = json::parse(out, nullptr, false);
    if (j.is_discarded()) j = json::array();
    json resp;
    resp["items"] = j;
    resp["total"] = total;
    resp["page"] = page > 0 ? page : 1;
    resp["page_size"] = per_page > 0 ? per_page : 20;
    ctx->send(resp.dump());
}

// 单条任务：先判 kind 的读权限，再判设备范围；越权按不存在处理，不泄露存在性
static bool loadVisibleTask(const AdminDeps& d, const HttpContextPtr& ctx, json& task) {
    long long id = atoll(ctx->param("id").c_str());
    std::string out;
    if (id <= 0 || !d.db->taskGet(id, out)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"任务不存在\"}");
        return false;
    }
    task = json::parse(out, nullptr, false);
    if (task.is_discarded()) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"任务不存在\"}");
        return false;
    }
    std::string kind = task.value("kind", std::string());
    if (!kindReadable(d, kind)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"任务不存在\"}");
        return false;
    }
    if (kindIsDevice(kind) && devScopeRestricted() && !inDevScope(myDevidsOf(d), task.value("target", std::string()))) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"任务不存在\"}");
        return false;
    }
    return true;
}

void handleTaskSummary(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::vector<std::string> devids;
    bool scoped = devScopeRestricted();
    if (scoped) devids = myDevidsOf(d);
    std::string out;
    if (!d.db->taskSummary(readableKinds(d), devids, scoped, out)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"db error\"}");
        return;
    }
    ctx->send(out);
}

void handleTaskGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    json task;
    if (!loadVisibleTask(d, ctx, task)) return;
    std::string ev;
    if (d.db->taskEvents(task.value("id", 0LL), 200, ev)) {
        json arr = json::parse(ev, nullptr, false);
        task["events"] = arr.is_discarded() ? json::array() : arr;
    } else {
        task["events"] = json::array();
    }
    ctx->send(task.dump());
}

void handleTaskEvents(const AdminDeps& d, const HttpContextPtr& ctx) {
    json task;
    if (!loadVisibleTask(d, ctx, task)) return;
    std::string out;
    int limit = atoi(ctx->param("limit").c_str());
    if (!d.db->taskEvents(task.value("id", 0LL), limit, out)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"db error\"}");
        return;
    }
    ctx->send(out);
}

}  // namespace

void AdminServer::registerTaskRoutes() {
    AdminDeps d = deps();
    // 混合列表：权限在 handler 里按 kind 求，路由只要求已登录
    onRoute(d, "auth", "GET", "/api/v1/tasks", handleTaskList);
    onRoute(d, "auth", "GET", "/api/v1/tasks/summary", handleTaskSummary);
    onRoute(d, "auth", "GET", "/api/v1/tasks/:id", handleTaskGet);
    onRoute(d, "auth", "GET", "/api/v1/tasks/:id/events", handleTaskEvents);
}
