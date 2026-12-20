// 连接注册表与流表：agent/client 查找、状态快照、待开流队列、断链清理。
// 另含管理台写操作（踢流/踢设备/吊销证书）与 mTLS SAN 校验。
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

// ---------------------------------------------------------------- 注册表与流

// devid 精确查找走哈希表；链表只留给需要遍历的场景（采样、列表、席位统计）。
// 表与链表必须同步维护：registryAdd 插入，registryRemove 摘除。
RelayConn* RelayServer::findAgent(const char* devid) {
    if (devid == NULL || devid[0] == 0) return NULL;
    auto it = agents_by_devid.find(devid);
    return it == agents_by_devid.end() ? NULL : it->second;
}

void RelayServer::registryAdd(RelayConn* c) {
    c->reg_next = agents;
    agents = c;
    if (c->devid[0]) agents_by_devid[c->devid] = c;
    // 按需 agent（a:）不占租户席位
    if (c->devid[0] && strncmp(c->devid, "a:", 2) != 0) ++tenant_online[acl_.tenantOf(c->devid)];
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
    d.peer_proto = c->peer_proto;
    for (RelayStream* s = c->streams; s; s = s->next_c) ++d.streams;

    d.version = agentVersion(c->devid);
    d.arch = agentArch(c->devid);
    d.local_web = agentLocalWeb(c->devid);
    d.ports = agentPorts(c->devid);
    d.boot_ms = agentBootMs(c->devid);

    auto dm = device_metrics.find(c->devid);
    if (dm != device_metrics.end()) {
        d.cpu_usage = dm->second.cpu_usage;
        d.mem_total_kb = dm->second.mem_total_kb;
        d.mem_available_kb = dm->second.mem_available_kb;
        d.metrics_ts = dm->second.ts;
    }

    auto sh = caps_shell.find(c->devid);
    d.caps_shell = (sh == caps_shell.end()) ? 1 : sh->second;  // 旧 agent 默认允许 shell
    d.caps_ota = agentOtaCap(c->devid);
    d.caps_net = agentNetCap(c->devid);
    d.caps_proc = agentProcCap(c->devid);
    d.caps_sysop = agentSysopCap(c->devid);
    return d;
}

std::vector<DeviceBrief> RelayServer::deviceBriefs() {
    std::vector<DeviceBrief> out;
    out.reserve(agents_by_devid.size());
    for (RelayConn* c = agents; c; c = c->reg_next) {
        if (c->role != rtnp::ROLE_AGENT || !c->authed) continue;
        DeviceBrief b;
        b.devid = c->devid;
        b.version = agentVersion(c->devid);
        b.remote_addr = c->remote_addr;
        b.last_seen_ms = c->last_seen_ms;
        b.bytes_in = c->bytes_in;
        b.bytes_out = c->bytes_out;
        for (RelayStream* s = c->streams; s; s = s->next_c) ++b.streams;
        out.push_back(std::move(b));
    }
    return out;
}

std::vector<DeviceState> RelayServer::deviceStatesFor(const std::vector<std::string>& devids) {
    std::vector<DeviceState> out;
    out.reserve(devids.size());
    for (const auto& id : devids) {
        RelayConn* c = findAgent(id.c_str());
        if (c == NULL || c->role != rtnp::ROLE_AGENT || !c->authed) continue;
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

ClientState RelayServer::snapshotClient(RelayConn* c) {
    ClientState d;
    if (c == NULL) return d;
    d.user = c->user;
    d.remote_addr = c->remote_addr;
    d.connected_at_ms = c->connected_at_ms;
    d.last_seen_ms = c->last_seen_ms;
    d.bytes_in = c->bytes_in;
    d.bytes_out = c->bytes_out;
    d.internal = c->internal != 0;
    for (RelayStream* s = c->streams; s; s = s->next_c) {
        ++d.streams;
        if (s->a && s->a->devid[0]) {
            bool dup = false;
            for (const auto& x : d.devids) {
                if (x == s->a->devid) { dup = true; break; }
            }
            if (!dup) d.devids.push_back(s->a->devid);
        }
    }
    return d;
}

std::vector<ClientState> RelayServer::clientStates() {
    std::vector<ClientState> out;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role != rtnp::ROLE_CLIENT || !c->authed) continue;
        out.push_back(snapshotClient(c));
    }
    return out;
}

StreamState RelayServer::snapshotStream(RelayConn* a, RelayStream* s) {
    StreamState st;
    if (a == NULL || s == NULL) return st;
    st.c_devid = a->devid;
    st.c_sid = s->c_sid;
    st.a_sid = s->a_sid;
    st.a_user = s->a ? s->a->user : "";
    st.state = !s->opened ? "OPENING" : (s->a_closed || s->c_closed) ? "HALF_CLOSED" : "OPEN";
    st.opened = s->opened != 0;
    st.a_closed = s->a_closed != 0;
    st.c_closed = s->c_closed != 0;
    st.opened_at_ms = s->opened_at_ms;
    st.last_active_ms = s->last_active_ms;
    st.bytes_up = s->bytes_up;
    st.bytes_down = s->bytes_down;
    return st;
}

std::vector<StreamState> RelayServer::streamStates(const char* only_devid) {
    std::vector<StreamState> out;
    for (RelayConn* c = agents; c; c = c->reg_next) {
        if (!c->authed) continue;
        if (only_devid && *only_devid && strcmp(c->devid, only_devid) != 0) continue;
        for (RelayStream* s = c->streams; s; s = s->next_c) out.push_back(snapshotStream(c, s));
    }
    return out;
}

bool RelayServer::streamOwnerDevid(uint32_t a_sid, std::string& devid) {
    for (RelayConn* c = agents; c; c = c->reg_next) {
        for (RelayStream* s = c->streams; s; s = s->next_c) {
            if (s->a_sid != a_sid) continue;
            devid = c->devid;
            return true;
        }
    }
    return false;
}

RelayTotals RelayServer::totals() {
    RelayTotals t;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (!c->authed) continue;
        if (c->role == rtnp::ROLE_AGENT) {
            ++t.agents;
            for (RelayStream* s = c->streams; s; s = s->next_c) ++t.streams;
        }
        else if (c->role == rtnp::ROLE_CLIENT) {
            if (!c->internal) ++t.clients;
        }
        t.bytes_in += c->bytes_in;
        t.bytes_out += c->bytes_out;
    }
    for (PendingOpen* p = pending; p; p = p->next) ++t.pending_opens;
    t.uptime_ms = hloop_now_ms(loop) - started_at_ms;
    t.mtls = require_mtls;
    t.allow_all = allow_all;
    t.revoked = revoked_sans.size();
    return t;
}

RelayCounters RelayServer::counters() {
    return stats;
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
    if (s->c && s->c->stream_count > 0) s->c->stream_count--;
    if (active_streams > 0) active_streams--;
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
int RelayServer::checkPeerSan(RelayConn* c, const char* claimed, const char* what,
                             const char* id_name, bool need_cert) {
    // 吊销黑名单优先于一切：身份被吊销即拒（与是否 mTLS 无关）
    if (isRevoked(claimed)) {
        logf_("[relay] %s identity revoked: %s=%s", what, id_name, claimed);
        sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "identity revoked");
        hio_close(c->io);
        return 0;
    }
    if (!require_mtls && !need_cert) return 1;
#ifdef WITH_OPENSSL
    char san[256] = {0};
    if (peer_cert_san(hio_get_ssl(c->io), san, sizeof(san)) != 0 ||
        strcmp(san, claimed) != 0) {
        logf_e_("[relay] %s cert SAN mismatch: %s=%s san=%s", what, id_name, claimed, san);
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
    bool found = false;
    while (*pp) {
        if (*pp == c) { *pp = c->reg_next; found = true; break; }
        pp = &(*pp)->reg_next;
    }
    if (found && c->devid[0]) {
        auto it = agents_by_devid.find(c->devid);
        // 同一 devid 可能已被新连接顶替：只删指向自己的那条
        if (it != agents_by_devid.end() && it->second == c) agents_by_devid.erase(it);
        if (strncmp(c->devid, "a:", 2) != 0) {
            auto ti = tenant_online.find(acl_.tenantOf(c->devid));
            if (ti != tenant_online.end() && --ti->second <= 0) tenant_online.erase(ti);
        }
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

int RelayServer::kickAgents(const std::vector<std::string>& devids,
                            std::vector<std::string>& out) {
    out.clear();
    // hio_close 会同步触发 onClose 并 delete 连接，所以每台都重新 find，别缓存指针
    for (const auto& devid : devids) {
        RelayConn* c = findAgent(devid.c_str());
        if (c == NULL) continue;
        connCloseAllStreams(c, rtnp::CANCELLED);
        registryRemove(c);
        hio_close(c->io);
        logf_("[relay] agent kicked: %s", devid.c_str());
        out.push_back(devid);
    }
    return (int)out.size();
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

