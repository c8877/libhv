// 分指标采样配置与实时查询
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "cpputil/json.hpp"
#include "common/gzip_util.hpp"

using nlohmann::json;

bool pushMetricSeriesConfigIn(const AdminDeps& d, const std::string& devid) {
    std::string list;
    if (!d.db->metricSeriesList(devid, list)) return false;
    auto rows = json::parse(list, nullptr, false);
    if (rows.is_discarded() || !rows.is_array()) return false;
    long long rev = 0;
    json out;
    json arr = json::array();
    for (auto& r : rows) {
        rev = std::max(rev, r.value("revision", (long long)0));
        json s;
        s["series"] = r.value("series", "");
        s["enabled"] = r.value("enabled", true);
        s["interval_sec"] = r.value("interval_sec", 5);
        s["points"] = r.value("points", 720);
        arr.push_back(s);
    }
    out["revision"] = rev;
    out["series"] = arr;
    return d.relay->pushMetricCfg(devid.c_str(), out.dump());
}

void adminMetricSeriesCfgGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    std::string st = d.relay->takeMetricStatus(devid);
    auto sj = nlohmann::json::parse(st, nullptr, false);
    if (!sj.is_discarded() && sj.value("applied", false)) {
        d.db->metricSeriesAck(devid, sj.value("revision", (long long)0));
    }
    std::string out;
    d.db->metricSeriesList(devid, out);
    pushMetricSeriesConfigIn(d, devid);
    ctx->send(out);
}

void adminMetricSeriesCfgPut(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    auto body = json::parse(ctx->body(), nullptr, false);
    if (body.is_discarded() || !body.is_array() || body.empty()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad config");
        return;
    }
    AdminActor actor = currentActorSnapshot();
    long long rev = 0;
    std::string err;
    if (!d.db->metricSeriesPut(devid, body.dump(), actor.username, rev, err)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, err);
        return;
    }
    writeAudit(d, actor.username, "metrics.series_config", devid);
    pushMetricSeriesConfigIn(d, devid);
    std::string out;
    d.db->metricSeriesList(devid, out);
    ctx->send(out);
}

void adminMetricSeriesData(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    std::string series = ctx->param("series");
    std::string since = ctx->param("since_ts");
    if (series.empty()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "series required");
        return;
    }
    json q;
    q["series"] = series;
    q["since_ts"] = since.empty() ? 0LL : atoll(since.c_str());
    uint32_t rid = 0;
    std::string err;
    std::string ok = callRelayVia(d, [d, &devid, &q, &rid, &err]() {
        return d.relay->startMetricQuery(devid.c_str(), q.dump(), rid, err) ? "1" : "0";
    });
    if (ok != "1") {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, err);
        return;
    }
    std::string data;
    for (int i = 0; i < 30 && data.empty(); ++i) {
        usleep(100000);
        data = callRelayVia(d, [d, rid]() { return d.relay->takeMetricData(rid); });
    }
    if (data.empty()) {
        apiError(ctx, HTTP_STATUS_GATEWAY_TIMEOUT, "timeout");
        return;
    }
    std::string ae = ctx->header("Accept-Encoding");
    bool accepts_gzip = ae.find("gzip") != std::string::npos;
    if (data[0] == '\1' && data.size() > 1) {
        if (accepts_gzip) {
            // agent 已是完整 gzip 流，直接作为 HTTP gzip 响应，避免 relay 解压再压缩
            ctx->response->headers["Content-Encoding"] = "gzip";
            ctx->response->headers["Vary"] = "Accept-Encoding";
            ctx->response->content_type = APPLICATION_JSON;
            ctx->send(data.substr(1));
            return;
        }
        std::string plain;
        if (!gzipDecompress(data.data() + 1, data.size() - 1, plain)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "gunzip failed");
            return;
        }
        data.swap(plain);
    } else if (data[0] == '\0') {
        data.erase(0, 1);
    } else {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "bad metric payload");
        return;
    }
    ctx->response->content_type = APPLICATION_JSON;
    ctx->send(data);
}
