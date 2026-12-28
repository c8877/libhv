// 插件开放平台：评分与评论（列表/提交/删除本人/管理员隐藏）。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_repo.hpp"
#include "plugins/plugin_service.hpp"
#include "common/sha256.hpp"
#include "ai/ai_internal.hpp"
#include "hv/base64.h"

#include "cpputil/json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <string>

using nlohmann::json;

namespace {

bool validPluginTarget(const std::string& kind, const std::string& id) {
    return pluginrepo::validKind(kind) && pluginrepo::validId(id);
}

// 评分防刷：同一账号对同一插件一小时内最多写 20 次（进程内节流；重启清零）
bool rateLimited(long long uid, const std::string& kind, const std::string& id) {
    static std::mutex mu;
    static std::map<std::string, std::deque<long long>> hist;
    long long now = AdminDb::nowMs();
    std::lock_guard<std::mutex> lk(mu);
    std::string key = std::to_string(uid) + "|" + kind + "|" + id;
    auto& dq = hist[key];
    while (!dq.empty() && dq.front() < now - 3600 * 1000) dq.pop_front();
    if (dq.size() >= 20) return true;
    dq.push_back(now);
    return false;
}

bool loginAccountOnly(const AdminActor& a) {
    // 仅管理台已登录账号：拒绝 rtk 接入账号与 atk API Token
    if (a.id <= 0) return false;
    if (a.is_client) return false;
    if (a.token_id > 0) return false;
    return true;
}

bool readReviewImage(const AdminDeps& d, const HttpContextPtr& ctx, long long review_id) {
    if (review_id <= 0) { apiBad(ctx, "图片参数不合法"); return false; }
    const auto a = currentActorSnapshot();
    if (!hasPermIn(d, "plugin.read")) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 plugin.read 权限"); return false; }
    std::string mime, body;
    const bool manager = hasPermIn(d, "plugin.review") || hasPermIn(d, "plugin.write");
    if (!d.db->pluginReviewAttachmentGet(ctx->param("kind"), ctx->param("id"), review_id,
                                         atoll(ctx->param("attachment_id").c_str()), a.id,
                                         manager, manager, mime, body)) {
        apiNotFound(ctx, "图片不存在"); return false;
    }
    ctx->setContentType(mime.c_str());
    ctx->send(body);
    return true;
}

void handleReviewAttachment(const AdminDeps& d, const HttpContextPtr& ctx) {
    const std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) { apiBad(ctx, "kind/id 不合法"); return; }
    const auto a = currentActorSnapshot();
    if (!loginAccountOnly(a) || !hasPermIn(d, "plugin.read")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有已登录管理台账号可以上传评论图片"); return;
    }
    const std::string& body = ctx->body();
    const std::string mime = ctx->param("mime");
    int width = 0, height = 0;
    if (body.empty() || body.size() > 8 * 1024 * 1024 ||
        (mime != "image/png" && mime != "image/jpeg" && mime != "image/webp") ||
        !pluginsvc::imageMeta(body, mime, width, height)) {
        apiBad(ctx, "只支持有效的 PNG/JPEG/WebP 图片，且不超过 8 MiB"); return;
    }
    const long long review_id = atoll(ctx->param("review_id").c_str());
    json annotations = json::parse(ctx->param("annotations"), nullptr, false);
    if (!pluginsvc::validReviewAnnotations(annotations)) { apiBad(ctx, "图片标注格式或坐标不合法"); return; }
    long long aid = 0; std::string err;
    if (!d.db->pluginReviewAttachmentSave(review_id, kind, id, a.id, mime, width, height,
                                          body, annotations, aid, err)) {
        apiError(ctx, HTTP_STATUS_CONFLICT, err.empty() ? "保存图片附件失败" : err); return;
    }
    writeAudit(d, a.username, "plugin.review.attachment", "review=" + std::to_string(review_id));
    apiJson(ctx, json{{"ok", true}, {"id", aid}, {"sha256", rtutil::sha256Hex(body)},
                      {"mime", mime}, {"width", width}, {"height", height}});
}

void handleReviewFeedbackAnalyze(const AdminDeps& d, const HttpContextPtr& ctx) {
    const std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) { apiBad(ctx, "kind/id 不合法"); return; }
    const auto a = currentActorSnapshot();
    if (!loginAccountOnly(a) || !hasPermIn(d, "plugin.read")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有已登录管理台账号可以分析评论图片"); return;
    }
    const auto req = reqBodyObj(ctx);
    const long long rid = reqInt(req, "review_id", 0), aid = reqInt(req, "attachment_id", 0);
    if (rid <= 0 || aid <= 0) { apiBad(ctx, "review_id/attachment_id 不合法"); return; }
    long long developer = 0; bool exists = false; std::string role, derr;
    const bool manager = hasPermIn(d, "plugin.write") || hasPermIn(d, "plugin.review");
    if (!d.db->pluginProfileOwner(kind, id, developer, exists) || !exists ||
        (!manager && (developer <= 0 || !d.db->pluginDevMemberRole(developer, a.id, role, derr) || role.empty()))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有插件维护者可以分析该反馈"); return;
    }
    const std::string subject = aiSubject(a);
    AiProfile prof = loadAiProfile(*d.db, d.cfg->db_path, subject);
    if (!prof.ready()) { apiError(ctx, HTTP_STATUS_CONFLICT, prof.missing()); return; }
    if (prof.is_agent || prof.is_cli) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "截图分析必须使用支持多模态图片的 HTTP 视觉模型，不能使用 CLI 或 Agent 插件 provider");
        return;
    }
    json input;
    std::vector<AdminDb::ReviewImage> images;
    if (!d.db->pluginReviewAnalysisInput(kind, id, rid, input, images) || images.empty() || images.front().id != aid) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "截图已变更，请刷新反馈后重新分析"); return;
    }
    json parts = json::array({json{{"type", "text"}, {"text", json{{"feedback_text", input.at("text")},
        {"instruction", "依次查看所有编号截图，坐标为原图左上角的 0-1 归一化坐标。区分可见内容与评论文字中的推测。"}}.dump()}}});
    size_t idx = 0;
    for (const auto& image : images) {
        const auto& evidence = input.at("attachments").at(idx);
        pluginsvc::appendVisionImage(parts, ++idx, evidence, image);
    }
    const json messages = json::array({
        json{{"role", "system"}, {"content", "你是插件反馈分析器。只根据截图、红框坐标和反馈文字识别可复现的问题，返回 JSON：problem、evidence、hypotheses、acceptance。在 evidence 中引用截图编号和可见内容，不提出无证据的修改。"}},
        json{{"role", "user"}, {"content", std::move(parts)}}});
    {
        std::string event_err;
        d.db->pluginFeedbackEventAdd(rid, 0, "analysis.started", a.id,
                                     json{{"attachment_id", aid}, {"image_count", images.size()}, {"model", prof.provider}}, event_err);
    }
    json result; std::string err;
    const bool ok = aiModelJson(d, prof, messages, 2048, 0.1, 120, result, err);
    long long analysis_id = 0;
    if (!d.db->pluginFeedbackAnalysisSave(rid, 0, prof.provider, ok ? "succeeded" : "failed", input,
                                          ok ? result : json{{"error", err}}, AdminDb::nowMs(), analysis_id, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "保存反馈分析失败"); return;
    }
    {
        std::string event_err;
        d.db->pluginFeedbackEventAdd(rid, 0, ok ? "analysis.succeeded" : "analysis.failed", a.id,
                                     json{{"analysis_id", analysis_id}, {"model", prof.provider},
                                          {"attachment_id", aid}, {"image_count", images.size()},
                                          {"error", ok ? std::string() : err}}, event_err);
    }
    if (!ok) { apiError(ctx, HTTP_STATUS_BAD_GATEWAY, err.empty() ? "图片分析失败" : err); return; }
    writeAudit(d, a.username, "plugin.review.feedback.analyze", "review=" + std::to_string(rid) + " analysis=" + std::to_string(analysis_id));
    apiJson(ctx, json{{"ok", true}, {"analysis_id", analysis_id}, {"data", result}});
}

void handleReviewAttachmentImage(const AdminDeps& d, const HttpContextPtr& ctx) {
    const long long rid = atoll(ctx->param("review_id").c_str());
    if (!readReviewImage(d, ctx, rid)) return;
}

void handleReviewFeedbackConfirm(const AdminDeps& d, const HttpContextPtr& ctx) {
    const std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) { apiBad(ctx, "kind/id 不合法"); return; }
    const auto a = currentActorSnapshot();
    if (!loginAccountOnly(a) || !hasPermIn(d, "plugin.read")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有已登录管理台账号可以确认反馈分析"); return;
    }
    const auto req = reqBodyObj(ctx);
    const long long rid = reqInt(req, "review_id", 0);
    const long long aid = reqInt(req, "attachment_id", 0);
    const long long analysis_id = reqInt(req, "analysis_id", 0);
    const long long project_id = reqInt(req, "project_id", 0);
    const std::string intent = reqStr(req, "intent");
    std::string spec_sha256 = reqStr(req, "spec_sha256");
    if (rid <= 0 || aid <= 0 || analysis_id <= 0 || project_id <= 0 || intent.empty()) {
        apiBad(ctx, "反馈确认参数不完整"); return;
    }
    const bool manager = hasPermIn(d, "plugin.write") || hasPermIn(d, "plugin.review");
    long long developer = 0; bool exists = false; std::string role, err;
    if (!d.db->pluginProfileOwner(kind, id, developer, exists) || !exists ||
        (!manager && (developer <= 0 || !d.db->pluginDevMemberRole(developer, a.id, role, err) || role.empty()))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有插件维护者可以确认该反馈"); return;
    }
    std::string project_json; bool found = false;
    if (!d.db->pluginIdeProjectGet(project_id, project_json, found) || !found) {
        apiNotFound(ctx, "关联 IDE 项目不存在"); return;
    }
    const json project = json::parse(project_json, nullptr, false);
    if (!project.is_object() || project.value("kind", std::string()) != kind ||
        project.value("plugin_id", std::string()) != id ||
        (!manager && project.value("owner_user_id", 0LL) != a.id)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "反馈确认不能使用其他插件或账号的 IDE 项目"); return;
    }
    if (spec_sha256.empty() && project.contains("spec") && project["spec"].is_object())
        spec_sha256 = rtutil::sha256Hex(project["spec"].dump());
    if (spec_sha256.empty()) { apiBad(ctx, "IDE 项目没有可确认的源码基线"); return; }
    long long confirmation_id = 0; json out;
    if (!d.db->pluginFeedbackConfirmationCreate(kind, id, rid, aid, analysis_id, project_id, a.id,
                                                intent, spec_sha256, confirmation_id, out, err)) {
        apiError(ctx, HTTP_STATUS_CONFLICT, err.empty() ? "反馈分析已失效，请重新分析" : err); return;
    }
    {
        std::string event_err;
        d.db->pluginFeedbackEventAdd(rid, 0, "analysis.confirmed", a.id,
                                     json{{"analysis_id", analysis_id}, {"attachment_id", aid},
                                          {"confirmation_id", confirmation_id}, {"project_id", project_id},
                                          {"intent", intent}}, event_err);
    }
    writeAudit(d, a.username, "plugin.review.feedback.confirm",
               "review=" + std::to_string(rid) + " analysis=" + std::to_string(analysis_id) +
               " confirmation=" + std::to_string(confirmation_id));
    apiJson(ctx, json{{"ok", true}, {"data", out}});
}

void handleReviewFeedbackHistory(const AdminDeps& d, const HttpContextPtr& ctx) {
    const long long rid = atoll(ctx->param("review_id").c_str());
    if (rid <= 0 || !hasPermIn(d, "plugin.read")) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 plugin.read 权限"); return; }
    const bool manager = hasPermIn(d, "plugin.review") || hasPermIn(d, "plugin.write");
    json out;
    if (!d.db->pluginFeedbackHistory(ctx->param("kind"), ctx->param("id"), rid, manager, out)) {
        apiNotFound(ctx, "反馈历史不存在或无权访问"); return;
    }
    apiJson(ctx, json{{"ok", true}, {"data", out}});
}

void handleReviewsList(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    if (!hasPermIn(d, "plugin.read")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 plugin.read 权限");
        return;
    }
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 20;
    if (page_size > 50) page_size = 50;
    AdminActor a = currentActorSnapshot();
    bool include_hidden = hasPermIn(d, "plugin.review") || hasPermIn(d, "plugin.write");
    std::string out;
    const long long review_id = atoll(ctx->param("review_id").c_str());
    if (!d.db->pluginReviewsList(kind, id, page, page_size, include_hidden, a.id, out, review_id)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询评论失败");
        return;
    }
    auto result = json::parse(out, nullptr, false);
    if (!result.is_object()) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "评论数据损坏");
        return;
    }
    apiJson(ctx, result);
}

void handleFeedbackProjects(const AdminDeps& d, const HttpContextPtr& ctx) {
    const auto kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) { apiBad(ctx, "kind/id 不合法"); return; }
    const auto a = currentActorSnapshot();
    const bool manage = hasPermIn(d, "plugin.write");
    long long developer = 0;
    bool exists = false;
    if (!d.db->pluginProfileOwner(kind, id, developer, exists)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询插件归属失败");
        return;
    }
    if (!exists) { apiNotFound(ctx, "插件不存在"); return; }
    std::string role, err;
    if (!manage && (developer <= 0 || !d.db->pluginDevMemberRole(developer, a.id, role, err) || role.empty())) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只能采纳所属插件的反馈");
        return;
    }
    json projects;
    if (!d.db->pluginIdeFeedbackProjects(kind, id, manage ? 0 : a.id, a.id, a.token_id, projects)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询插件 IDE 项目失败");
        return;
    }
    for (auto& p : projects)
        if (p.contains("session_target") && !ownsDevidIn(d, reqStr(p["session_target"], "devid")))
            p.erase("session_target");
    apiJson(ctx, json{{"ok", true}, {"data", projects}});
}

void handleReviewUpsert(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    AdminActor a = currentActorSnapshot();
    if (!loginAccountOnly(a)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有已登录管理台账号可以评分（不支持接入账号或 API Token）");
        return;
    }
    if (!hasPermIn(d, "plugin.read")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 plugin.read 权限");
        return;
    }
    json req = reqBodyObj(ctx);
    int score = (int)reqInt(req, "score", 0);
    std::string content = reqStr(req, "content");
    std::string version = reqStr(req, "version");
    std::vector<AdminDb::ReviewImage> images;
    const bool legacy_image = req.contains("image_base64") || req.contains("image_mime") || req.contains("annotations");
    const bool replace_images = req.contains("images") || legacy_image;
    if (replace_images) {
        if (req.contains("images") && legacy_image) { apiBad(ctx, "请使用同一种截图提交格式"); return; }
        const json entries = legacy_image ? json::array({req}) : std::move(req["images"]);
        if (!entries.is_array() || entries.size() > AdminDb::kReviewImageCount) {
            apiBad(ctx, "每条评论最多添加 6 张截图"); return;
        }
        size_t incoming_bytes = 0;
        for (const auto& entry : entries) {
            if (!entry.is_object()) { apiBad(ctx, "截图格式不合法"); return; }
            AdminDb::ReviewImage image;
            image.annotations = entry.value("annotations", json::array());
            if (!pluginsvc::validReviewAnnotations(image.annotations)) { apiBad(ctx, "图片标注格式或坐标不合法"); return; }
            if (!legacy_image && entry.contains("id")) {
                image.id = reqInt(entry, "id", 0);
                if (image.id <= 0 || entry.contains("image_base64") || entry.contains("image_mime")) {
                    apiBad(ctx, "已有截图引用不合法"); return;
                }
            } else {
                image.mime = reqStr(entry, "image_mime");
                const auto base64 = entry.find("image_base64");
                if (base64 == entry.end() || !base64->is_string()) { apiBad(ctx, "缺少截图内容"); return; }
                const auto& encoded = base64->get_ref<const std::string&>();
                if (encoded.empty() || encoded.size() > (AdminDb::kReviewImageBytes + 2u) / 3u * 4u || encoded.size() % 4u ||
                    encoded.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") != std::string::npos) {
                    apiBad(ctx, "截图编码不合法或单张超过 8 MiB"); return;
                }
                image.bytes = hv::Base64Decode(encoded.c_str(), (unsigned)encoded.size());
                if (image.bytes.empty() || image.bytes.size() > AdminDb::kReviewImageBytes ||
                    !pluginsvc::imageMeta(image.bytes, image.mime, image.width, image.height)) {
                    apiBad(ctx, "只支持有效的 PNG/JPEG/WebP 图片，单张不超过 8 MiB"); return;
                }
                incoming_bytes += image.bytes.size();
                if (incoming_bytes > AdminDb::kReviewTotalBytes) { apiBad(ctx, "截图总大小不能超过 16 MiB"); return; }
            }
            images.push_back(std::move(image));
        }
    }
    if (score < 1 || score > 5) {
        apiBad(ctx, "评分必须是 1-5 星");
        return;
    }
    if (content.size() > 1000) {
        apiBad(ctx, "评论内容最多 1000 字");
        return;
    }
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    const json* p = pluginsvc::findProfile(catalog, kind, id);
    if (!p) {
        apiNotFound(ctx, "插件不存在");
        return;
    }
    std::string state = p->value("state", std::string("published"));
    if (state != "published") {
        apiBad(ctx, "只能评价已发布的插件");
        return;
    }
    if (rateLimited(a.id, kind, id)) {
        apiError(ctx, HTTP_STATUS_TOO_MANY_REQUESTS, "操作过于频繁，请稍后再试");
        return;
    }
    long long review_id = 0;
    if (!d.db->pluginReviewUpsert(kind, id, a.id, a.username, score, content, version, err,
                                  review_id, replace_images ? &images : nullptr)) {
        apiBad(ctx, err.empty() ? "写入评分失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.review.rate",
               "rate " + kind + "/" + id + " score=" + std::to_string(score));
    std::string out;
    json resp = json{{"ok", true}};
    if (d.db->pluginReviewsList(kind, id, 1, 20, false, a.id, out)) {
        json j = json::parse(out, nullptr, false);
        if (j.is_object()) {
            resp["data"] = j;
            resp["summary"] = j.value("summary", json::object());
            resp["mine"] = j.contains("mine") ? j["mine"] : json(nullptr);
            resp["review_id"] = review_id;
        }
    }
    apiJson(ctx, resp);
}

void handleReviewDeleteMine(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    AdminActor a = currentActorSnapshot();
    if (!loginAccountOnly(a)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有已登录管理台账号可以删除评分");
        return;
    }
    std::string err;
    if (!d.db->pluginReviewDeleteMine(kind, id, a.id, err)) {
        apiBad(ctx, err.empty() ? "删除评分失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.review.delete", "delete mine " + kind + "/" + id);
    apiJson(ctx, json{{"ok", true}});
}

void handleReviewSetStatus(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    long long rid = atoll(ctx->param("review_id").c_str());
    if (!validPluginTarget(kind, id) || rid <= 0) {
        apiBad(ctx, "参数不合法");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string status = reqStr(req, "status");
    if (status != "visible" && status != "hidden") {
        apiBad(ctx, "status 只能是 visible/hidden");
        return;
    }
    std::string err;
    if (!d.db->pluginReviewSetStatus(kind, id, rid, status, err)) {
        apiBad(ctx, err.empty() ? "更新评论状态失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.review.moderate",
               "review " + std::to_string(rid) + " " + kind + "/" + id + " -> " + status);
    apiJson(ctx, json{{"ok", true}});
}

} // namespace

void AdminServer::registerPluginReviewsRoutes() {
    AdminDeps d = deps();
    onRoute(d, "plugin.publish|plugin.write", "GET", "/api/v1/plugins/:kind/:id/feedback-projects",
            ::handleFeedbackProjects);
    onRoute(d, "auth", "GET", "/api/v1/plugins/:kind/:id/reviews", ::handleReviewsList);
    onRoute(d, "auth", "POST", "/api/v1/plugins/:kind/:id/reviews", ::handleReviewUpsert);
    onRoute(d, "auth", "POST", "/api/v1/plugins/:kind/:id/reviews/:review_id/attachments", ::handleReviewAttachment);
    onRoute(d, "auth", "GET", "/api/v1/plugins/:kind/:id/reviews/:review_id/attachments/:attachment_id", ::handleReviewAttachmentImage);
    onRoute(d, "auth", "GET", "/api/v1/plugins/:kind/:id/reviews/:review_id/feedback-history", ::handleReviewFeedbackHistory);
    onRoute(d, "auth", "POST", "/api/v1/plugins/:kind/:id/reviews/:review_id/feedback-analyze", ::handleReviewFeedbackAnalyze);
    onRoute(d, "auth", "POST", "/api/v1/plugins/:kind/:id/reviews/:review_id/feedback-confirm", ::handleReviewFeedbackConfirm);
    onRoute(d, "auth", "DELETE", "/api/v1/plugins/:kind/:id/reviews/mine",
            ::handleReviewDeleteMine);
    onRoute(d, "plugin.review|plugin.write", "PATCH",
            "/api/v1/plugins/:kind/:id/reviews/:review_id", ::handleReviewSetStatus);
}
