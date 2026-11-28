#include "relay_server.hpp"

#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/endpoint.hpp"
#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "common/token_util.hpp"
#include "relay/admin/backend/admin_server.hpp"
#include "hsocket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

#if defined(WITH_OPENSSL)
// mTLS 身份校验在 rtunnel 内完成，不改 libhv：
// 用公开的 hio_get_ssl() 取到 SSL*，直接读对端证书 SAN。
#include "openssl/ssl.h"
#include "openssl/x509v3.h"

static int peer_cert_san(hssl_t ssl, char* buf, int bufsize) {
    if (ssl == NULL || buf == NULL || bufsize <= 0) return -1;
    SSL* ssl_ = (SSL*)ssl;
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    X509* cert = SSL_get1_peer_certificate(ssl_);
#else
    X509* cert = SSL_get_peer_certificate(ssl_);
#endif
    if (cert == NULL) return -1;
    int ret = -1;
    GENERAL_NAMES* names = (GENERAL_NAMES*)X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
    if (names) {
        int n = sk_GENERAL_NAME_num(names);
        for (int i = 0; i < n; ++i) {
            GENERAL_NAME* nm = sk_GENERAL_NAME_value(names, i);
            if (nm->type != GEN_DNS) continue;
            const unsigned char* d = ASN1_STRING_get0_data(nm->d.dNSName);
            int len = ASN1_STRING_length(nm->d.dNSName);
            if (d == NULL || len <= 0 || len >= bufsize) continue;
            memcpy(buf, d, (size_t)len);
            buf[len] = '\0';
            ret = 0;
            break;
        }
        GENERAL_NAMES_free(names);
    }
    X509_free(cert);
    return ret;
}
#endif

// accept 回调拿不到 hio_context（新连接尚未挂对象），用进程内单例指针
static RelayServer* g_self = nullptr;

// ---------------------------------------------------------------- 回调薄封装

void RelayServer::readCb(hio_t* io, void* buf, int n) {
    auto* c = (RelayConn*)hio_context(io);
    if (c) c->server->onRead(c, buf, n);
}

void RelayServer::closeCb(hio_t* io) {
    auto* c = (RelayConn*)hio_context(io);
    if (c) c->server->onClose(c);
}

void RelayServer::acceptCb(hio_t* io) {
    if (g_self) g_self->onAccept(io);
}

void RelayServer::hsTimeoutCb(htimer_t* t) {
    auto* c = (RelayConn*)hevent_userdata(t);
    if (c) c->server->onHsTimeout(c);
}

void RelayServer::statsCb(htimer_t* t) {
    auto* self = (RelayServer*)hevent_userdata(t);
    if (self) self->onStats();
}

void RelayServer::tokenCutCb(htimer_t* t) {
    auto* self = (RelayServer*)hevent_userdata(t);
    if (self) self->tokenApplyCuts();
}

void RelayServer::tokenCb(htimer_t* t) {
    auto* self = (RelayServer*)hevent_userdata(t);
    if (self) self->tokenSweep();
}

void RelayServer::drainCb(htimer_t* t) {
    auto* self = (RelayServer*)hevent_userdata(t);
    if (self) self->onDrain(t);
}

void RelayServer::shutdownCb(hsignal_t* sig) {
    auto* self = (RelayServer*)hevent_userdata(sig);
    if (self) self->onShutdown((int)hevent_id(sig));
}

// ---------------------------------------------------------------- ACL

static int pattern_match(const char* pat, const char* s) {
    size_t n = strlen(pat);
    if (n > 0 && pat[n - 1] == '*') {
        return strncmp(pat, s, n - 1) == 0;
    }
    return strcmp(pat, s) == 0;
}

RelayConn* RelayServer::findClientByUser(const char* user) {
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role == rtnp::ROLE_CLIENT && c->authed && strcmp(c->user, user) == 0) return c;
    }
    return NULL;
}

void RelayServer::addPending(RelayConn* a, uint32_t a_sid, const char* devid, uint16_t port, uint16_t flags) {
    auto* p = new PendingOpen{};
    p->a = a;
    p->a_sid = a_sid;
    snprintf(p->devid, sizeof(p->devid), "%s", devid);
    p->port = port;
    p->flags = flags;
    p->deadline_ms = hloop_now_ms(loop) + 10000;
    p->next = pending;
    pending = p;
}

void RelayServer::completePending(const char* devid) {
    RelayConn* agent = findAgent(devid);
    if (agent == NULL) return;
    PendingOpen** pp = &pending;
    while (*pp) {
        PendingOpen* p = *pp;
        if (strcmp(p->devid, devid) != 0) { pp = &p->next; continue; }
        *pp = p->next;
        if (p->a == NULL || p->a->io == NULL || hio_is_closed(p->a->io)) { delete p; continue; }

        auto* s = new RelayStream{};
        s->a = p->a; s->a_sid = p->a_sid;
        s->c = agent; s->c_sid = ++agent->next_c_sid;
        s->port = p->port;
        s->kind = "shell";
        s->opened_at_ms = s->last_active_ms = hloop_now_ms(loop);
        s->next_a = p->a->streams; p->a->streams = s;
        s->next_c = agent->streams; agent->streams = s;

        rtnp::Writer w;
        w.u16(p->port);
        rtnp::send(agent->io, rtnp::OPEN, s->c_sid, w.data, (uint16_t)w.len, p->flags);
        logf_("[relay] OPEN_SHELL %s resumed (a_sid=%u c_sid=%u)", devid, s->a_sid, s->c_sid);
        delete p;
    }
}

void RelayServer::sweepPending() {
    uint64_t now = hloop_now_ms(loop);
    PendingOpen** pp = &pending;
    while (*pp) {
        PendingOpen* p = *pp;
        if (now < p->deadline_ms) { pp = &p->next; continue; }
        *pp = p->next;
        if (p->a && p->a->io && !hio_is_closed(p->a->io)) {
            sendErr(p->a->io, rtnp::OPEN_FAIL, p->a_sid, rtnp::TIMEOUT, "agent spawn timeout");
        }
        logf_("[relay] OPEN_SHELL %s: spawn timeout", p->devid);
        delete p;
    }
}

void RelayServer::sweepIdleAgents() {
    // agent 每 15s 发一次 PING，60s 没有任何帧就认为整机失联。
    // 没有这一步时 TCP 会一直挂着重传，管理台会把已经断电的设备显示成在线。
    static const uint64_t kIdleMs = 60000;
    uint64_t now = hloop_now_ms(loop);
    // hio_close 会同步触发 onClose 并 delete 连接，先收集再关闭
    std::vector<hio_t*> dead;
    std::vector<std::string> devids;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role != rtnp::ROLE_AGENT || !c->authed || c->io == NULL) continue;
        if (now < c->last_seen_ms || now - c->last_seen_ms < kIdleMs) continue;
        dead.push_back(c->io);
        devids.push_back(c->devid);
    }
    for (size_t i = 0; i < dead.size(); ++i) {
        logf_("[relay] agent idle timeout (60s), close: %s", devids[i].c_str());
        hio_close(dead[i]);
    }
}

void RelayServer::sweepStreams() {
    if (stream_idle_timeout_ms == 0) return;
    uint64_t now = hloop_now_ms(loop);
    // 先收集再删除：streamRemove 会同时改两侧链表
    std::vector<RelayStream*> dead;
    for (RelayConn* c = agents; c; c = c->reg_next) {
        for (RelayStream* s = c->streams; s; s = s->next_c) {
            if (now >= s->last_active_ms && now - s->last_active_ms >= stream_idle_timeout_ms) {
                dead.push_back(s);
            }
        }
    }
    for (auto* s : dead) {
        uint64_t idle_s = (now - s->last_active_ms) / 1000;
        if (verbose) {
            logf_("[relay] stream idle %llus, reset: a=%s a_sid=%u c=%s c_sid=%u",
                  (unsigned long long)idle_s, s->a ? s->a->user : "", s->a_sid,
                  s->c ? s->c->devid : "", s->c_sid);
        }
        if (s->a && s->a->io && !hio_is_closed(s->a->io)) {
            sendErr(s->a->io, rtnp::RESET, s->a_sid, rtnp::TIMEOUT, "stream idle timeout");
        }
        if (s->c && s->c->io && !hio_is_closed(s->c->io)) {
            sendErr(s->c->io, rtnp::RESET, s->c_sid, rtnp::TIMEOUT, "stream idle timeout");
        }
        ++stats.streams_idle_reset_total;
        s->a_closed = s->c_closed = 1;
        streamRemove(s);
    }
}

void RelayServer::dropPendingFor(RelayConn* a) {
    PendingOpen** pp = &pending;
    while (*pp) {
        PendingOpen* p = *pp;
        if (p->a == a) { *pp = p->next; delete p; }
        else pp = &p->next;
    }
}

void RelayServer::setGroupAcl(std::vector<GroupAclRule> rules, std::set<std::string> users,
                              std::set<long long> scoped_tokens,
                              std::map<std::string, long long> device_tenants) {
    acl_groups = std::move(rules);
    acl_grouped_users = std::move(users);
    acl_scoped_tokens = std::move(scoped_tokens);
    acl_device_tenant = std::move(device_tenants);
    if (verbose) logf_("[relay] group acl: %zu rules, %zu grouped users, %zu scoped tokens",
                       acl_groups.size(), acl_grouped_users.size(), acl_scoped_tokens.size());
}

// 规则是否适用于本次连接：配了 rtk 权限组的令牌只认令牌级规则（哪怕规则为空 = 拒绝），
// 未配组的令牌用账号级规则（token_id=0）
bool RelayServer::groupAclApplies(const GroupAclRule& r, const char* user, long long token_id) const {
    if (r.user != user) return false;
    if (token_id != 0 && acl_scoped_tokens.count(token_id)) return r.token_id == token_id;
    return r.token_id == 0;
}

// ---------------------------------------------------------------- Token 运行时

void RelayServer::setAuthPolicies(const std::string& json) {
    auto doc = nlohmann::json::parse(json, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || !doc.contains("tokens")) {
        logf_("[relay] auth policies: bad payload");
        return;
    }
    account_active.clear();
    if (doc.contains("accounts") && doc["accounts"].is_object()) {
        for (auto it = doc["accounts"].begin(); it != doc["accounts"].end(); ++it) {
            account_active[it.key()] = it.value() == "active" ? 1 : 0;
        }
    }
    // 租户套餐：并发与月流量在数据面强制。used_bytes 是成员令牌当前周期用量之和，
    // 用作重启后的下界（本地内存里的值只会更大）。
    tenant_limit.clear();
    if (doc.contains("tenants") && doc["tenants"].is_object()) {
        long long month_start =
            rtutil::tokenPeriodStart(rtutil::PERIOD_MONTHLY, (long long)time(NULL) * 1000);
        for (auto it = doc["tenants"].begin(); it != doc["tenants"].end(); ++it) {
            long long tid = atoll(it.key().c_str());
            if (tid <= 0 || !it.value().is_object()) continue;
            TenantLimit l;
            l.max_devices = it.value().value("max_devices", 0);
            l.max_sessions = it.value().value("max_sessions", 0);
            l.quota_bytes = it.value().value("quota_bytes", (long long)0);
            tenant_limit[tid] = l;
            TenantUsage& tu = tenant_usage[tid];
            long long base = it.value().value("used_bytes", (long long)0);
            if (tu.period_start_ms != month_start) {
                tu.used_bytes = base;
                tu.period_start_ms = month_start;
            } else if (base > tu.used_bytes) {
                tu.used_bytes = base;
            }
            tenant_period_start = month_start;
        }
    }
    std::unordered_map<std::string, TokenPolicy> next;
    for (auto& item : doc["tokens"]) {
        if (!item.is_object()) continue;
        TokenPolicy p;
        p.id = item.value("id", 0LL);
        p.account_id = item.value("account_id", 0LL);
        p.username = item.value("username", std::string());
        p.hash = item.value("hash", std::string());
        p.prefix = item.value("prefix", std::string());
        p.name = item.value("name", std::string());
        p.status = item.value("status", std::string()) == "active" ? 0 : 1;
        p.account_active = item.value("account_status", std::string()) == "active" ? 1 : 0;
        p.expires_at_ms = item.value("expires_at_ms", 0LL);
        p.quota_bytes = item.value("quota_bytes", 0LL);
        p.quota_period = (int)rtutil::tokenPeriodFromName(item.value("quota_period", std::string("total")));
        p.period_start_ms = item.value("period_start_ms", 0LL);
        p.used_base = item.value("used_bytes", 0LL);
        p.rate_per_min = item.value("rate_per_min", 0);
        p.burst = item.value("burst", 0);
        p.max_sessions = item.value("max_sessions", 0);
        p.quota_action = item.value("quota_action", std::string()) == "block" ? 1 : 0;
        p.tenant_id = item.value("tenant_id", (long long)1);
        p.rate_bps = item.value("rate_bps", (long long)0);
        if (p.hash.empty()) continue;

        auto it = token_usage.find(p.id);
        if (it == token_usage.end()) {
            TokenUsage u;
            u.used_bytes = p.used_base;
            u.reported_bytes = p.used_base;   // DB 里已有的用量不再重复上报
            u.period_start_ms = p.period_start_ms;
            u.tenant_id = p.tenant_id;
            u.rate_last_ms = hloop_now_ms(loop);
            token_usage[p.id] = u;
        } else if (p.period_start_ms > 0 && p.period_start_ms > it->second.period_start_ms) {
            // 周期已重置（或管理员改了周期），以 DB 为准；未上报的增量仍记到旧周期
            long long delta = it->second.used_bytes - it->second.reported_bytes;
            if (delta > 0) {
                usagePushRaw("token", std::to_string(p.id), "bytes", delta, "",
                             usageLocalDay((long long)time(NULL) * 1000), p.tenant_id);
            }
            it->second.used_bytes = p.used_base;
            it->second.reported_bytes = p.used_base;
            it->second.period_start_ms = p.period_start_ms;
            it->second.tenant_id = p.tenant_id;
            it->second.bucket = 0;
        } else if (p.period_start_ms == it->second.period_start_ms && p.used_base > it->second.used_bytes) {
            // 落库值比本地大（例如重启后），取大者
            it->second.used_bytes = p.used_base;
        }
        // 账号换租户后，用量归属跟着走（租户统计与断连都读这里）
        auto uit = token_usage.find(p.id);
        if (uit != token_usage.end()) uit->second.tenant_id = p.tenant_id;
        next[p.hash] = p;
    }
    token_cache = std::move(next);

    // 丢掉已删除 Token 的运行状态
    for (auto it = token_usage.begin(); it != token_usage.end();) {
        bool keep = false;
        for (auto& kv : token_cache) {
            if (kv.second.id == it->first) { keep = true; break; }
        }
        if (keep) ++it;
        else {
            long long delta = it->second.used_bytes - it->second.reported_bytes;
            if (delta > 0) {
                usagePushRaw("token", std::to_string(it->first), "bytes", delta, "",
                             usageLocalDay((long long)time(NULL) * 1000), it->second.tenant_id);
            }
            it = token_usage.erase(it);
        }
    }

    // 停用/过期/账号停用的 Token：踢掉在线连接（先收集，close 会同步 delete）
    uint64_t now = (uint64_t)time(NULL) * 1000;
    std::vector<RelayConn*> dead_conns;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->token_id == 0) continue;
        const TokenPolicy* p = tokenById(c->token_id);
        bool dead = (p == nullptr) || p->status != 0 || !p->account_active ||
                    (p->expires_at_ms > 0 && (int64_t)now >= p->expires_at_ms);
        if (dead) dead_conns.push_back(c);
    }
    for (RelayConn* c : dead_conns) {
        sendErr(c->io, rtnp::ERROR, 0, rtnp::TOKEN_DISABLED, "token disabled");
        connCloseAllStreams(c, rtnp::TOKEN_DISABLED);
        hio_close(c->io);
    }
    if (verbose) logf_("[relay] auth policies: %zu tokens, %zu accounts",
                       token_cache.size(), account_active.size());
}

std::string RelayServer::tokenUsageSnapshot() {
    nlohmann::json arr = nlohmann::json::array();
    for (auto& kv : token_usage) {
        nlohmann::json j;
        j["id"] = kv.first;
        j["used_bytes"] = kv.second.used_bytes;
        j["period_start_ms"] = kv.second.period_start_ms;
        j["last_used_ms"] = (long long)kv.second.last_used_ms;
        j["last_used_ip"] = kv.second.last_ip;
        arr.push_back(j);
    }
    return arr.dump();
}

const TokenPolicy* RelayServer::tokenById(long long id) const {
    for (auto& kv : token_cache) {
        if (kv.second.id == id) return &kv.second;
    }
    return nullptr;
}

TokenPolicy* RelayServer::tokenById(long long id) {
    for (auto& kv : token_cache) {
        if (kv.second.id == id) return &kv.second;
    }
    return nullptr;
}

void RelayServer::tokenSweep() {
    uint64_t now = (uint64_t)time(NULL) * 1000;

    // 租户月流量跨月归零（配额是自然月）
    long long month_start = rtutil::tokenPeriodStart(rtutil::PERIOD_MONTHLY, (int64_t)now);
    if (month_start != tenant_period_start) {
        for (auto& kv : tenant_usage) kv.second.used_bytes = 0;
        tenant_period_start = month_start;
    }

    for (auto it = token_cache.begin(); it != token_cache.end();) {
        TokenPolicy& p = it->second;
        bool expired = p.status != 0 || !p.account_active ||
                       (p.expires_at_ms > 0 && (int64_t)now >= p.expires_at_ms);
        if (expired) {
            tokenDropConnections(p.id, rtnp::TOKEN_DISABLED, "token disabled");
            it = token_cache.erase(it);
            continue;
        }
        // 周期重置
        TokenUsage& u = token_usage[p.id];
        if (p.quota_period != rtutil::PERIOD_TOTAL && u.period_start_ms > 0) {
            int64_t next = rtutil::tokenPeriodNextFrom((rtutil::TokenPeriod)p.quota_period, u.period_start_ms);
            if (next > 0 && (int64_t)now >= next) {
                long long delta = u.used_bytes - u.reported_bytes;
                if (delta > 0) {
                    usagePushRaw("token", std::to_string(p.id), "bytes", delta, "",
                                 usageLocalDay((long long)now), u.tenant_id);
                }
                u.used_bytes = 0;
                u.reported_bytes = 0;
                u.period_start_ms = rtutil::tokenPeriodStart((rtutil::TokenPeriod)p.quota_period, (int64_t)now);
            }
        }
        ++it;
    }
}

void RelayServer::tokenDropConnections(long long token_id, uint16_t code, const char* msg) {
    // 先收集再关闭：hio_close 会同步触发 onClose 并 delete 连接，不能边走链表边关
    std::vector<RelayConn*> targets;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->token_id == token_id) targets.push_back(c);
    }
    for (RelayConn* c : targets) {
        sendErr(c->io, rtnp::ERROR, 0, code, msg);
        connCloseAllStreams(c, code);
        hio_close(c->io);
    }
}

void RelayServer::tokenApplyCuts() {
    if (!pending_tenant_cuts.empty()) {
        std::set<long long> tenants;
        tenants.swap(pending_tenant_cuts);
        std::vector<long long> victims;
        for (auto& kv : token_usage) {
            if (tenants.count(kv.second.tenant_id)) victims.push_back(kv.first);
        }
        for (long long id : victims)
            tokenDropConnections(id, rtnp::QUOTA_EXCEEDED, "tenant quota exceeded");
    }
    if (pending_token_cuts.empty()) return;
    std::set<long long> ids;
    ids.swap(pending_token_cuts);
    for (long long id : ids) tokenDropConnections(id, rtnp::QUOTA_EXCEEDED, "token quota exceeded");
}

int RelayServer::tenantSessions(long long tenant_id) const {
    int n = 0;
    for (auto& kv : token_usage) {
        if (kv.second.tenant_id == tenant_id) n += kv.second.active_sessions;
    }
    return n;
}

// 带宽整形：按令牌做令牌桶（容量 = 200ms 的量，最小 8 KiB）。
// 超额时暂停“数据来源”那一侧的读，TCP 窗口自然把压力传回发送方；
// 上行来源是客户端连接（精确到令牌），下行来源是设备连接（该设备上的流一起等），
// 单次暂停上限 500ms，由 50ms 的 rateSweep 恢复。
void RelayServer::rateCheck(RelayConn* tokenConn, RelayConn* src, uint32_t n) {
    if (tokenConn == nullptr || src == nullptr || n == 0) return;
    long long tid = tokenConn->token_id;
    if (tid <= 0) return;
    const TokenPolicy* p = tokenById(tid);
    if (p == nullptr || p->rate_bps <= 0) return;
    auto it = token_usage.find(tid);
    if (it == token_usage.end()) return;
    TokenUsage& u = it->second;

    uint64_t now = hloop_now_ms(loop);
    if (u.rate_last_ms == 0) {
        u.rate_tokens = (double)p->rate_bps * 0.2;
        u.rate_last_ms = now;
    }
    if (now > u.rate_last_ms) {
        u.rate_tokens += (double)p->rate_bps * (double)(now - u.rate_last_ms) / 1000.0;
        double cap = (double)p->rate_bps * 0.2;
        if (cap < 8192.0) cap = 8192.0;
        if (u.rate_tokens > cap) u.rate_tokens = cap;
        u.rate_last_ms = now;
    }
    u.rate_tokens -= (double)n;
    if (u.rate_tokens >= 0) return;

    int wait_ms = (int)(-u.rate_tokens * 1000.0 / (double)p->rate_bps) + 1;
    if (wait_ms < 10) wait_ms = 10;
    if (wait_ms > 500) wait_ms = 500;
    uint64_t until = now + (uint64_t)wait_ms;
    if (src->rate_paused_until == 0) {
        hio_read_stop(src->io);
        src->rate_paused_until = until;
    } else if (until > src->rate_paused_until) {
        src->rate_paused_until = until;
    }
}

void RelayServer::rateSweep() {
    uint64_t now = hloop_now_ms(loop);
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->rate_paused_until == 0 || now < c->rate_paused_until) continue;
        c->rate_paused_until = 0;
        hio_read_start(c->io);
    }
}

void RelayServer::tokenAddBytes(RelayConn* c, uint32_t n) {
    if (c == NULL || c->token_id == 0 || n == 0) return;
    auto uit = token_usage.find(c->token_id);
    if (uit == token_usage.end()) return;
    TokenUsage& u = uit->second;
    u.used_bytes += n;
    u.last_used_ms = (uint64_t)time(NULL) * 1000;
    snprintf(u.last_ip, sizeof(u.last_ip), "%s", c->remote_addr);

    const TokenPolicy* p = tokenById(c->token_id);

    // 租户月度流量：成员令牌累加；到顶后断开该租户全部令牌（事件循环末尾统一处理）
    if (p != nullptr && p->tenant_id > 0) {
        TenantUsage& tu = tenant_usage[p->tenant_id];
        if (tenant_period_start > 0 && tu.period_start_ms != tenant_period_start) {
            tu.used_bytes = 0;
            tu.period_start_ms = tenant_period_start;
        }
        tu.used_bytes += n;
        auto lt = tenant_limit.find(p->tenant_id);
        if (lt != tenant_limit.end() && lt->second.quota_bytes > 0 &&
            tu.used_bytes >= lt->second.quota_bytes &&
            pending_tenant_cuts.count(p->tenant_id) == 0) {
            logf_("[relay] tenant %lld quota exceeded (%lld bytes)", (long long)p->tenant_id,
                  (long long)tu.used_bytes);
            pending_tenant_cuts.insert(p->tenant_id);
            htimer_t* t = htimer_add(loop, tokenCutCb, 1, 1);
            hevent_set_userdata(t, this);
        }
    }

    if (p == nullptr || p->quota_bytes <= 0) return;
    if (u.used_bytes < p->quota_bytes) return;
    if (p->quota_action == 1) return;   // block：已有会话继续，只拒绝新 OPEN
    // 这里在帧处理路径内，直接 close 会同步 delete 连接并造成悬垂，改为事件循环末尾统一处理
    logf_("[relay] token %lld quota exceeded (%lld bytes)", (long long)c->token_id,
          (long long)u.used_bytes);
    if (pending_token_cuts.insert(c->token_id).second) {
        htimer_t* t = htimer_add(loop, tokenCutCb, 1, 1);
        hevent_set_userdata(t, this);
    }
}

bool RelayServer::tokenRateAllow(RelayConn* c, uint32_t* retry_after_ms) {
    if (c == NULL || c->token_id == 0) return true;
    const TokenPolicy* p = tokenById(c->token_id);
    if (p == nullptr || p->rate_per_min <= 0) return true;
    TokenUsage& u = token_usage[c->token_id];
    int burst = p->burst > 0 ? p->burst : p->rate_per_min;
    double rate = p->rate_per_min / 60.0;   // 每秒补充
    uint64_t now = (uint64_t)time(NULL) * 1000;
    if (u.refill_ms == 0) {
        u.bucket = burst;
        u.refill_ms = now;
    } else if (now > u.refill_ms) {
        u.bucket += (now - u.refill_ms) * rate / 1000.0;
        if (u.bucket > burst) u.bucket = burst;
        u.refill_ms = now;
    }
    if (u.bucket >= 1.0) {
        u.bucket -= 1.0;
        return true;
    }
    if (retry_after_ms) {
        double need = 1.0 - u.bucket;
        *retry_after_ms = (uint32_t)(need / rate * 1000.0) + 1;
    }
    return false;
}

void RelayServer::tokenSessionAdd(RelayConn* c) {
    if (c == NULL || c->token_id == 0) return;
    token_usage[c->token_id].active_sessions++;
}

void RelayServer::tokenSessionRemove(RelayConn* c) {
    if (c == NULL || c->token_id == 0) return;
    auto it = token_usage.find(c->token_id);
    if (it != token_usage.end() && it->second.active_sessions > 0) it->second.active_sessions--;
}

static bool aclPortAllowed(const std::string& ports, uint16_t port) {
    if (ports.empty()) return false;
    size_t pos = 0;
    while (pos <= ports.size()) {
        size_t comma = ports.find(',', pos);
        std::string one = ports.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        while (!one.empty() && (one[0] == ' ' || one[0] == '\t')) one.erase(0, 1);
        if (one == "*") return true;
        size_t dash = one.find('-');
        if (dash == std::string::npos) {
            if (atoi(one.c_str()) == port) return true;
        } else {
            int lo = atoi(one.substr(0, dash).c_str());
            int hi = atoi(one.substr(dash + 1).c_str());
            if (lo <= port && port <= hi) return true;
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
}

static bool aclTtyAllowed(const std::string& ttys, const char* path) {
    if (ttys.empty() || !path || !path[0]) return false;
    size_t pos = 0;
    while (pos <= ttys.size()) {
        size_t comma = ttys.find(',', pos);
        std::string one = ttys.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        while (!one.empty() && (one[0] == ' ' || one[0] == '\t')) one.erase(0, 1);
        if (!one.empty() && pattern_match(one.c_str(), path)) return true;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
}

bool RelayServer::groupAclDevice(const char* user, long long token_id, const char* devid) {
    if (allow_all) return true;
    for (auto& r : acl_groups) {
        if (!groupAclApplies(r, user, token_id)) continue;
        if (pattern_match(r.devid.c_str(), devid)) return true;
    }
    return false;
}

bool RelayServer::groupAclCheck(const char* user, long long token_id, const char* devid, uint16_t port,
                                int is_shell, const char* tty_path, int tty_write, int is_fs, int fs_rw,
                                int is_svc) {
    if (allow_all) return true;
    long long dev_tenant = 1;   // 未登记的设备按默认租户
    auto dt = acl_device_tenant.find(devid);
    if (dt != acl_device_tenant.end()) dev_tenant = dt->second;
    for (auto& r : acl_groups) {
        if (!groupAclApplies(r, user, token_id)) continue;
        if (r.tenant_id != dev_tenant) continue;   // 跨租户一律不匹配
        if (!pattern_match(r.devid.c_str(), devid)) continue;
        if (is_shell) {
            if (r.shell) return true;
        } else if (tty_path && tty_path[0]) {
            // 只读监听只需 tty.read；普通打开 / 强制接管要求 tty.write
            if (aclTtyAllowed(r.tty, tty_path) && (tty_write == 0 || r.tty_write)) return true;
        } else if (is_fs) {
            if (r.file >= (fs_rw ? 2 : 1)) return true;
        } else if (is_svc) {
            if (r.svc) return true;
        } else if (aclPortAllowed(r.ports, port)) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- 注册表与流

RelayConn* RelayServer::findAgent(const char* devid) {
    for (RelayConn* c = agents; c; c = c->reg_next) {
        if (strcmp(c->devid, devid) == 0) return c;
    }
    return NULL;
}

// 一台设备的完整状态。caps 的缺省语义与 agentBootMs 一致：表里没有就是「未知」。
DeviceState RelayServer::snapshotOf(RelayConn* c) {
    DeviceState d;
    if (c == NULL) return d;
    d.devid = c->devid;
    d.remote_addr = c->remote_addr;
    d.connected_at_ms = c->connected_at_ms;
    d.last_seen_ms = c->last_seen_ms;
    d.bytes_in = c->bytes_in;
    d.bytes_out = c->bytes_out;
    for (RelayStream* s = c->streams; s; s = s->next_c) ++d.streams;

    d.version = agentVersion(c->devid);
    d.arch = agentArch(c->devid);
    d.local_web = agentLocalWeb(c->devid);
    d.nmap_version = agentNmapVersion(c->devid);
    d.ports = agentPorts(c->devid);
    d.boot_ms = agentBootMs(c->devid);

    auto sh = caps_shell.find(c->devid);
    d.caps_shell = (sh == caps_shell.end()) ? 1 : sh->second;  // 旧 agent 默认允许 shell
    d.caps_ota = agentOtaCap(c->devid);
    d.caps_net = agentNetCap(c->devid);
    d.caps_proc = agentProcCap(c->devid);
    d.caps_nmap = agentNmapCap(c->devid);
    return d;
}

std::vector<DeviceState> RelayServer::deviceStates() {
    std::vector<DeviceState> out;
    for (RelayConn* c = agents; c; c = c->reg_next) {
        if (c->role != rtnp::ROLE_AGENT || !c->authed) continue;
        out.push_back(snapshotOf(c));
    }
    return out;
}

bool RelayServer::deviceState(const char* devid, DeviceState& out) {
    RelayConn* c = findAgent(devid);
    if (c == NULL || c->role != rtnp::ROLE_AGENT || !c->authed) return false;
    out = snapshotOf(c);
    return true;
}

RelayStream* RelayServer::findStreamByA(RelayConn* a, uint32_t sid, RelayStream** prev) {
    RelayStream* p = NULL;
    for (RelayStream* s = a->streams; s; p = s, s = s->next_a) {
        if (s->a_sid == sid) { if (prev) *prev = p; return s; }
    }
    return NULL;
}

RelayStream* RelayServer::findStreamByC(RelayConn* c, uint32_t sid, RelayStream** prev) {
    RelayStream* p = NULL;
    for (RelayStream* s = c->streams; s; p = s, s = s->next_c) {
        if (s->c_sid == sid) { if (prev) *prev = p; return s; }
    }
    return NULL;
}

void RelayServer::streamRemove(RelayStream* s) {
    RelayStream* prev = NULL;
    if (findStreamByA(s->a, s->a_sid, &prev)) {
        if (prev) prev->next_a = s->next_a; else s->a->streams = s->next_a;
    }
    if (s->c) {
        prev = NULL;
        if (findStreamByC(s->c, s->c_sid, &prev)) {
            if (prev) prev->next_c = s->next_c; else s->c->streams = s->next_c;
        }
    }
    if (s->opened) {
        nlohmann::json ev;
        ev["devid"] = (s->c && s->c->devid[0]) ? s->c->devid : "";
        ev["kind"] = s->kind ? s->kind : "port";
        ev["port"] = (int)s->port;
        ev["token_id"] = (s->a ? s->a->token_id : 0);
        ev["bytes_up"] = (long long)s->bytes_up;
        ev["bytes_down"] = (long long)s->bytes_down;
        uint64_t now = hloop_now_ms(loop);
        ev["duration_ms"] = now > s->opened_at_ms ? (long long)(now - s->opened_at_ms) : 0;
        pushEvent("stream.close", ev.dump());
    }
    usageOnStreamClose(s);
    tokenSessionRemove(s->a);
    delete s;
}

void RelayServer::sendErr(hio_t* io, uint8_t type, uint32_t sid, uint16_t code, const char* msg) {
    if (type == rtnp::AUTH_FAIL) ++stats.auth_failed_total;
    if (type == rtnp::OPEN_FAIL) ++stats.streams_open_failed_total;
    if (code == rtnp::PROTOCOL_ERROR) ++stats.frame_errors_total;
    rtnp::Writer w;
    w.u16(code);
    w.str(msg ? msg : "");
    rtnp::send(io, type, sid, w.data, (uint16_t)w.len);
}

void RelayServer::forward(RelayConn* to, uint8_t type, uint32_t sid, const uint8_t* payload, uint16_t len, uint16_t flags) {
    if (to && to->io && !hio_is_closed(to->io)) {
        if (rtnp::send(to->io, type, sid, payload, len, flags) == 0) {
            to->bytes_out += (uint64_t)len + rtnp::HEADER_SIZE;
            ++stats.frames_forwarded_total;
            stats.bytes_forwarded_total += (uint64_t)len + rtnp::HEADER_SIZE;
        }
    }
}

// mTLS 身份校验：对端证书 SAN 必须与 AUTH 声称的身份一致（agent 的 devid、
// client 的 user）——身份取自证书，不信任自报。返回 1 = 通过，0 = 已拒绝并关闭。
int RelayServer::checkPeerSan(RelayConn* c, const char* claimed, const char* what, const char* id_name) {
    // 吊销黑名单优先于一切：身份被吊销即拒（与是否 mTLS 无关）
    if (isRevoked(claimed)) {
        logf_("[relay] %s identity revoked: %s=%s", what, id_name, claimed);
        sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "identity revoked");
        hio_close(c->io);
        return 0;
    }
    if (!require_mtls) return 1;
#ifdef WITH_OPENSSL
    char san[256] = {0};
    if (peer_cert_san(hio_get_ssl(c->io), san, sizeof(san)) != 0 ||
        strcmp(san, claimed) != 0) {
        logf_("[relay] %s cert SAN mismatch: %s=%s san=%s", what, id_name, claimed, san);
        sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "cert identity mismatch");
        hio_close(c->io);
        return 0;
    }
    return 1;
#else
    logf_("[relay] mTLS required but built without OpenSSL");
    sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "mtls unsupported");
    hio_close(c->io);
    return 0;
#endif
}

void RelayServer::registryRemove(RelayConn* c) {
    RelayConn** pp = &agents;
    while (*pp) {
        if (*pp == c) { *pp = c->reg_next; break; }
        pp = &(*pp)->reg_next;
    }
}

void RelayServer::connCloseAllStreams(RelayConn* c, uint16_t code) {
    RelayStream* s = c->streams;
    while (s) {
        RelayStream* next = (c->role == rtnp::ROLE_AGENT) ? s->next_c : s->next_a;
        RelayConn* peer = (c->role == rtnp::ROLE_AGENT) ? s->a : s->c;
        if (peer && peer->io && !hio_is_closed(peer->io)) {
            sendErr(peer->io, rtnp::RESET,
                    c->role == rtnp::ROLE_AGENT ? s->a_sid : s->c_sid, code, "peer gone");
        }
        // 解链另一侧，避免悬垂
        s->a_closed = s->c_closed = 1;
        streamRemove(s);
        s = next;
    }
    c->streams = NULL;
}

// ---------------------------------------------------------------- 管理台写操作

bool RelayServer::kickStream(uint32_t a_sid) {
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role != rtnp::ROLE_CLIENT) continue;
        RelayStream* s = findStreamByA(c, a_sid, NULL);
        if (!s) continue;
        if (s->a && !hio_is_closed(s->a->io)) {
            sendErr(s->a->io, rtnp::RESET, s->a_sid, rtnp::CANCELLED, "kicked by admin");
        }
        if (s->c && !hio_is_closed(s->c->io)) {
            sendErr(s->c->io, rtnp::RESET, s->c_sid, rtnp::CANCELLED, "kicked by admin");
        }
        s->a_closed = s->c_closed = 1;
        streamRemove(s);
        logf_("[relay] stream kicked: a_sid=%u", a_sid);
        return true;
    }
    return false;
}

bool RelayServer::kickAgent(const char* devid) {
    RelayConn* c = findAgent(devid);
    if (c == NULL) return false;
    connCloseAllStreams(c, rtnp::CANCELLED);
    registryRemove(c);
    hio_close(c->io);
    logf_("[relay] agent kicked: %s", devid);
    return true;
}

int RelayServer::kickClientSessions(const std::vector<std::string>& users, long long token_id,
                                    const char* reason) {
    if (users.empty() && token_id <= 0) return 0;
    // hio_close 会同步触发 onClose 并 delete 连接，先收集再关
    std::vector<RelayConn*> dead;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role != rtnp::ROLE_CLIENT || c->admin_proxy) continue;
        if (token_id > 0) {
            if (c->token_id != token_id) continue;
        } else {
            bool hit = false;
            for (const auto& u : users)
                if (u == c->user) { hit = true; break; }
            if (!hit) continue;
        }
        dead.push_back(c);
    }
    for (RelayConn* c : dead) {
        if (!c->io || hio_is_closed(c->io)) continue;
        logf_("[relay] client session revoked: user=%s token=%lld (%s)", c->user, (long long)c->token_id,
              reason ? reason : "");
        connCloseAllStreams(c, rtnp::CANCELLED);
        hio_close(c->io);
    }
    return (int)dead.size();
}

bool RelayServer::isRevoked(const std::string& san) const {
    for (const auto& r : revoked_sans) {
        if (r == san) return true;
    }
    return false;
}

bool RelayServer::revokeSan(const std::string& san) {
    if (!isRevoked(san)) {
        revoked_sans.push_back(san);
        if (!cert_dir.empty()) {
            FILE* fp = fopen((cert_dir + "/revoked.txt").c_str(), "a");
            if (fp) {
                fprintf(fp, "%s\n", san.c_str());
                fclose(fp);
            }
        }
    }
    // 先收集再关闭：hio_close 可能同步触发 onClose → delete c，不能边遍历边关
    std::vector<RelayConn*> victims;
    for (RelayConn* c = conns; c; c = c->next_all) {
        const char* id = (c->role == rtnp::ROLE_AGENT) ? c->devid : c->user;
        if (id[0] && san == id) victims.push_back(c);
    }
    for (RelayConn* c : victims) {
        connCloseAllStreams(c, rtnp::UNAUTHORIZED);
        if (c->role == rtnp::ROLE_AGENT) registryRemove(c);
        hio_close(c->io);
    }
    logf_("[relay] revoked: %s (kicked %zu connections)", san.c_str(), victims.size());
    return true;
}

static const uint64_t FILE_WINDOW = 256 * 1024;
static const size_t   FILE_CHUNK  = rtnp::MAX_PAYLOAD;

static bool sendFileChunk(RelayConn* a, uint32_t tid, FilePush& p) {
    if (!p.fp || p.sent >= p.size) return false;
    size_t want = (size_t)((p.size - p.sent) > FILE_CHUNK ? FILE_CHUNK : (p.size - p.sent));
    std::vector<char> buf(want);
    size_t got = fread(buf.data(), 1, want, p.fp);
    if (got == 0) return false;
    rtnp::send(a->io, rtnp::FILE_DATA, tid, buf.data(), (uint16_t)got);
    p.sent += got;
    return true;
}

static bool pumpFile(RelayConn* a, uint32_t tid, FilePush& p) {
    while (p.sent < p.size && p.sent - p.received < FILE_WINDOW) {
        if (!sendFileChunk(a, tid, p)) return false;
    }
    return true;
}

bool RelayServer::startFilePush(const char* devid, const char* path, const char* dir,
                                const char* name, uint64_t size, const std::string& sha,
                                std::string& err, uint32_t& tid) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    FILE* fp = fopen(path, "rb");
    if (!fp) { err = "open failed"; return false; }
    tid = ++push_seq;
    FilePush p;
    p.fp = fp;
    p.size = size;
    p.devid = devid;
    p.name = name;
    p.sha = sha;
    p.phase = 0;
    pushes[tid] = p;
    rtnp::Writer w;
    w.str(dir && dir[0] ? dir : "");
    w.str(name);
    w.u64(size);
    w.str(sha.c_str());
    rtnp::send(a->io, rtnp::FILE_BEGIN, tid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::fileDirOf(const char* devid) {
    auto it = caps_file_dir.find(devid);
    return it == caps_file_dir.end() ? std::string() : it->second;
}

bool RelayServer::startTtyList(const char* devid, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    rid = ++tty_list_seq;
    rtnp::send(a->io, rtnp::TTY_LIST_REQ, rid, NULL, 0);
    return true;
}

std::string RelayServer::takeTtyListResult(uint32_t rid) {
    auto it = tty_list_results.find(rid);
    if (it == tty_list_results.end()) return std::string();
    std::string s = it->second;
    tty_list_results.erase(it);
    return s;
}

bool RelayServer::hasAgent(const char* devid) { return findAgent(devid) != NULL; }

bool RelayServer::startMetricQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    rid = ++metric_query_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::METRICS_QUERY, rid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::takeMetricData(uint32_t rid) {
    auto it = metric_data_results.find(rid);
    if (it == metric_data_results.end()) return std::string();
    std::string s = it->second;
    metric_data_results.erase(it);
    return s;
}

std::string RelayServer::takeMetricStatus(const std::string& devid) {
    auto it = metric_status.find(devid);
    if (it == metric_status.end()) return std::string();
    std::string s = it->second;
    metric_status.erase(it);
    return s;
}

bool RelayServer::pushMetricCfg(const char* devid, const std::string& json) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return false;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::METRICS_CFG, 0, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::pushTtyCfg(const char* devid, const std::string& json) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return false;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::TTY_CFG_SET, 0, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::startFileCheck(const char* devid, const char* dir, const char* name,
                                 uint32_t& cid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    cid = ++check_seq;
    rtnp::Writer w;
    w.str(dir && dir[0] ? dir : "");
    w.str(name);
    rtnp::send(a->io, rtnp::FILE_CHECK_REQ, cid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::takeCheckResult(uint32_t cid) {
    auto it = check_results.find(cid);
    if (it == check_results.end()) return std::string();
    std::string s = it->second;
    check_results.erase(it);
    return s;
}

bool RelayServer::cancelFilePush(uint32_t tid) {
    auto it = pushes.find(tid);
    if (it == pushes.end()) return false;
    if (it->second.fp) fclose(it->second.fp);
    nlohmann::json r;
    r["ok"] = false;
    r["error"] = "canceled";
    push_results[tid] = r.dump();
    pushes.erase(it);
    return true;
}

std::string RelayServer::pushProgress(uint32_t tid) {
    nlohmann::json j;
    auto pit = pushes.find(tid);
    if (pit != pushes.end()) {
        j["found"] = true;
        j["done"] = false;
        j["sent"] = pit->second.sent;
        j["size"] = pit->second.size;
        return j.dump();
    }
    auto rit = push_results.find(tid);
    if (rit != push_results.end()) {
        auto r = nlohmann::json::parse(rit->second, nullptr, false);
        j["found"] = true;
        j["done"] = true;
        j["ok"] = r.is_discarded() ? false : r.value("ok", false);
        j["received"] = r.is_discarded() ? 0 : r.value("received", (uint64_t)0);
        j["size"] = j["received"];
        if (!r.is_discarded() && r.contains("error")) j["error"] = r["error"];
        return j.dump();
    }
    j["found"] = false;
    return j.dump();
}

void RelayServer::onFileAck(RelayConn* c, const rtnp::Frame* f) {
    auto it = pushes.find(f->sid);
    if (it == pushes.end()) return;
    FilePush& p = it->second;
    rtnp::Reader rr(f->payload, f->len);
    static char ackbuf[1024];
    rr.str(ackbuf, sizeof ackbuf);
    auto j = nlohmann::json::parse(rr.err ? std::string() : std::string(ackbuf), nullptr, false);
    auto fail = [&](const std::string& e) {
        if (p.fp) fclose(p.fp);
        nlohmann::json r;
        r["ok"] = false;
        r["error"] = e;
        push_results[f->sid] = r.dump();
        pushes.erase(it);
    };
    if (j.is_discarded() || !j.value("ok", false)) {
        fail(j.is_discarded() ? "bad ack" : j.value("error", std::string("agent error")));
        return;
    }
    uint64_t received = j.value("received", (uint64_t)0);
    if (p.phase == 0) {
        if (received > p.size) { fail("received > size"); return; }
        p.received = received;
        p.sent = received;
        if (p.fp) fseek(p.fp, (long)received, SEEK_SET);
        p.phase = 1;
        if (!pumpFile(c, f->sid, p)) fail("read failed");
        return;
    }
    if (p.phase == 1) {
        if (received > p.sent) { fail("received mismatch"); return; }
        p.received = received;
        if (p.sent >= p.size && p.received >= p.size) {
            p.phase = 2;
            rtnp::Writer w;
            w.str(p.sha.c_str());
            rtnp::send(c->io, rtnp::FILE_END, f->sid, w.data, (uint16_t)w.len);
            return;
        }
        if (!pumpFile(c, f->sid, p)) fail("read failed");
        return;
    }
    // phase 2：完成
    if (p.fp) fclose(p.fp);
    nlohmann::json r;
    r["ok"] = true;
    r["received"] = received;
    push_results[f->sid] = r.dump();
    pushes.erase(it);
}

// ---------------------------------------------------------------- OTA（安装阶段）
// 文件传输复用 FILE_BEGIN/DATA/END；这里只让 agent 校验 file_dir 里的文件并安装。

bool RelayServer::startOtaApply(const char* devid, const char* path, const std::string& version,
                                uint64_t size, const std::string& sha, std::string& err, uint32_t& tid) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    for (auto& kv : ota_applies) {
        if (kv.second.devid == devid && !kv.second.done) { err = "ota already running"; return false; }
    }
    if (ota_applies.size() > 512) {
        for (auto i = ota_applies.begin(); i != ota_applies.end(); ) {
            if (i->second.done) i = ota_applies.erase(i);
            else ++i;
        }
    }
    tid = ++ota_seq;
    OtaApply st;
    st.devid = devid;
    st.version = version;
    st.ts = (uint64_t)time(NULL) * 1000;
    ota_applies[tid] = st;
    nlohmann::json j;
    j["path"] = path;
    j["version"] = version;
    j["size"] = size;
    j["sha256"] = sha;
    std::string js = j.dump();
    rtnp::Writer w;
    w.str(js.c_str());
    rtnp::send(a->io, rtnp::OTA_APPLY, tid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::otaApplyProgress(uint32_t tid) {
    nlohmann::json j;
    auto it = ota_applies.find(tid);
    if (it == ota_applies.end()) { j["found"] = false; return j.dump(); }
    auto& s = it->second;
    j["found"] = true;
    j["done"] = s.done != 0;
    j["ok"] = s.ok != 0;
    j["phase"] = s.phase;
    if (!s.error.empty()) j["error"] = s.error;
    return j.dump();
}

bool RelayServer::cancelOtaApply(uint32_t tid) {
    auto it = ota_applies.find(tid);
    if (it == ota_applies.end() || it->second.done) return false;
    RelayConn* a = findAgent(it->second.devid.c_str());
    if (a && a->io) rtnp::send(a->io, rtnp::OTA_CANCEL, tid, NULL, 0);
    it->second.done = 1;
    it->second.ok = 0;
    it->second.error = "canceled";
    return true;
}

std::string RelayServer::agentVersion(const char* devid) {
    auto it = agent_versions.find(devid);
    if (it != agent_versions.end()) return it->second;
    auto si = sysinfo_cache.find(devid);
    if (si != sysinfo_cache.end()) {
        auto j = nlohmann::json::parse(si->second.json, nullptr, false);
        if (!j.is_discarded() && j.contains("version") && j["version"].is_string()) {
            return j["version"].get<std::string>();
        }
    }
    return std::string();
}

std::string RelayServer::agentArch(const char* devid) {
    auto it = caps_arch.find(devid);
    if (it != caps_arch.end()) return it->second;
    auto si = sysinfo_cache.find(devid);
    if (si != sysinfo_cache.end()) {
        auto j = nlohmann::json::parse(si->second.json, nullptr, false);
        if (!j.is_discarded() && j.contains("caps") && j["caps"].contains("arch") &&
            j["caps"]["arch"].is_string()) {
            return j["caps"]["arch"].get<std::string>();
        }
    }
    return std::string();
}

std::vector<int> RelayServer::agentPorts(const char* devid) {
    auto it = caps_ports.find(devid);
    return it == caps_ports.end() ? std::vector<int>() : it->second;
}

std::string RelayServer::agentLocalWeb(const char* devid) {
    auto it = caps_local_web.find(devid);
    return it == caps_local_web.end() ? std::string() : it->second;
}

int RelayServer::agentOtaCap(const char* devid) {
    auto it = caps_ota.find(devid);
    return it == caps_ota.end() ? -1 : it->second;
}

int RelayServer::agentNetCap(const char* devid) {
    auto it = caps_net.find(devid);
    return it == caps_net.end() ? -1 : it->second;
}

int RelayServer::agentNmapCap(const char* devid) {
    auto it = caps_nmap.find(devid);
    return it == caps_nmap.end() ? -1 : it->second;
}

std::string RelayServer::agentNmapVersion(const char* devid) {
    auto it = caps_nmap_ver.find(devid);
    return it == caps_nmap_ver.end() ? std::string() : it->second;
}

int RelayServer::agentScanCap(const char* devid) {
    auto it = caps_scan.find(devid);
    return it == caps_scan.end() ? -1 : it->second;
}

int RelayServer::agentProcCap(const char* devid) {
    auto it = caps_proc.find(devid);
    return it == caps_proc.end() ? -1 : it->second;
}

int RelayServer::agentExecCap(const char* devid) {
    auto it = caps_exec.find(devid);
    return it == caps_exec.end() ? -1 : it->second;
}

bool RelayServer::startProcQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    rid = ++proc_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::PROC_REQ, rid, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::startExec(const char* devid, const std::string& json, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    rid = ++exec_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::EXEC_REQ, rid, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::takeExecResult(uint32_t rid, std::string& meta, std::string& body) {
    auto it = exec_results.find(rid);
    if (it == exec_results.end()) return false;
    meta = it->second.meta;
    body = std::move(it->second.body);
    exec_results.erase(it);
    return true;
}

void RelayServer::warmDevice(const char* devid, uint32_t ttl_ms) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return;
    uint64_t now = (uint64_t)time(NULL) * 1000;
    auto it = warm_sent_ms.find(devid);
    if (it != warm_sent_ms.end() && now - it->second < 15000) return;
    warm_sent_ms[devid] = now;
    nlohmann::json j;
    j["ttl_ms"] = ttl_ms;
    std::string s = j.dump();
    rtnp::Writer w;
    w.str(s.c_str());
    rtnp::send(a->io, rtnp::WARM_REQ, 0, w.data, (uint16_t)w.len);
}

std::string RelayServer::takeProcResult(uint32_t rid) {
    auto it = proc_results.find(rid);
    if (it == proc_results.end()) return std::string();
    std::string s = it->second;
    proc_results.erase(it);
    return s;
}

bool RelayServer::startPowerAction(const char* devid, const std::string& json, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    rid = ++power_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::POWER_REQ, rid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::takePowerResult(uint32_t rid) {
    auto it = power_results.find(rid);
    if (it == power_results.end()) return std::string();
    std::string s = it->second;
    power_results.erase(it);
    return s;
}

bool RelayServer::startDiag(const char* devid, const std::string& json, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    rid = ++diag_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::DIAG_REQ, rid, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::takeDiag(uint32_t rid, std::string& meta, std::string& body) {
    auto it = diag_results.find(rid);
    if (it == diag_results.end()) return false;
    meta = it->second.meta;
    body = std::move(it->second.body);
    diag_results.erase(it);
    return true;
}

bool RelayServer::startStorageQuery(const char* devid, const std::string& json, uint32_t& rid,
                                    std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    rid = ++storage_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::STORAGE_REQ, rid, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::takeStorageResult(uint32_t rid, std::string& meta, std::string& body) {
    auto it = storage_results.find(rid);
    if (it == storage_results.end()) return false;
    meta = it->second.meta;
    body = std::move(it->second.body);
    storage_results.erase(it);
    return true;
}

bool RelayServer::startNetQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    rid = ++net_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::NET_REQ, rid, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::startScanQuery(const char* devid, const std::string& json, uint32_t& rid,
                                 std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    rid = ++scan_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::SCAN_REQ, rid, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::startNmapQuery(const char* devid, const std::string& json, uint32_t& rid,
                                 std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    // 结果没人取（请求超时/页面关掉）时会留下大对象：简单限个量
    if (nmap_results.size() > 16) nmap_results.clear();
    if (nmap_parts.size() > 16) nmap_parts.clear();
    rid = ++nmap_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::NMAP_REQ, rid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::takeNmapResult(uint32_t rid) {
    auto it = nmap_results.find(rid);
    if (it == nmap_results.end()) return std::string();
    std::string s = std::move(it->second);
    nmap_results.erase(it);
    return s;
}

std::string RelayServer::takeScanResult(uint32_t rid) {
    auto it = scan_results.find(rid);
    if (it == scan_results.end()) return std::string();
    std::string s = it->second;
    scan_results.erase(it);
    return s;
}

std::string RelayServer::takeNetResult(uint32_t rid) {
    auto it = net_results.find(rid);
    if (it == net_results.end()) return std::string();
    std::string s = it->second;
    net_results.erase(it);
    return s;
}

bool RelayServer::netCacheGet(const std::string& key, uint64_t max_age_ms, std::string& out, uint64_t& ts) {
    auto it = net_cache.find(key);
    if (it == net_cache.end()) return false;
    uint64_t now = (uint64_t)time(NULL) * 1000;
    if (now - it->second.ts > max_age_ms) return false;
    out = it->second.json;
    ts = it->second.ts;
    return true;
}

void RelayServer::netCachePut(const std::string& key, const std::string& json) {
    NetCache c;
    c.json = json;
    c.ts = (uint64_t)time(NULL) * 1000;
    net_cache[key] = c;
    if (net_cache.size() > 512) {
        for (auto it = net_cache.begin(); it != net_cache.end();) {
            if (c.ts - it->second.ts > 60000) it = net_cache.erase(it);
            else ++it;
        }
    }
}

uint64_t RelayServer::agentBootMs(const char* devid) {
    auto it = agent_boot_ms.find(devid);
    return it == agent_boot_ms.end() ? 0 : it->second;
}

void RelayServer::onOtaAck(RelayConn* /*c*/, const rtnp::Frame* f) {
    auto it = ota_applies.find(f->sid);
    if (it == ota_applies.end()) return;
    OtaApply& s = it->second;
    rtnp::Reader rr(f->payload, f->len);
    static char buf[1024];
    rr.str(buf, sizeof buf);
    auto j = nlohmann::json::parse(rr.err ? std::string() : std::string(buf), nullptr, false);
    if (j.is_discarded()) { s.done = 1; s.ok = 0; s.error = "bad ack"; return; }
    s.phase = j.value("phase", s.phase);
    if (!j.value("ok", false)) {
        s.done = 1;
        s.ok = 0;
        s.error = j.value("error", std::string("install failed"));
        return;
    }
    if (s.phase == "installed") { s.done = 1; s.ok = 1; }
    s.ts = (uint64_t)time(NULL) * 1000;
}

bool RelayServer::sendConfig(const char* devid, uint32_t sid, const std::string& json) {    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return false;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::CONFIG_SET, sid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::configAck(const char* devid, uint32_t sid, uint64_t* ts) {
    auto it = config_acks.find(devid);
    if (it == config_acks.end() || it->second.sid != sid) { if (ts) *ts = 0; return std::string(); }
    if (ts) *ts = it->second.ts;
    return it->second.json;
}

// ---------------------------------------------------------------- relay 地址列表下发

// 内容哈希当版本号：relay 重启后同一份列表的 rev 不变，agent 侧无需比较大小。
static uint32_t relayListHash(const std::string& servers, bool allow_leave) {
    uint32_t h = 2166136261u;
    for (unsigned char c : servers) { h ^= c; h *= 16777619u; }
    h ^= allow_leave ? 1u : 0u;
    h *= 16777619u;
    return h;
}

bool RelayServer::sendRelayList(RelayConn* c) {
    if (c == NULL || c->io == NULL || c->role != rtnp::ROLE_AGENT) return false;
    if (relay_list_json.empty()) return false;
    rtnp::Writer w;
    w.str(relay_list_json.c_str());
    return rtnp::send(c->io, rtnp::RELAY_LIST, 0, w.data, (uint16_t)w.len) == 0;
}

bool RelayServer::setRelayList(const std::string& servers, bool allow_leave, std::string& err) {
    err.clear();
    std::vector<TunnelEndpoint> eps;
    std::string trimmed = servers;
    size_t b = trimmed.find_first_not_of(" \t");
    if (b == std::string::npos) trimmed.clear();
    else trimmed = trimmed.substr(b, trimmed.find_last_not_of(" \t") - b + 1);

    if (!trimmed.empty() && !tunnel_parse_endpoints(trimmed, 8443, eps, err)) return false;
    std::string canon = tunnel_format_endpoints(eps);

    bool changed = (canon != relay_list_servers) || (allow_leave != relay_list_allow_leave);
    if (changed) {
        relay_list_servers = canon;
        relay_list_allow_leave = allow_leave;
        relay_list_acks.clear();
        if (canon.empty()) {
            relay_list_json.clear();
            relay_list_rev = 0;
            logf_("[relay] relay list disabled");
        } else {
            relay_list_rev = relayListHash(canon, allow_leave);
            nlohmann::json j;
            j["servers"] = canon;
            j["rev"] = relay_list_rev;
            j["allow_leave"] = allow_leave;
            relay_list_json = j.dump();
            logf_("[relay] relay list set: %s (rev=%u leave=%d)", canon.c_str(), relay_list_rev,
                  allow_leave ? 1 : 0);
        }
    }
    // 列表变更只更新期望状态；主动下发由同步任务触发，设备上线时 AUTH_OK 自动对齐
    return true;
}

std::string RelayServer::relayListStatus() {
    nlohmann::json j;
    j["servers"] = relay_list_servers;
    j["allow_leave"] = relay_list_allow_leave;
    j["rev"] = relay_list_rev;
    j["configured"] = !relay_list_json.empty();
    nlohmann::json arr = nlohmann::json::array();
    for (RelayConn* c = agents; c != NULL; c = c->reg_next) {
        nlohmann::json a = nlohmann::json::object();
        a["devid"] = c->devid;
        auto it = relay_list_acks.find(c->devid);
        if (it == relay_list_acks.end()) {
            a["pending"] = true;
        } else {
            auto aj = nlohmann::json::parse(it->second.json, nullptr, false);
            if (!aj.is_discarded() && aj.is_object()) {
                a = aj;
                a["devid"] = c->devid;
            } else {
                a["raw"] = it->second.json;
            }
            a["ts"] = it->second.ts;
        }
        arr.push_back(a);
    }
    j["agents"] = arr;
    return j.dump();
}

bool RelayServer::sendRelayListJson(const char* devid, const std::string& json) {
    RelayConn* c = findAgent(devid);
    if (c == NULL || c->io == NULL) return false;
    if (json.empty()) return false;
    rtnp::Writer w;
    w.str(json.c_str());
    return rtnp::send(c->io, rtnp::RELAY_LIST, 0, w.data, (uint16_t)w.len) == 0;
}

std::string RelayServer::relayListAcksJson() {
    nlohmann::json out = nlohmann::json::object();
    for (auto& kv : relay_list_acks) {
        auto j = nlohmann::json::parse(kv.second.json, nullptr, false);
        if (j.is_discarded() || !j.is_object()) continue;
        j["ts"] = kv.second.ts;
        out[kv.first] = j;
    }
    return out.dump();
}

std::string RelayServer::onlineAgentDevids() {
    nlohmann::json arr = nlohmann::json::array();
    for (RelayConn* c = agents; c != NULL; c = c->reg_next) arr.push_back(c->devid);
    return arr.dump();
}

bool RelayServer::sendSysinfoReq(const char* devid, int mode) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return false;
    rtnp::Writer w;
    w.u8((uint8_t)mode);
    rtnp::send(a->io, rtnp::SYSINFO_REQ, 0, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::sysinfoLastOf(const char* devid, bool* full, uint64_t* ts) {
    auto it = sysinfo_last.find(devid);
    if (it == sysinfo_last.end()) { if (full) *full = true; if (ts) *ts = 0; return std::string(); }
    if (full) *full = it->second.full;
    if (ts) *ts = it->second.ts;
    return it->second.json;
}

std::string RelayServer::sysinfoOf(const char* devid, uint64_t* ts) {
    auto it = sysinfo_cache.find(devid);
    if (it == sysinfo_cache.end()) { if (ts) *ts = 0; return std::string(); }
    if (ts) *ts = it->second.ts;
    return it->second.json;
}

void RelayServer::loadRevoked() {
    if (cert_dir.empty()) return;
    FILE* fp = fopen((cert_dir + "/revoked.txt").c_str(), "r");
    if (fp == NULL) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        std::string san(line);
        while (!san.empty() && (san.back() == '\n' || san.back() == '\r' || san.back() == ' ')) san.pop_back();
        if (!san.empty() && san[0] != '#' && !isRevoked(san)) revoked_sans.push_back(san);
    }
    fclose(fp);
    logf_("[relay] loaded %zu revoked identities", revoked_sans.size());
}

// 未认证连接超时：10s 内未走完 HELLO + AUTH 即回收，防半开连接占 fd
void RelayServer::onHsTimeout(RelayConn* c) {
    c->hs_timer = NULL;
    if (!c->authed) {
        logf_("[relay] handshake/auth timeout fd=%d", hio_fd(c->io));
        hio_close(c->io);
    }
}

// ---------------------------------------------------------------- 读循环

void RelayServer::handleFrame(RelayConn* c, rtnp::Frame* f) {
    if (verbose) logf_("[relay] frame role=%d type=0x%02x sid=%u len=%u", c->role, f->type, f->sid, f->len);

    switch (f->type) {
    case rtnp::HELLO: {
        rtnp::Reader r(f->payload, f->len);
        uint8_t role = r.u8();
        uint8_t ver  = r.u8();
        char aver[64] = {0};
        r.str(aver, sizeof(aver));
        c->internal = (strstr(aver, "admin") != NULL || strstr(aver, "terminal") != NULL);
        // 只拒绝低于下限的语义版本；更高的版本按“向前兼容”接受，
        // 未识别的帧类型回 ERROR，由对端决定是否降级。
        if (r.err || ver < rtnp::PROTO_MIN_VERSION ||
            (role != rtnp::ROLE_AGENT && role != rtnp::ROLE_CLIENT)) {
            sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::PROTOCOL_ERROR, "bad hello");
            hio_close(c->io);
            return;
        }
        c->role = role;
        c->peer_proto = ver;
        if (role == rtnp::ROLE_AGENT) ++stats.conns_agent_total;
        else ++stats.conns_client_total;
        if (ver > rtnp::PROTO_VERSION) {
            logf_("[relay] HELLO proto=%d newer than relay %d, unknown frames will be rejected",
                  ver, rtnp::PROTO_VERSION);
        }
        rtnp::Writer w;
        w.u16(rtnp::MAX_PAYLOAD);
        w.u8(rtnp::AUTH_RTK);
        w.u32(15000);
        w.u32(0);
        // 尾部（旧端忽略）：relay 的语义版本与最低支持版本
        w.u8((uint8_t)rtnp::PROTO_VERSION);
        w.u8((uint8_t)rtnp::PROTO_MIN_VERSION);
        rtnp::send(c->io, rtnp::HELLO_ACK, 0, w.data, (uint16_t)w.len);
        if (verbose) logf_("[relay] HELLO role=%d fd=%d", role, hio_fd(c->io));
        return;
    }
    case rtnp::FILE_ACK:
        onFileAck(c, f);
        return;
    case rtnp::OTA_APPLY_ACK:
        onOtaAck(c, f);
        return;
    case rtnp::METRICS_DATA: {
        rtnp::Reader rr(f->payload, f->len);
        std::string md = rr.strBytes();
        if (!rr.err) metric_data_results[f->sid] = md;
        return;
    }
    case rtnp::METRICS_STATUS: {
        rtnp::Reader rr(f->payload, f->len);
        static char ms[4096];
        rr.str(ms, sizeof ms);
        if (!rr.err && c->devid) metric_status[c->devid] = std::string(ms);
        return;
    }
    case rtnp::TTY_LIST_ACK: {
        rtnp::Reader rr(f->payload, f->len);
        static char tb[64 * 1024];
        rr.str(tb, sizeof tb);
        if (!rr.err) tty_list_results[f->sid] = std::string(tb);
        return;
    }
    case rtnp::NET_INFO: {
        rtnp::Reader rr(f->payload, f->len);
        static char nb[64 * 1024];
        rr.str(nb, sizeof nb);
        if (!rr.err) net_results[f->sid] = std::string(nb);
        return;
    }
    case rtnp::NMAP_INFO: {
        rtnp::Reader rr(f->payload, f->len);
        uint16_t part = rr.u16();
        uint16_t total = rr.u16();
        std::string chunk = rr.strBytes();
        if (rr.err || total == 0 || part >= total) return;
        auto& as = nmap_parts[f->sid];
        if (as.total != total) {
            as.total = total;
            as.got = 0;
            as.data.clear();
        }
        // TCP 是有序的：只有当前该到的分片才收，否则整组丢弃
        if (part != as.got) {
            nmap_parts.erase(f->sid);
            return;
        }
        if (as.data.size() + chunk.size() > 2 * 1024 * 1024) {
            nmap_parts.erase(f->sid);
            nmap_results[f->sid] =
                "{\"ok\":false,\"error\":\"nmap 结果超过 2MB，缩小范围或减少端口再试\",\"hosts\":[]}";
            return;
        }
        as.data += chunk;
        ++as.got;
        if (as.got >= as.total) {
            nmap_results[f->sid] = std::move(as.data);
            nmap_parts.erase(f->sid);
        }
        return;
    }
    case rtnp::SCAN_INFO: {
        rtnp::Reader rr(f->payload, f->len);
        static char sb[256 * 1024];
        rr.str(sb, sizeof sb);
        if (!rr.err) scan_results[f->sid] = std::string(sb);
        return;
    }
    case rtnp::PROC_INFO: {
        rtnp::Reader rr(f->payload, f->len);
        static char pb[64 * 1024];
        rr.str(pb, sizeof pb);
        if (!rr.err) proc_results[f->sid] = std::string(pb);
        return;
    }
    case rtnp::POWER_ACK: {
        rtnp::Reader rr(f->payload, f->len);
        static char pw[1024];
        rr.str(pw, sizeof pw);
        if (!rr.err) power_results[f->sid] = std::string(pw);
        return;
    }
    case rtnp::DIAG_INFO: {
        rtnp::Reader rr(f->payload, f->len);
        static char dm[4096];
        rr.str(dm, sizeof dm);
        if (!rr.err) diag_acc[f->sid].meta = std::string(dm);
        return;
    }
    case rtnp::DIAG_DATA: {
        ChunkAcc& acc = diag_acc[f->sid];
        if (acc.body.size() + f->len > 16 * 1024 * 1024) {
            acc.body.clear();
            acc.meta = "{\"ok\":false,\"error\":\"bundle too large\"}";
            return;
        }
        acc.body.append((const char*)f->payload, f->len);
        return;
    }
    case rtnp::DIAG_END: {
        rtnp::Reader rr(f->payload, f->len);
        static char de[1024];
        rr.str(de, sizeof de);
        auto it = diag_acc.find(f->sid);
        if (it != diag_acc.end()) {
            diag_results[f->sid] = std::move(it->second);
            diag_acc.erase(it);
        }
        if (diag_results.size() > 8) diag_results.erase(diag_results.begin());
        return;
    }
    case rtnp::STORAGE_INFO: {
        rtnp::Reader rr(f->payload, f->len);
        static char sm[8192];
        rr.str(sm, sizeof sm);
        if (!rr.err) storage_acc[f->sid].meta = std::string(sm);
        return;
    }
    case rtnp::STORAGE_DATA: {
        ChunkAcc& acc = storage_acc[f->sid];
        // 目录树回传上限 8MB；超过说明 agent 端节点上限失效
        if (acc.body.size() + f->len > 8 * 1024 * 1024) {
            acc.body.clear();
            acc.meta = "{\"ok\":false,\"error\":\"tree too large\"}";
            return;
        }
        acc.body.append((const char*)f->payload, f->len);
        return;
    }
    case rtnp::STORAGE_END: {
        auto it = storage_acc.find(f->sid);
        if (it != storage_acc.end()) {
            storage_results[f->sid] = std::move(it->second);
            storage_acc.erase(it);
        }
        if (storage_results.size() > 8) storage_results.erase(storage_results.begin());
        return;
    }
    case rtnp::EXEC_DATA: {
        ChunkAcc& acc = exec_acc[f->sid];
        // 输出上限在 agent 侧已经截断（默认 256KB），这里再兜一层防止异常对端
        if (acc.body.size() + f->len > 8 * 1024 * 1024) {
            acc.body.clear();
            acc.meta = "{\"ok\":false,\"error\":\"output too large\"}";
            return;
        }
        acc.body.append((const char*)f->payload, f->len);
        return;
    }
    case rtnp::EXEC_END: {
        auto it = exec_acc.find(f->sid);
        ChunkAcc acc;
        if (it != exec_acc.end()) {
            acc = std::move(it->second);
            exec_acc.erase(it);
        }
        rtnp::Reader rr(f->payload, f->len);
        static char em[8192];
        rr.str(em, sizeof em);
        acc.meta = rr.err ? std::string("{\"ok\":false,\"error\":\"bad exec end\"}") : std::string(em);
        exec_results[f->sid] = std::move(acc);
        // 管理台一直不来取才丢：最多保留 16 份
        while (exec_results.size() > 16) exec_results.erase(exec_results.begin());
        return;
    }
    case rtnp::FILE_CHECK_ACK: {
        rtnp::Reader rr(f->payload, f->len);
        static char buf[1024];
        rr.str(buf, sizeof buf);
        if (!rr.err) check_results[f->sid] = std::string(buf);
        return;
    }
    case rtnp::RELAY_LIST_ACK: {
        if (c->role != rtnp::ROLE_AGENT) return;
        rtnp::Reader r(f->payload, f->len);
        static char buf[4096];
        r.str(buf, sizeof(buf));
        if (r.err) return;
        RelayListAck a;
        a.json = std::string(buf);
        a.ts = hloop_now_ms(loop);
        relay_list_acks[c->devid] = a;
        if (verbose) logf_("[relay] relay list ack from %s: %s", c->devid, a.json.c_str());
        return;
    }
    case rtnp::CONFIG_ACK: {
        if (c->role != rtnp::ROLE_AGENT) return;
        rtnp::Reader r(f->payload, f->len);
        static char buf[4096];
        r.str(buf, sizeof(buf));
        if (!r.err) {
            ConfigAck a;
            a.sid = f->sid;
            a.json = std::string(buf);
            a.ts = (uint64_t)time(NULL) * 1000;
            config_acks[c->devid] = a;
            auto aj = nlohmann::json::parse(a.json, nullptr, false);
            if (!aj.is_discarded() && aj.contains("shell")) {
                caps_shell[c->devid] = aj["shell"].get<bool>() ? 1 : 0;
            }
            if (!aj.is_discarded() && aj.contains("file_dir")) {
                caps_file_dir[c->devid] = aj["file_dir"].get<std::string>();
            }
            if (!aj.is_discarded() && aj.contains("ota")) {
                caps_ota[c->devid] = aj["ota"].get<bool>() ? 1 : 0;
            }
            if (!aj.is_discarded() && aj.contains("version")) {
                agent_versions[c->devid] = aj["version"].get<std::string>();
            }
            if (!aj.is_discarded() && aj.contains("arch") && aj["arch"].is_string()) {
                caps_arch[c->devid] = aj["arch"].get<std::string>();
            }
        }
        return;
    }
    case rtnp::SYSINFO: {
        if (c->role != rtnp::ROLE_AGENT) return;
        rtnp::Reader r(f->payload, f->len);
        static char buf[65600];
        r.str(buf, sizeof(buf));
        if (!r.err) {
            SysinfoEntry e;
            auto part = nlohmann::json::parse(std::string(buf), nullptr, false);
            bool full = part.is_discarded() || part.value("full", true);
            e.ts = hloop_now_ms(loop);
            if (full) {
                e.json = std::string(buf);
                sysinfo_cache[c->devid] = e;
            } else {
                auto it = sysinfo_cache.find(c->devid);
                if (it == sysinfo_cache.end()) {
                    e.json = std::string(buf);
                    sysinfo_cache[c->devid] = e;
                } else {
                    auto base = nlohmann::json::parse(it->second.json, nullptr, false);
                    if (base.is_discarded()) base = nlohmann::json::object();
                    if (part.contains("swap_free_kb")) base["swap_free_kb"] = part["swap_free_kb"];
                    if (part.contains("mounts") && base.contains("mounts")) {
                        std::map<std::string, std::pair<uint64_t, uint64_t>> usage;
                        for (auto& m : part["mounts"]) {
                            usage[m.value("mount", "")] =
                                std::make_pair(m.value("used_kb", (uint64_t)0), m.value("avail_kb", (uint64_t)0));
                        }
                        for (auto& m : base["mounts"]) {
                            auto fi = usage.find(m.value("mount", ""));
                            if (fi == usage.end()) continue;
                            m["used_kb"] = fi->second.first;
                            m["avail_kb"] = fi->second.second;
                        }
                    }
                    if (part.contains("serial")) base["serial"] = part["serial"];
                    if (part.contains("nics") && base.contains("nics")) {
                        std::map<std::string, nlohmann::json> nm;
                        for (auto& n : part["nics"]) nm[n.value("name", "")] = n;
                        for (auto& n : base["nics"]) {
                            auto ni = nm.find(n.value("name", ""));
                            if (ni == nm.end()) continue;
                            for (const char* k : {"ip", "netmask", "up", "mac", "mtu", "speed_mbps", "operstate",
                                                  "carrier", "rx_bytes", "tx_bytes", "rx_errors", "tx_errors",
                                                  "rx_dropped", "tx_dropped"}) {
                                if (ni->second.contains(k)) n[k] = ni->second[k];
                            }
                        }
                    }
                    e.json = base.dump();
                    sysinfo_cache[c->devid] = e;
                }
            }
            SysinfoLast sl;
            sl.json = std::string(buf);
            sl.full = full;
            sl.ts = e.ts;
            sysinfo_last[c->devid] = sl;
            auto sj = nlohmann::json::parse(e.json, nullptr, false);
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("shell")) {
                caps_shell[c->devid] = sj["caps"]["shell"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("file_dir")) {
                caps_file_dir[c->devid] = sj["caps"]["file_dir"].get<std::string>();
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("ota")) {
                caps_ota[c->devid] = sj["caps"]["ota"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("version") && sj["version"].is_string()) {
                agent_versions[c->devid] = sj["version"].get<std::string>();
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("arch") &&
                sj["caps"]["arch"].is_string()) {
                caps_arch[c->devid] = sj["caps"]["arch"].get<std::string>();
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("ports") &&
                sj["caps"]["ports"].is_array()) {
                std::vector<int> ports;
                for (auto& p : sj["caps"]["ports"]) {
                    if (p.is_number_integer()) ports.push_back(p.get<int>());
                }
                caps_ports[c->devid] = ports;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("local_web") &&
                sj["caps"]["local_web"].is_string()) {
                caps_local_web[c->devid] = sj["caps"]["local_web"].get<std::string>();
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("net")) {
                caps_net[c->devid] = sj["caps"]["net"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("proc")) {
                caps_proc[c->devid] = sj["caps"]["proc"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("exec")) {
                caps_exec[c->devid] = sj["caps"]["exec"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("scan")) {
                caps_scan[c->devid] = sj["caps"]["scan"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("nmap")) {
                caps_nmap[c->devid] = sj["caps"]["nmap"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("nmap_version")) {
                caps_nmap_ver[c->devid] = sj["caps"]["nmap_version"].get<std::string>();
            }
            // 分钟级时序：任何一次 sysinfo 到达都可能触发（增量帧也带 CPU/内存/网卡），
            // 由 sampleMetrics 内部按 60s 节流，所以管理台频繁看页面也不会多写。
            sampleMetrics(c->devid);
            // uptime 只出现在全量帧；用收帧时刻反推开机时间，列表可随时算当前时长
            if (full && !sj.is_discarded()) {
                if (sj.contains("uptime_sec") && sj["uptime_sec"].is_number_integer()) {
                    long long up = sj["uptime_sec"].get<long long>();
                    if (up >= 0) {
                        agent_boot_ms[c->devid] =
                            e.ts > (uint64_t)up * 1000 ? e.ts - (uint64_t)up * 1000 : e.ts;
                    }
                }
            }
        }
        return;
    }
    case rtnp::AUTH: {
        rtnp::Reader r(f->payload, f->len);
        if (c->role == rtnp::ROLE_AGENT) {
            r.str(c->devid, sizeof(c->devid));
            if (r.err || c->devid[0] == '\0') {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "bad devid");
                hio_close(c->io);
                return;
            }
            // AUTH 尾部固定为 auth_type + dtk + 指纹分量 JSON，缺字段即协议错误。
            // 按需 agent（devid = a:<user>）由 relay 自己拉起、复用客户端证书，
            // 没有独立设备令牌，是唯一允许 auth_type=0 的情形。
            const bool ondemand = strncmp(c->devid, "a:", 2) == 0;
            uint8_t auth_type = 0;
            std::string dtk, fp_json;
            if (r.remaining() > 0) auth_type = r.u8();
            if (r.remaining() > 0) dtk = r.strBytes();
            if (r.remaining() > 0) fp_json = r.strBytes();
            if (r.err) {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::PROTOCOL_ERROR, "bad auth payload");
                hio_close(c->io);
                return;
            }
            if (!ondemand) {
                // 普通设备必须用一键安装签发的 dtk + 现场指纹签到
                if (auth_type != rtnp::AUTH_DTK || dtk.empty() || fp_json.empty()) {
                    logf_("[relay] device auth rejected: %s (device token required)",
                          c->devid);
                    sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "device token required");
                    hio_close(c->io);
                    return;
                }
            }
            else if (auth_type != 0 && auth_type != rtnp::AUTH_DTK) {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::PROTOCOL_ERROR, "bad auth payload");
                hio_close(c->io);
                return;
            }
            // A 侧按需 agent 用 a:<user> 注册，证书 SAN 仍是 user（复用客户端证书）
            const char* san_expect = c->devid;
            if (ondemand) san_expect += 2;
            if (!checkPeerSan(c, san_expect, "device", "devid")) return;
            // 设备签到：dtk + 指纹由管理台的账号库校验；没有注入校验器说明
            // 这套 relay 没接账号库，任何设备都不放行（不再有“只信 devid”的退路）。
            if (!agent_auth_hook_) {
                logf_("[relay] device auth rejected: %s (admin db not attached)", c->devid);
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "device auth unavailable");
                hio_close(c->io);
                return;
            }
            if (!ondemand) {
                std::string aerr;
                if (!agent_auth_hook_(c->devid, dtk, fp_json, c->remote_addr, aerr)) {
                    logf_("[relay] device auth rejected: %s (%s)", c->devid, aerr.c_str());
                    sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED,
                            aerr.empty() ? "device auth failed" : aerr.c_str());
                    hio_close(c->io);
                    return;
                }
            }
            // 顶替旧连接
            RelayConn* old = findAgent(c->devid);
            if (old && old != c) {
                connCloseAllStreams(old, rtnp::DEVICE_REPLACED);
                registryRemove(old);
                hio_close(old->io);
            }
            // 租户在线设备席位：管理台按需 agent（a:）不占席位
            if (strncmp(c->devid, "a:", 2) != 0) {
                long long tid = 1;   // 未登记设备按默认租户
                auto dt = acl_device_tenant.find(c->devid);
                if (dt != acl_device_tenant.end()) tid = dt->second;
                auto lt = tenant_limit.find(tid);
                if (lt != tenant_limit.end() && lt->second.max_devices > 0) {
                    int n = 0;
                    for (RelayConn* o = agents; o; o = o->reg_next) {
                        if (!o->authed || strncmp(o->devid, "a:", 2) == 0) continue;
                        long long ot = 1;
                        auto od = acl_device_tenant.find(o->devid);
                        if (od != acl_device_tenant.end()) ot = od->second;
                        if (ot == tid) ++n;
                    }
                    if (n >= lt->second.max_devices) {
                        logf_("[relay] tenant %lld device limit reached, reject %s", (long long)tid,
                              c->devid);
                        sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::LIMIT_EXCEEDED,
                                "tenant device limit reached");
                        hio_close(c->io);
                        return;
                    }
                }
            }
            c->authed = 1;
            c->usage_online_ms = hloop_now_ms(loop);
            if (c->hs_timer) { htimer_del(c->hs_timer); c->hs_timer = NULL; }
            c->reg_next = agents;
            agents = c;
            rtnp::Writer w;
            w.str(c->devid);
            w.u32(15000);
            rtnp::send(c->io, rtnp::AUTH_OK, 0, w.data, (uint16_t)w.len);
            logf_("[relay] agent online: %s (fd=%d)", c->devid, hio_fd(c->io));
            if (strncmp(c->devid, "a:", 2) != 0) {
                nlohmann::json ev;
                ev["devid"] = c->devid;
                std::string ver = agentVersion(c->devid);
                if (!ver.empty()) ev["version"] = ver;
                std::string arch = agentArch(c->devid);
                if (!arch.empty()) ev["arch"] = arch;
                pushEvent("device.online", ev.dump());
            }
            // 连上就对齐一次地址列表；未配置时不下发，agent 保留本地已有列表
            sendRelayList(c);
            completePending(c->devid);
        } else {
            // identity 字段仍保留在协议里（mTLS 下用于比对证书），但 client 不再用它登录
            r.str(c->user, sizeof(c->user));
            // 凭证：u8 auth_type(0=none, 1=rtk-, 3=内部代理) + str token
            uint8_t auth_type = r.err ? 0 : r.u8();
            char tok[256] = {0};
            if (!r.err && (auth_type == rtnp::AUTH_RTK || auth_type == rtnp::AUTH_INTERNAL_PROXY))
                r.str(tok, sizeof(tok));

            if (!r.err && auth_type == rtnp::AUTH_INTERNAL_PROXY) {
                // AdminServer 与本对象同进程：启动时生成的随机密钥不落盘、不配置，
                // 管理台侧已按账号/设备范围鉴权，这里只校验密钥后放行。
                if (admin_proxy_secret.empty() || tok != admin_proxy_secret) {
                    sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "bad proxy secret");
                    hio_close(c->io);
                    return;
                }
                c->admin_proxy = 1;
                c->internal = 1;
                c->authed = 1;
                c->token_id = 0;
                snprintf(c->user, sizeof(c->user), "console");
                snprintf(c->token_prefix, sizeof(c->token_prefix), "proxy");
                if (c->hs_timer) { htimer_del(c->hs_timer); c->hs_timer = NULL; }
                rtnp::Writer w;
                w.str(c->user);
                w.u32(15000);
                rtnp::send(c->io, rtnp::AUTH_OK, 0, w.data, (uint16_t)w.len);
                return;
            }

            if (r.err || auth_type != rtnp::AUTH_RTK || !rtutil::isClientToken(tok)) {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "rtk- token required");
                hio_close(c->io);
                return;
            }

            const TokenPolicy* pol = NULL;
            TokenUsage* usage = NULL;
            uint64_t now = (uint64_t)time(NULL) * 1000;

            std::string hash = rtutil::sha256Hex(std::string(tok));
            auto it = token_cache.find(hash);
            if (it == token_cache.end()) {
                logf_("[relay] token auth rejected: unknown token prefix=%.12s", tok);
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::TOKEN_DISABLED, "invalid token");
                hio_close(c->io);
                return;
            }
            pol = &it->second;
            if (pol->status != 0 || !pol->account_active) {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::TOKEN_DISABLED, "token disabled");
                hio_close(c->io);
                return;
            }
            if (pol->expires_at_ms > 0 && (int64_t)now >= pol->expires_at_ms) {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::TOKEN_EXPIRED, "token expired");
                hio_close(c->io);
                return;
            }
            // 令牌就是身份：用户名只从 TokenPolicy 取，客户端自报的 identity 不参与认证
            snprintf(c->user, sizeof(c->user), "%s", pol->username.c_str());
            usage = &token_usage[pol->id];
            if (pol->quota_bytes > 0 && usage->used_bytes >= pol->quota_bytes) {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::QUOTA_EXCEEDED, "token quota exceeded");
                hio_close(c->io);
                return;
            }
            c->token_id = pol->id;
            c->account_id = pol->account_id;
            c->tenant_id = pol->tenant_id;
            snprintf(c->token_prefix, sizeof(c->token_prefix), "%s", pol->prefix.c_str());
            usage->last_used_ms = now;
            snprintf(usage->last_ip, sizeof(usage->last_ip), "%s", c->remote_addr);

            if (r.err || c->user[0] == '\0') {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "bad token owner");
                hio_close(c->io);
                return;
            }
            if (!checkPeerSan(c, c->user, "client", "user")) return;
            c->authed = 1;
            if (c->hs_timer) { htimer_del(c->hs_timer); c->hs_timer = NULL; }
            rtnp::Writer w;
            w.str(c->user);
            w.u32(15000);
            if (pol != NULL) {
                // 可选尾部：旧客户端读到 username+heartbeat 即停止解析，多出的字节被忽略
                w.u8(1);
                w.u64((uint64_t)pol->expires_at_ms);
                w.u64((uint64_t)pol->quota_bytes);
                w.u64((uint64_t)usage->used_bytes);
                w.u32((uint32_t)pol->rate_per_min);
                w.u32((uint32_t)pol->max_sessions);
            }
            rtnp::send(c->io, rtnp::AUTH_OK, 0, w.data, (uint16_t)w.len);
            if (pol != NULL) {
                logf_("[relay] client online: %s token=%s (fd=%d)", c->user,
                      c->token_prefix, hio_fd(c->io));
            } else {
                logf_("[relay] client online: %s (fd=%d)", c->user, hio_fd(c->io));
            }
        }
        return;
    }
    case rtnp::PING:
        rtnp::send(c->io, rtnp::PONG, 0, f->payload, f->len);
        return;
    case rtnp::DEVICE_QUERY: {
        rtnp::Reader r(f->payload, f->len);
        char devid[128] = {0};
        r.str(devid, sizeof(devid));
        int online = 0;
        uint32_t active = 0;
        bool allowed = c->authed && c->role == rtnp::ROLE_CLIENT &&
                       (c->admin_proxy || groupAclDevice(c->user, c->token_id, devid));
        // 查询限速：超限按离线处理，不返回 ERROR（客户端会把 ERROR 当作认证失败断链）
        if (!r.err && allowed && !tokenRateAllow(c, NULL)) allowed = false;
        if (!r.err && allowed) {
            RelayConn* agent = findAgent(devid);
            if (agent) {
                online = 1;
                for (RelayStream* st = agent->streams; st; st = st->next_c) active++;
            }
        }
        rtnp::Writer w;
        w.str(devid);
        w.u8((uint8_t)online);
        w.u32(active);
        rtnp::send(c->io, rtnp::DEVICE_STATUS, 0, w.data, (uint16_t)w.len);
        return;
    }
    default:
        break;
    }

    if (!c->authed) {
        sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "not authed");
        hio_close(c->io);
        return;
    }

    if (c->role == rtnp::ROLE_CLIENT) {
        switch (f->type) {
        case rtnp::OPEN: {
            rtnp::Reader r(f->payload, f->len);
            char devid[128] = {0};
            r.str(devid, sizeof(devid));
            // 内建服务（shell/tty/文件/服务管理）无目标端口，port=0 合法；普通 OPEN 必须非 0
            bool is_shell = (f->flags & rtnp::OPEN_SHELL) != 0;
            bool is_tty = (f->flags & rtnp::OPEN_TTY) != 0;
            bool is_fs = (f->flags & rtnp::OPEN_FS) != 0;
            bool is_svc = (f->flags & rtnp::OPEN_SVC) != 0;
            bool is_lan = (f->flags & rtnp::OPEN_LAN) != 0;
            uint16_t port = 0;
            uint8_t fs_rw = 0;
            std::string lan_host;
            if (is_fs || is_svc) {
                if (is_fs) fs_rw = r.u8();
                r.u8();   // trusted：客户端值忽略，relay 转发时重写
            } else if (is_lan) {
                // OPEN_LAN：devid + 子网目标 host + port
                lan_host = r.strBytes();
                port = r.u16();
            } else if (!is_tty) {
                // OPEN_TTY 的 payload 是 devid + tty_path + termios，没有端口
                port = r.u16();
            }
            char tty_path[256] = {0};
            if (is_tty && !r.err) {
                // 负载布局：[devid/目标 devid][tty path][baud:u32][db][parity][stop]
                r.str(tty_path, sizeof(tty_path));
            }
            if (r.err || devid[0] == '\0' || (is_lan && lan_host.empty()) ||
                (!is_shell && !is_tty && !is_fs && !is_svc && !is_lan && port == 0)) {
                sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::PROTOCOL_ERROR, "bad open");
                return;
            }
            if (findStreamByA(c, f->sid, NULL) != NULL) {
                sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::PROTOCOL_ERROR, "sid in use");
                return;
            }
            if (c->token_id != 0) {
                uint32_t retry = 0;
                if (!tokenRateAllow(c, &retry)) {
                    char msg[64];
                    snprintf(msg, sizeof(msg), "rate limited, retry after %u ms", retry);
                    sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::RATE_LIMITED, msg);
                    return;
                }
                const TokenPolicy* tp = tokenById(c->token_id);
                TokenUsage& tu = token_usage[c->token_id];
                if (tp != NULL) {
                    if (tp->max_sessions > 0 && tu.active_sessions >= tp->max_sessions) {
                        sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::SESSION_LIMIT, "session limit reached");
                        return;
                    }
                    if (tp->quota_action == 1 && tp->quota_bytes > 0 && tu.used_bytes >= tp->quota_bytes) {
                        sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::QUOTA_EXCEEDED, "token quota exceeded");
                        return;
                    }
                    // 租户套餐：并发与月流量，超限一律拒绝新 OPEN
                    auto lt = tenant_limit.find(tp->tenant_id);
                    if (lt != tenant_limit.end()) {
                        if (lt->second.max_sessions > 0 &&
                            tenantSessions(tp->tenant_id) >= lt->second.max_sessions) {
                            sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::SESSION_LIMIT,
                                    "tenant session limit reached");
                            return;
                        }
                        if (lt->second.quota_bytes > 0) {
                            auto tut = tenant_usage.find(tp->tenant_id);
                            if (tut != tenant_usage.end() &&
                                tut->second.used_bytes >= lt->second.quota_bytes) {
                                sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::QUOTA_EXCEEDED,
                                        "tenant quota exceeded");
                                return;
                            }
                        }
                    }
                }
            }
            // 接入账号一律按权限组鉴权（未分组 = 无权限）
            // 串口写权限：monitor 是只读监听、OPEN_TTY_RDONLY 是只读打开，其余要求 tty.write
            int tty_write = is_tty && (f->flags & (rtnp::OPEN_TTY_MONITOR | rtnp::OPEN_TTY_RDONLY)) == 0 ? 1 : 0;
            bool acl_ok = c->admin_proxy ||
                          groupAclCheck(c->user, c->token_id, devid, port, is_shell ? 1 : 0, tty_path,
                                        tty_write, is_fs ? 1 : 0, (int)fs_rw, is_svc ? 1 : 0);
            if (!acl_ok) {
                sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::ACL_DENIED, "acl denied");
                return;
            }
            RelayConn* agent = findAgent(devid);
            if (agent == NULL) {
                // A 侧按需 agent：a:<user> 未注册时通知该 client 拉起本地 agent，先挂起 OPEN
                if (is_shell && strncmp(devid, "a:", 2) == 0) {
                    RelayConn* target = findClientByUser(devid + 2);
                    if (target != NULL) {
                        rtnp::Writer w;
                        w.str(devid);
                        rtnp::send(target->io, rtnp::SPAWN_AGENT, 0, w.data, (uint16_t)w.len);
                        addPending(c, f->sid, devid, port, f->flags);
                        logf_("[relay] OPEN_SHELL %s: ask client %s to spawn agent", devid, target->user);
                        return;
                    }
                }
                sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::DEVICE_OFFLINE, "device offline");
                return;
            }
            auto* s = new RelayStream{};
            s->a = c; s->a_sid = f->sid;
            s->c = agent; s->c_sid = ++agent->next_c_sid;
            s->port = port;
            s->kind = is_tty ? "tty" : (is_fs ? "fs" : (is_svc ? "svc" : (is_shell ? "shell" : "port")));
            s->opened_at_ms = s->last_active_ms = hloop_now_ms(loop);
            // 只读串口在 relay 侧也拦写方向：老 agent 不认识只读标志，不能只依赖它
            s->a_readonly = is_tty &&
                (f->flags & (rtnp::OPEN_TTY_MONITOR | rtnp::OPEN_TTY_RDONLY)) != 0;
            s->next_a = c->streams; c->streams = s;
            s->next_c = agent->streams; agent->streams = s;
            tokenSessionAdd(c);

            if (is_tty) {
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, f->payload, f->len, f->flags);
            } else if (is_fs) {
                // payload: u8 want_rw + u8 trusted。relay 已完成认证，trusted 由 relay 填写，
                // agent 侧据此跳过本地 file-token 校验（本地 Web 入口仍会校验）。
                char pl[2] = {(char)(fs_rw ? 1 : 0), 1};
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, pl, sizeof(pl), f->flags);
            } else if (is_svc) {
                // payload: u8 trusted。是否可写由 agent 的 --svc-rw 决定
                char pl[1] = {1};
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, pl, sizeof(pl), f->flags);
            } else if (is_lan) {
                // 子网跳板：payload = str host + u16 port（agent 只接受私有 IPv4）
                rtnp::Writer w;
                w.str(lan_host.c_str());
                w.u16(port);
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, w.data, (uint16_t)w.len, f->flags);
            } else {
                rtnp::Writer w;
                w.u16(port);
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, w.data, (uint16_t)w.len, f->flags);
            }
            if (verbose) logf_("[relay] OPEN %s:%u a_sid=%u c_sid=%u flags=0x%04x", devid, port, s->a_sid, s->c_sid, f->flags);
            return;
        }
        case rtnp::DATA:
        case rtnp::WINDOW:
        case rtnp::CLOSE:
        case rtnp::RESET:
        case rtnp::RESIZE: {
            RelayStream* s = findStreamByA(c, f->sid, NULL);
            if (s == NULL || s->c == NULL) {
                sendErr(c->io, rtnp::RESET, f->sid, rtnp::PROTOCOL_ERROR, "unknown sid");
                return;
            }
            // 只读串口：丢弃写方向数据，回窗口避免对端窗口耗尽
            if (s->a_readonly && f->type == rtnp::DATA) {
                if (f->len > 0) {
                    rtnp::Writer w;
                    w.u32(f->len);
                    rtnp::send(c->io, rtnp::WINDOW, f->sid, w.data, (uint16_t)w.len);
                }
                return;
            }
            forward(s->c, f->type, s->c_sid, f->payload, f->len, f->flags);
            s->last_active_ms = hloop_now_ms(loop);
            if (f->type == rtnp::DATA) {
                tokenAddBytes(c, f->len);
                rateCheck(c, c, f->len);
                s->bytes_up += f->len;
            }
            if (f->type == rtnp::CLOSE) s->a_closed = 1;
            if (f->type == rtnp::RESET) { s->a_closed = s->c_closed = 1; }
            if (s->a_closed && s->c_closed) streamRemove(s);
            return;
        }
        default:
            sendErr(c->io, rtnp::ERROR, 0, rtnp::PROTOCOL_ERROR, "unexpected type");
            return;
        }
    }

    // 来自 agent 的会话级帧（含 A 的 client 作为 agent 端点：按 c_sid 路由）
    switch (f->type) {
    case rtnp::OPEN_OK:
    case rtnp::OPEN_FAIL: {
        RelayStream* s = findStreamByC(c, f->sid, NULL);
        if (s == NULL) return;
        if (f->type == rtnp::OPEN_OK && !s->opened) {
            s->opened = 1;
            s->last_active_ms = hloop_now_ms(loop);
            ++stats.streams_opened_total;
            nlohmann::json ev;
            ev["devid"] = (s->c && s->c->devid[0]) ? s->c->devid : "";
            ev["kind"] = s->kind ? s->kind : "port";
            ev["port"] = (int)s->port;
            ev["token_id"] = (s->a ? s->a->token_id : 0);
            if (s->a && s->a->user[0]) ev["user"] = s->a->user;
            pushEvent("stream.open", ev.dump());
        }
        forward(s->a, f->type, s->a_sid, f->payload, f->len, f->flags);
        if (f->type == rtnp::OPEN_FAIL) { s->a_closed = s->c_closed = 1; streamRemove(s); }
        return;
    }
    case rtnp::DATA:
    case rtnp::WINDOW:
    case rtnp::CLOSE:
    case rtnp::RESET:
    case rtnp::RESIZE: {
        RelayStream* s = findStreamByC(c, f->sid, NULL);
        if (s == NULL) {
            sendErr(c->io, rtnp::RESET, f->sid, rtnp::PROTOCOL_ERROR, "unknown sid");
            return;
        }
        forward(s->a, f->type, s->a_sid, f->payload, f->len, f->flags);
        s->last_active_ms = hloop_now_ms(loop);
        if (f->type == rtnp::DATA) {
            tokenAddBytes(s->a, f->len);
            rateCheck(s->a, c, f->len);
            s->bytes_down += f->len;
        }
        if (f->type == rtnp::CLOSE) s->c_closed = 1;
        if (f->type == rtnp::RESET) { s->a_closed = s->c_closed = 1; }
        if (s->a_closed && s->c_closed) streamRemove(s);
        return;
    }
    default:
        sendErr(c->io, rtnp::ERROR, 0, rtnp::PROTOCOL_ERROR, "unexpected type");
        return;
    }
}

void RelayServer::onRead(RelayConn* c, void* buf, int readbytes) {
    // handleFrame 可能经 hio_close 同步触发 onClose 并 delete c，
    // 此后只允许使用 io 的局部副本，不得再解引用 c（与原 C 版一致）。
    hio_t* io = c->io;
    c->bytes_in += (uint64_t)readbytes;
    stats.bytes_in_total += (uint64_t)readbytes;
    c->last_seen_ms = hloop_now_ms(loop);
    if (c->in.append(buf, (size_t)readbytes) != 0) {
        hio_close(io);
        return;
    }
    for (;;) {
        rtnp::Frame f;
        int rc = c->in.next(f);
        if (rc == 0) return;
        if (rc < 0) {
            sendErr(io, rtnp::ERROR, 0, rtnp::PROTOCOL_ERROR, "bad frame");
            hio_close(io);
            return;
        }
        ++stats.frames_in_total;
        handleFrame(c, &f);
        if (hio_is_closed(io)) return;
    }
}

void RelayServer::onClose(RelayConn* c) {
    if (c->hs_timer) { htimer_del(c->hs_timer); c->hs_timer = NULL; }
    // agent 掉线 = 设备离线；client 掉线 = 会话取消（设备并未离线）
    connCloseAllStreams(c, c->role == rtnp::ROLE_AGENT ? rtnp::DEVICE_OFFLINE : rtnp::CANCELLED);
    dropPendingFor(c);
    if (c->role == rtnp::ROLE_AGENT) {
        // 该设备未完成的安装立即失败；已安装（等重启重连）的保留成功结果
        if (c->devid[0]) {
            for (auto& kv : ota_applies) {
                OtaApply& s = kv.second;
                if (s.devid == c->devid && !s.done) {
                    s.done = 1;
                    s.ok = 0;
                    s.error = "device disconnected";
                }
            }
        }
        registryRemove(c);
        usageOnAgentClose(c);
        if (c->devid[0]) {
            // 断线后旧的 RELAY_LIST ACK 不再可信：设备可能重装/换机，
            // 重连时 AUTH_OK 会重新下发并重新 ACK。
            relay_list_acks.erase(c->devid);
            logf_("[relay] agent offline: %s", c->devid);
            if (strncmp(c->devid, "a:", 2) != 0) {
                nlohmann::json ev;
                ev["devid"] = c->devid;
                pushEvent("device.offline", ev.dump());
            }
        }
    } else if (c->role == rtnp::ROLE_CLIENT && c->user[0]) {
        logf_("[relay] client offline: %s", c->user);
    }

    // 从全局链表摘除
    RelayConn** pp = &conns;
    while (*pp) {
        if (*pp == c) { *pp = c->next_all; break; }
        pp = &(*pp)->next_all;
    }
    hio_set_context(c->io, NULL);
    delete c;
}

void RelayServer::onAccept(hio_t* io) {
    auto* c = new RelayConn{};
    c->server = this;
    c->io = io;
    c->connected_at_ms = c->last_seen_ms = hloop_now_ms(loop);
    SOCKADDR_STR(hio_peeraddr(io), c->remote_addr);
    c->next_all = conns;
    conns = c;

    hio_set_context(io, c);
    // 同上：转发 RTNP 帧时避免 Nagle 与延时 ACK 叠加成每帧 40ms
    tcp_nodelay(hio_fd(io), 1);
    hio_setcb_read(io, readCb);
    hio_setcb_close(io, closeCb);
    hio_set_max_write_bufsize(io, rtnp::CONN_INFLIGHT + rtnp::MAX_PAYLOAD);
    hio_read(io);
    // 未认证连接 10s 未走完 HELLO+AUTH 即回收
    c->hs_timer = htimer_add(loop, hsTimeoutCb, 10000, 1);
    hevent_set_userdata(c->hs_timer, c);
    if (verbose) logf_("[relay] accept fd=%d", hio_fd(io));
}

// ---------------------------------------------------------------- 运维面

// 周期统计：连接数 / 活跃流（按 agent 侧计，避免双算）/ 累计字节
void RelayServer::onStats() {
    int nclient = 0, nagent = 0, nstream = 0;
    uint64_t in = 0, out = 0;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role == rtnp::ROLE_AGENT) {
            nagent++;
            for (RelayStream* s = c->streams; s; s = s->next_c) nstream++;
        } else if (c->role == rtnp::ROLE_CLIENT) {
            nclient++;
        }
        in += c->bytes_in;
        out += c->bytes_out;
    }
    logf_("[relay] stats: agents=%d clients=%d streams=%d bytes_in=%llu bytes_out=%llu "
          "frames_in=%llu fwd=%llu auth_fail=%llu open_fail=%llu",
          nagent, nclient, nstream, (unsigned long long)in, (unsigned long long)out,
          (unsigned long long)stats.frames_in_total,
          (unsigned long long)stats.frames_forwarded_total,
          (unsigned long long)stats.auth_failed_total,
          (unsigned long long)stats.streams_open_failed_total);
}

void RelayServer::onDrain(htimer_t* timer) {
    if (conns && hloop_now_ms(loop) < drain_deadline) return;
    int left = 0;
    for (RelayConn* c = conns; c; c = c->next_all) left++;
    logf_("[relay] drain done (remaining=%d), exiting", left);
    htimer_del(timer);
    hloop_stop(loop);
}

// SIGTERM/SIGINT：停止 accept → 等现有连接收尾（--drain-timeout）→ 退出。
// 第二次信号立即退出。A/C 侧断线后按既有退避重连，无需额外通知。
void RelayServer::onShutdown(int signo) {
    if (draining) {
        logf_("[relay] signal %d again, force exit", signo);
        hloop_stop(loop);
        return;
    }
    draining = 1;
    logf_("[relay] signal %d: draining (stop accept, timeout %u ms)", signo, drain_timeout_ms);
    if (listenio) hio_close(listenio);
    if (conns == NULL) { hloop_stop(loop); return; }
    drain_deadline = hloop_now_ms(loop) + drain_timeout_ms;
    htimer_t* t = htimer_add(loop, drainCb, 100, INFINITE);
    hevent_set_userdata(t, this);
}

// ---------------------------------------------------------------- 入口

int RelayServer::run(int argc, char** argv) {
    // 部署包与自举脚本靠 --version 对齐版本，必须与 agent/client 一致
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            printf("%s\n", hv_version());
            return 0;
        }
    }
    g_self = this;
    const char* host = "0.0.0.0";
    int port = 8443;
    const char* tls_cert = NULL;
    const char* tls_key  = NULL;
    const char* tls_ca   = NULL;
    const char* admin_addr = NULL;
    const char* admin_token = NULL;
    const char* admin_docroot = NULL;
    const char* admin_ca_cert = NULL;
    const char* admin_ca_key = NULL;
    const char* admin_cert_dir = NULL;
    const char* admin_file_dir = NULL;
    const char* admin_db = NULL;
    const char* admin_tls_cert = NULL;
    const char* admin_tls_key = NULL;
    const char* admin_tls_dir = NULL;
    int         admin_tls_selfsigned = 0;
    int         admin_tls_days = 3650;
    int         admin_threads = 4;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            host = argv[++i];
        } else if (strcmp(argv[i], "--tls-cert") == 0 && i + 1 < argc) {
            tls_cert = argv[++i];
        } else if (strcmp(argv[i], "--tls-key") == 0 && i + 1 < argc) {
            tls_key = argv[++i];
        } else if (strcmp(argv[i], "--tls-ca") == 0 && i + 1 < argc) {
            tls_ca = argv[++i];
        } else if (strcmp(argv[i], "--allow-all") == 0) {
            allow_all = 1;
        } else if (strcmp(argv[i], "--admin-db") == 0 && i + 1 < argc) {
            admin_db = argv[++i];
        } else if (strcmp(argv[i], "--admin-tls-cert") == 0 && i + 1 < argc) {
            admin_tls_cert = argv[++i];
        } else if (strcmp(argv[i], "--admin-tls-key") == 0 && i + 1 < argc) {
            admin_tls_key = argv[++i];
        } else if (strcmp(argv[i], "--admin-tls-selfsigned") == 0) {
            admin_tls_selfsigned = 1;
        } else if (strcmp(argv[i], "--admin-tls-dir") == 0 && i + 1 < argc) {
            admin_tls_dir = argv[++i];
        } else if (strcmp(argv[i], "--admin-tls-days") == 0 && i + 1 < argc) {
            admin_tls_days = atoi(argv[++i]);
            if (admin_tls_days <= 0) admin_tls_days = 3650;
        } else if (strcmp(argv[i], "--admin-threads") == 0 && i + 1 < argc) {
            admin_threads = atoi(argv[++i]);
            if (admin_threads < 1) admin_threads = 1;
            if (admin_threads > 32) admin_threads = 32;
        } else if (strcmp(argv[i], "--verbose") == 0) {
            verbose = 1;
        } else if (strcmp(argv[i], "--drain-timeout") == 0 && i + 1 < argc) {
            drain_timeout_ms = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--stream-idle") == 0 && i + 1 < argc) {
            stream_idle_timeout_ms = (uint32_t)atoi(argv[++i]) * 1000;
        } else if (strcmp(argv[i], "--admin") == 0 && i + 1 < argc) {
            admin_addr = argv[++i];
        } else if (strcmp(argv[i], "--admin-token") == 0 && i + 1 < argc) {
            admin_token = argv[++i];
        } else if (strcmp(argv[i], "--admin-docroot") == 0 && i + 1 < argc) {
            admin_docroot = argv[++i];
        } else if (strcmp(argv[i], "--admin-ca-cert") == 0 && i + 1 < argc) {
            admin_ca_cert = argv[++i];
        } else if (strcmp(argv[i], "--admin-ca-key") == 0 && i + 1 < argc) {
            admin_ca_key = argv[++i];
        } else if (strcmp(argv[i], "--admin-cert-dir") == 0 && i + 1 < argc) {
            admin_cert_dir = argv[++i];
        } else if (strcmp(argv[i], "--admin-file-dir") == 0 && i + 1 < argc) {
            admin_file_dir = argv[++i];
        } else {
            fprintf(stderr,
                "Usage: %s [--host H] [--port P] [--allow-all]\n"
                "          [--drain-timeout MS] [--stream-idle SEC]\n"
                "          [--tls-cert crt --tls-key key [--tls-ca ca]] [--verbose]\n"
                "          [--admin 127.0.0.1:9443 [--admin-token T] [--admin-db PATH]\n"
                "            [--admin-docroot DIR]\n"
                "            [--admin-ca-cert C --admin-ca-key K --admin-cert-dir D]\n"
                "            [--admin-tls-cert C --admin-tls-key K | --admin-tls-selfsigned\n"
                "             [--admin-tls-dir D] [--admin-tls-days N]]\n"
                "            [--admin-threads N]]\n",
                argv[0]);
            return 1;
        }
    }

    if (tls_ca) require_mtls = 1;
    if (require_mtls && !(tls_cert && tls_key)) {
        fprintf(stderr, "--tls-ca requires --tls-cert/--tls-key\n");
        return 1;
    }

    loop = hloop_new(0);
    if (tls_cert && tls_key) {
        listenio = hloop_create_ssl_server(loop, host, port, acceptCb);
        if (listenio) {
            hssl_ctx_opt_t opt;
            memset(&opt, 0, sizeof(opt));
            opt.crt_file = tls_cert;
            opt.key_file = tls_key;
            opt.ca_file  = tls_ca;
            opt.verify_peer = tls_ca ? 1 : 0;
            opt.endpoint = HSSL_SERVER;
            if (hio_new_ssl_ctx(listenio, &opt) != 0) {
                fprintf(stderr, "ssl ctx init failed\n");
                return 3;
            }
        }
    } else {
        listenio = hloop_create_tcp_server(loop, host, port, acceptCb);
    }
    if (listenio == NULL) {
        fprintf(stderr, "listen %s:%d failed\n", host, port);
        return 2;
    }
    started_at_ms = hloop_now_ms(loop);
    admin_proxy_secret = rtutil::newAdminToken();   // 每次启动重新生成，不落盘
    if (admin_addr) {
        auto* adm = new AdminServer(this);
        admin = adm;
        AdminConfig cfg;
        cfg.addr = admin_addr;
        cfg.shell_relay_port = port;   // 终端 direct 模式连本机 relay 的端口，必须跟 --port 一致
        cfg.token = admin_token ? admin_token : "";
        cfg.docroot = admin_docroot ? admin_docroot : "";
        cfg.ca_cert = admin_ca_cert ? admin_ca_cert : "";
        cfg.ca_key = admin_ca_key ? admin_ca_key : "";
        cfg.cert_dir = admin_cert_dir ? admin_cert_dir : "";
        cfg.file_dir = admin_file_dir ? admin_file_dir : "";
        cfg.proxy_secret = admin_proxy_secret;
        if (admin_db) cfg.db_path = admin_db;
        cfg.tls_cert = admin_tls_cert ? admin_tls_cert : "";
        cfg.tls_key = admin_tls_key ? admin_tls_key : "";
        cfg.tls_selfsigned = admin_tls_selfsigned != 0;
        cfg.tls_dir = admin_tls_dir ? admin_tls_dir : "";
        cfg.tls_days = admin_tls_days;
        cfg.threads = admin_threads;
        if (adm->start(cfg) != 0) {
            delete adm;
            admin = NULL;
            return 4;
        }
    }
    logf_("[relay] listening on %s:%d (%s, acl=%s)", host, port,
          (tls_cert && tls_key) ? "tls" : "tcp", allow_all ? "allow-all" : "permission-groups");
    if (!require_mtls) {
        logf_("[relay] WARNING: no peer identity verification (--tls-ca off); "
              "peers can claim any devid/user");
    }
    if (admin != NULL) {
        logf_("[relay] client auth: rtk- token only (签发自管理台接入账号)");
    } else {
        logf_("[relay] WARNING: admin disabled; clients cannot authenticate (rtk- token required)");
    }
    hsignal_t* sig;
    sig = hsignal_add(loop, shutdownCb, SIGTERM);
    hevent_set_userdata(sig, this);
    sig = hsignal_add(loop, shutdownCb, SIGINT);
    hevent_set_userdata(sig, this);
    htimer_t* sweeper = htimer_add(loop, [](htimer_t* t) { ((RelayServer*)hevent_userdata(t))->sweepPending(); }, 1000, INFINITE);
    hevent_set_userdata(sweeper, this);
    // 已建流的空闲回收：客户端异常挂住时不至于白占 token 会话配额
    htimer_t* ssweeper = htimer_add(loop, [](htimer_t* t) { ((RelayServer*)hevent_userdata(t))->sweepStreams(); }, 5000, INFINITE);
    hevent_set_userdata(ssweeper, this);
    // agent 控制连接空闲巡检：整机失联时不能一直显示在线
    htimer_t* asweeper = htimer_add(loop, [](htimer_t* t) { ((RelayServer*)hevent_userdata(t))->sweepIdleAgents(); }, 5000, INFINITE);
    hevent_set_userdata(asweeper, this);
    htimer_t* t = htimer_add(loop, statsCb, 60000, INFINITE);
    hevent_set_userdata(t, this);
    // 过期 / 配额的兜底扫描（限流与计量本身在收发路径上实时完成）
    htimer_t* tk = htimer_add(loop, tokenCb, 5000, INFINITE);
    // 分钟级指标：30s 一轮，只给到点的设备要增量 sysinfo（对比全量帧省一半以上）
    htimer_t* mt = htimer_add(loop,
                              [](htimer_t* t) { ((RelayServer*)hevent_userdata(t))->metricsTick(); }, 30000,
                              INFINITE);
    hevent_set_userdata(mt, this);
    // 带宽整形恢复：50ms 粒度，只有被暂停的连接才会被遍历到
    htimer_t* rt = htimer_add(loop,
                              [](htimer_t* t) { ((RelayServer*)hevent_userdata(t))->rateSweep(); }, 50,
                              INFINITE);
    hevent_set_userdata(rt, this);
    hevent_set_userdata(tk, this);
    hloop_run(loop);
    if (admin) {
        auto* adm = (AdminServer*)admin;
        adm->stop();
        delete adm;
        admin = NULL;
    }
    hloop_free(&loop);
    return 0;
}
