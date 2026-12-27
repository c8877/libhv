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

bool imageMeta(const std::string& body, const std::string& mime, int& width, int& height) {
    width = height = 0;
    if (mime == "image/png") {
        if (body.size() < 33 || body.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) != 0) return false;
        auto be32 = [&](size_t p) { return (int)((unsigned char)body[p] << 24 | (unsigned char)body[p + 1] << 16 |
                                                   (unsigned char)body[p + 2] << 8 | (unsigned char)body[p + 3]); };
        size_t p = 8; bool have_ihdr = false, have_iend = false;
        while (p + 12 <= body.size()) {
            const size_t len = (size_t)(unsigned int)be32(p);
            if (len > body.size() - p - 12) return false;
            const size_t data = p + 8;
            const std::string type = body.substr(p + 4, 4);
            if (!have_ihdr) {
                if (type != "IHDR" || len != 13) return false;
                width = be32(data); height = be32(data + 4);
                have_ihdr = true;
            }
            if (type == "IEND") {
                if (len != 0) return false;
                have_iend = true;
                break;
            }
            p += 12 + len;
        }
        if (!have_ihdr || !have_iend) return false;
    } else if (mime == "image/webp") {
        if (body.size() < 16 || body.compare(0, 4, "RIFF", 4) != 0 || body.compare(8, 4, "WEBP", 4) != 0) return false;
        const unsigned int riff_size = (unsigned int)(unsigned char)body[4] | ((unsigned int)(unsigned char)body[5] << 8) |
                                       ((unsigned int)(unsigned char)body[6] << 16) | ((unsigned int)(unsigned char)body[7] << 24);
        if (riff_size < 8 || (size_t)riff_size + 8 > body.size()) return false;
        const std::string chunk = body.substr(12, 4);
        const unsigned int chunk_size = (unsigned int)(unsigned char)body[16] | ((unsigned int)(unsigned char)body[17] << 8) |
                                       ((unsigned int)(unsigned char)body[18] << 16) | ((unsigned int)(unsigned char)body[19] << 24);
        if ((size_t)chunk_size > body.size() - 20) return false;
        if (chunk == "VP8X") {
            if (chunk_size < 10) return false;
            width = 1 + (unsigned char)body[24] + ((unsigned char)body[25] << 8) + ((unsigned char)body[26] << 16);
            height = 1 + (unsigned char)body[27] + ((unsigned char)body[28] << 8) + ((unsigned char)body[29] << 16);
        } else if (chunk == "VP8 " ) {
            if (chunk_size < 10 || (unsigned char)body[23] != 0x9d || (unsigned char)body[24] != 0x01 || (unsigned char)body[25] != 0x2a) return false;
            width = ((unsigned char)body[26] | ((unsigned char)body[27] << 8)) & 0x3fff;
            height = ((unsigned char)body[28] | ((unsigned char)body[29] << 8)) & 0x3fff;
        } else if (chunk == "VP8L") {
            if (chunk_size < 5 || (unsigned char)body[20] != 0x2f) return false;
            width = 1 + ((unsigned char)body[21] | (((unsigned char)body[22] & 0x3f) << 8));
            height = 1 + ((((unsigned char)body[22] >> 6) | ((unsigned char)body[23] << 2) | (((unsigned char)body[24] & 0x0f) << 10)));
        } else return false;
    } else if (mime == "image/jpeg") {
        if (body.size() < 4 || (unsigned char)body[0] != 0xff || (unsigned char)body[1] != 0xd8) return false;
        size_t p = 2; bool have_sof = false, have_eoi = false;
        while (p + 4 < body.size()) {
            if ((unsigned char)body[p++] != 0xff) continue;
            while (p < body.size() && (unsigned char)body[p] == 0xff) ++p;
            if (p >= body.size()) break;
            unsigned char marker = (unsigned char)body[p++];
            if (marker == 0xd8 || marker == 0xd9 || (marker >= 0xd0 && marker <= 0xd7)) continue;
            if (p + 2 > body.size()) break;
            int len = ((unsigned char)body[p] << 8) | (unsigned char)body[p + 1];
            if (len < 2 || p + len > body.size()) break;
            const bool sof = (marker >= 0xc0 && marker <= 0xc3) || (marker >= 0xc5 && marker <= 0xc7) ||
                             (marker >= 0xc9 && marker <= 0xcb) || (marker >= 0xcd && marker <= 0xcf);
            if (sof && len >= 7) {
                height = ((unsigned char)body[p + 3] << 8) | (unsigned char)body[p + 4];
                width = ((unsigned char)body[p + 5] << 8) | (unsigned char)body[p + 6];
                have_sof = true;
                break;
            }
            p += len;
        }
        if (body.size() < 2 || (unsigned char)body[body.size() - 2] != 0xff || (unsigned char)body[body.size() - 1] != 0xd9) return false;
        have_eoi = true;
        if (!have_sof || !have_eoi) return false;
    } else return false;
    return width > 0 && height > 0 && width <= 12000 && height <= 12000;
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
        !imageMeta(body, mime, width, height)) {
        apiBad(ctx, "只支持有效的 PNG/JPEG/WebP 图片，且不超过 8 MiB"); return;
    }
    const long long review_id = atoll(ctx->param("review_id").c_str());
    json annotations = json::parse(ctx->param("annotations"), nullptr, false);
    if (annotations.is_discarded() || !annotations.is_array() || annotations.size() > 16) { apiBad(ctx, "图片标注格式不合法"); return; }
    for (const auto& box : annotations) {
        if (!box.is_object() || box.value("shape_type", std::string("rect")) != "rect" ||
            box.value("color", std::string("#ff0000")) != "#ff0000" || box.value("label", std::string()).size() > 120) {
            apiBad(ctx, "图片标注格式不合法"); return;
        }
        const double x = box.value("x", -1.0), y = box.value("y", -1.0);
        const double w = box.value("width", -1.0), h = box.value("height", -1.0);
        if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > 1.000001 || y + h > 1.000001) {
            apiBad(ctx, "图片标注坐标必须在 0-1 范围内"); return;
        }
    }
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
    std::string mime, image;
    if (!d.db->pluginReviewAttachmentGet(kind, id, rid, aid, a.id, manager, manager, mime, image)) {
        apiNotFound(ctx, "图片不存在或无权访问"); return;
    }
    const std::string subject = aiSubject(a);
    AiProfile prof = loadAiProfile(*d.db, d.cfg->db_path, subject);
    if (!prof.ready()) { apiError(ctx, HTTP_STATUS_CONFLICT, prof.missing()); return; }
    if (prof.is_agent || prof.is_cli) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "截图分析必须使用支持多模态图片的 HTTP 视觉模型，不能使用 CLI 或 Agent 插件 provider");
        return;
    }
    std::string attachment_sha256, annotations_json, meta_mime;
    int image_width = 0, image_height = 0;
    if (!d.db->pluginReviewAttachmentMeta(kind, id, rid, aid, attachment_sha256,
                                          annotations_json, meta_mime, image_width, image_height) ||
        meta_mime != mime || attachment_sha256 != rtutil::sha256Hex(image)) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "截图标注证据已失效，请重新上传并分析");
        return;
    }
    const json annotations = json::parse(annotations_json, nullptr, false);
    if (annotations.is_discarded() || !annotations.is_array()) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "截图标注数据损坏，请重新上传并分析");
        return;
    }
    const json annotation_evidence = json{
        {"coordinate_space", "normalized"},
        {"image_width", image_width},
        {"image_height", image_height},
        {"rectangles", annotations},
    };
    const std::string text = reqStr(req, "text");
    const json prompt_context = json{
        {"feedback_text", text},
        {"red_rectangle_evidence", annotation_evidence},
        {"instruction", "优先检查红框区域。坐标为相对于原图左上角的 0-1 归一化坐标；区分截图中真实可见内容与评论文字中的推测。"},
    };
    const std::string data_url = "data:" + mime + ";base64," +
                                 hv::Base64Encode(reinterpret_cast<const unsigned char*>(image.data()), (unsigned int)image.size());
    json messages = json::array({json{{"role", "system"}, {"content", "你是插件反馈分析器。只根据截图、红框坐标证据和文字反馈识别可复现的界面或功能问题，返回 JSON：problem、evidence、hypotheses、acceptance。必须在 evidence 中说明红框对应的可见内容；不要提出未被证据支持的修改。"}},
                                 json{{"role", "user"}, {"content", json::array({
                                     json{{"type", "text"}, {"text", prompt_context.dump()}},
                                     json{{"type", "image_url"}, {"image_url", json{{"url", data_url}}}},
                                 })}}});
    {
        std::string event_err;
        d.db->pluginFeedbackEventAdd(rid, 0, "analysis.started", a.id,
                                     json{{"attachment_id", aid}, {"model", prof.provider}, {"mime", mime}}, event_err);
    }
    json result; std::string err;
    const bool ok = aiModelJson(d, prof, messages, 2048, 0.1, 120, result, err);
    const json input{{"review_id", rid}, {"attachment_id", aid}, {"sha256", rtutil::sha256Hex(image)},
                      {"mime", mime}, {"text", text}, {"red_rectangle_evidence", annotation_evidence},
                      {"annotation_evidence_sha256", rtutil::sha256Hex(annotation_evidence.dump())}};
    long long analysis_id = 0;
    if (!d.db->pluginFeedbackAnalysisSave(rid, 0, prof.provider, ok ? "succeeded" : "failed", input,
                                          ok ? result : json{{"error", err}}, AdminDb::nowMs(), analysis_id, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "保存反馈分析失败"); return;
    }
    {
        std::string event_err;
        d.db->pluginFeedbackEventAdd(rid, 0, ok ? "analysis.succeeded" : "analysis.failed", a.id,
                                     json{{"analysis_id", analysis_id}, {"model", prof.provider},
                                          {"mime", mime}, {"attachment_id", aid},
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
    AdminDb::ReviewImage review_image;
    const AdminDb::ReviewImage* review_image_ptr = nullptr;
    if (req.contains("image_base64") || req.contains("image_mime") || req.contains("annotations")) {
        const std::string mime = reqStr(req, "image_mime");
        const std::string encoded = reqStr(req, "image_base64");
        json annotations = req.contains("annotations") && req["annotations"].is_array()
            ? req["annotations"] : json::array();
        const std::string image = hv::Base64Decode(encoded.c_str(), (unsigned)encoded.size());
        int width = 0, height = 0;
        if (encoded.empty() || image.empty() || image.size() > 8 * 1024 * 1024 ||
            (mime != "image/png" && mime != "image/jpeg" && mime != "image/webp") ||
            !imageMeta(image, mime, width, height) || annotations.size() > 16) {
            apiBad(ctx, "只支持有效的 PNG/JPEG/WebP 图片，且不超过 8 MiB");
            return;
        }
        for (const auto& box : annotations) {
            if (!box.is_object() || box.value("shape_type", std::string("rect")) != "rect" ||
                box.value("color", std::string("#ff0000")) != "#ff0000" ||
                box.value("label", std::string()).size() > 120) {
                apiBad(ctx, "图片标注格式不合法"); return;
            }
            const double x = box.value("x", -1.0), y = box.value("y", -1.0);
            const double w = box.value("width", -1.0), h = box.value("height", -1.0);
            if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > 1.000001 || y + h > 1.000001) {
                apiBad(ctx, "图片标注坐标必须在 0-1 范围内"); return;
            }
        }
        review_image.mime = mime;
        review_image.bytes = image;
        review_image.width = width;
        review_image.height = height;
        review_image.annotations = annotations;
        review_image_ptr = &review_image;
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
                                  review_id, review_image_ptr, false)) {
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
