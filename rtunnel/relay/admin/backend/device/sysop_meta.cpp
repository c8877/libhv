// 系统运维元数据接口：条目显示名称与备注（存 relay，不写设备）。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "device/agents_internal.hpp"

#include "cpputil/json.hpp"

#include <cctype>
#include <ctime>
#include <string>

using nlohmann::json;

namespace {

// 与前端 sysop 面板的 scope 一致；新增分类时两边一起改
const char* const kScopes[] = {"ip", "gpio", "usb", "users", "fw", "rtc"};

std::string trimStr(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

bool validScope(const std::string& s) {
    for (size_t i = 0; i < sizeof(kScopes) / sizeof(kScopes[0]); ++i) {
        if (s == kScopes[i]) return true;
    }
    return false;
}

// 条目 key 来自设备回报的 ifname / GPIO 号 / USB 节点 / 用户名 / 防火墙后端
bool validKey(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

long long nowMs() {
    return (long long)time(NULL) * 1000;
}

} // namespace

int handleSysopMetaGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return HTTP_STATUS_FORBIDDEN;
    }
    std::string raw;
    if (!d.db->sysopMetaList(devid, raw)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "read failed");
        return HTTP_STATUS_INTERNAL_SERVER_ERROR;
    }
    json items = json::parse(raw, nullptr, false);
    if (items.is_discarded()) items = json::array();
    json out;
    out["items"] = items;
    ctx->send(out.dump());
    return HTTP_STATUS_OK;
}

int handleSysopMetaPut(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return HTTP_STATUS_FORBIDDEN;
    }
    json req = reqBodyObj(ctx);
    std::string scope = trimStr(reqStr(req, "scope"));
    std::string key = trimStr(reqStr(req, "key"));
    std::string name = trimStr(reqStr(req, "name"));
    std::string note = trimStr(reqStr(req, "note"));
    if (!validScope(scope)) {
        apiBad(ctx, "invalid scope");
        return HTTP_STATUS_BAD_REQUEST;
    }
    if (!validKey(key)) {
        apiBad(ctx, "invalid key");
        return HTTP_STATUS_BAD_REQUEST;
    }
    if (name.size() > 40) {
        apiBad(ctx, "名称最多 40 个字符");
        return HTTP_STATUS_BAD_REQUEST;
    }
    if (note.size() > 400) {
        apiBad(ctx, "备注最多 400 个字符");
        return HTTP_STATUS_BAD_REQUEST;
    }

    std::string who = currentActorSnapshot().username;
    if (who.empty()) who = "anonymous";
    std::string err;
    if (!d.db->sysopMetaSet(devid, scope, key, name, note, who, nowMs(), err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "write failed" : err);
        return HTTP_STATUS_INTERNAL_SERVER_ERROR;
    }
    writeAudit(d, who, "device.sysop.meta",
               devid + " " + scope + "/" + key + (name.empty() && note.empty() ? " cleared" : " set"));

    json out;
    out["ok"] = true;
    if (name.empty() && note.empty()) {
        out["item"] = nullptr;
    } else {
        json item;
        item["scope"] = scope;
        item["key"] = key;
        item["name"] = name;
        item["note"] = note;
        item["updated_by"] = who;
        item["updated_ms"] = nowMs();
        out["item"] = item;
    }
    ctx->send(out.dump());
    return HTTP_STATUS_OK;
}
