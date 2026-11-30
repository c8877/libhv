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
#include <string.h>
#include <signal.h>

// ---------------------------------------------------------------- 读循环

void RelayServer::handleFrame(RelayConn* c, rtnp::Frame* f) {
    logf_d_("[relay] frame role=%d type=0x%02x sid=%u len=%u", c->role, f->type, f->sid, f->len);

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
            logf_w_("[relay] HELLO proto=%d newer than relay %d, unknown frames will be rejected",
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
        logf_d_("[relay] HELLO role=%d fd=%d", role, hio_fd(c->io));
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
        relay_list_.ack(c->devid, std::string(buf), hloop_now_ms(loop));
        logf_d_("[relay] relay list ack from %s: %s", c->devid, buf);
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
    case rtnp::AUTH:
        handleAuthFrame(c, f);
        return;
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
        case rtnp::OPEN:
            handleClientOpen(c, f);
            return;
        case rtnp::DATA:
        case rtnp::WINDOW:
        case rtnp::CLOSE:
        case rtnp::RESET:
        case rtnp::RESIZE:
            handleClientStream(c, f);
            return;
        default:
            sendErr(c->io, rtnp::ERROR, 0, rtnp::PROTOCOL_ERROR, "unexpected type");
            return;
        }
    }

    // 来自 agent 的会话级帧（含 A 的 client 作为 agent 端点：按 c_sid 路由）
    // 来自 agent 的会话级帧（含 A 的 client 作为 agent 端点：按 c_sid 路由）
    handleAgentStream(c, f);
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
        if (c->devid[0]) ota_.failDevice(c->devid, "device disconnected");
        registryRemove(c);
        usageOnAgentClose(c);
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

// ---------------------------------------------------------------- 帧处理（按用途拆分）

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
            if (!ondemand) {
                // 普通设备必须用一键安装签发的 dtk + 现场指纹签到
                if (auth_type != rtnp::AUTH_DTK || dtk.empty() || fp_json.empty()) {
                    logf_e_("[relay] device auth rejected: %s (device token required)",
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
                logf_e_("[relay] device auth rejected: %s (admin db not attached)", c->devid);
                sendErr(c->io, rtnp::AUTH_FAIL, 0, rtnp::UNAUTHORIZED, "device auth unavailable");
                hio_close(c->io);
                return;
            }
            if (!ondemand) {
                std::string aerr;
                if (!agent_auth_hook_(c->devid, dtk, fp_json, c->remote_addr, aerr)) {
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
                    int n = 0;
                    for (RelayConn* o = agents; o; o = o->reg_next) {
                        if (!o->authed || strncmp(o->devid, "a:", 2) == 0) continue;
                        long long ot = acl_.tenantOf(o->devid);
                        if (ot == tid) ++n;
                    }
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

// 客户端开流：找到目标 agent 建流并转发 OPEN，内含 shell/tty/文件/服务的建流参数。
void RelayServer::handleClientOpen(RelayConn* c, rtnp::Frame* f) {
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
