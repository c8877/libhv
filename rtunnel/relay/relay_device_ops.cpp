// 管理面写操作：OTA 安装、能力查询、进程/执行/网络等查询入口与结果取回。
//
// 这些函数都在 relay 线程内跑，走 RelayServer 的连接表与 sid 表；拆出 relay_server.cpp
// 后，帧分发（handleFrame）只保留协议本身。
#include "relay_server.hpp"

#include "common/logging.hpp"
#include "common/gzip_util.hpp"
#include "cpputil/json.hpp"

#include <string>
#include <vector>

// ---------------------------------------------------------------- OTA（安装阶段）
// 文件传输复用 FILE_BEGIN/DATA/END；这里只让 agent 校验 file_dir 里的文件并安装。

bool RelayServer::startOtaApply(const char* devid, const char* path, const std::string& version,
                                uint64_t size, const std::string& sha, std::string& err, uint32_t& tid) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    if (!ota_.begin(devid, version, tid, err)) return false;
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
    return ota_.progress(tid);
}

bool RelayServer::cancelOtaApply(uint32_t tid) {
    std::string devid = ota_.cancel(tid);
    if (devid.empty()) return false;
    RelayConn* a = findAgent(devid.c_str());
    if (a && a->io) rtnp::send(a->io, rtnp::OTA_CANCEL, tid, NULL, 0);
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

int RelayServer::agentProcCap(const char* devid) {
    auto it = caps_proc.find(devid);
    return it == caps_proc.end() ? -1 : it->second;
}

int RelayServer::agentSysopCap(const char* devid) {
    auto it = caps_sysop.find(devid);
    return it == caps_sysop.end() ? -1 : it->second;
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

// 插件租约（连接级）：管理面按「这台设备当前有哪些插件被页面订阅」周期续期，
// agent 在租约期内不把这些插件空闲卸载。空 ids + ttl_ms=0 表示释放。
// 不做节流：调用方（plugin-rpc）自己按订阅变化与到期时间控制发送频率。
void RelayServer::leasePlugins(const char* devid, const std::vector<std::string>& ids,
                               uint32_t ttl_ms) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return;
    nlohmann::json j;
    j["plugins"] = ids;
    j["ttl_ms"] = ttl_ms;
    std::string s = j.dump();
    rtnp::Writer w;
    w.str(s.c_str());
    rtnp::send(a->io, rtnp::PLUGIN_LEASE, 0, w.data, (uint16_t)w.len);
}

std::string RelayServer::takeProcResult(uint32_t rid) {
    auto it = proc_results.find(rid);
    if (it == proc_results.end()) return std::string();
    std::string s = it->second;
    proc_results.erase(it);
    return s;
}

bool RelayServer::startSysopQuery(const char* devid, const std::string& json, uint32_t& rid,
                                  std::string& err, bool* permanent) {
    if (permanent) *permanent = false;
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    // 单帧 payload 32KB（字符串前面还有 2 字节长度）。长提示词（AI 经设备插件调编程 CLI）
    // 会超过它：首字节 0x01 标记后面是 gzip，agent 收到后先解压再按 JSON 解析。
    // JSON 一定以 '{' 开头，不会和标记撞上。
    std::string payload = json;
    if (payload.size() + 2 > rtnp::MAX_PAYLOAD) {
        std::string gz;
        if (!gzipCompress(payload, gz)) {
            if (permanent) *permanent = true;
            err = "请求过大且压缩失败";
            return false;
        }
        payload.assign(1, '\x01');
        payload += gz;
    }
    if (payload.size() + 2 > rtnp::MAX_PAYLOAD) {
        if (permanent) *permanent = true;
        err = "请求过大（压缩后仍超过单帧上限）";
        return false;
    }
    rid = ++sysop_seq;
    rtnp::Writer w;
    w.strn(payload.data(), payload.size());
    if (w.err || w.len > rtnp::MAX_PAYLOAD) {
        if (permanent) *permanent = true;
        err = "请求编码失败";
        return false;
    }
    if (rtnp::send(a->io, rtnp::SYSOP_REQ, rid, w.data, (uint16_t)w.len) != 0) {
        err = "发送请求失败";
        return false;
    }
    return true;
}

std::string RelayServer::takeSysopResult(uint32_t rid) {
    auto it = sysop_results.find(rid);
    if (it == sysop_results.end()) return std::string();
    std::string s = it->second;
    sysop_results.erase(it);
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
    rtnp::Reader rr(f->payload, f->len);
    static char buf[1024];
    rr.str(buf, sizeof buf);
    ota_.ack(f->sid, rr.err ? std::string() : std::string(buf));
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
