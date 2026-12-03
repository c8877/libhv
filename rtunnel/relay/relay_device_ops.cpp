// 管理面写操作：OTA 安装、能力查询、进程/执行/网络等查询入口与结果取回。
//
// 这些函数都在 relay 线程内跑，走 RelayServer 的连接表与 sid 表；拆出 relay_server.cpp
// 后，帧分发（handleFrame）只保留协议本身。
#include "relay_server.hpp"

#include "common/logging.hpp"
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

int RelayServer::agentNmapCap(const char* devid) {
    auto it = caps_nmap.find(devid);
    return it == caps_nmap.end() ? -1 : it->second;
}

int RelayServer::agentStorageSnap(const char* devid) {
    auto it = caps_storage_snap.find(devid);
    return it == caps_storage_snap.end() ? -1 : it->second;
}

// 让 agent 确保后台扫描任务在跑。只发请求、不等结果：agent 立即回一个骨架，
// 进度和最终结果都走 STORAGE_SNAP 主动上报，页面读 relay 侧缓存。
bool RelayServer::ensureStorageJob(const char* devid, const std::string& json, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    ++storage_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::STORAGE_REQ, storage_seq, w.data, (uint16_t)w.len);
    return true;
}

void RelayServer::takeStorageSnapshots(std::vector<StorageSnap>& out) {
    out.swap(storage_snap_pending);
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

std::string RelayServer::takeProcResult(uint32_t rid) {
    auto it = proc_results.find(rid);
    if (it == proc_results.end()) return std::string();
    std::string s = it->second;
    proc_results.erase(it);
    return s;
}

bool RelayServer::startSysopQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) {
        err = "device offline";
        return false;
    }
    rid = ++sysop_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::SYSOP_REQ, rid, w.data, (uint16_t)w.len);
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
