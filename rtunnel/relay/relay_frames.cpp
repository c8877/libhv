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

#include <algorithm>
#include <vector>

namespace {

// nlohmann 的 value<bool> 遇到数字会抛 type_error；sysinfo 里的布尔位新老 agent
// 既有 true/false 也有 1/0，统一走这里。
bool asBool(const nlohmann::json& j) {
    if (j.is_boolean()) return j.get<bool>();
    if (j.is_number()) return j.get<double>() != 0;
    return false;
}

// 全量 sysinfo 里第一个有地址的网卡（跳过回环）
std::string firstNicIp(const nlohmann::json& si) {
    if (!si.contains("nics") || !si["nics"].is_array()) return std::string();
    for (auto& n : si["nics"]) {
        if (!n.is_object()) continue;
        std::string ip = n.contains("ip") && n["ip"].is_string() ? n["ip"].get<std::string>() : std::string();
        if (ip.empty() || ip == "0.0.0.0" || ip.rfind("127.", 0) == 0) continue;
        return ip;
    }
    return std::string();
}

void fillRelayDeviceMeta(RelayDeviceMeta& dm, const nlohmann::json& si) {
    auto pick = [&si, &dm](const char* key, std::string& dst) {
        if (si.contains(key) && si[key].is_string()) dst = si[key].get<std::string>();
    };
    pick("board", dm.board);
    pick("machine", dm.machine);
    pick("kernel", dm.kernel);
    pick("version", dm.version);
    std::string ip = firstNicIp(si);
    if (!ip.empty()) dm.ip = ip;
}

nlohmann::json aclJson(const GroupAclGrant& g) {
    nlohmann::json a;
    a["ports"] = g.ports;
    a["tty"] = g.tty;
    a["tty_write"] = g.tty_write;
    a["shell"] = g.shell;
    a["file"] = g.file;
    a["svc"] = g.svc;
    return a;
}

} // namespace

// ---------------------------------------------------------------- 控制面：设备列表

// 该连接能看见的设备（在线 agent）。管理台内部代理看全部，接入客户端按权限组。
// 先按规则里的设备模式批量命中，避免「每台设备 × 每条规则」的两层遍历。
std::vector<std::string> RelayServer::visibleDevids(RelayConn* c) {
    std::vector<std::string> out;
    auto add = [&out](const char* d) {
        for (auto& x : out)
            if (x == d) return;
        out.push_back(d);
    };

    if (c->admin_proxy) {
        for (RelayConn* a = agents; a; a = a->reg_next) add(a->devid);
        std::sort(out.begin(), out.end());
        return out;
    }

    std::vector<const GroupAclRule*> rules = acl_.rulesFor(c->user, c->token_id);
    std::set<long long> tenants;
    for (auto* r : rules) tenants.insert(r->tenant_id);
    auto tenantOk = [&](const char* devid) { return tenants.count(acl_.tenantOf(devid)) > 0; };

    for (auto* r : rules) {
        if (r->devid.empty()) continue;
        if (r->devid == "*") {
            for (RelayConn* a = agents; a; a = a->reg_next)
                if (tenantOk(a->devid)) add(a->devid);
        } else if (r->devid.back() == '*') {
            std::string prefix = r->devid.substr(0, r->devid.size() - 1);
            for (RelayConn* a = agents; a; a = a->reg_next)
                if (strncmp(a->devid, prefix.c_str(), prefix.size()) == 0 && tenantOk(a->devid)) add(a->devid);
        } else {
            RelayConn* a = findAgent(r->devid.c_str());
            if (a && tenantOk(a->devid)) add(a->devid);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {

// sysinfo 里的数字字段类型在不同 agent 版本间不统一（long/int），统一按 double 取再转。
long long numOf(const nlohmann::json& j, const char* key) {
    if (!j.contains(key)) return 0;
    const auto& v = j[key];
    if (v.is_number()) return (long long)v.get<double>();
    return 0;
}

std::string strOf(const nlohmann::json& j, const char* key) {
    if (!j.contains(key) || !j[key].is_string()) return std::string();
    return j[key].get<std::string>();
}

bool flagOf(const std::unordered_map<std::string, int>& m, const std::string& devid) {
    auto it = m.find(devid);
    return it != m.end() && it->second != 0;
}

} // namespace

std::string RelayServer::deviceListJson(RelayConn* c, const std::string& query, int offset, int limit) {
    using nlohmann::json;
    if (limit <= 0) limit = 40;
    // 单帧上限 32KB：每台设备带 caps/acl 约 400-600 字节，一页 40 台留足余量。
    if (limit > 40) limit = 40;
    if (offset < 0) offset = 0;

    std::string q = query;
    std::transform(q.begin(), q.end(), q.begin(), [](unsigned char ch) { return (char)tolower(ch); });
    auto contains = [&q](const std::string& s) {
        if (q.empty()) return true;
        std::string low = s;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return (char)tolower(ch); });
        return low.find(q) != std::string::npos;
    };

    std::vector<std::string> all = visibleDevids(c);
    json items = json::array();
    int matched = 0;
    for (const auto& d : all) {
        bool hit = contains(d);
        if (!hit) {
            auto mi = device_meta.find(d);
            if (mi != device_meta.end()) {
                const RelayDeviceMeta& m = mi->second;
                hit = contains(m.ip) || contains(m.board) || contains(m.machine) || contains(m.kernel) ||
                      contains(m.version);
            }
        }
        if (!hit) continue;
        if (matched++ < offset) continue;
        if ((int)items.size() >= limit) continue;

        RelayConn* a = findAgent(d.c_str());
        auto mi = device_meta.find(d);
        json it;
        it["devid"] = d;
        it["online"] = a != NULL;
        it["ip"] = mi != device_meta.end() && !mi->second.ip.empty()
                       ? mi->second.ip
                       : (a && a->remote_addr[0] ? std::string(a->remote_addr) : std::string());
        if (mi != device_meta.end()) {
            it["board"] = mi->second.board;
            it["machine"] = mi->second.machine;
            it["kernel"] = mi->second.kernel;
            it["version"] = mi->second.version;
        }
        auto ai = caps_arch.find(d);
        if (ai != caps_arch.end()) it["arch"] = ai->second;
        if (a) {
            uint64_t now = hloop_now_ms(loop);
            it["connected_sec"] = a->connected_at_ms && now > a->connected_at_ms
                                      ? (now - a->connected_at_ms) / 1000
                                      : 0;
        }

        json si;
        auto sit = sysinfo_cache.find(d);
        if (sit != sysinfo_cache.end()) si = json::parse(sit->second.json, nullptr, false);
        if (!si.is_discarded()) {
            it["uptime_sec"] = numOf(si, "uptime_sec");
            it["agent_uptime_sec"] = numOf(si, "agent_uptime_sec");
            it["cpu_cores"] = numOf(si, "cpu_cores");
            it["mem_total_kb"] = numOf(si, "mem_total_kb");
        }

        json caps;
        caps["shell"] = flagOf(caps_shell, d);
        caps["file"] = false;
        caps["ota"] = flagOf(caps_ota, d);
        caps["net"] = flagOf(caps_net, d);
        caps["proc"] = flagOf(caps_proc, d);
        caps["sysop"] = flagOf(caps_sysop, d);
        caps["exec"] = flagOf(caps_exec, d);
        caps["scan"] = flagOf(caps_scan, d);
        caps["storage_snap"] = flagOf(caps_storage_snap, d);
        caps["nmap"] = flagOf(caps_nmap, d);
        caps["ports"] = json::array();
        auto pi = caps_ports.find(d);
        if (pi != caps_ports.end())
            for (int p : pi->second) caps["ports"].push_back(p);
        auto li = caps_local_web.find(d);
        caps["local_web"] = li != caps_local_web.end() ? li->second : std::string();
        caps["tty"] = json::array();
        if (!si.is_discarded() && si.contains("caps") && si["caps"].is_object()) {
            const json& sc = si["caps"];
            caps["shell"] = sc.contains("shell") ? asBool(sc["shell"]) : caps["shell"].get<bool>();
            caps["file"] = sc.contains("fs") ? asBool(sc["fs"]) : false;
            caps["svc"] = sc.contains("svc") ? asBool(sc["svc"]) : false;
            caps["variant"] = strOf(sc, "variant");
            if (sc.contains("allow_tty") && sc["allow_tty"].is_array()) {
                for (auto& t : sc["allow_tty"])
                    if (t.is_string()) caps["tty"].push_back(t.get<std::string>());
            }
        }

        GroupAclGrant g;
        if (c->admin_proxy) {
            g.device = true;
            g.ports = "*";
            g.tty = "*";
            g.tty_write = true;
            g.shell = true;
            g.file = 2;
            g.svc = true;
        } else {
            g = acl_.grantOf(c->user, c->token_id, d.c_str());
        }
        it["caps"] = std::move(caps);
        it["acl"] = aclJson(g);
        items.push_back(std::move(it));
    }

    json out;
    out["ok"] = true;
    out["total"] = matched;
    out["offset"] = offset;
    out["limit"] = limit;
    out["items"] = std::move(items);
    out["next_offset"] = offset + (int)out["items"].size();
    std::string s = out.dump();
    // 设备名很长、caps 很多时可能顶到单帧上限：宁可少返几台，也不能让对端解帧失败。
    while (s.size() > 30000 && !out["items"].empty()) {
        out["items"].erase(out["items"].end() - 1);
        out["next_offset"] = offset + (int)out["items"].size();
        s = out.dump();
    }
    return s;
}

std::string RelayServer::deviceInfoJson(RelayConn* c, const std::string& devid) {
    using nlohmann::json;
    json out;
    out["ok"] = false;
    if (devid.empty() || devid.size() > 127) {
        out["error"] = "设备 ID 无效";
        return out.dump();
    }
    GroupAclGrant g;
    if (c->admin_proxy) {
        g.device = true;
        g.ports = "*";
        g.tty = "*";
        g.tty_write = true;
        g.shell = true;
        g.file = 2;
        g.svc = true;
    } else {
        g = acl_.grantOf(c->user, c->token_id, devid.c_str());
    }
    if (!g.device) {
        out["error"] = "没有该设备的权限";
        return out.dump();
    }
    RelayConn* a = findAgent(devid.c_str());
    out["ok"] = true;
    out["online"] = a != NULL;
    if (a) {
        uint64_t now = hloop_now_ms(loop);
        out["connected_sec"] = a->connected_at_ms && now > a->connected_at_ms ? (now - a->connected_at_ms) / 1000 : 0;
        out["remote_addr"] = a->remote_addr;
    }
    auto mi = device_meta.find(devid);
    if (mi != device_meta.end()) {
        out["ip"] = mi->second.ip;
        out["board"] = mi->second.board;
        out["machine"] = mi->second.machine;
        out["kernel"] = mi->second.kernel;
        out["version"] = mi->second.version;
    }
    auto ai = caps_arch.find(devid);
    if (ai != caps_arch.end()) out["arch"] = ai->second;

    json caps;
    caps["shell"] = flagOf(caps_shell, devid);
    caps["ota"] = flagOf(caps_ota, devid);
    caps["net"] = flagOf(caps_net, devid);
    caps["proc"] = flagOf(caps_proc, devid);
    caps["sysop"] = flagOf(caps_sysop, devid);
    caps["exec"] = flagOf(caps_exec, devid);
    caps["scan"] = flagOf(caps_scan, devid);
    caps["storage_snap"] = flagOf(caps_storage_snap, devid);
    caps["nmap"] = flagOf(caps_nmap, devid);
    auto pi = caps_ports.find(devid);
    caps["ports"] = json::array();
    if (pi != caps_ports.end())
        for (int p : pi->second) caps["ports"].push_back(p);
    auto li = caps_local_web.find(devid);
    caps["local_web"] = li != caps_local_web.end() ? li->second : std::string();
    caps["tty"] = json::array();

    json si;
    auto sit = sysinfo_cache.find(devid);
    if (sit != sysinfo_cache.end()) si = json::parse(sit->second.json, nullptr, false);
    if (!si.is_discarded()) {
        out["uptime_sec"] = numOf(si, "uptime_sec");
        out["agent_uptime_sec"] = numOf(si, "agent_uptime_sec");
        out["cpu_cores"] = numOf(si, "cpu_cores");
        out["mem_total_kb"] = numOf(si, "mem_total_kb");
        out["cpu_model"] = strOf(si, "cpu_model");
        if (!out.contains("version")) out["version"] = strOf(si, "version");
        if (!out.contains("kernel")) out["kernel"] = strOf(si, "kernel");
        if (!out.contains("machine")) out["machine"] = strOf(si, "machine");
        if (!out.contains("board")) out["board"] = strOf(si, "board");
        caps["file"] = false;
        caps["fs_rw"] = false;
        caps["svc"] = false;
        caps["svc_rw"] = false;
        caps["reboot"] = false;
        caps["poweroff"] = false;
        caps["variant"] = std::string();
        if (si.contains("caps") && si["caps"].is_object()) {
            const json& sc = si["caps"];
            if (sc.contains("shell")) caps["shell"] = asBool(sc["shell"]);
            if (sc.contains("fs")) caps["file"] = asBool(sc["fs"]);
            if (sc.contains("fs_rw")) caps["fs_rw"] = asBool(sc["fs_rw"]);
            if (sc.contains("fs_root")) caps["fs_root"] = strOf(sc, "fs_root");
            if (sc.contains("fs_max_mb")) caps["fs_max_mb"] = numOf(sc, "fs_max_mb");
            if (sc.contains("svc")) caps["svc"] = asBool(sc["svc"]);
            if (sc.contains("svc_rw")) caps["svc_rw"] = asBool(sc["svc_rw"]);
            if (sc.contains("reboot")) caps["reboot"] = asBool(sc["reboot"]);
            if (sc.contains("poweroff")) caps["poweroff"] = asBool(sc["poweroff"]);
            if (sc.contains("variant")) caps["variant"] = strOf(sc, "variant");
            if (sc.contains("exec_allow") && sc["exec_allow"].is_array()) {
                json arr = json::array();
                for (auto& x : sc["exec_allow"])
                    if (x.is_string()) arr.push_back(x.get<std::string>());
                caps["exec_allow"] = std::move(arr);
            }
            if (sc.contains("allow_tty") && sc["allow_tty"].is_array()) {
                for (auto& t : sc["allow_tty"])
                    if (t.is_string()) caps["tty"].push_back(t.get<std::string>());
            }
            if (sc.contains("ports") && sc["ports"].is_array()) {
                caps["ports"] = json::array();
                for (auto& p : sc["ports"])
                    if (p.is_number()) caps["ports"].push_back((int)p.get<double>());
            }
            if (sc.contains("local_web") && sc["local_web"].is_string()) {
                caps["local_web"] = sc["local_web"].get<std::string>();
            }
        }
    }
    out["caps"] = std::move(caps);
    out["acl"] = aclJson(g);
    return out.dump();
}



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
    case rtnp::SYSOP_INFO: {
        rtnp::Reader rr(f->payload, f->len);
        static char so[64 * 1024];
        rr.str(so, sizeof so);
        if (!rr.err) sysop_results[f->sid] = std::string(so);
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
    case rtnp::STORAGE_SNAP: {
        // agent 主动推的目录树快照（大分区扫描中每 1.2 秒一份）。
        // 分片按 (devid,key) 组装，gen 变了说明是新一轮扫描，丢掉半截重来。
        if (c->role != rtnp::ROLE_AGENT || c->devid[0] == 0) return;
        rtnp::Reader rr(f->payload, f->len);
        uint32_t gen = rr.u32();
        uint16_t part = rr.u16();
        uint16_t total = rr.u16();
        uint8_t flags = rr.u8();
        std::string key = rr.strBytes();
        std::string chunk = rr.strBytes();
        if (rr.err || total == 0 || part >= total || key.empty() || key.size() > 2048) return;
        std::string ak = std::string(c->devid) + '\n' + key;
        StorageSnapAcc& acc = storage_snap_acc[ak];
        if (acc.gen != gen || acc.total != total) {
            acc.gen = gen;
            acc.total = total;
            acc.got = 0;
            acc.data.clear();
        }
        if (part != acc.got || acc.data.size() + chunk.size() > 4 * 1024 * 1024) {
            storage_snap_acc.erase(ak);
            return;
        }
        acc.data += chunk;
        if (++acc.got < acc.total) return;
        StorageSnap snap;
        snap.devid = c->devid;
        snap.key = std::move(key);
        snap.body = std::move(acc.data);
        snap.done = (flags & 0x02) != 0;
        snap.gen = gen;
        snap.ts_ms = (uint64_t)time(NULL) * 1000;
        storage_snap_acc.erase(ak);
        storage_snap_pending.push_back(std::move(snap));
        // 管理面每 500ms 取一次；正常不会堆积。除了份数，再按总字节收一道：
        // 单份上限 4MB，64 份极端情况下是 256MB，不该让一个 agent 撑爆 relay。
        size_t pending_bytes = 0;
        for (const auto& s : storage_snap_pending) pending_bytes += s.body.size();
        while (storage_snap_pending.size() > 1 &&
               (storage_snap_pending.size() > 64 || pending_bytes > 16 * 1024 * 1024)) {
            pending_bytes -= storage_snap_pending.front().body.size();
            storage_snap_pending.erase(storage_snap_pending.begin());
        }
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
                // 重启后第一帧就带版本：用它收敛可能丢 ACK 的安装状态
                if (ota_.resolveInstalled(c->devid, agent_versions[c->devid])) {
                    logf_("[relay] ota resolved by version %s: %s", c->devid, agent_versions[c->devid].c_str());
                }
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
                    if (part.contains("helper_ok")) base["helper_ok"] = part["helper_ok"];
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
            if (!sj.is_discarded()) fillRelayDeviceMeta(device_meta[c->devid], sj);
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
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("sysop")) {
                caps_sysop[c->devid] = sj["caps"]["sysop"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("exec")) {
                caps_exec[c->devid] = sj["caps"]["exec"].get<bool>() ? 1 : 0;
            }
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("scan")) {
                caps_scan[c->devid] = sj["caps"]["scan"].get<bool>() ? 1 : 0;
            }
            // 大分区目录统计：支持后台扫描 + STORAGE_SNAP 推送。没有这一位的旧 agent
            // 走「一次请求一棵树」的旧路径，管理面按这个位切换。
            if (!sj.is_discarded() && sj.contains("caps") && sj["caps"].contains("storage_snap")) {
                caps_storage_snap[c->devid] = sj["caps"]["storage_snap"].get<bool>() ? 1 : 0;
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
    case rtnp::DEVICE_LIST_REQ:
    case rtnp::DEVICE_INFO_REQ: {
        uint8_t reply_type = f->type == rtnp::DEVICE_LIST_REQ ? rtnp::DEVICE_LIST : rtnp::DEVICE_INFO;
        if (!c->authed || c->role != rtnp::ROLE_CLIENT) {
            sendErr(c->io, rtnp::ERROR, f->sid, rtnp::UNAUTHORIZED, "not authed");
            return;
        }
        // 与 OPEN 共用令牌限速；超限回业务错误而不是 ERROR，客户端会把它显示成页面提示。
        uint32_t retry = 0;
        if (!tokenRateAllow(c, &retry)) {
            nlohmann::json err;
            err["ok"] = false;
            err["error"] = "请求过于频繁，请稍后再试";
            err["retry_after_ms"] = retry;
            rtnp::Writer w;
            w.str(err.dump().c_str());
            rtnp::send(c->io, reply_type, f->sid, w.data, (uint16_t)w.len);
            return;
        }
        rtnp::Reader rr(f->payload, f->len);
        std::string body = rr.strBytes();
        std::string out;
        if (f->type == rtnp::DEVICE_LIST_REQ) {
            std::string query;
            int offset = 0, limit = 40;
            auto q = nlohmann::json::parse(body, nullptr, false);
            if (!q.is_discarded() && q.is_object()) {
                if (q.contains("q") && q["q"].is_string()) query = q["q"].get<std::string>();
                if (q.contains("offset") && q["offset"].is_number_integer()) offset = q["offset"].get<int>();
                if (q.contains("limit") && q["limit"].is_number_integer()) limit = q["limit"].get<int>();
            }
            if (query.size() > 128) query.resize(128);
            out = deviceListJson(c, query, offset, limit);
        } else {
            if (body.size() > 127) body.resize(127);
            out = deviceInfoJson(c, body);
        }
        rtnp::Writer w;
        w.str(out.c_str());
        if (w.err || w.len > rtnp::MAX_PAYLOAD) {
            nlohmann::json err;
            err["ok"] = false;
            err["error"] = "结果过大";
            rtnp::Writer ew;
            ew.str(err.dump().c_str());
            rtnp::send(c->io, reply_type, f->sid, ew.data, (uint16_t)ew.len);
            return;
        }
        rtnp::send(c->io, reply_type, f->sid, w.data, (uint16_t)w.len);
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
    handleAgentStream(c, f);
}
