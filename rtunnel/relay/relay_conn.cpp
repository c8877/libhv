// 连接读循环：解帧后交给 handleFrame，处理半包与断链清理。
// 读循环与帧分发：解帧、按用途分给认证/开流/流帧/设备操作，断链时清理。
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
        if (c->devid[0]) ota_.failDevice(c->devid, "device disconnected");
        registryRemove(c);
        usageOnAgentClose(c);
        // 实时 sysinfo / 采样节流 / 订阅都只对在线连接有意义，断开即清；
        // 离线要展示的「最后一次快照」在 sysinfo_last 里，另有上限
        forgetLiveState(c->devid);
        if (c->devid[0]) {
            // 断线后旧的 RELAY_LIST ACK 不再可信：设备可能重装/换机，
            // 重连时 AUTH_OK 会重新下发并重新 ACK。
            relay_list_.forget(c->devid);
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
    logf_d_("[relay] accept fd=%d", hio_fd(io));
}
