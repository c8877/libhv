// handler 迁移用的自由函数层：鉴权、审计、投递数据面、路由登记。
//
// 这些逻辑原来都是 AdminServer 的成员（只能用 this 访问 core_->cfg/core_->db/core_->audit/core_->bus），
// 迁移后 handler 是自由函数，只拿 AdminDeps。成员版本在 admin_server.cpp 里保留为
// 一行转调，所以尚未迁移的 handler 行为完全不变，实现也只有一份。

#include "core/admin_types.hpp"
#include "common/local_web.hpp"

#include "core/admin_util.hpp"
#include "common/logging.hpp"
#include "common/token_util.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <future>
#include <mutex>

using json = nlohmann::json;

// 请求级身份：HTTP worker 线程写、同线程后续读取（各 .cpp 沿用 extern 声明）
extern thread_local AdminActor tl_actor;

namespace {

// 运营商侧资源：权限组/字典/中继/证书/系统设置/atk 管理属于平台自身运维，
// 接入令牌（客户）即使被误授也不能用，避免跨租户看到别人的设备与配置。
bool permIsOperatorKey(const std::string& k) {
    static const char* kPrefix[] = {"group.", "dict.",   "relay.",  "cert.",
                                    "settings.", "token.", "playbook."};
    for (const char* p : kPrefix)
        if (k.rfind(p, 0) == 0) return true;
    // 价目与审批是运营方动作：接入令牌可以看本租户费用、也能用自己的 AI 助手
    // （模型配置按账号隔离，改的是自己的，不影响别人），但不能改单价或放行设备写操作。
    return k == "system.shutdown" || k == "system.update" || k == "billing.write" ||
           k == "op.approve";
}

}  // namespace

// 把库里算出的有效授权装进请求身份。权限只在库里求值，库不可用时 fail closed。
void loadActorPermsFrom(const AdminDeps& d) {
    tl_actor.perms.clear();
    tl_actor.devices.clear();
    tl_actor.ports.clear();
    tl_actor.super = false;
    tl_actor.all_devices = false;
    tl_actor.global_scope = false;
    tl_actor.token_scoped = false;
    if (d.db == nullptr || !d.db->ok()) return;
    DbPermScope sc;
    if (tl_actor.is_client) {
        if (tl_actor.token_id > 0) d.db->permScopeOfClientToken(tl_actor.token_id, tl_actor.client_id, sc);
        else d.db->permScopeOfClient(tl_actor.client_id, sc);
    }
    else if (tl_actor.token_id > 0 && tl_actor.id > 0) {
        d.db->permScopeOfAdminToken(tl_actor.token_id, tl_actor.id, sc);
    }
    else if (tl_actor.id > 0) {
        d.db->permScopeOfUser(tl_actor.id, sc);
    }
    else {
        return;   // 只有 bootstrap 初始化令牌走这里，它的 super 在 resolveActor 里显式设置
    }
    tl_actor.super = sc.super;
    tl_actor.all_devices = sc.all_devices;
    // 全部设备本身就意味着能影响整个部署；显式 global_scope 用于受限设备的委派管理员
    tl_actor.global_scope = sc.super || sc.all_devices || sc.global_scope;
    tl_actor.token_scoped = sc.token_groups;
    tl_actor.perms = sc.resources;
    tl_actor.devices = sc.devices;
    tl_actor.ports = sc.ports;
}

// 解析本次请求的身份，写 tl_actor 并返回角色；空串表示未授权
std::string resolveActor(const AdminDeps& d, const HttpContextPtr& ctx) {
    tl_actor = AdminActor{};
    if (ctx->request) tl_actor.ip = ctx->request->client_addr.ip;
    // AI 调用方用 X-Actor: ai:<模型/会话> 自报身份，只进审计标签，不参与授权。
    // 限制前缀与长度，避免被伪造成普通账号名。
    {
        std::string xa = ctx->header("X-Actor");
        if (xa.rfind("ai:", 0) == 0 && xa.size() <= 80) tl_actor.ai_actor = xa;
    }
    if (d.db == nullptr) return std::string();

    // 1) 会话 Cookie
    std::string sid = adminCookieValue(ctx, "rt_sid");
    if (!sid.empty() && d.db->ok()) {
        DbUser u;
        if (d.db->getSession(AdminDb::sha256Hex(sid), u, AdminDb::nowMs())) {
            tl_actor.id = u.id;
            tl_actor.username = u.username;
            tl_actor.role = u.role;
            loadActorPermsFrom(d);
            return u.role;
        }
    }

    // 2) 管理台 API Token（atk-）：不受数据库初始化状态影响
    bool initialized = d.db->ok() && d.db->initialized();
    std::string auth = ctx->header("Authorization");
    const std::string prefix = "Bearer ";
    if (auth.compare(0, prefix.size(), prefix) != 0) return std::string();
    std::string tok = auth.substr(prefix.size());

    if (rtutil::isAdminToken(tok) && d.db->ok()) {
        DbUser u;
        long long token_id = 0;
        std::string err;
        std::string ip = ctx->request ? ctx->request->client_addr.ip : "";
        if (d.db->adminTokenAuth(AdminDb::sha256Hex(tok), AdminDb::nowMs(), ip, u, token_id, err)) {
            tl_actor.id = u.id;
            tl_actor.username = u.username;
            tl_actor.role = u.role;
            tl_actor.token_id = token_id;
            loadActorPermsFrom(d);
            return u.role;
        }
        return std::string();
    }

    // 2b) 接入账号 Token（rtk_）：继承所在权限组的资源
    if (rtutil::isClientToken(tok) && d.db->ok()) {
        long long account_id = 0, token_id = 0;
        std::string uname, err;
        std::string ip = ctx->request ? ctx->request->client_addr.ip : "";
        if (d.db->clientTokenAuth(AdminDb::sha256Hex(tok), AdminDb::nowMs(), ip, account_id, uname,
                                  token_id, err)) {
            tl_actor.username = uname;
            tl_actor.role = "client";
            tl_actor.token_id = token_id;
            tl_actor.is_client = true;
            tl_actor.client_id = account_id;
            long long t = 0;
            if (d.db->tenantOfClient(account_id, t)) tl_actor.tenant_id = t;
            loadActorPermsFrom(d);
            return "client";
        }
        return std::string();
    }

    // 3) 首次初始化前，或显式配置了紧急 token 时，允许 Bearer
    if (d.cfg != nullptr && !d.cfg->token.empty() && tok == d.cfg->token) {
        bool allow = !initialized;
        if (allow && ctx->request && ctx->request->path.find("/api/v1/setup") != 0) allow = false;
        if (allow) {
            tl_actor.username = "bootstrap";
            tl_actor.role = "admin";
            tl_actor.super = true;
            return "admin";
        }
    }
    return std::string();
}

AdminActor currentActorSnapshot() { return tl_actor; }

long long currentActorId() { return tl_actor.id; }

std::string currentActorLabel() {
    AdminActor a = tl_actor;
    if (a.username.empty()) return std::string();
    std::string who = a.is_client ? "client:" + a.username : a.username;
    if (a.id > 0) who += "#" + std::to_string(a.id);
    if (a.token_id > 0) who += "/token" + std::to_string(a.token_id);
    if (!a.role.empty()) who += "/" + a.role;
    if (!a.ip.empty()) who += "/" + a.ip;
    // 模型调用：把标签放最前面，审计可按 actor_type=ai 过滤
    if (!a.ai_actor.empty()) who = a.ai_actor + "|" + who;
    return who;
}

bool wsAuthorizeIn(const AdminDeps& d, const HttpRequestPtr& req, AdminActor& actor,
                   std::string& role) {
    actor = AdminActor{};
    role.clear();
    // 鉴权失败时不能沿用同一 worker 线程上一个请求的身份（hasPerm 读 tl_actor）
    tl_actor = AdminActor{};
    std::string origin = req->GetHeader("Origin");
    if (!origin.empty()) {
        // 只比较 scheme://authority 的 authority 部分，必须与 Host 完全一致；
        // 子串匹配会把 evil-admin.example 当成 admin.example 的合法来源。
        std::string host = req->GetHeader("Host");
        if (!rtweb::originMatchesHost(origin, host)) {
            fprintf(stderr, "[admin] ws origin mismatch: %s host=%s\n", origin.c_str(), host.c_str());
            return false;
        }
    }
    const HttpCookie& ck = req->GetCookie("rt_sid");
    if (!ck.name.empty() && d.db->ok()) {
        DbUser u;
        if (d.db->getSession(AdminDb::sha256Hex(ck.value), u, AdminDb::nowMs())) {
            actor.id = u.id; actor.username = u.username; actor.role = u.role;
            role = u.role;
            tl_actor = actor;   // 供随后的 ownsDevid() 使用，避免沿用上一个请求的身份
            loadActorPermsFrom(d);
            actor = tl_actor;
            return true;
        }
    }
    // 非浏览器客户端：只接受 Authorization 头。浏览器走上面的会话 Cookie，
    // 不要再用 ?atk= 传令牌——查询串会进反向代理日志和访问记录。
    std::string auth = req->GetHeader("Authorization");
    const std::string prefix = "Bearer ";
    std::vector<std::string> cand;
    if (auth.compare(0, prefix.size(), prefix) == 0) cand.push_back(auth.substr(prefix.size()));
    for (const auto& tok : cand) {
        if (rtutil::isAdminToken(tok) && d.db->ok()) {
            DbUser u;
            long long token_id = 0;
            std::string err;
            std::string ip = req->client_addr.ip;
            if (d.db->adminTokenAuth(AdminDb::sha256Hex(tok), AdminDb::nowMs(), ip, u, token_id, err)) {
                actor.id = u.id; actor.username = u.username; actor.role = u.role;
                actor.token_id = token_id;
                role = u.role;
                tl_actor = actor;
                loadActorPermsFrom(d);
                actor = tl_actor;
                return true;
            }
            return false;
        }
        if (rtutil::isClientToken(tok) && d.db->ok()) {
            long long account_id = 0, token_id = 0;
            std::string uname, err;
            if (d.db->clientTokenAuth(AdminDb::sha256Hex(tok), AdminDb::nowMs(), req->client_addr.ip,
                                    account_id, uname, token_id, err)) {
                actor.username = uname;
                actor.role = "client";
                actor.token_id = token_id;
                actor.is_client = true;
                actor.client_id = account_id;
                role = "client";
                tl_actor = actor;
                loadActorPermsFrom(d);
                actor = tl_actor;
                return true;
            }
            return false;
        }
    }
    // 初始化前仅放行 /api/v1/setup*
    if (auth.compare(0, prefix.size(), prefix) == 0) {
        std::string tok = auth.substr(prefix.size());
        bool initialized = d.db->ok() && d.db->initialized();
        if (!d.cfg->token.empty() && tok == d.cfg->token && !initialized) {
            actor.id = 0; actor.username = "bootstrap"; actor.role = "admin";
            role = "admin";
            tl_actor = actor;
            return true;
        }
    }
    return false;
}


bool permAllowed(const std::string& key);   // 定义在下面

void writeAuditAs(const AdminDeps& d, const std::string& who, const std::string& action,
                  const std::string& detail) {
    if (d.audit) d.audit->write(who, action, detail);
}

bool hasPermIn(const AdminDeps& d, const std::string& key) {
    (void)d;   // 身份在 thread_local 里，d 只为与其它 helper 保持一致的签名
    return permAllowed(key);
}

bool actorPermAllowed(const AdminActor& a, const std::string& key) {
    if (a.super) return true;
    if (a.is_client && permIsOperatorKey(key)) return false;
    if (!a.perms.count(key)) return false;
    // 全局资源需要组显式开启「全局权限」（全部设备与 super 自动视为开启），
    // 避免受限设备的组通过 relay/dict 等全局键影响范围外的设备。
    if (permIsGlobal(key) && !a.global_scope) return false;
    return true;
}

bool permAllowed(const std::string& key) {
    return actorPermAllowed(tl_actor, key);
}

// 浏览器写请求的同源校验：SameSite=Strict 之外再校验 Origin/Sec-Fetch-Site，
// 防止不同源页面借浏览器凭据发起状态变更；无 Origin 的脚本/API 客户端不受影响。
static bool adminCsrfOk(const HttpContextPtr& ctx) {
    if (!ctx->request) return true;
    auto m = ctx->request->method;
    if (m == HTTP_GET || m == HTTP_HEAD || m == HTTP_OPTIONS) return true;
    std::string host = ctx->request->GetHeader("Host");
    std::string origin = ctx->request->GetHeader("Origin");
    if (!origin.empty()) return rtweb::originMatchesHost(origin, host);
    std::string site = ctx->request->GetHeader("Sec-Fetch-Site");
    if (!site.empty()) return site == "same-origin" || site == "none";
    return true;
}

int checkPerm(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& need,
              std::string& role) {
    role = resolveActor(d, ctx);
    if (role.empty()) {
        ctx->response->status_code = HTTP_STATUS_UNAUTHORIZED;
        ctx->response->content_type = APPLICATION_JSON;
        ctx->response->body = "{\"error\":\"unauthorized\"}";
        return 401;
    }
    if (!adminCsrfOk(ctx)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->response->content_type = APPLICATION_JSON;
        ctx->response->body = "{\"error\":\"csrf\",\"message\":\"cross-origin request rejected\"}";
        return 403;
    }
    if (need.empty() || need == "auth") return 0;
    if (need.find('|') != std::string::npos) {
        // 多资源取并集：任一满足即可（如 plugin.publish|plugin.write）
        size_t s = 0;
        while (s <= need.size()) {
            size_t b = need.find('|', s);
            std::string k = need.substr(s, b == std::string::npos ? std::string::npos : b - s);
            if (!k.empty() && permAllowed(k)) return 0;
            if (b == std::string::npos) break;
            s = b + 1;
        }
    } else if (permAllowed(need)) {
        return 0;
    }
    // 越权也要留痕：审计里“拒绝”比“成功”更该看得见（谁、从哪、要什么）
    std::string path = ctx->request ? ctx->request->path : std::string();
    writeAuditEx(d, "perm.denied", "perm", need, "denied",
                 "path=" + path + " need=" + need + " role=" + role);
    ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
    ctx->response->content_type = APPLICATION_JSON;
    ctx->response->body = "{\"error\":\"forbidden\",\"need\":\"" + need + "\"}";
    return 403;
}

bool devScopeRestricted() {
    // 接入账号的「全部设备」只在租户内成立，列表仍要按租户过滤
    if (tl_actor.is_client) return true;
    return !(tl_actor.super || tl_actor.all_devices);
}

std::vector<std::string> myDevidsOf(const AdminDeps& d) {
    std::vector<std::string> v;
    if (tl_actor.is_client) {
        std::vector<std::string> tdev;
        if (d.db) d.db->tenantDevices(tl_actor.tenant_id, tdev);
        if (tl_actor.super || tl_actor.all_devices) return tdev;
        for (const auto& x : tdev)
            if (tl_actor.devices.count(x)) v.push_back(x);
        return v;
    }
    if (tl_actor.super || tl_actor.all_devices) return v;
    v.assign(tl_actor.devices.begin(), tl_actor.devices.end());
    return v;
}

bool ownsDevidIn(const AdminDeps& d, const std::string& devid) {
    if (tl_actor.is_client) {
        long long t = 0;
        if (d.db == nullptr || !d.db->deviceTenant(devid, t) || t != tl_actor.tenant_id) return false;
    }
    if (tl_actor.super || tl_actor.all_devices) return true;
    return tl_actor.devices.count(devid) > 0;
}

bool ownsAllDevids(const AdminDeps& d, const std::vector<std::string>& devids, std::string& bad) {
    bad.clear();
    for (const auto& devid : devids) {
        if (!ownsDevidIn(d, devid)) {
            bad = devid;
            return false;
        }
    }
    return true;
}

void writeAudit(const AdminDeps& d, const std::string& role, const std::string& action,
                const std::string& detail) {
    // 审计主体：优先用当前请求的真实账号（含 id / 令牌 / 来源），没有请求上下文时才退回角色
    std::string who = currentActorLabel();
    if (who.empty()) who = role.empty() ? "anonymous" : role;
    if (d.audit) d.audit->write(who, action, detail);

    // 事件流只带概要（detail 可能很长）：完整内容仍在 audit.log/.jsonl
    if (d.bus == nullptr) return;
    json j;
    j["actor"] = who;
    j["action"] = action;
    j["ts"] = AdminDb::nowMs();   // 事件发生时刻，SSE 用它过滤「连接前」的旧事件
    if (!detail.empty()) {
        j["detail"] = detail.size() > 200 ? detail.substr(0, 200) + "…" : detail;
    }
    d.bus->publish("audit", j.dump());
}

void writeAuditEx(const AdminDeps& d, const std::string& action, const std::string& target_type,
                  const std::string& target_id, const std::string& result,
                  const std::string& detail, const std::string& op_id) {
    std::string who = currentActorLabel();
    if (who.empty()) who = "anonymous";
    AuditEntry e;
    e.actor = who;
    e.action = action;
    e.target_type = target_type;
    e.target_id = target_id;
    e.result = result.empty() ? "ok" : result;
    e.detail = detail;
    e.op_id = op_id;
    if (d.audit) d.audit->writeEntry(e);

    // 同一条审计也进事件流：AI/页面不需要轮询 /audit 就能看到「谁在做什么」
    if (d.bus == nullptr) return;
    json j;
    j["actor"] = e.actor;
    j["action"] = e.action;
    j["target_type"] = e.target_type;
    j["target_id"] = e.target_id;
    j["result"] = e.result;
    j["ts"] = AdminDb::nowMs();
    if (!e.detail.empty()) j["detail"] = e.detail;
    if (!e.op_id.empty()) j["op_id"] = e.op_id;
    d.bus->publish("audit", j.dump());
}

std::string callRelayVia(const AdminDeps& d, std::function<std::string()> fn) {
    if (d.relay == nullptr) return "{\"error\":\"relay not attached\"}";
    // fn 可能按引用捕获调用方栈上的变量（含输出参数）。等待超时后调用方会返回，
    // 此时若 relay 线程再执行 fn 就是悬空引用；用 abandoned 标记让回调跳过它。
    // 回调与超时路径用同一把锁互斥：fn 已经开始执行时，超时方必须等它结束才能返回。
    struct Task {
        std::function<std::string()> fn;
        std::promise<std::string>    promise;
        std::mutex                   mu;
        bool                         abandoned = false;
        bool                         done = false;
    };
    auto task = std::make_shared<Task>();
    task->fn = std::move(fn);
    std::future<std::string> fut = task->promise.get_future();

    // task 由 shared_ptr 持有：即使等待方超时返回，投递出去的回调也能安全执行
    if (!d.relay->postToLoop([task]() {
            Task* t = task.get();
            std::string result;
            {
                std::lock_guard<std::mutex> lk(t->mu);
                if (t->abandoned) {
                    result = "{\"error\":\"relay timeout\"}";
                }
                else {
                    try {
                        result = t->fn();
                    } catch (...) {
                        result = "{\"error\":\"internal\"}";
                    }
                    t->done = true;
                }
            }
            t->promise.set_value(result);
        })) {
        return "{\"error\":\"relay not running\"}";
    }

    if (fut.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
        std::unique_lock<std::mutex> lk(task->mu);
        if (!task->done) {
            task->abandoned = true;
            return "{\"error\":\"relay timeout\"}";
        }
        // 刚好在超时与取锁之间完成，返回真实结果
        lk.unlock();
        return fut.get();
    }
    return fut.get();
}

void emitEventTo(const AdminDeps& d, const std::string& type, const std::string& data_json) {
    if (d.bus) d.bus->publish(type, data_json);
}

namespace {

// 写接口必须留下审计。之前靠每个 handler 自觉：新增一条 POST 忘了 writeAudit，
// 没有任何检查会失败（check:docs 只校验「路由 ↔ 文档」对表）。
// 这里在路由层做一次运行期自检：写方法返回 2xx 但本线程一条审计都没写，
// 就按路由名告警一次——同一个路由只报一次，不刷屏。
void auditRequire(const char* method, const char* path, int before) {
    if (before != auditSeqTls()) return;
    if (strcmp(method, "POST") != 0 && strcmp(method, "PUT") != 0 &&
        strcmp(method, "DELETE") != 0 && strcmp(method, "PATCH") != 0)
        return;
    static std::mutex mu;
    static std::set<std::string> seen;
    std::string key = std::string(method) + " " + path;
    {
        std::lock_guard<std::mutex> lk(mu);
        if (!seen.insert(key).second) return;
    }
    logf_e_("[audit] %s 返回成功但没有写审计：写接口必须调用 writeAudit/writeAuditEx", key.c_str());
}

// handler 里的异常绝不能逃出去：libhv 的 HTTP 回调跑在 worker 线程里，
// 异常穿过回调就是 std::terminate —— 一条畸形请求能让整个 relay 退出，
// 所有人的隧道一起断（POST /api/v1/login 带 "[]" 就是这么崩的）。
// 这里统一兜住：记路由与异常内容，回 500。
template <class F>
int guardHandler(const char* path, const HttpContextPtr& ctx, const F& fn) {
    try {
        return fn();
    } catch (const std::exception& e) {
        logf_e_("[admin] %s handler 抛异常: %s", path, e.what());
    } catch (...) {
        logf_e_("[admin] %s handler 抛未知异常", path);
    }
    try {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"internal error\"}");
    } catch (...) {
    }
    return HTTP_STATUS_INTERNAL_SERVER_ERROR;
}

}  // namespace

void onRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
             AdminHandler h) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    d.service->Handle(method, path, [deps, need, h, method, path](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(deps, ctx, need, role);
        if (rc) return rc;
        const int audit_before = auditSeqTls();
        const int code = guardHandler(path, ctx, [&]() {
            h(deps, ctx);
            return (int)ctx->response->status_code;
        });
        if (code >= 400) return code;
        auditRequire(method, path, audit_before);
        return 200;
    });
}

void onRoleRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
                 AdminRoleHandler h) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    d.service->Handle(method, path, [deps, need, h, method, path](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(deps, ctx, need, role);
        if (rc) return rc;
        const int audit_before = auditSeqTls();
        const int code = guardHandler(path, ctx, [&]() {
            h(deps, ctx, role);
            return (int)ctx->response->status_code;
        });
        if (code >= 400) return code;
        auditRequire(method, path, audit_before);
        return 200;
    });
}

void onPublicRoute(const AdminDeps& d, const char* method, const char* path, AdminHandler h) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    d.service->Handle(method, path, [deps, h, path](const HttpContextPtr& ctx) {
        return guardHandler(path, ctx, [&]() {
            h(deps, ctx);
            return (int)ctx->response->status_code;
        });
    });
}

void onRouteAsync(const AdminDeps& d, const char* need, const char* method, const char* path,
                  AdminHandlerR h) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    d.service->Handle(method, path, [deps, need, h, method, path](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(deps, ctx, need, role);
        if (rc) return rc;
        const int audit_before = auditSeqTls();
        const int code = guardHandler(path, ctx, [&]() { return h(deps, ctx); });
        // code == HTTP_STATUS_NEXT(0)：handler 已把响应交给别的线程，审计也在那边写
        if (code != HTTP_STATUS_NEXT && (int)ctx->response->status_code < 400 && code < 400)
            auditRequire(method, path, audit_before);
        return code;
    });
}

void onActorRouteAsync(const AdminDeps& d, const char* need, const char* method, const char* path,
                       AdminActorHandlerR h) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    d.service->Handle(method, path, [deps, need, h, method, path](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(deps, ctx, need, role);
        if (rc) return rc;
        const int audit_before = auditSeqTls();
        const int code = guardHandler(path, ctx, [&]() { return h(deps, ctx, currentActorSnapshot()); });
        // code == HTTP_STATUS_NEXT(0)：handler 已把响应交给别的线程，此刻状态码还没意义
        if (code != HTTP_STATUS_NEXT && (int)ctx->response->status_code < 400 && code < 400)
            auditRequire(method, path, audit_before);
        return code;
    });
}

void onRoleRouteAsync(const AdminDeps& d, const char* need, const char* method, const char* path,
                      AdminRoleHandlerR h) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    d.service->Handle(method, path, [deps, need, h, method, path](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(deps, ctx, need, role);
        if (rc) return rc;
        const int audit_before = auditSeqTls();
        const int code = guardHandler(path, ctx, [&]() { return h(deps, ctx, role); });
        // 同上：异步 handler 的审计在工作线程里写，这里不能提前判定“没写审计”
        if (code != HTTP_STATUS_NEXT && (int)ctx->response->status_code < 400 && code < 400)
            auditRequire(method, path, audit_before);
        return code;
    });
}

void onActorRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
                  AdminActorHandler h) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    d.service->Handle(method, path, [deps, need, h, method, path](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(deps, ctx, need, role);
        if (rc) return rc;
        const int audit_before = auditSeqTls();
        const int code = guardHandler(path, ctx, [&]() {
            h(deps, ctx, currentActorSnapshot());
            return (int)ctx->response->status_code;
        });
        if (code >= 400) return code;
        auditRequire(method, path, audit_before);
        return code;
    });
}

void onActionRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
                   const char* action, AdminActionHandler h) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    const std::string act = action ? action : "";
    d.service->Handle(method, path, [deps, need, h, act, method, path](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(deps, ctx, need, role);
        if (rc) return rc;
        const int audit_before = auditSeqTls();
        const int code = guardHandler(path, ctx, [&]() {
            h(deps, ctx, act);
            return (int)ctx->response->status_code;
        });
        if (code >= 400) return code;
        auditRequire(method, path, audit_before);
        return code;
    });
}
