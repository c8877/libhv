#include "tunnel_link.hpp"
#include "logging.hpp"
#include "token_util.hpp"
#include "hsocket.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

// 连不上/握手失败的地址在这段时间内跳过，避免每次重连都在故障地址上超时；
// 冷却结束后会重新从高优先级开始尝试。
static const long long kEndpointFailCooldownMs = 30000;

// ---------------------------------------------------------------- 回调薄封装

void TunnelLink::tunnelReadCb(hio_t* io, void* buf, int n) {
    auto* self = (TunnelLink*)hio_context(io);
    if (self) self->onTunnelRead(buf, n);
}

void TunnelLink::tunnelCloseCb(hio_t* io) {
    auto* self = (TunnelLink*)hio_context(io);
    if (self) self->onTunnelClose();
}

void TunnelLink::connectCb(hio_t* io) {
    auto* self = (TunnelLink*)hio_context(io);
    if (self) self->onConnect(io);
}

void TunnelLink::pingCb(htimer_t* t) {
    auto* self = (TunnelLink*)hevent_userdata(t);
    if (self) self->onPing();
}

void TunnelLink::reconnectCb(htimer_t* t) {
    auto* self = (TunnelLink*)hevent_userdata(t);
    if (!self) return;
    self->reconnect_timer_ = nullptr;
    self->onReconnect();
}

void TunnelLink::hsTimeoutCb(htimer_t* t) {
    auto* self = (TunnelLink*)hevent_userdata(t);
    if (self) self->onHsTimeout();
}

void TunnelLink::switchCb(htimer_t* t) {
    auto* self = (TunnelLink*)hevent_userdata(t);
    if (self && self->io) hio_close(self->io);
}

// ---------------------------------------------------------------- 帧处理

void TunnelLink::handleFrame(rtnp::Frame* f) {
    switch (f->type) {
    case rtnp::HELLO_ACK: {
        // 可选尾部：u8 proto + u8 proto_min（旧 relay 不发）。
        // 这里只记录，具体用哪个能力由业务帧自己按对端版本决定。
        {
            rtnp::Reader hr(f->payload, f->len);
            hr.u16();   // max_payload
            hr.u8();    // auth flags
            hr.u32();   // heartbeat_ms
            hr.u32();
            if (!hr.err && hr.remaining() >= 2) {
                int rv = hr.u8();   // relay 自身版本
                int rm = hr.u8();   // relay 要求的最低版本
                relay_proto = rv;
                if (rm > rtnp::PROTO_VERSION) {
                    logf_e_("[%s] relay(v%d) requires protocol >= %d, local %d", logTag(), rv, rm,
                            rtnp::PROTO_VERSION);
                }
            }
        }
        rtnp::Writer w;
        w.str(identity());
        // AUTH：identity + auth_type + token + extra
        //   0 = 无凭证（仅按需 agent）；1 = client 的 rtk-；2 = agent 的 dtk-
        // client 的身份完全由令牌决定，identity 只对 agent（devid）有意义。
        // extra 是 agent 的设备指纹分量（str json），旧 relay 忽略。
        bool has_token = auth_token[0] != '\0';
        uint8_t at = 0;
        if (has_token) at = (role() == rtnp::ROLE_AGENT) ? rtnp::AUTH_DTK : rtnp::AUTH_RTK;
        w.u8(at);
        w.str(has_token ? auth_token : "");
        std::string extra = authExtra();
        w.str(extra.c_str());
        rtnp::send(io, rtnp::AUTH, 0, w.data, (uint16_t)w.len);
        state = 1;
        armHsTimer(10000);   // 认证超时
        return;
    }
    case rtnp::AUTH_OK: {
        state = 2;
        backoff_ms = 1000;
        ping_unacked_ = 0;
        last_error.clear();
        if (ep_index_ < ep_fail_until_.size()) ep_fail_until_[ep_index_] = 0;
        if (hs_timer_) { htimer_del(hs_timer_); hs_timer_ = NULL; }
        // 可选尾部：账号 Token 会带回来用户名与限额，旧 relay 不发送
        rtnp::Reader r(f->payload, f->len);
        char name[128] = {0};
        r.str(name, sizeof(name));
        r.u32();   // heartbeat_ms
        if (!r.err && r.remaining() >= 1) {
            uint8_t flags = r.u8();
            if ((flags & 1) && !r.err) {
                r.u64(); r.u64(); r.u64(); r.u32(); r.u32();
                if (!r.err) onAuthInfo(name);
            }
        }
        logf_("[%s] authenticated as %s", logTag(), identity());
        onReady();
        return;
    }
    case rtnp::AUTH_FAIL: {
        rtnp::Reader r(f->payload, f->len);
        uint16_t code = r.u16();
        std::string msg = r.strBytes();
        logf_e_("[%s] auth failed: code=%u %s", logTag(), code, msg.c_str());
        last_error = "接入被拒绝：" + (msg.empty() ? std::string("令牌无效或已停用") : msg);
        // 凭证问题不会自愈：该地址标记失败，继续试其它 relay；
        // 全部地址都拒绝才彻底停止重连（运维改完配置后重启进程即可）。
        if (ep_index_ < ep_auth_bad_.size()) ep_auth_bad_[ep_index_] = 1;
        bool all_bad = !ep_auth_bad_.empty();
        for (char bad : ep_auth_bad_) {
            if (!bad) { all_bad = false; break; }
        }
        if (all_bad) auth_fatal_ = 1;
        hio_close(io);
        return;
    }
    case rtnp::ERROR:
        logf_e_("[%s] rejected by relay", logTag());
        hio_close(io);
        return;
    case rtnp::PING:
        rtnp::send(io, rtnp::PONG, 0, f->payload, f->len);
        return;
    case rtnp::PONG:
        ping_unacked_ = 0;
        return;
    default:
        break;
    }

    if (state != 2) return;
    onFrame(f);
}

void TunnelLink::onTunnelRead(void* buf, int readbytes) {
    if (in_.append(buf, (size_t)readbytes) != 0) {
        hio_close(io);
        return;
    }
    for (;;) {
        rtnp::Frame f;
        int rc = in_.next(f);
        if (rc == 0) return;
        if (rc < 0) { hio_close(io); return; }
        logf_d_("[%s] frame type=0x%02x sid=%u len=%u", logTag(), f.type, f.sid, f.len);
        handleFrame(&f);
        if (io == NULL || hio_is_closed(io)) return;
    }
}

void TunnelLink::onTunnelClose() {
    bool was_ready = (state == 2);
    int was_state = state;
    onLinkDown();
    if (hs_timer_) { htimer_del(hs_timer_); hs_timer_ = NULL; }
    io = NULL;
    state = 0;
    relay_proto = 0;
    ping_unacked_ = 0;
    in_.reset();

    if (auth_fatal_) {
        // 准入被拒通常是 relay 侧状态（设备停用/未登记/令牌轮换），
        // 不让设备就此躺平：清掉标记，用最长退避继续重试，修好后自动回来。
        logf_e_("[%s] credential rejected, retry with max backoff", logTag());
        auth_fatal_ = 0;
        for (auto& bad : ep_auth_bad_) bad = 0;
        backoff_ms = 30000;
        if (!autoReconnect()) return;
        scheduleReconnect();
        return;
    }
    if (!autoReconnect()) return;

    if (!was_ready) {
        // 端口填成管理台 HTTPS 时，TCP 能连上但 RTNP 握手立刻被断开，
        // 这是最常见的一次性错误，直接把原因写进状态里。
        if (was_state == 1) {
            last_error = "握手阶段被断开：确认地址是 relay 隧道端口（部署默认 18443）；管理台网页端口（默认 9443）不能用于隧道";
        } else if (last_error.empty()) {
            last_error = "连接 relay 失败";
        }
    } else {
        last_error = "连接已断开，正在重连";
    }

    if (pin_next_) {
        // 按 relay 下发的新列表迁移：已经设好 ep_index_，不再重新选
        pin_next_ = false;
    } else {
        // 连不上/握手失败：给该地址一个冷却期，然后从最高优先级重新选；
        // 已建立过连接再断开的（relay 重启等）不计冷却，下次仍优先试它。
        if (!was_ready && ep_index_ < ep_fail_until_.size())
            ep_fail_until_[ep_index_] = (long long)hloop_now_ms(loop) + kEndpointFailCooldownMs;
        pickPreferred(was_ready ? "session lost" : "connect/auth failed");
    }
    logf_("[%s] tunnel closed, reconnect in %d ms", logTag(), backoff_ms);
    scheduleReconnect();
}

// 握手/认证阶段超时：HELLO_ACK 5s、AUTH_OK 10s（设计 §8.8）
void TunnelLink::onHsTimeout() {
    hs_timer_ = NULL;
    if (state == 2) return;
    logf_e_("[%s] handshake/auth timeout", logTag());
    last_error = "握手/认证超时：对端没有回 RTNP，确认端口是 relay 隧道端口（部署默认 18443）";
    if (io) hio_close(io);
}

void TunnelLink::armHsTimer(uint32_t ms) {
    if (hs_timer_) htimer_del(hs_timer_);
    hs_timer_ = htimer_add(loop, hsTimeoutCb, ms, 1);
    hevent_set_userdata(hs_timer_, this);
}

void TunnelLink::onConnect(hio_t* io) {
    if (hio_error(io) != 0) {
        int err = hio_error(io);
        logf_w_("[%s] connect to relay failed: %d", logTag(), err);
        last_error = std::string("连接 relay 失败：") + strerror(err);
        hio_close(io);
        return;
    }
    this->io = io;
    state = 1;
    last_error.clear();   // 这一轮 TCP 已连上，上一轮的错误不再适用
    logf_d_("[%s] connected to relay", logTag());
    hio_read(io);
    char agent_ver[64];
    snprintf(agent_ver, sizeof(agent_ver), "rtunnel-%s/1", logTag());
    rtnp::Writer w;
    w.u8(role());
    w.u8(rtnp::PROTO_VERSION);
    w.str(agent_ver);
    w.u32(0);
    rtnp::send(io, rtnp::HELLO, 0, w.data, (uint16_t)w.len);
    armHsTimer(5000);   // 握手超时
}

void TunnelLink::onPing() {
    if (state == 2 && io) {
        if (ping_unacked_ >= 3) {
            // 连续 3 个 PING 无 PONG：连接半开，断开走重连（设计 §5.3）
            logf_w_("[%s] heartbeat lost, reconnecting", logTag());
            hio_close(io);
            return;
        }
        rtnp::Writer w;
        w.u64(hloop_now_ms(loop));
        rtnp::send(io, rtnp::PING, 0, w.data, (uint16_t)w.len);
        ping_unacked_++;
    }
}

void TunnelLink::onReconnect() {
    if (io != NULL || endpoints.empty()) return;
    const TunnelEndpoint& ep = endpoints[ep_index_];
    hio_t* nio = hloop_create_tcp_client(loop, ep.host.c_str(), ep.port, connectCb, tunnelCloseCb);
    if (nio == NULL) { last_error = "创建连接失败"; scheduleReconnect(); return; }
    // RTNP 帧按「16 字节头 + payload」两次写，开 Nagle 时小帧要等对端延时 ACK（40ms）
    tcp_nodelay(hio_fd(nio), 1);
    if (tls_ca[0]) {
        hssl_ctx_opt_t opt;
        memset(&opt, 0, sizeof(opt));
        opt.ca_file = tls_ca;
        opt.crt_file = tls_cert[0] ? tls_cert : NULL;
        opt.key_file = tls_key[0] ? tls_key : NULL;
        opt.verify_peer = 1;
        opt.endpoint = HSSL_CLIENT;
        if (hio_new_ssl_ctx(nio, &opt) != 0) {
            logf_e_("[%s] ssl ctx init failed", logTag());
            hio_close(nio);
            return;
        }
        hio_enable_ssl(nio);
        if (tls_sni[0]) hio_set_hostname(nio, tls_sni);
    }
    hio_set_context(nio, this);
    hio_setcb_read(nio, tunnelReadCb);
    hio_set_max_write_bufsize(nio, rtnp::CONN_INFLIGHT + rtnp::MAX_PAYLOAD);
    io = nio;
}

void TunnelLink::scheduleReconnect() {
    int delay = backoff_ms;
    // ±20% 抖动，避免所有设备同时重连打爆 relay。
    // 单地址也要抖动：relay 重启时 10 万台设备会在同一秒醒来，
    // 抖动 + 退避才能把 SYN 摊开，否则全压在 listen backlog（默认 4096）上。
    {
        jitter_seed_ = jitter_seed_ * 1103515245u + 12345u;
        int span = delay / 5;
        if (span > 0) delay += (int)(jitter_seed_ % (uint32_t)(2 * span + 1)) - span;
        if (delay < 100) delay = 100;
    }
    backoff_ms *= 2;
    if (backoff_ms > 30000) backoff_ms = 30000;
    if (reconnect_timer_) {
        htimer_del(reconnect_timer_);
        reconnect_timer_ = nullptr;
    }
    reconnect_timer_ = htimer_add(loop, reconnectCb, (uint32_t)delay, 1);
    hevent_set_userdata(reconnect_timer_, this);
}

// 按优先级选地址：从下标 0 开始，跳过认证失败与冷却中的地址。
// 全部不可用时保持当前地址，交给退避重试；已建立的连接不会被更高优先级抢占。
void TunnelLink::pickPreferred(const char* why) {
    if (endpoints.size() <= 1) return;
    size_t next = tunnel_pick_endpoint(ep_auth_bad_, ep_fail_until_, (long long)hloop_now_ms(loop));
    if (next >= endpoints.size() || next == ep_index_) return;
    logf_("[%s] prefer %s:%d -> %s:%d (%s)", logTag(),
          endpoints[ep_index_].host.c_str(), endpoints[ep_index_].port,
          endpoints[next].host.c_str(), endpoints[next].port, why);
    size_t from = ep_index_;
    ep_index_ = next;
    onEndpointChange(from, next);
}

bool TunnelLink::replaceEndpoints(const std::vector<TunnelEndpoint>& eps, bool allow_leave, bool& switching) {
    switching = false;
    if (eps.empty()) return false;
    size_t cur = eps.size();
    if (!endpoints.empty() && ep_index_ < endpoints.size()) {
        cur = tunnel_endpoint_index(eps, endpoints[ep_index_]);
    }
    if (cur == eps.size() && !allow_leave) return false;

    // 列表常常在每次重连时整份下发，故障地址的冷却要按 host:port 继承下来，
    // 否则每次重连都会把已知的故障地址重新超时一遍。
    std::vector<long long> fail_until(eps.size(), 0);
    for (size_t i = 0; i < eps.size(); ++i) {
        size_t old = tunnel_endpoint_index(endpoints, eps[i]);
        if (old < endpoints.size() && old < ep_fail_until_.size()) fail_until[i] = ep_fail_until_[old];
    }

    // 保留当前连接，只换后续故障切换用的列表；当前地址不在列表里才迁移。
    endpoints = eps;
    ep_index_ = (cur == eps.size()) ? 0 : cur;
    ep_auth_bad_.assign(endpoints.size(), 0);
    ep_fail_until_ = fail_until;
    auth_fatal_ = 0;
    if (cur == eps.size()) {
        switching = true;
        pin_next_ = true;
        backoff_ms = 1000;
        if (io != NULL) {
            // 调用方还要回 RELAY_LIST_ACK，200ms 后再断，避免 ACK 被丢掉
            htimer_t* t = htimer_add(loop, switchCb, 200, 1);
            hevent_set_userdata(t, this);
        } else {
            pin_next_ = false;
            onReconnect();
        }
    }
    return true;
}

void TunnelLink::appendEndpoints(const std::vector<TunnelEndpoint>& extra) {
    for (const auto& e : extra) {
        if (tunnel_endpoint_index(endpoints, e) != endpoints.size()) continue;
        endpoints.push_back(e);
        ep_auth_bad_.push_back(0);
        ep_fail_until_.push_back(0);
    }
}

void TunnelLink::init(hloop_t* loop, bool autoconnect) {
    this->loop = loop;
    if (endpoints.empty() && seedEndpoint()) {
        TunnelEndpoint ep;
        ep.host = (host && host[0]) ? host : "127.0.0.1";
        ep.port = port > 0 ? port : 8443;
        endpoints.push_back(ep);
    }
    if (ep_index_ >= endpoints.size()) ep_index_ = 0;
    ep_auth_bad_.assign(endpoints.size(), 0);
    ep_fail_until_.assign(endpoints.size(), 0);
    if (jitter_seed_ == 0) {
        jitter_seed_ = (uint32_t)(hloop_now_ms(loop) ^ (uint64_t)(uintptr_t)this);
        if (jitter_seed_ == 0) jitter_seed_ = 1;
    }
    if (autoconnect) onReconnect();
    htimer_t* t = htimer_add(loop, pingCb, 15000, INFINITE);
    hevent_set_userdata(t, this);
}

void TunnelLink::applyConfig(const std::string& token, const std::vector<TunnelEndpoint>& eps) {
    if (!token.empty()) snprintf(auth_token, sizeof(auth_token), "%s", token.c_str());
    if (!eps.empty()) {
        endpoints = eps;
        ep_index_ = 0;
        ep_auth_bad_.assign(endpoints.size(), 0);
        ep_fail_until_.assign(endpoints.size(), 0);
        pin_next_ = false;
    }
    reconnectNow();
}

void TunnelLink::reconnectNow() {
    backoff_ms = 1000;
    auth_fatal_ = 0;
    for (auto& bad : ep_auth_bad_) bad = 0;
    for (auto& until : ep_fail_until_) until = 0;
    if (reconnect_timer_) {
        htimer_del(reconnect_timer_);
        reconnect_timer_ = nullptr;
    }
    if (io) {
        hio_close(io);
    } else if (!endpoints.empty() && auth_token[0] != '\0') {
        onReconnect();
    }
}
