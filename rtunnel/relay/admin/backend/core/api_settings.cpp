// 系统配置与个人偏好
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "core/admin_util.hpp"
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
    {"security.profile",     "1",   0, 3,        "接入安全等级",   "级",  "接入安全", "0 不认证直连；1 dtk 认证；2 TLS + dtk；3 双向证书（mTLS）"},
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
    {"metrics.sample_all",   "0",   0, 1,        "全量采样",       "",    "监控", "开启后所有在线设备每 60s 采一次；关（默认）只采有人打开图表的设备"},
    {"metrics.subscribe_min","10",  1, 1440,     "订阅保持",       "分钟","监控", "打开设备图表后按该时长续订采样，关闭页面即停止"},
    {"metrics.sample_interval_s","60",5, 3600,   "采样间隔",       "秒",  "监控", "同一设备两次采样之间的最小间隔；设备多或库涨得快就调大"},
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

// 缺省值表 → map：AdminSettings::load 用它补齐库里没有的键
static std::map<std::string, std::string> defaultSettings() {
    std::map<std::string, std::string> m;
    for (const auto& d : kDefs) m[d.key] = d.val;
    // 内部键：由「运维 → 中继列表」写入，不在设置页展示，但要随进程重启恢复
    m["relay.allow_leave"] = "0";
    return m;
}

void AdminServer::loadSettings() {
    auto defs = defaultSettings();
    // 库里没有这一项时用启动参数 --security-profile 作为默认值，
    // 之后以管理台设置为准（改配置不需要重启）。
    if (relay_ != nullptr) defs["security.profile"] = std::to_string(relay_->securityProfile());
    core_->settings.load(core_->db, defs);
}

bool AdminServer::setSettingCached(const std::string& key, const std::string& val,
                                   const std::string& by) {
    return core_->settings.set(core_->db, key, val, by);
}

int AdminServer::settingInt(const std::string& key, int def) {
    return core_->settings.intOf(key, def);
}

std::string AdminServer::settingStr(const std::string& key, const std::string& def) {
    return core_->settings.strOf(key, def);
}

static void handleSettingsGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    bool admin = (currentActorSnapshot().role == "admin");
    auto all = d.settings->snapshot();
    nlohmann::json j = nlohmann::json::object();
    for (const auto& kv : all) {
        if (!admin && isSecretKey(kv.first)) continue;   // 非 admin 不下发敏感项
        j[kv.first] = kv.second;
    }
    if (!admin) {
        auto it = all.find("alert.webhook_url");
        j["alert.webhook_url"] = adminMaskUrl(it != all.end() ? it->second : "");
        j["_redacted"] = true;
    }
    nlohmann::json schema = nlohmann::json::array();
    for (const auto& def : kDefs) {
        schema.push_back({{"key", def.key}, {"label", def.label}, {"unit", def.unit},
                          {"group", def.group}, {"min", def.lo}, {"max", def.hi},
                          {"desc", def.desc}, {"maxlen", maxLenOf(def.key)},
                          {"secret", isSecretKey(def.key)}});
    }
    j["_schema"] = schema;
    ctx->send(j.dump());
}

static int handleSettingsSet(const AdminDeps& d, const HttpContextPtr& ctx) {
    auto req = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad json");
        return HTTP_STATUS_BAD_REQUEST;
    }
    std::map<std::string, std::string> next;
    for (auto it = req.begin(); it != req.end(); ++it) {
        std::string k = it.key();
        std::string v = it.value().is_string() ? it.value().get<std::string>()
                                               : nlohmann::to_string(it.value());
        std::string err;
        if (!validate(k, v, err)) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, k + ": " + err);
            return HTTP_STATUS_BAD_REQUEST;
        }
        next[k] = v;
    }
    if (next.empty()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "nothing to update");
        return HTTP_STATUS_BAD_REQUEST;
    }
    // 等级 2/3 依赖数据面的 TLS 能力：能力在 relay 启动时固定，配置错只能重启，
    // 所以保存前就按实际能力拒绝，避免“设置成功、设备全被拒”。
    auto sp = next.find("security.profile");
    if (sp != next.end() && d.relay != nullptr) {
        int profile = atoi(sp->second.c_str());
        if (profile >= 2 && !d.relay->dataPlaneTls()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST,
                     "security.profile: relay 未启用数据面 TLS（--tls-cert/--tls-key），"
                     "不能启用等级 2/3");
            return HTTP_STATUS_BAD_REQUEST;
        }
        if (profile >= 3 && !d.relay->dataPlaneMtls()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST,
                     "security.profile: relay 未配置 --tls-ca，不能启用等级 3");
            return HTTP_STATUS_BAD_REQUEST;
        }
    }
    std::string by = currentActorLabel();
    for (const auto& kv : next) {
        if (!d.settings->set(*d.db, kv.first, kv.second, by)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
            return HTTP_STATUS_INTERNAL_SERVER_ERROR;
        }
        writeAudit(d, by, "settings.update", isSecretKey(kv.first)
                                                ? kv.first + " = ***"
                                                : kv.first + " = " + kv.second);
    }
    handleSettingsGet(d, ctx);
    return (int)ctx->response->status_code;
}

static void handleProfileGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    std::map<std::string, std::string> p;
    d.db->getUserPrefs(actor.id, p);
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

static int handleProfileSet(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    auto req = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad json");
        return HTTP_STATUS_BAD_REQUEST;
    }
    for (auto it = req.begin(); it != req.end(); ++it) {
        std::string k = it.key();
        bool ok = false;
        for (const auto* p : kPrefs) if (k == p) ok = true;
        if (!ok) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "unknown key " + k);
            return HTTP_STATUS_BAD_REQUEST;
        }
        std::string v = it.value().is_string() ? it.value().get<std::string>()
                                               : nlohmann::to_string(it.value());
        if (v.size() > 64) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "value too long");
            return HTTP_STATUS_BAD_REQUEST;
        }
        if (k == "term_font") {
            int f = atoi(v.c_str());
            if (f < 10 || f > 24) {
                apiError(ctx, HTTP_STATUS_BAD_REQUEST, "term_font 10-24");
                return HTTP_STATUS_BAD_REQUEST;
            }
        }
        if (k == "default_page" && v != "overview" && v != "agents") {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad default_page");
            return HTTP_STATUS_BAD_REQUEST;
        }
        if (k == "time_format" && v != "local" && v != "relative") {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad time_format");
            return HTTP_STATUS_BAD_REQUEST;
        }
        if (k == "theme" && v != "light" && v != "dark" && v != "color") {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad theme");
            return HTTP_STATUS_BAD_REQUEST;
        }
        if (k == "theme_color" && !v.empty() && (v.size() != 7 || v[0] != '#')) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad theme_color");
            return HTTP_STATUS_BAD_REQUEST;
        }
        if (k == "avatar_color" && v.size() != 7 && !v.empty()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad color");
            return HTTP_STATUS_BAD_REQUEST;
        }
        if (!d.db->setUserPref(actor.id, k, v)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
            return HTTP_STATUS_INTERNAL_SERVER_ERROR;
        }
    }
    handleProfileGet(d, ctx);
    return (int)ctx->response->status_code;
}

// 审计日志按天清理：只留最近 days 天（文件在 cert_dir/audit.log）
void cleanupAuditLog(const AdminConfig& cfg, int days) {
    if (cfg.cert_dir.empty()) return;
    std::string path = cfg.cert_dir + "/audit.log";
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

void AdminServer::cleanupAudit(int days) { cleanupAuditLog(core_->cfg, days); }

static int handleLogoutAll(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    d.db->dropUserSessions(actor.id);
    writeAudit(d, actor.username, "account.logout_all", "");
    ctx->response->headers["Set-Cookie"] =
        "rt_sid=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict";
    ctx->send("{\"ok\":true}");
    return (int)ctx->response->status_code;
}

// ---- 路由注册（与上面的 handler 同一模块）----
// /api/v1/me 的 handler 在 api_users.cpp（registerAccountRoutes），这里不重复登记。
void AdminServer::registerSettingsRoutes() {
    AdminDeps d = deps();
    onRoute(d, "settings.read", "GET", "/api/v1/settings", handleSettingsGet);
    onRouteAsync(d, "settings.write", "PUT", "/api/v1/settings", handleSettingsSet);
    onRoute(d, "auth", "GET", "/api/v1/me/profile", handleProfileGet);
    onRouteAsync(d, "auth", "PUT", "/api/v1/me/profile", handleProfileSet);
    onRouteAsync(d, "auth", "POST", "/api/v1/me/logout-all", handleLogoutAll);
}
