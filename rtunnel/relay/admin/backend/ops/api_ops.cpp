// 操作面：踢会话 / 设备下线 / 审计查询 / 停机
#include "core/admin_server.hpp"
#include "core/api_input.hpp"
#include "core/api_reply.hpp"
#include "cpputil/json.hpp"

#include <set>
#include <signal.h>

using nlohmann::json;

// 踢一条转发会话：先按设备授权判断归属，再让数据面双侧 RESET。
// 路由在 api_streams.cpp 登记（DELETE /api/v1/streams/:a_sid，连接页的「踢掉」）。
void handleKickStream(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    uint32_t a_sid = (uint32_t)atoi(ctx->param("a_sid").c_str());
    bool all = !devScopeRestricted();
    std::vector<std::string> mine = myDevidsOf(d);
    int found = 0;   // 0 不存在 / 1 已踢 / 2 不在授权范围
    callRelayVia(d, [d, a_sid, &found, all, mine]() {
        std::string owner;
        if (!d.relay->streamOwnerDevid(a_sid, owner)) return std::string();
        if (!all && std::find(mine.begin(), mine.end(), owner) == mine.end()) {
            found = 2;
            return std::string();
        }
        found = d.relay->kickStream(a_sid) ? 1 : 0;
        return std::string();
    });
    if (found == 2) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    if (!found) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "stream not found");
        return;
    }
    writeAudit(d, role, "streams.kick", "a_sid=" + std::to_string(a_sid));
    json j;
    j["a_sid"] = a_sid;
    j["kicked"] = true;
    apiJson(ctx, j);
}

// 批量下线：一次请求处理完，逐台回结果。前端据此显示「成功 N 台 / 失败 M 台」。
// 越权的设备不投递到数据面，单独标记；离线设备不是错误，只是「无需下线」。
void handleBatchKickAgents(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& /*role*/) {
    json req = reqBodyObj(ctx);
    std::vector<std::string> devids;
    std::string err;
    if (!parseDevids(req, devids, err)) {
        apiBad(ctx, err);
        return;
    }
    std::set<std::string> allowed;
    std::set<std::string> denied;
    for (const auto& devid : devids) {
        if (ownsDevidIn(d, devid)) allowed.insert(devid);
        else denied.insert(devid);
    }
    std::vector<std::string> want(allowed.begin(), allowed.end());
    std::vector<std::string> kicked;
    if (!want.empty()) {
        if (d.relay == nullptr) {
            apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, "relay 未就绪，请稍后重试");
            return;
        }
        std::string rc = callRelayVia(d, [d, &want, &kicked]() {
            d.relay->kickAgents(want, kicked);
            return std::string();
        });
        if (rc.find("\"error\"") != std::string::npos) {
            writeAuditEx(d, "agents.batch-kick", "device", std::to_string(devids.size()) + " 台",
                         "error", "relay=" + rc.substr(0, 120));
            apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, "relay 暂不可用，请稍后重试");
            return;
        }
    }
    std::set<std::string> done(kicked.begin(), kicked.end());
    json items = json::array();
    int ok = 0;
    int failed = 0;
    for (const auto& devid : devids) {
        json it;
        it["devid"] = devid;
        if (denied.count(devid)) {
            it["ok"] = false;
            it["error"] = "不在授权范围";
            ++failed;
        } else if (done.count(devid)) {
            it["ok"] = true;
            ++ok;
        } else {
            it["ok"] = false;
            it["error"] = "设备不在线";
            ++failed;
        }
        items.push_back(it);
    }
    json resp;
    resp["items"] = items;
    resp["ok"] = ok;
    resp["failed"] = failed;
    resp["total"] = (int)devids.size();
    writeAuditEx(d, "agents.batch-kick", "device", std::to_string(devids.size()) + " 台",
                 ok > 0 ? "ok" : "error",
                 "ok=" + std::to_string(ok) + " failed=" + std::to_string(failed));
    apiJson(ctx, resp);
}

// 路由在 api_agents.cpp 登记（/api/v1/agents/:devid/kick）
void handleKickAgent(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
        return;
    }
    int found = 0;
    callRelayVia(d, [d, &devid, &found]() {
        found = d.relay->kickAgent(devid.c_str()) ? 1 : 0;
        return std::string();
    });
    if (!found) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "device not online");
        return;
    }
    writeAudit(d, role, "agents.kick", devid);
    json j;
    j["devid"] = devid;
    j["kicked"] = true;
    apiJson(ctx, j);
}

static void handleAudit(const AdminDeps& d, const HttpContextPtr& ctx) {
    // 默认最近 200 条；页面一次要一屏以上的历史时传 limit（上限 ring 的 1000 条）
    int limit = atoi(ctx->param("limit").c_str());
    if (limit <= 0) limit = 200;
    if (limit > 1000) limit = 1000;
    ctx->send(d.audit->tailJson(limit));
}

static void handleShutdown(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    writeAudit(d, role, "shutdown", "requested");
    ctx->send("{\"draining\":true}");
    // 在 relay 线程复用 SIGTERM 的 drain 路径；drain 期间 admin 线程仍可写回响应
    callRelayVia(d, [d]() {
        d.relay->onShutdown(SIGTERM);
        return std::string();
    });
}

// ---- 路由注册（与上面的 handler 同一模块）----
// 踢会话/踢设备的路径分别在 api_streams、api_agents 登记，这里只管审计与停机。
void AdminServer::registerOpsRoutes() {
    AdminDeps d = deps();
    onRoute(d, "audit.read", "GET", "/api/v1/audit", ::handleAudit);
    onRoute(d, "system.update", "GET", "/api/v1/relay/self-update",
            ::handleRelaySelfUpdateStatus);
    onRoute(d, "system.update", "POST", "/api/v1/relay/self-update",
            ::handleRelaySelfUpdateApply);
    onRoleRoute(d, "system.shutdown", "POST", "/api/v1/shutdown", ::handleShutdown);
}
