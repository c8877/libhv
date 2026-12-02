// AUTH 帧：agent 用 dtk + 证书指纹，接入账号用 rtk- 与策略；失败直接断开。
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
// AUTH：agent 用 dtk + 指纹，接入账号用 rtk- + 策略；失败直接断开。
void RelayServer::handleAuthFrame(RelayConn* c, rtnp::Frame* f) {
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
            // 准入等级：0 不认证、1 dtk、2 TLS + dtk、3 mTLS + dtk。
            // 等级由管理面设置推送，数据面的 TLS 能力在启动时固定。
            const int profile = securityProfile();
            const bool tls_link = hio_get_ssl(c->io) != NULL;
            if (profile >= 2 && !tls_link) {
                logf_e_("[relay] device auth rejected: %s (profile %d requires TLS)",
                        c->devid, profile);
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "tls required");
                hio_close(c->io);
                return;
            }
            if (profile >= 3 && !dataPlaneMtls()) {
                logf_e_("[relay] device auth rejected: %s (profile 3 requires --tls-ca)", c->devid);
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED,
                        "client certificate required");
                hio_close(c->io);
                return;
            }
            if (profile >= 1 && !ondemand) {
                // 普通设备必须用一键安装签发的 dtk + 现场指纹签到
                if (auth_type != rtnp::AUTH_DTK || dtk.empty() || fp_json.empty()) {
                    logf_e_("[relay] device auth rejected: %s (device token required)",
                            c->devid);
                    sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "device token required");
                    hio_close(c->io);
                    return;
                }
            }
            else if (ondemand && auth_type != 0 && auth_type != rtnp::AUTH_DTK) {
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::PROTOCOL_ERROR, "bad auth payload");
                hio_close(c->io);
                return;
            }
            // A 侧按需 agent 用 a:<user> 注册，证书 SAN 仍是 user（复用客户端证书）
            const char* san_expect = c->devid;
            if (ondemand) san_expect += 2;
            // 等级 3 必须出示证书；1/2 只在 relay 配了 --tls-ca 时校验
            if (!checkPeerSan(c, san_expect, "device", "devid", profile >= 3)) return;
            if (profile == 0 && !ondemand) {
                // 无认证档：不校验 dtk 与指纹，但仍让管理面挡住已停用的设备。
                if (agent_auth_hook_) {
                    std::string aerr;
                    if (!agent_auth_hook_(c->devid, std::string(), std::string(),
                                          c->remote_addr, true, aerr)) {
                        logf_e_("[relay] device rejected: %s (%s)", c->devid, aerr.c_str());
                        sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED,
                                aerr.empty() ? "device disabled" : aerr.c_str());
                        hio_close(c->io);
                        return;
                    }
                }
            }
            else if (!ondemand) {
                // 设备签到：dtk + 指纹由管理台的账号库校验；没有注入校验器说明
                // 这套 relay 没接账号库，任何设备都不放行（不再有“只信 devid”的退路）。
                if (!agent_auth_hook_) {
                    logf_e_("[relay] device auth rejected: %s (admin db not attached)", c->devid);
                    sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED,
                            "device auth unavailable");
                    hio_close(c->io);
                    return;
                }
                std::string aerr;
                if (!agent_auth_hook_(c->devid, dtk, fp_json, c->remote_addr, false, aerr)) {
                    logf_e_("[relay] device auth rejected: %s (%s)", c->devid, aerr.c_str());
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
                long long tid = acl_.tenantOf(c->devid);   // 未登记设备按默认租户
                auto lt = tenant_limit.find(tid);
                if (lt != tenant_limit.end() && lt->second.max_devices > 0) {
                    // 计数器随注册表增删维护，不再每次 AUTH 扫全表
                    auto on = tenant_online.find(tid);
                    int n = (on == tenant_online.end()) ? 0 : on->second;
                    if (n >= lt->second.max_devices) {
                        logf_w_("[relay] tenant %lld device limit reached, reject %s", (long long)tid,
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
            registryAdd(c);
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
            // 内部代理在密钥后附加管理面请求 id（老版本没有这一段，读到空串即可）
            std::string req_id;
            if (!r.err && auth_type == rtnp::AUTH_INTERNAL_PROXY && r.remaining() > 0)
                req_id = r.strBytes();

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
                c->rid = req_id;
                if (!c->rid.empty()) logf_d_("[relay] proxy auth rid=%s fd=%d", c->rid.c_str(), hio_fd(c->io));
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
                logf_e_("[relay] token auth rejected: unknown token prefix=%.12s", tok);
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

