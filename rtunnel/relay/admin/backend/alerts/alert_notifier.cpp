// 告警：设备离线/恢复、证书到期、分发任务失败 → webhook。
// 采集与发送都在 alertLoop 这一个受管 worker 里，不阻塞 relay 与 HTTP 线程。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "core/admin_util.hpp"

#include "web/admin_tls.hpp"
#include "common/logging.hpp"
#include "cpputil/json.hpp"

#include "util/base64.h"
#include "http/client/HttpClient.h"

#include "openssl/hmac.h"

#include <ctype.h>
#include <set>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vector>

using nlohmann::json;

namespace {

// ---------------------------------------------------------------- 加密/编码

// HMAC-SHA256 直接用 OpenSSL，避免自己拼 ipad/opad
void hmacSha256(const std::string& key, const std::string& msg, uint8_t out[32]) {
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), (int)key.size(),
         (const unsigned char*)msg.data(), msg.size(), out, &len);
    if (len != 32) memset(out, 0, 32);
}

std::string hmacHex(const std::string& key, const std::string& msg) {
    uint8_t mac[32];
    hmacSha256(key, msg, mac);
    static const char* hex = "0123456789abcdef";
    std::string s;
    s.reserve(64);
    for (size_t i = 0; i < sizeof(mac); ++i) {
        s += hex[mac[i] >> 4];
        s += hex[mac[i] & 0x0f];
    }
    return s;
}

std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0f];
        }
    }
    return out;
}

std::string isoTime(long long ms) {
    time_t t = (time_t)(ms / 1000);
    struct tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

long long wallMs() { return (long long)time(NULL) * 1000; }

std::string relayName() {
    char host[128] = {0};
    if (gethostname(host, sizeof(host) - 1) != 0 || !host[0]) return "rtunnel-relay";
    return host;
}


} // namespace

// ---------------------------------------------------------------- 采集

void alertEnqueueIn(const AdminDeps& d, const AlertEvent& ev) {
    {
        std::lock_guard<std::mutex> lk(d.alert->mu);
        if (d.alert->q.size() >= 256) d.alert->q.pop_front();   // 队列有界，避免内存涨
        d.alert->q.push_back(ev);
    }
    // 事件流：告警本身与 webhook 无关（webhook 关掉也要能订阅）
    json j;
    j["event"] = ev.event;
    j["level"] = ev.level;
    j["title"] = ev.title;
    j["text"] = ev.text;
    if (!ev.details.empty()) {
        json d = json::parse(ev.details, nullptr, false);
        if (!d.is_discarded() && d.is_object()) {
            for (auto it = d.begin(); it != d.end(); ++it) j[it.key()] = it.value();
        }
    }
    d.bus->publish("alert", j.dump());
    // 落库供「告警」页查看与确认：事件流只推给当前打开页面的人，刷新就没了
    d.db->alertInsert(wallMs(), ev.event, ev.level, ev.title, ev.text, ev.details);
    // 自愈：同一条告警驱动规则匹配（匹配失败不影响告警本身）
    playbookOnAlertIn(d, ev);
}

void notifyTaskFailedIn(const AdminDeps& d, long long id, const std::string& devid,
                         const std::string& status, const std::string& err,
                         const std::string& kind) {
    if (!d.settings->intOf("alert.task_fail", 1)) return;
    AlertEvent ev;
    ev.key = "task:" + std::to_string(id) + ":" + status;
    ev.event = "task.failed";
    ev.level = (status == "timeout") ? "warning" : "critical";
    const char* kind_text = "分发任务";
    if (kind == "ota") kind_text = "OTA 任务";
    else if (kind == "relay") kind_text = "中继下发任务";
    else if (kind == "deploy") kind_text = "部署作业";
    ev.title = std::string(kind_text) + status;
    ev.text = "任务 #" + std::to_string(id) + " → " + devid + " " + status;
    if (!err.empty()) ev.text += "：" + err;
    json det;
    det["task_id"] = id;
    det["devid"] = devid;
    det["status"] = status;
    det["kind"] = kind;
    det["error"] = err;
    ev.details = det.dump();
    alertEnqueueIn(d, ev);
}

// 设备在线表：每次快照更新；消失超过阈值发一次离线，恢复时发一次上线
static void alertCheckDevicesIn(const AdminDeps& d, long long now_ms) {
    if (!d.settings->intOf("alert.device_offline", 1)) return;
    int after_s = d.settings->intOf("alert.offline_after_s", 120);
    if (after_s < 1) after_s = 1;

    // 在线设备只取 devid 与心跳时间：简报就够，不必为 10 万设备构造完整状态
    std::set<std::string> online;
    callRelayVia(d, [d, &online]() {
        for (const auto& one : d.relay->deviceBriefs()) {
            if (!one.devid.empty()) online.insert(one.devid);
        }
        return std::string("1");
    });

    std::vector<AlertEvent> out;
    {
        std::lock_guard<std::mutex> lk(d.alert->mu);
        for (auto& dev : online) {
            auto it = d.alert->agent_online.find(dev);
            bool was_offline = (it != d.alert->agent_online.end() && it->second == 0);
            d.alert->agent_seen[dev] = now_ms;
            d.alert->agent_online[dev] = 1;
            if (was_offline) {
                AlertEvent ev;
                ev.key = "device.online:" + dev;
                ev.event = "device.online";
                ev.level = "info";
                ev.title = "设备恢复在线";
                ev.text = "设备 " + dev + " 已重新连接 relay";
                json det;
                det["devid"] = dev;
                ev.details = det.dump();
                out.push_back(ev);
            }
        }
        for (auto& kv : d.alert->agent_online) {
            if (kv.second != 1) continue;
            if (online.count(kv.first)) continue;
            long long seen = d.alert->agent_seen.count(kv.first) ? d.alert->agent_seen[kv.first] : 0;
            if (now_ms - seen < (long long)after_s * 1000) continue;
            kv.second = 0;
            AlertEvent ev;
            ev.key = "device.offline:" + kv.first;
            ev.event = "device.offline";
            ev.level = "warning";
            ev.title = "设备离线";
            ev.text = "设备 " + kv.first + " 已离线超过 " + std::to_string(after_s) + " 秒";
            json det;
            det["devid"] = kv.first;
            det["offline_ms"] = now_ms - seen;
            ev.details = det.dump();
            out.push_back(ev);
        }
        // 首次采集只建基线，不对“启动前就离线”的设备刷屏
        bool baseline = !d.alert->baseline_done;
        d.alert->baseline_done = true;
        if (baseline) out.clear();
    }
    for (auto& e : out) alertEnqueueIn(d, e);
}

static void alertCheckCertsIn(const AdminDeps& d, long long now_ms) {
    int warn = d.settings->intOf("alert.cert_warn_days", 30);
    int crit = d.settings->intOf("alert.cert_crit_days", 7);
    if (warn < 1) warn = 1;
    if (crit < 1) crit = 1;
    if (crit > warn) crit = warn;

    std::vector<AlertEvent> out;

    struct Item {
        std::string san;
        std::string role;
        long long expire_ms = 0;
    };
    std::vector<Item> items;

    if (!d.cfg->cert_dir.empty()) {
        FILE* fp = fopen((d.cfg->cert_dir + "/index.txt").c_str(), "r");
        if (fp) {
            char line[512];
            while (fgets(line, sizeof(line), fp)) {
                char san[128] = {0}, role[32] = {0};
                unsigned long long serial = 0, issue = 0, expire = 0;
                if (sscanf(line, "%127[^|]|%31[^|]|%llu|%llu|%llu",
                           san, role, &serial, &issue, &expire) != 5) {
                    continue;
                }
                Item it;
                it.san = san;
                it.role = role;
                it.expire_ms = (long long)expire;
                items.push_back(it);
            }
            fclose(fp);
        }
    }
    if (!d.alert->admin_cert_path.empty()) {
        int days = 0;
        if (admin_tls_cert_days_left(d.alert->admin_cert_path, days)) {
            Item it;
            it.san = "admin-console";
            it.role = "admin";
            it.expire_ms = now_ms + (long long)days * 86400 * 1000;
            items.push_back(it);
        }
    }

    {
        std::lock_guard<std::mutex> lk(d.alert->mu);
        for (auto& it : items) {
            if (it.expire_ms <= 0) continue;
            long long left_ms = it.expire_ms - now_ms;
            long long left_days = left_ms / 86400000;
            int level = left_days <= crit ? 2 : (left_days <= warn ? 1 : 0);
            if (level == 0) continue;
            std::string key = "cert:" + it.san + ":" + std::to_string(it.expire_ms) + ":" +
                              std::to_string(level);
            if (d.alert->cert_level[key]) continue;
            d.alert->cert_level[key] = 1;
            AlertEvent ev;
            ev.key = key;
            ev.event = "cert.expiring";
            ev.level = level == 2 ? "critical" : "warning";
            ev.title = level == 2 ? "证书即将过期（严重）" : "证书即将过期";
            ev.text = "证书 " + it.san + "（" + it.role + "）剩余 " +
                      std::to_string(left_days) + " 天";
            json det;
            det["san"] = it.san;
            det["role"] = it.role;
            det["expire_ms"] = it.expire_ms;
            det["days_left"] = left_days;
            ev.details = det.dump();
            ev.cooldown_s = 86400;
            out.push_back(ev);
        }
        // 保留最近 4096 条去重记录，防止无限增长
        while (d.alert->cert_level.size() > 4096) d.alert->cert_level.erase(d.alert->cert_level.begin());
    }
    for (auto& e : out) alertEnqueueIn(d, e);
}

// ---------------------------------------------------------------- 发送

static bool alertSendIn(const AdminDeps& d, const AlertEvent& ev) {
    if (!d.settings->intOf("alert.enabled", 0)) return false;
    std::string url = d.settings->strOf("alert.webhook_url", "");
    if (url.empty()) return false;

    int cooldown = ev.cooldown_s > 0 ? ev.cooldown_s : d.settings->intOf("alert.cooldown_s", 300);
    long long now = wallMs();
    {
        std::lock_guard<std::mutex> lk(d.alert->mu);
        auto it = d.alert->last_sent.find(ev.key);
        if (it != d.alert->last_sent.end() && now - it->second < (long long)cooldown * 1000) return false;
        d.alert->last_sent[ev.key] = now;
        d.alert->last_try_ms = now;
    }

    std::string kind = d.settings->strOf("alert.kind", "generic");
    std::string secret = d.settings->strOf("alert.webhook_secret", "");
    std::string relay = relayName();
    std::string body;
    std::string sign_header, sign_value;

    std::string content = "### " + ev.title + "\n> 级别: " + ev.level + " · 时间: " +
                          isoTime(now) + " · relay: " + relay + "\n\n" + ev.text;

    if (kind == "wecom") {
        json j;
        j["msgtype"] = "markdown";
        j["markdown"]["content"] = content;
        body = j.dump();
    } else if (kind == "dingtalk") {
        json j;
        j["msgtype"] = "markdown";
        j["markdown"]["title"] = ev.title;
        j["markdown"]["text"] = content;
        body = j.dump();
        if (!secret.empty()) {
            std::string ts = std::to_string(now);
            uint8_t mac[32];
            std::string msg = ts + "\n" + secret;
            hmacSha256(secret, msg, mac);
            std::string sign = hv::Base64Encode(mac, sizeof(mac));
            url += (url.find('?') == std::string::npos ? "?" : "&");
            url += "timestamp=" + ts + "&sign=" + urlEncode(sign);
        }
    } else if (kind == "feishu") {
        json j;
        j["msg_type"] = "text";
        j["content"]["text"] = ev.title + "\n" + ev.text + "\n(" + isoTime(now) + ")";
        body = j.dump();
    } else {
        json j;
        j["event"] = ev.event;
        j["level"] = ev.level;
        j["ts"] = now;
        j["relay"] = relay;
        j["title"] = ev.title;
        j["text"] = ev.text;
        auto det = json::parse(ev.details, nullptr, false);
        j["details"] = det.is_discarded() ? json::object() : det;
        body = j.dump();
        if (!secret.empty()) {
            sign_header = "X-Rtunnel-Signature";
            sign_value = "sha256=" + hmacHex(secret, body);
        }
    }

    hv::HttpClient cli;
    cli.setTimeout(3);
    HttpRequest req;
    req.method = HTTP_POST;
    req.url = url;
    req.headers["Content-Type"] = "application/json";
    if (!sign_header.empty()) req.headers[sign_header] = sign_value;
    req.body = body;
    HttpResponse resp;
    int rc = cli.send(&req, &resp);
    bool ok = (rc == 0 && resp.status_code >= 200 && resp.status_code < 300);

    std::lock_guard<std::mutex> lk(d.alert->mu);
    if (ok) {
        d.alert->last_ok_ms = now;
        d.alert->sent_total++;
        d.alert->last_error.clear();
        logf_("[alert] sent %s (%s) -> %d", ev.event.c_str(), ev.title.c_str(), resp.status_code);
    } else {
        d.alert->last_error = rc != 0 ? ("http rc=" + std::to_string(rc))
                                    : ("http status " + std::to_string(resp.status_code));
        logf_e_("[alert] send failed: %s (%s)", ev.event.c_str(), d.alert->last_error.c_str());
    }
    return ok;
}

void alertLoopIn(const AdminDeps& d) {
    long long last_check = 0;
    long long last_cert_check = 0;
    bool had_channel = false;
    while (!d.stop->wait(500)) {
        long long now = wallMs();
        // 采集与「是否发 webhook」解耦：自愈规则和事件流都要靠它产生上下线事件，
        // 没配 webhook 的用户也应该能收到 device.offline 并触发规则。
        bool enabled = d.settings->intOf("alert.enabled", 0) != 0 || d.settings->intOf("playbook.enabled", 1) != 0;
        // 通道从「没有」变成「有」时重新评估一次持续中的状况（证书快到期这类条件不会自己
        // 再变一次）。否则启动时就存在的告警会因为当时发不出去而被去重表永久压住，
        // 用户配好 webhook 后反而一条都收不到。
        bool has_channel = d.settings->intOf("alert.enabled", 0) != 0 &&
                           !d.settings->strOf("alert.webhook_url", "").empty();
        if (has_channel && !had_channel) {
            std::lock_guard<std::mutex> lk(d.alert->mu);
            d.alert->cert_level.clear();
            last_cert_check = 0;
        }
        had_channel = has_channel;
        if (enabled && now - last_check >= 5000) {
            last_check = now;
            alertCheckDevicesIn(d, now);
            if (now - last_cert_check >= 60000) {
                last_cert_check = now;
                alertCheckCertsIn(d, now);
            }
        }
        std::vector<AlertEvent> batch;
        {
            std::lock_guard<std::mutex> lk(d.alert->mu);
            while (!d.alert->q.empty() && batch.size() < 10) {
                batch.push_back(d.alert->q.front());
                d.alert->q.pop_front();
            }
        }
        for (auto& ev : batch) {
            if (d.stop->wait(0)) return;
            alertSendIn(d, ev);
        }
    }
}

// ---------------------------------------------------------------- API

std::string alertStatusJsonIn(const AdminDeps& d) {
    std::string url = d.settings->strOf("alert.webhook_url", "");
    json j;
    j["enabled"] = d.settings->intOf("alert.enabled", 0);
    j["kind"] = d.settings->strOf("alert.kind", "generic");
    j["url"] = url.empty() ? "" : adminMaskUrl(url);
    {
        std::lock_guard<std::mutex> lk(d.alert->mu);
        j["last_try_ms"] = d.alert->last_try_ms;
        j["last_ok_ms"] = d.alert->last_ok_ms;
        j["last_error"] = d.alert->last_error;
        j["sent_total"] = d.alert->sent_total;
        j["queue"] = (long long)d.alert->q.size();
        int online = 0, offline = 0;
        for (auto& kv : d.alert->agent_online) (kv.second ? online : offline)++;
        j["devices_online"] = online;
        j["devices_offline"] = offline;
    }
    return j.dump();
}

static void handleAlerts(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string state = ctx->param("state", "open");
    if (state != "open" && state != "acked" && state != "all") state = "open";
    int limit = atoi(ctx->param("limit").c_str());
    std::string out;
    if (!d.db->alertList(state, limit, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
        return;
    }
    ctx->send(out);
}

static void handleAlertAck(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    long long id = atoll(ctx->param("id").c_str());
    bool found = false;
    if (id <= 0 || !d.db->alertAck(id, role, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
        return;
    }
    if (!found) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "告警不存在或已确认");
        return;
    }
    writeAudit(d, role, "alerts.ack", std::to_string(id));
    ctx->send("{\"acked\":true}");
}

static void handleAlertAckAll(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    int n = 0;
    if (!d.db->alertAckAll(role, n)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
        return;
    }
    writeAudit(d, role, "alerts.ack_all", std::to_string(n));
    json out;
    out["acked"] = n;
    ctx->send(out.dump());
}

static void handleAlertStatus(const AdminDeps& d, const HttpContextPtr& ctx) {
    ctx->send(alertStatusJsonIn(d));
}

static void handleAlertTest(const AdminDeps& d, const HttpContextPtr& ctx) {
    if (d.settings->intOf("alert.enabled", 0) == 0) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "alert disabled");
        return;
    }
    AlertEvent ev;
    ev.key = "test:" + std::to_string(wallMs());
    ev.event = "test";
    ev.level = "info";
    ev.title = "rtunnel 告警测试";
    ev.text = "收到这条消息说明 webhook 配置可用";
    ev.details = "{\"source\":\"admin\"}";
    ev.cooldown_s = 1;
    alertEnqueueIn(d, ev);
    writeAudit(d, currentActorSnapshot().username, "alerts.test", "");
    ctx->send("{\"ok\":true,\"queued\":true}");
}


// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerAlertRoutes() {
    AdminDeps d = deps();
    onRoute(d, "settings.read", "GET", "/api/v1/alerts/status", ::handleAlertStatus);
    // 告警事件（与 webhook 配置无关）：列表给所有能看设备的人，确认要 alert.write
    onRoute(d, "alert.read", "GET", "/api/v1/alerts", ::handleAlerts);
    onRoleRoute(d, "alert.write", "POST", "/api/v1/alerts/ack-all", ::handleAlertAckAll);
    onRoleRoute(d, "alert.write", "POST", "/api/v1/alerts/:id/ack", ::handleAlertAck);
    onRoute(d, "settings.write", "POST", "/api/v1/alerts/test", ::handleAlertTest);
}
