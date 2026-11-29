// 操作面：踢会话 / 设备下线 / 审计查询 / 停机
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "cpputil/json.hpp"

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
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    if (!found) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"stream not found\"}");
        return;
    }
    writeAudit(d, role, "streams.kick", "a_sid=" + std::to_string(a_sid));
    json j;
    j["a_sid"] = a_sid;
    j["kicked"] = true;
    ctx->send(j.dump());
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
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device not online\"}");
        return;
    }
    writeAudit(d, role, "agents.kick", devid);
    json j;
    j["devid"] = devid;
    j["kicked"] = true;
    ctx->send(j.dump());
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
    onRoleRoute(d, "system.shutdown", "POST", "/api/v1/shutdown", ::handleShutdown);
}
