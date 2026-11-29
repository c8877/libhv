// AI 会话记录：按账号隔离、永久保留（列表/新建/读取/改名/删除）。
#include "ai/ai_internal.hpp"

#include "core/api_reply.hpp"

#include <string>

using nlohmann::json;

void handleAiSessions(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string subject = aiSubject(currentActorSnapshot());
    if (subject.empty()) {
        apiError(ctx, HTTP_STATUS_UNAUTHORIZED, "请先登录管理台");
        return;
    }
    int limit = 10;
    long long before_ms = 0, before_id = 0;
    for (const auto& kv : ctx->request->query_params) {
        if (kv.first == "limit") limit = atoi(kv.second.c_str());
        else if (kv.first == "before") before_ms = atoll(kv.second.c_str());
        else if (kv.first == "before_id") before_id = atoll(kv.second.c_str());
    }
    if (limit < 1) limit = 10;
    if (limit > 100) limit = 100;
    std::string out;
    if (!d.db->aiSessionList(subject, limit, before_ms, before_id, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
        return;
    }
    ctx->send(out);
}

void handleAiSessionCreate(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string subject = aiSubject(currentActorSnapshot());
    if (subject.empty()) {
        apiError(ctx, HTTP_STATUS_UNAUTHORIZED, "请先登录管理台");
        return;
    }
    json req = json::parse(ctx->body(), nullptr, false);
    std::string title = req.is_object() ? req.value("title", std::string()) : std::string();
    long long id = 0;
    std::string err;
    if (!d.db->aiSessionCreate(subject, title, id, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "db error" : err);
        return;
    }
    json resp;
    resp["id"] = id;
    resp["title"] = title;
    resp["msg_count"] = 0;
    resp["created_ms"] = AdminDb::nowMs();
    ctx->send(resp.dump());
}

void handleAiSessionGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string subject = aiSubject(currentActorSnapshot());
    if (subject.empty()) {
        apiError(ctx, HTTP_STATUS_UNAUTHORIZED, "请先登录管理台");
        return;
    }
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "会话 id 不合法");
        return;
    }
    std::string out;
    if (!d.db->aiSessionGet(id, subject, out)) {
        apiNotFound(ctx, "会话不存在");
        return;
    }
    ctx->send(out);
}

void handleAiSessionRename(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string subject = aiSubject(currentActorSnapshot());
    if (subject.empty()) {
        apiError(ctx, HTTP_STATUS_UNAUTHORIZED, "请先登录管理台");
        return;
    }
    long long id = atoll(ctx->param("id").c_str());
    json req = json::parse(ctx->body(), nullptr, false);
    std::string title = req.is_object() ? hv::trim(req.value("title", std::string())) : std::string();
    if (id <= 0 || title.empty()) {
        apiBad(ctx, "需要会话 id 和非空标题");
        return;
    }
    std::string err;
    if (!d.db->aiSessionRename(id, subject, title, err)) {
        if (err == "会话不存在")
            apiNotFound(ctx, err);
        else
            apiBad(ctx, err.empty() ? "db error" : err);
        return;
    }
    json resp;
    resp["id"] = id;
    resp["title"] = title.size() > 80 ? title.substr(0, 80) : title;
    ctx->send(resp.dump());
}

void handleAiSessionDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string subject = aiSubject(currentActorSnapshot());
    if (subject.empty()) {
        apiError(ctx, HTTP_STATUS_UNAUTHORIZED, "请先登录管理台");
        return;
    }
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "会话 id 不合法");
        return;
    }
    std::string err;
    if (!d.db->aiSessionDelete(id, subject, err)) {
        if (err == "会话不存在")
            apiNotFound(ctx, err);
        else
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "db error" : err);
        return;
    }
    writeAuditEx(d, "ai.session.delete", "ai", subject, "ok", "删除会话 " + std::to_string(id));
    ctx->send("{\"ok\":true}");
}
