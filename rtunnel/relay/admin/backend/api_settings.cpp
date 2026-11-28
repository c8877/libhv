// 系统配置与个人偏好
#include "admin_server.hpp"
#include "admin_util.hpp"
#include "common/logging.hpp"
#include "cpputil/json.hpp"

#include <map>
#include <string>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <thread>
#include <chrono>

namespace {

struct Def { const char* key; const char* val; int lo; int hi;
             const char* label; const char* unit; const char* group; const char* desc; };
const Def kDefs[] = {
    {"file.max_upload_mb",   "32",  1, 512,      "单文件上传上限", "MiB", "文件", "单个上传文件大小上限"},
    {"file.max_download_mb", "32",  1, 512,      "单文件下载上限", "MiB", "文件", "单个下载文件大小上限"},
    {"proxy.max_concurrent", "32",  1, 256,      "并发上限",       "条",  "代理", "同时进行的分发任务上限"},
    {"proxy.sysinfo_wait_ms","2000",500, 10000,  "SYSINFO 等待",   "ms",  "代理", "请求 SYSINFO 的最长等待时间"},
    {"proxy.config_wait_ms", "2000",500, 10000,  "CONFIG_ACK 等待","ms",  "代理", "下发配置后等待 agent 确认的最长时间"},
    {"ota.apply_timeout_s",  "180", 30, 1800,    "OTA 确认超时",   "秒",  "OTA",  "安装后等待 agent 以新版本重连的最长时间"},
    {"auth.session_hours",   "12",  1, 168,      "会话有效期",     "小时","账号安全", "登录会话的有效时长"},
    {"auth.password_min",    "8",   6, 32,       "密码最小长度",   "位",  "账号安全", "密码允许的最小长度"},
    {"auth.lock_fails",      "5",   1, 20,       "登录失败锁定",   "次",  "账号安全", "连续失败多少次后锁定账号"},
    {"auth.lock_minutes",    "5",   1, 120,      "锁定时长",       "分钟","账号安全", "账号锁定持续时间"},
    {"term.max_sessions",    "4",   1, 32,       "单账号最大终端数","个", "终端", "单账号同时打开的终端数量"},
    {"audit.retention_days", "30",  7, 365,      "审计保留",       "天",  "审计", "审计日志保留天数"},
    {"ui.site_title",        "rtunnel", 0, 0,    "站点标题",       "",    "展示", "浏览器标题和页面标题"},
    {"token.max_per_account","20",   1, 200,      "单账号 Token 上限","个", "接入账号", "每个账号可同时存在的 Token 数"},
    {"token.usage_flush_ms", "5000", 1000, 60000,"用量落库间隔",   "ms",  "接入账号", "relay 用量写回数据库的间隔"},
    {"alert.enabled",        "0",   0, 1,        "启用告警",       "",    "告警", "总开关，关闭后不发送任何通知"},
    {"alert.kind",           "generic", 0, 0,    "通知渠道",       "",    "告警", "generic / wecom / dingtalk / feishu"},
    {"alert.webhook_url",    "",    0, 0,        "Webhook 地址",   "",    "告警", "http(s):// 完整地址，留空则不发送"},
    {"alert.webhook_secret", "",    0, 0,        "签名密钥",       "",    "告警", "可选：钉钉加签或通用 HMAC-SHA256"},
    {"alert.device_offline", "1",   0, 1,        "设备离线",       "",    "告警", "设备断开超过阈值时通知"},
    {"alert.offline_after_s","120", 5, 3600,     "离线判定",       "秒",  "告警", "断开多久判定为离线（检测周期 5s，最小 5s）"},
    {"alert.cert_warn_days", "30",  1, 365,      "证书预警",       "天",  "告警", "剩余多少天开始提醒"},
    {"alert.cert_crit_days", "7",   1, 90,       "证书紧急",       "天",  "告警", "剩余多少天升级为严重"},
    {"alert.task_fail",      "1",   0, 1,        "分发失败",       "",    "告警", "分发任务最终失败或超时时通知"},
    {"alert.cooldown_s",     "300", 10, 86400,   "同类冷却",       "秒",  "告警", "同一事件的最小发送间隔"},
    {"ops.require_approval_risk", "2", 1, 3,     "审批阈值",       "级",  "操作作业", "风险达到该级别需另一账号批准（1=都批 2=改状态起 3=仅破坏性）"},
    {"ops.max_per_minute",   "0",   0, 600,      "每分钟执行上限", "个",  "操作作业", "每个账号每分钟最多执行的作业数，0=不限"},
    {"ops.max_per_hour_device","0", 0, 1000,     "单设备每小时上限","个", "操作作业", "同一设备每小时最多执行的作业数，0=不限"},
    {"ops.window",           "",    0, 0,        "执行窗口",       "",    "操作作业", "HH:MM-HH:MM，空=全天；不在时段内拒绝执行写操作"},
    {"metrics.retention_days","7",  1, 90,       "指标保留",       "天",  "监控", "分钟级设备指标保留天数（每小时清理一次）"},
    {"playbook.enabled",     "1",   0, 1,        "启用自愈",       "",    "自愈", "总开关：关闭后所有规则只记录匹配、不生成作业"},
    {"playbook.auto_apply_max_risk","1",1,3,     "自动执行上限",   "",    "自愈", "命令风险不超过该值才自动执行（1只读 2改状态 3破坏性）；其余进待批"},
    {"playbook.max_per_hour","30",  0, 1000,     "自愈频率上限",   "次/时","自愈", "所有规则合计每小时最多触发次数，0=不限"},
};

// 字符串类配置的最大长度（默认 64）
int maxLenOf(const std::string& key) {
    if (key == "alert.webhook_url") return 512;
    if (key == "alert.webhook_url") return 512;
    if (key == "alert.webhook_secret") return 256;
    return 64;
}

// 是否敏感：GET 时对非 admin 脱敏，审计日志写 ***
bool isSecretKey(const std::string& key) {
    return key == "alert.webhook_url" || key == "alert.webhook_secret";
}


const Def* findDef(const std::string& k) {
    for (auto& d : kDefs) if (k == d.key) return &d;
    return nullptr;
}

bool validate(const std::string& key, const std::string& val, std::string& err) {
    const Def* d = findDef(key);
    if (!d) { err = "unknown key"; return false; }
    if (d->lo == 0 && d->hi == 0) {
        if (val.size() > (size_t)maxLenOf(key)) { err = "value too long"; return false; }
        if (key == "alert.kind" &&
            val != "generic" && val != "wecom" && val != "dingtalk" && val != "feishu") {
            err = "kind must be generic/wecom/dingtalk/feishu";
            return false;
        }
        if (key == "playbook.auto_apply_max_risk") {
            int v = atoi(val.c_str());
            if (v < 1 || v > 3) {
                err = "auto_apply_max_risk must be 1..3";
                return false;
            }
        }
        if (key == "alert.webhook_url" && !val.empty() &&
            val.rfind("http://", 0) != 0 && val.rfind("https://", 0) != 0) {
            err = "webhook_url must start with http:// or https://";
            return false;
        }
        // 执行窗口必须是 HH:MM-HH:MM；写错会让写操作全被拦，宁可直接拒绝保存
        if (key == "ops.window" && !val.empty()) {
            if (val.size() != 11 || val[2] != ':' || val[5] != '-' || val[8] != ':') {
                err = "window must be HH:MM-HH:MM";
                return false;
            }
            for (size_t i : {0u, 1u, 3u, 4u, 6u, 7u, 9u, 10u}) {
                if (val[i] < '0' || val[i] > '9') { err = "window must be HH:MM-HH:MM"; return false; }
            }
            int h1 = atoi(val.substr(0, 2).c_str()), m1 = atoi(val.substr(3, 2).c_str());
            int h2 = atoi(val.substr(6, 2).c_str()), m2 = atoi(val.substr(9, 2).c_str());
            if (h1 > 23 || h2 > 23 || m1 > 59 || m2 > 59) {
                err = "window hour/minute out of range";
                return false;
            }
        }
        return true;
    }
    if (val.empty()) { err = "empty value"; return false; }
    for (char c : val) if (c < '0' || c > '9') { err = "not a number"; return false; }
    long n = atol(val.c_str());
    if (n < d->lo || n > d->hi) { err = "out of range"; return false; }
    return true;
}

const char* kPrefs[] = {"display_name", "avatar_color", "default_page", "time_format",
                       "term_font", "theme", "theme_color"};

} // namespace

void AdminServer::loadSettings() {
    std::map<std::string, std::string> dbv;
    db_.getSettings(dbv);
    std::lock_guard<std::mutex> lk(settings_mu_);
    settings_.clear();
    for (auto& d : kDefs) {
        auto it = dbv.find(d.key);
        settings_[d.key] = (it != dbv.end()) ? it->second : d.val;
    }
    // 内部键：由「运维 → 中继列表」写入，不在设置页展示，但要随进程重启恢复
    {
        auto it = dbv.find("relay.allow_leave");
        settings_["relay.allow_leave"] = (it != dbv.end()) ? it->second : "0";
    }
}

bool AdminServer::setSettingCached(const std::string& key, const std::string& val,
                                   const std::string& by) {
    if (!db_.setSetting(key, val, by)) return false;
    std::lock_guard<std::mutex> lk(settings_mu_);
    settings_[key] = val;
    return true;
}

int AdminServer::settingInt(const std::string& key, int def) {
    std::lock_guard<std::mutex> lk(settings_mu_);
    auto it = settings_.find(key);
    if (it == settings_.end()) return def;
    return atoi(it->second.c_str());
}

std::string AdminServer::settingStr(const std::string& key, const std::string& def) {
    std::lock_guard<std::mutex> lk(settings_mu_);
    auto it = settings_.find(key);
    if (it == settings_.end()) return def;
    return it->second;
}

void AdminServer::handleSettingsGet(const HttpContextPtr& ctx) {
    std::string role = roleOf(ctx);
    bool admin = (role == "admin");
    std::lock_guard<std::mutex> lk(settings_mu_);
    nlohmann::json j = nlohmann::json::object();
    for (auto& kv : settings_) {
        if (!admin && isSecretKey(kv.first)) continue;   // 非 admin 不下发敏感项
        j[kv.first] = kv.second;
    }
    if (!admin) {
        j["alert.webhook_url"] = adminMaskUrl(settings_.count("alert.webhook_url")
                                             ? settings_["alert.webhook_url"] : "");
        j["_redacted"] = true;
    }
    nlohmann::json schema = nlohmann::json::array();
    for (auto& d : kDefs) {
        schema.push_back({{"key", d.key}, {"label", d.label}, {"unit", d.unit},
                          {"group", d.group}, {"min", d.lo}, {"max", d.hi},
                          {"desc", d.desc}, {"maxlen", maxLenOf(d.key)},
                          {"secret", isSecretKey(d.key)}});
    }
    j["_schema"] = schema;
    ctx->send(j.dump());
}

void AdminServer::handleSettingsSet(const HttpContextPtr& ctx) {
    auto req = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return;
    }
    std::map<std::string, std::string> next;
    for (auto it = req.begin(); it != req.end(); ++it) {
        std::string k = it.key();
        std::string v = it.value().is_string() ? it.value().get<std::string>() : nlohmann::to_string(it.value());
        std::string err;
        if (!validate(k, v, err)) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"" + k + ": " + err + "\"}");
            return;
        }
        next[k] = v;
    }
    if (next.empty()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"nothing to update\"}");
        return;
    }
    std::string by = currentActor().username;
    for (auto& kv : next) {
        if (!setSettingCached(kv.first, kv.second, by)) {
            ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
            ctx->send("{\"error\":\"db error\"}");
            return;
        }
        audit(by, "settings.update", isSecretKey(kv.first)
                                          ? kv.first + " = ***"
                                          : kv.first + " = " + kv.second);
    }
    handleSettingsGet(ctx);
}

void AdminServer::handleProfileGet(const HttpContextPtr& ctx) {
    AdminActor actor = currentActor();
    std::map<std::string, std::string> p;
    db_.getUserPrefs(actor.id, p);
    nlohmann::json j;
    j["username"] = actor.username;
    j["role"] = actor.role;
    j["display_name"] = p.count("display_name") ? p["display_name"] : actor.username;
    j["avatar_color"] = p.count("avatar_color") ? p["avatar_color"] : "";
    j["default_page"] = p.count("default_page") ? p["default_page"] : "overview";
    j["time_format"] = p.count("time_format") ? p["time_format"] : "local";
    j["term_font"] = p.count("term_font") ? p["term_font"] : "14";
    j["theme"] = p.count("theme") ? p["theme"] : "light";
    j["theme_color"] = p.count("theme_color") ? p["theme_color"] : "";
    ctx->send(j.dump());
}

void AdminServer::handleProfileSet(const HttpContextPtr& ctx) {
    AdminActor actor = currentActor();
    auto req = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return;
    }
    for (auto it = req.begin(); it != req.end(); ++it) {
        std::string k = it.key();
        bool ok = false;
        for (auto* p : kPrefs) if (k == p) ok = true;
        if (!ok) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"unknown key " + k + "\"}");
            return;
        }
        std::string v = it.value().is_string() ? it.value().get<std::string>() : nlohmann::to_string(it.value());
        if (v.size() > 64) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"value too long\"}");
            return;
        }
        if (k == "term_font") {
            int f = atoi(v.c_str());
            if (f < 10 || f > 24) { ctx->response->status_code = HTTP_STATUS_BAD_REQUEST; ctx->send("{\"error\":\"term_font 10-24\"}"); return; }
        }
        if (k == "default_page" && v != "overview" && v != "agents") {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad default_page\"}");
            return;
        }
        if (k == "time_format" && v != "local" && v != "relative") {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad time_format\"}");
            return;
        }
        if (k == "theme" && v != "light" && v != "dark" && v != "color") {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad theme\"}");
            return;
        }
        if (k == "theme_color" && !v.empty() && (v.size() != 7 || v[0] != '#')) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad theme_color\"}");
            return;
        }
        if (k == "avatar_color" && v.size() != 7 && !v.empty()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad color\"}");
            return;
        }
        if (!db_.setUserPref(actor.id, k, v)) {
            ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
            ctx->send("{\"error\":\"db error\"}");
            return;
        }
    }
    handleProfileGet(ctx);
}

void AdminServer::cleanupAudit(int days) {
    if (cfg_.cert_dir.empty()) return;
    std::string path = cfg_.cert_dir + "/audit.log";
    FILE* fp = fopen(path.c_str(), "r");
    if (!fp) return;
    time_t cutoff = time(NULL) - (time_t)days * 86400;
    std::string keep;
    char line[4096];
    while (fgets(line, sizeof(line), fp)) {
        char ts[32] = {0};
        struct tm tm{};
        bool old = false;
        if (sscanf(line, "[%31[^]]]", ts) == 1 &&
            strptime(ts, "%Y-%m-%dT%H:%M:%SZ", &tm) != NULL) {
            time_t t = timegm(&tm);
            old = (t < cutoff);
        }
        if (!old) keep += line;
    }
    fclose(fp);
    std::string tmp = path + ".tmp";
    FILE* out = fopen(tmp.c_str(), "w");
    if (!out) return;
    fwrite(keep.data(), 1, keep.size(), out);
    fclose(out);
    rename(tmp.c_str(), path.c_str());
}

void AdminServer::handleLogoutAll(const HttpContextPtr& ctx) {
    AdminActor actor = currentActor();
    db_.dropUserSessions(actor.id);
    audit(actor.username, "account.logout_all", "");
    ctx->response->headers["Set-Cookie"] = "rt_sid=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict";
    ctx->send("{\"ok\":true}");
}


// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerSettingsRoutes() {
    on("settings.read", "GET", "/api/v1/settings", &AdminServer::handleSettingsGet);
    on("auth", "GET", "/api/v1/me/profile", &AdminServer::handleProfileGet);
    service_.Handle("PUT", "/api/v1/settings", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "settings.write", role);
        if (rc) return rc;
        handleSettingsSet(ctx);
        return (int)ctx->response->status_code;
    });
    service_.Handle("PUT", "/api/v1/me/profile", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "auth", role);
        if (rc) return rc;
        handleProfileSet(ctx);
        return (int)ctx->response->status_code;
    });
    service_.Handle("POST", "/api/v1/me/logout-all", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "auth", role);
        if (rc) return rc;
        handleLogoutAll(ctx);
        return (int)ctx->response->status_code;
    });
    service_.Handle("GET", "/api/v1/me", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "auth", role);
        if (rc) return rc;
        handleMe(ctx); return (int)ctx->response->status_code;
    });
}
