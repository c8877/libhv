// 开流与会话级帧：客户端 OPEN 建流、DATA/WINDOW/CLOSE 转发，agent 侧回传按 c_sid 路由。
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
// 客户端开流：找到目标 agent 建流并转发 OPEN，内含 shell/tty/文件/服务的建流参数。
void RelayServer::handleClientOpen(RelayConn* c, rtnp::Frame* f) {
            rtnp::Reader r(f->payload, f->len);
            char devid[128] = {0};
            r.str(devid, sizeof(devid));
            // 内建服务（shell/tty/文件/服务管理）无目标端口，port=0 合法；普通 OPEN 必须非 0
            bool is_shell = (f->flags & rtnp::OPEN_SHELL) != 0;
            bool is_tty = (f->flags & rtnp::OPEN_TTY) != 0;
            bool is_fs = (f->flags & rtnp::OPEN_FS) != 0;
            bool is_lan = (f->flags & rtnp::OPEN_LAN) != 0;
            bool is_plugin = (f->flags & rtnp::OPEN_PLUGIN) != 0;
            uint16_t port = 0;
            uint8_t fs_rw = 0;
            std::string lan_host;
            if (is_fs) {
                fs_rw = r.u8();
                r.u8();   // trusted：客户端值忽略，relay 转发时重写
            } else if (is_lan) {
                // OPEN_LAN：devid + 子网目标 host + port
                lan_host = r.strBytes();
                port = r.u16();
            } else if (!is_tty && !is_plugin) {
                // OPEN_TTY 的 payload 是 devid + tty_path + termios，没有端口
                port = r.u16();
            }
            char tty_path[256] = {0};
            if (is_tty && !r.err) {
                // 负载布局：[devid/目标 devid][tty path][baud:u32][db][parity][stop]
                r.str(tty_path, sizeof(tty_path));
            }
            if (r.err || devid[0] == '\0' || (is_lan && lan_host.empty()) ||
                (!is_shell && !is_tty && !is_fs && !is_lan && !is_plugin && port == 0)) {
                sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::PROTOCOL_ERROR, "bad open");
                return;
            }
            if (findStreamByA(c, f->sid, NULL) != NULL) {
                sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::PROTOCOL_ERROR, "sid in use");
                return;
            }
            // 全局/单连接流上限：配置 max_sessions=0 的令牌与内部代理链路也要有兜底
            if (active_streams >= kMaxActiveStreams || c->stream_count >= kMaxStreamsPerConn) {
                sendErr(c->io, rtnp::OPEN_FAIL, f->sid, rtnp::SESSION_LIMIT, "stream limit reached");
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
                                        tty_write, is_fs ? 1 : 0, (int)fs_rw);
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
            s->kind = is_tty ? "tty" : (is_fs ? "fs" : (is_plugin ? "plugin" : (is_shell ? "shell" : "port")));
            s->opened_at_ms = s->last_active_ms = hloop_now_ms(loop);
            // 只读串口在 relay 侧也拦写方向：老 agent 不认识只读标志，不能只依赖它
            s->a_readonly = is_tty &&
                (f->flags & (rtnp::OPEN_TTY_MONITOR | rtnp::OPEN_TTY_RDONLY)) != 0;
            s->next_a = c->streams; c->streams = s;
            s->next_c = agent->streams; agent->streams = s;
            c->stream_count++;
            active_streams++;
            tokenSessionAdd(c);

            if (is_tty) {
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, f->payload, f->len, f->flags);
            } else if (is_fs) {
                // payload: u8 want_rw + u8 trusted。relay 已完成认证，trusted 由 relay 填写，
                // agent 侧据此跳过本地 file-token 校验（本地 Web 入口仍会校验）。
                char pl[2] = {(char)(fs_rw ? 1 : 0), 1};
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, pl, sizeof(pl), f->flags);
            } else if (is_lan) {
                // 子网跳板：payload = str host + u16 port（agent 只接受私有 IPv4）
                rtnp::Writer w;
                w.str(lan_host.c_str());
                w.u16(port);
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, w.data, (uint16_t)w.len, f->flags);
            } else if (is_plugin) {
                // 插件流：去掉 devid 前缀，余下是 {"id","op","params"} JSON
                size_t off = f->len - r.remaining();
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, f->payload + off,
                           (uint16_t)r.remaining(), f->flags);
            } else {
                rtnp::Writer w;
                w.u16(port);
                rtnp::send(agent->io, rtnp::OPEN, s->c_sid, w.data, (uint16_t)w.len, f->flags);
            }
            std::string rid_note = c->rid.empty() ? std::string() : (" rid=" + c->rid);
            logf_d_("[relay] OPEN %s:%u a_sid=%u c_sid=%u flags=0x%04x%s", devid, port, s->a_sid,
                    s->c_sid, f->flags, rid_note.c_str());
            return;
}

// 客户端侧的会话级帧：DATA/WINDOW/CLOSE/RESET/RESIZE，按 a_sid 转发给 agent。
void RelayServer::handleClientStream(RelayConn* c, rtnp::Frame* f) {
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

// agent 侧的会话级帧：OPEN_OK/OPEN_FAIL 与数据回传，按 c_sid 路由回客户端。
void RelayServer::handleAgentStream(RelayConn* c, rtnp::Frame* f) {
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
