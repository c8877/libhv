// Token 运行时：策略下发、用量与限速、会话计数、按用户/令牌的 ACL。
//
// 从 relay_server.cpp 拆出来，纯状态计算，不碰 IO 和连接表。
#include "relay_server.hpp"

#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/endpoint.hpp"
#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "common/token_util.hpp"
#include "relay_options.hpp"
#include "hsocket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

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
    logf_d_("[relay] auth policies: %zu tokens, %zu accounts",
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

bool RelayServer::groupAclDevice(const char* user, long long token_id, const char* devid) {
    if (allow_all) return true;
    return acl_.device(user, token_id, devid);
}

bool RelayServer::groupAclCheck(const char* user, long long token_id, const char* devid, uint16_t port,
                                int is_shell, const char* tty_path, int tty_write, int is_fs, int fs_rw,
                                int is_svc) {
    if (allow_all) return true;
    return acl_.check(user, token_id, devid, port, is_shell, tty_path, tty_write, is_fs, fs_rw, is_svc);
}
