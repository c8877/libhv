// A/C 连接列表与设备详情（在 relay 线程内取快照，JSON 序列化后回 admin 线程）
#include "admin_server.hpp"
#include "api_reply.hpp"
#include "cpputil/hasync.h"
#include "cpputil/json.hpp"
#include "common/gzip_util.hpp"

#include <atomic>
#include <sys/stat.h>
#if defined(WITH_OPENSSL)
#include "openssl/evp.h"
#endif
#include <map>
#include <set>
#include <ctype.h>

#include <algorithm>
#include <thread>
#include <unistd.h>

using nlohmann::json;

// remote_addr 是 ip:port（IPv6 带方括号），列表只显示主机部分
static std::string peerIp(const std::string& addr) {
    if (addr.empty()) return addr;
    if (addr[0] == '[') {
        size_t p = addr.find(']');
        if (p != std::string::npos) return addr.substr(1, p - 1);
    }
    size_t p = addr.rfind(':');
    if (p == std::string::npos) return addr;
    return addr.substr(0, p);
}

// 设备快照 → JSON。列表与详情共用；新增能力位只改这一个函数，
// 不再出现「详情里有、列表里没有」。
static json deviceStateJson(const DeviceState& d) {
    json j;
    j["devid"] = d.devid;
    j["online"] = true;   // 快照只包含已注册且已认证的设备
    j["ip"] = peerIp(d.remote_addr);
    j["remote_addr"] = d.remote_addr;
    j["connected_at_ms"] = d.connected_at_ms;
    j["last_seen_ms"] = d.last_seen_ms;
    j["bytes_in"] = d.bytes_in;
    j["bytes_out"] = d.bytes_out;
    j["streams"] = d.streams;
    j["version"] = d.version;
    j["boot_ms"] = d.boot_ms;
    j["caps_shell"] = d.caps_shell;
    j["caps_ota"] = d.caps_ota;
    j["caps_arch"] = d.arch;
    j["caps_ports"] = d.ports;
    j["caps_local_web"] = d.local_web;
    j["caps_net"] = d.caps_net;
    j["caps_proc"] = d.caps_proc;
    j["caps_nmap"] = d.caps_nmap;
    j["caps_nmap_version"] = d.nmap_version;
    return j;
}

void AdminServer::handleAgents(const HttpContextPtr& ctx) {
    bool all = !scopeRestricted();
    std::vector<std::string> mine = myDevids();
    // 命名/停用/离线这些只存在库里，先取出来；relay 线程里不查库
    std::string meta_json;
    db_.resDevicesMeta(meta_json);
    std::map<std::string, json> meta;
    {
        auto mj = json::parse(meta_json, nullptr, false);
        if (mj.is_array()) {
            for (auto& m : mj) meta[m.value("devid", std::string())] = m;
        }
    }
    std::vector<std::tuple<std::string, std::string>> seen;
    std::string body = callRelay([this, all, mine, &seen]() {
        json arr = json::array();
        for (const auto& d : relay_->deviceStates()) {
            if (!all && std::find(mine.begin(), mine.end(), d.devid) == mine.end()) continue;
            seen.emplace_back(d.devid, d.version);
            arr.push_back(deviceStateJson(d));
        }
        return arr.dump();
    });
    // 设备资源表跟随全量在线列表刷新；受限账号只看到部分设备，不能据此标记其它设备离线
    if (all) {
        std::vector<std::string> online;
        long long now = AdminDb::nowMs();
        for (auto& s : seen) {
            db_.resDeviceSync(std::get<0>(s), "", std::get<1>(s), 1, now);
            online.push_back(std::get<0>(s));
        }
        db_.resDevicesMarkOffline(online);
    }

    json arr = json::parse(body, nullptr, false);
    if (!arr.is_array()) arr = json::array();
    std::set<std::string> live;
    for (auto& j : arr) {
        std::string d = j.value("devid", std::string());
        live.insert(d);
        auto it = meta.find(d);
        if (it == meta.end()) {
            j["name"] = "";
            j["enabled"] = true;
            continue;
        }
        j["name"] = it->second.value("name", std::string());
        j["enabled"] = it->second.value("enabled", true);
        if (j.value("version", std::string()).empty())
            j["version"] = it->second.value("version", std::string());
        if (j.value("last_seen_ms", (long long)0) <= 0)
            j["last_seen_ms"] = it->second.value("last_seen_ms", (long long)0);
    }
    // 已知但离线的设备也列出来，否则「在线状态」这一列没有意义
    for (auto& kv : meta) {
        const std::string& d = kv.first;
        if (live.count(d)) continue;
        if (!all && std::find(mine.begin(), mine.end(), d) == mine.end()) continue;
        json j;
        j["devid"] = d;
        j["name"] = kv.second.value("name", std::string());
        j["enabled"] = kv.second.value("enabled", true);
        j["online"] = false;
        j["version"] = kv.second.value("version", std::string());
        j["last_seen_ms"] = kv.second.value("last_seen_ms", (long long)0);
        j["ip"] = "";
        j["remote_addr"] = "";
        j["connected_at_ms"] = 0;
        j["boot_ms"] = 0;
        j["streams"] = 0;
        j["bytes_in"] = 0;
        j["bytes_out"] = 0;
        j["caps_shell"] = -1;
        arr.push_back(j);
    }
    ctx->send(arr.dump());
}

// 设备命名：只改显示名（默认展示 MAC），ID 不变
void AdminServer::handleAgentRename(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
        return;
    }
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        apiBad(ctx, "bad json");
        return;
    }
    std::string name = req.value("name", std::string());
    // 去掉首尾空白；中间控制字符会让列表与日志都难看
    size_t b = name.find_first_not_of(" \t\r\n");
    size_t e = name.find_last_not_of(" \t\r\n");
    name = (b == std::string::npos) ? std::string() : name.substr(b, e - b + 1);
    for (unsigned char c : name) {
        if (c < 0x20 || c == 0x7f) {
            apiBad(ctx, "命名不能包含控制字符");
            return;
        }
    }
    if (name.size() > 64) {
        apiBad(ctx, "命名最多 64 个字符");
        return;
    }
    std::string err;
    if (!db_.resDeviceRename(devid, name, err)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, err.empty() ? "保存失败" : err);
        return;
    }
    auditEx("device.rename", "agent", devid, "ok", name.empty() ? "cleared" : "name=" + name);
    json out;
    out["ok"] = true;
    out["devid"] = devid;
    out["name"] = name;
    ctx->send(out.dump());
}

void AdminServer::handleAgentDetail(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    int found = 0;
    std::string body = callRelay([this, &devid, &found]() {
        DeviceState d;
        if (!relay_->deviceState(devid.c_str(), d)) return std::string("{}");
        found = 1;
        // 详情页（含 5s 轮询）打开期间让 agent 预热进程与服务缓存
        relay_->warmDevice(devid.c_str());
        json j = deviceStateJson(d);
        // 详情要的是每个流的明细，数量已经由快照给出
        j["streams"] = json::array();
        for (const auto& s : relay_->streamStates(devid.c_str())) {
            json st;
            st["a_user"] = s.a_user;
            st["a_sid"] = s.a_sid;
            st["c_sid"] = s.c_sid;
            st["opened"] = s.opened;
            st["opened_at_ms"] = s.opened_at_ms;
            st["a_closed"] = s.a_closed;
            st["c_closed"] = s.c_closed;
            j["streams"].push_back(st);
        }
        return j.dump();
    });
    if (!found) {
        // 离线设备仍返回元信息（命名/版本/最后活跃），详情页据此展示「离线」与历史
        std::string meta;
        if (!db_.resDeviceGet(devid, meta)) {
            ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
            ctx->send("{\"error\":\"device not found\"}");
            return;
        }
        json j = json::parse(meta, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
            ctx->send("{\"error\":\"device not found\"}");
            return;
        }
        j["online"] = false;
        j["ip"] = "";
        j["remote_addr"] = "";
        j["connected_at_ms"] = 0;
        j["boot_ms"] = 0;
        j["streams"] = json::array();
        j["bytes_in"] = 0;
        j["bytes_out"] = 0;
        j["caps_shell"] = -1;
        std::string cred;
        if (db_.deviceCredGet(devid, cred)) {
            auto cj = json::parse(cred, nullptr, false);
            if (cj.is_object()) {
                for (auto& kv : cj.items()) j[kv.key()] = kv.value();
            }
        }
        ctx->send(j.dump());
        return;
    }
    json out = json::parse(body, nullptr, false);
    if (!out.is_object()) out = json::object();
    // 指纹与签到状态只存在库里，在线/离线都要带上
    std::string cred;
    if (db_.deviceCredGet(devid, cred)) {
        auto cj = json::parse(cred, nullptr, false);
        if (cj.is_object()) {
            for (auto& kv : cj.items()) out[kv.key()] = kv.value();
        }
    }
    ctx->send(out.dump());
}

static std::atomic<uint32_t> g_cfg_sid{0};

void AdminServer::handleAgentCaps(const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    auto req = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return;
    }
    nlohmann::json out = nlohmann::json::object();
    bool has_ports = req.contains("ports");
    bool has_shell = req.contains("shell");
    bool has_dir = req.contains("file_dir");
    bool has_fs = req.contains("fs");
    bool has_fs_root = req.contains("fs_root");
    bool has_fs_rw = req.contains("fs_rw");
    bool has_fs_max = req.contains("fs_max_mb");
    bool has_svc = req.contains("svc");
    bool has_svc_rw = req.contains("svc_rw");
    bool has_ota = req.contains("ota");
    bool has_reboot = req.contains("reboot");
    bool has_poweroff = req.contains("poweroff");
    bool has_tty = req.contains("allow_tty");
    if (!has_ports && !has_shell && !has_dir && !has_fs && !has_fs_root && !has_fs_rw && !has_fs_max &&
        !has_svc && !has_svc_rw && !has_ota && !has_reboot && !has_poweroff && !has_tty) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"nothing to update\"}");
        return;
    }
    // 每个字段组独立资源：能力配置 / OTA 开关 / 串口白名单
    if ((has_ports || has_shell || has_dir || has_fs || has_fs_root || has_fs_rw || has_fs_max ||
         has_svc || has_svc_rw || has_reboot || has_poweroff) &&
        !hasPerm("device.caps.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.caps.write\"}");
        return;
    }
    if (has_ota && !hasPerm("device.ota.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.ota.write\"}");
        return;
    }
    if (has_tty && !hasPerm("device.tty.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.tty.write\"}");
        return;
    }
    if (has_ports) {
        if (!req["ports"].is_array() || req["ports"].size() > 32) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"ports must be array (max 32)\"}");
            return;
        }
        nlohmann::json arr = nlohmann::json::array();
        std::set<int> seen;
        for (auto& v : req["ports"]) {
            if (!v.is_number_integer()) {
                ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
                ctx->send("{\"error\":\"bad port\"}");
                return;
            }
            int p = v.get<int>();
            if (p <= 0 || p > 65535) {
                ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
                ctx->send("{\"error\":\"port out of range\"}");
                return;
            }
            if (seen.insert(p).second) arr.push_back(p);
        }
        out["ports"] = arr;
    }
    if (has_dir) {
        if (!req["file_dir"].is_string()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"file_dir must be string\"}");
            return;
        }
        std::string v = req["file_dir"].get<std::string>();
        if (v.empty() || v[0] != '/' || v.find("..") != std::string::npos || v.size() > 200) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad file_dir\"}");
            return;
        }
        out["file_dir"] = v;
    }
    if (has_fs) {
        if (!req["fs"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs must be bool\"}");
            return;
        }
        out["fs"] = req["fs"].get<bool>();
    }
    if (has_fs_root) {
        if (!req["fs_root"].is_string()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs_root must be string\"}");
            return;
        }
        std::string v = req["fs_root"].get<std::string>();
        if (v.empty() || v[0] != '/' || v.find("..") != std::string::npos || v.size() > 512) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad fs_root\"}");
            return;
        }
        out["fs_root"] = v;
    }
    if (has_fs_rw) {
        if (!req["fs_rw"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs_rw must be bool\"}");
            return;
        }
        out["fs_rw"] = req["fs_rw"].get<bool>();
    }
    if (has_fs_max) {
        if (!req["fs_max_mb"].is_number_integer()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs_max_mb must be integer\"}");
            return;
        }
        int v = req["fs_max_mb"].get<int>();
        if (v <= 0 || v > 10240) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs_max_mb must be 1..10240\"}");
            return;
        }
        out["fs_max_mb"] = v;
    }
    if (has_svc) {
        if (!req["svc"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"svc must be bool\"}");
            return;
        }
        out["svc"] = req["svc"].get<bool>();
    }
    if (has_svc_rw) {
        if (!req["svc_rw"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"svc_rw must be bool\"}");
            return;
        }
        out["svc_rw"] = req["svc_rw"].get<bool>();
    }
    if (has_ota) {
        if (!req["ota"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"ota must be bool\"}");
            return;
        }
        out["ota"] = req["ota"].get<bool>();
    }
    if (has_reboot) {
        if (!req["reboot"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"reboot must be bool\"}");
            return;
        }
        out["reboot"] = req["reboot"].get<bool>();
    }
    if (has_poweroff) {
        if (!req["poweroff"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"poweroff must be bool\"}");
            return;
        }
        out["poweroff"] = req["poweroff"].get<bool>();
    }
    if (has_tty) {
        if (!req["allow_tty"].is_array() || req["allow_tty"].size() > 16) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"allow_tty must be array (max 16)\"}");
            return;
        }
        nlohmann::json arr = nlohmann::json::array();
        size_t total = 0;
        for (auto& v : req["allow_tty"]) {
            if (!v.is_string()) {
                ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
                ctx->send("{\"error\":\"bad tty path\"}");
                return;
            }
            std::string p = v.get<std::string>();
            if (p.empty() || p[0] != '/' || p.size() > 200 || p.find("..") != std::string::npos) {
                ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
                ctx->send("{\"error\":\"bad tty path\"}");
                return;
            }
            total += p.size() + 1;
            arr.push_back(p);
        }
        if (total > 500) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"allow_tty too long\"}");
            return;
        }
        out["allow_tty"] = arr;
    }
    if (has_shell) {
        if (!req["shell"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"shell must be bool\"}");
            return;
        }
        out["shell"] = req["shell"].get<bool>();
    }
    uint32_t sid = ++g_cfg_sid;
    std::string body = out.dump();
    std::string sent = callRelay([this, &devid, sid, &body]() { return relay_->sendConfig(devid.c_str(), sid, body) ? std::string("1") : std::string("0"); });
    if (sent != "1") {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device offline\"}");
        return;
    }
    std::string ack;
    int waits = settingInt("proxy.config_wait_ms", 2000) / 50;
    for (int i = 0; i < waits && ack.empty(); ++i) {
        usleep(50000);
        ack = callRelay([this, &devid, sid]() { return relay_->configAck(devid.c_str(), sid, nullptr); });
    }
    if (ack.empty()) {
        ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
        ctx->send("{\"error\":\"device did not respond\"}");
        return;
    }
    auto a = nlohmann::json::parse(ack, nullptr, false);
    if (a.is_discarded() || !a.value("ok", false)) {
        ctx->response->status_code = HTTP_STATUS_BAD_GATEWAY;
        ctx->send("{\"error\":\"" + a.value("error", std::string("agent rejected")) + "\"}");
        return;
    }
    audit(actor.username, "agent.caps", devid + " " + body);
    ctx->send(ack);
}

int AdminServer::handleAgentSysinfo(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    bool inc = ctx->param("mode") == "inc";
    std::string cached;
    uint64_t cache_ts = 0;
    cached = callRelay([this, &devid, &cache_ts]() { return relay_->sysinfoOf(devid.c_str(), &cache_ts); });
    if (cached.empty()) inc = false;
    bool online = callRelay([this, &devid]() {
                      return relay_->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        // 设备离线：直接回缓存，不为一个不可能到达的请求等待
        if (cached.empty()) {
            ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
            ctx->send("{\"error\":\"device offline or no response\"}");
            return HTTP_STATUS_NOT_FOUND;
        }
        ctx->send("{\"ts\":" + std::to_string(cache_ts) + ",\"mode\":\"full\",\"cached\":true,\"sysinfo\":" + cached + "}");
        return HTTP_STATUS_OK;
    }

    uint64_t start_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    bool sent = callRelay([this, &devid, inc]() {
                    return relay_->sendSysinfoReq(devid.c_str(), inc ? 1 : 0) ? std::string("1") : std::string("0");
                }) == "1";
    if (!sent) {
        if (cached.empty()) {
            ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
            ctx->send("{\"error\":\"device offline or no response\"}");
            return HTTP_STATUS_NOT_FOUND;
        }
        ctx->send("{\"ts\":" + std::to_string(cache_ts) + ",\"mode\":\"full\",\"cached\":true,\"sysinfo\":" + cached + "}");
        return HTTP_STATUS_OK;
    }

    // 等 agent 回帧最多 sysinfo_wait_ms。管理台只有一个 HTTP 线程，这里不能阻塞，
    // 否则一个慢设备会卡住整个管理台；放到线程池等，回帧后直接写响应。
    int wait_ms = settingInt("proxy.sysinfo_wait_ms", 2000);
    if (wait_ms < 0) wait_ms = 0;
    hv::async([this, ctx, devid, inc, cached, cache_ts, start_ms, wait_ms]() {
        std::string js;
        uint64_t ts = 0;
        int waits = wait_ms / 50;
        for (int i = 0; i < waits; ++i) {
            usleep(50000);
            js = callRelay([this, &devid, &ts]() { return relay_->sysinfoOf(devid.c_str(), &ts); });
            if (!js.empty() && ts >= start_ms) break;
            js.clear();
        }
        bool stale = false;
        if (js.empty()) {
            js = cached;
            ts = cache_ts;
            stale = !js.empty();
        }
        if (js.empty()) {
            ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
            ctx->send("{\"error\":\"device offline or no response\"}");
            return;
        }
        bool last_full = true;
        uint64_t last_ts = 0;
        std::string last = callRelay([this, &devid, &last_full, &last_ts]() { return relay_->sysinfoLastOf(devid.c_str(), &last_full, &last_ts); });
        if (inc && !stale && !last.empty() && !last_full) {
            ctx->send("{\"ts\":" + std::to_string(last_ts) + ",\"mode\":\"inc\",\"sysinfo\":" + last + "}");
            return;
        }
        ctx->send("{\"ts\":" + std::to_string(ts) + ",\"mode\":\"full\"" + (stale ? ",\"cached\":true" : "") +
                  ",\"sysinfo\":" + js + "}");
    });
    return HTTP_STATUS_NEXT;
}

int AdminServer::handleAgentNet(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    std::string scope = ctx->param("scope");
    if (scope.empty()) scope = "tcp";
    if (scope != "tcp" && scope != "udp" && scope != "unix" && scope != "ipc" && scope != "all") {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad scope\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    bool with_proc = ctx->param("proc") != "0";
    bool refresh = ctx->param("refresh") == "1";
    int page = atoi(ctx->param("page").c_str());
    if (page <= 0) page = 1;
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page_size <= 0) page_size = 10;
    if (page_size > 50) page_size = 50;
    std::string q = ctx->param("q");
    bool listen_only = ctx->param("listen") == "1";
    std::string utype = ctx->param("utype");
    if (utype.empty()) utype = "all";
    std::string ipc_kind = ctx->param("ipc_kind");
    if (ipc_kind != "msg" && ipc_kind != "sem" && ipc_kind != "posix") ipc_kind = "shm";
    std::string sort = ctx->param("sort");
    if (sort.size() > 32) sort.clear();
    int dir = atoi(ctx->param("dir").c_str());
    dir = dir > 0 ? 1 : (dir < 0 ? -1 : 0);
    std::string key = devid + "|" + scope + "|" + (with_proc ? "1" : "0") + "|" + std::to_string(page) +
                      "|" + std::to_string(page_size) + "|" + q + "|" + (listen_only ? "1" : "0") + "|" +
                      utype + "|" + ipc_kind + "|" + sort + "|" + std::to_string(dir);

    if (!refresh) {
        std::string cj;
        uint64_t cts = 0;
        bool hit = callRelay([this, &key, &cj, &cts]() {
                       return relay_->netCacheGet(key, 3000, cj, cts) ? std::string("1") : std::string("0");
                   }) == "1";
        if (hit) {
            json j = json::parse(cj, nullptr, false);
            if (!j.is_discarded()) {
                j["cached"] = true;
                j["cache_age_ms"] = (uint64_t)time(NULL) * 1000 - cts;
                ctx->send(j.dump());
            } else {
                ctx->send(cj);
            }
            return HTTP_STATUS_OK;
        }
    }

    bool online = callRelay([this, &devid]() {
                      return relay_->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        // 离线时给最后一次快照，不限制时长，前端会标出数据时间
        std::string cj;
        uint64_t cts = 0;
        bool hit = callRelay([this, &key, &cj, &cts]() {
                       return relay_->netCacheGet(key, ~0ULL, cj, cts) ? std::string("1") : std::string("0");
                   }) == "1";
        if (hit) {
            json j = json::parse(cj, nullptr, false);
            if (!j.is_discarded()) {
                j["cached"] = true;
                j["offline"] = true;
            }
            ctx->send(j.is_discarded() ? cj : j.dump());
            return HTTP_STATUS_OK;
        }
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device offline or no response\"}");
        return HTTP_STATUS_NOT_FOUND;
    }

    int cap = -1;
    callRelay([this, &devid, &cap]() {
        cap = relay_->agentNetCap(devid.c_str());
        return std::string("1");
    });
    if (cap != 1) {
        ctx->response->status_code = HTTP_STATUS_NOT_IMPLEMENTED;
        ctx->send("{\"error\":\"agent does not support net snapshot\",\"caps_net\":" +
                  std::to_string(cap) + "}");
        return HTTP_STATUS_NOT_IMPLEMENTED;
    }

    json req;
    req["scope"] = scope;
    req["proc"] = with_proc;
    req["page"] = page;
    req["page_size"] = page_size;
    req["q"] = q;
    req["listen"] = listen_only;
    req["utype"] = utype;
    req["ipc_kind"] = ipc_kind;
    req["sort"] = sort;
    req["dir"] = dir;
    req["refresh"] = refresh;
    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelay([this, &devid, &payload, &rid, &err]() {
                    return relay_->startNetQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                   : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }

    int wait_ms = settingInt("proxy.net_wait_ms", 3000);
    if (wait_ms < 0) wait_ms = 0;
    hv::async([this, ctx, key, rid, wait_ms]() {
        std::string js;
        int waits = wait_ms / 50;
        for (int i = 0; i < waits; ++i) {
            usleep(50000);
            js = callRelay([this, rid]() { return relay_->takeNetResult(rid); });
            if (!js.empty()) break;
        }
        if (js.empty()) {
            std::string cj;
            uint64_t cts = 0;
            bool hit = callRelay([this, &key, &cj, &cts]() {
                           return relay_->netCacheGet(key, ~0ULL, cj, cts) ? std::string("1") : std::string("0");
                       }) == "1";
            if (hit) {
                json j = json::parse(cj, nullptr, false);
                if (!j.is_discarded()) {
                    j["cached"] = true;
                    j["stale"] = true;
                }
                ctx->send(j.is_discarded() ? cj : j.dump());
                return;
            }
            ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
            ctx->send("{\"error\":\"timeout\"}");
            return;
        }
        callRelay([this, &key, &js]() {
            relay_->netCachePut(key, js);
            return std::string("1");
        });
        json j = json::parse(js, nullptr, false);
        if (!j.is_discarded()) j["cached"] = false;
        ctx->send(j.is_discarded() ? js : j.dump());
    });
    return HTTP_STATUS_NEXT;
}

// 经设备扫它所在子网：设备在子网里，扫描只能由它做；管理台只负责转发与标注。
// 返回的设备列表里 known=true 表示这条主机已经在「部署 → 主机」里登记过。
int AdminServer::handleAgentScan(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_OK;
    }
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) req = json::object();
    std::string cidr = req.value("cidr", std::string());
    int port = req.value("port", 22);
    int timeout_ms = req.value("timeout_ms", 600);
    std::string engine = req.value("engine", std::string("auto"));
    if (engine != "nmap" && engine != "tcp") engine = "auto";
    if (port < 1 || port > 65535) port = 22;
    if (timeout_ms < 100) timeout_ms = 100;
    if (timeout_ms > 2000) timeout_ms = 2000;

    bool online = callRelay([this, &devid]() {
                      return relay_->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device offline\"}");
        return HTTP_STATUS_OK;
    }
    int cap = -1;
    callRelay([this, &devid, &cap]() {
        cap = relay_->agentScanCap(devid.c_str());
        return std::string("1");
    });
    if (cap == 0) {
        ctx->response->status_code = HTTP_STATUS_NOT_IMPLEMENTED;
        ctx->send("{\"error\":\"agent 版本不支持局域网扫描，请先升级 agent\"}");
        return HTTP_STATUS_OK;
    }

    json q;
    q["cidr"] = cidr;
    q["port"] = port;
    q["timeout_ms"] = timeout_ms;
    q["engine"] = engine;
    std::string payload = q.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelay([this, &devid, &payload, &rid, &err]() {
                    return relay_->startScanQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                    : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_OK;
    }

    // /24 单端口在板子上通常几秒，给 20s 上限；扫描本身在 agent 的查询线程里跑
    hv::async([this, ctx, rid, devid, port, cidr]() {
        std::string js;
        for (int i = 0; i < 400; ++i) {
            usleep(50000);
            js = callRelay([this, rid]() { return relay_->takeScanResult(rid); });
            if (!js.empty()) break;
        }
        if (js.empty()) {
            ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
            ctx->send("{\"error\":\"扫描超时\",\"hint\":\"换小一点的网段，或稍后重试\"}");
            return;
        }
        json j = json::parse(js, nullptr, false);
        if (j.is_discarded()) {
            ctx->response->status_code = HTTP_STATUS_BAD_GATEWAY;
            ctx->send("{\"error\":\"bad scan result\"}");
            return;
        }
        if (!j.value("ok", false)) {
            // agent 报的是请求本身不合法（网段/权限），原样带回让页面提示
            j["via_devid"] = devid;
            ctx->send(j.dump());
            return;
        }
        // 已登记过的主机标出来，并带上 host_id，页面可直接跳到部署表单
        std::map<std::string, long long> known;
        std::string hosts_raw;
        if (db_.deployHostList(hosts_raw)) {
            auto hj = json::parse(hosts_raw, nullptr, false);
            if (hj.is_object() && hj.contains("items")) {
                for (auto& h : hj["items"]) {
                    known[h.value("host", std::string()) + ":" +
                          std::to_string(h.value("port", 22))] = h.value("id", (long long)0);
                }
            }
        }
        if (j.contains("items") && j["items"].is_array()) {
            for (auto& it : j["items"]) {
                std::string key = it.value("host", std::string()) + ":" +
                                  std::to_string(it.value("port", port));
                auto f = known.find(key);
                it["known"] = (f != known.end());
                if (f != known.end()) it["host_id"] = f->second;
            }
        }
        j["via_devid"] = devid;
        if (!cidr.empty()) j["requested_cidr"] = cidr;
        auditEx("deploy.scan", "agent", devid, "ok",
                "via=" + devid + " found=" + std::to_string(j["items"].size()));
        ctx->send(j.dump());
    });
    return HTTP_STATUS_NEXT;
}

// 场景化 nmap：参数由设备端做完整校验与拼装，管理端只转发。
// 扫描可能跑几分钟，handler 异步等待，不占用 HTTP 工作线程做阻塞读。
int AdminServer::handleAgentNmap(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    std::string target = req.value("target", std::string());
    if (target.empty()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"先填要扫描的网段，例如 192.168.1.0/24\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    std::string profile = req.value("profile", std::string("ports"));
    int def = 300;
    if (profile == "discover") def = 60;
    else if (profile == "ports") def = 180;
    else if (profile == "service") def = 240;
    else if (profile == "os") def = 180;
    int timeout_s = req.value("timeout_s", 0);
    if (timeout_s <= 0) timeout_s = def;
    if (timeout_s > 300) timeout_s = 300;
    req["timeout_s"] = timeout_s;

    bool online = callRelay([this, &devid]() {
                      return relay_->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device offline\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    int cap = -1;
    callRelay([this, &devid, &cap]() {
        cap = relay_->agentNmapCap(devid.c_str());
        return std::string("1");
    });
    if (cap == 0) {
        ctx->response->status_code = HTTP_STATUS_NOT_IMPLEMENTED;
        ctx->send("{\"error\":\"设备上没有可用的 nmap，先装 nmap 再用这个面板\",\"caps_nmap\":0}");
        return HTTP_STATUS_NOT_IMPLEMENTED;
    }

    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelay([this, &devid, &payload, &rid, &err]() {
                    return relay_->startNmapQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                     : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }

    hv::async([this, ctx, rid, devid, profile, timeout_s]() {
        std::string js;
        int loops = (timeout_s + 10) * 4;   // 250ms 一次
        for (int i = 0; i < loops; ++i) {
            usleep(250 * 1000);
            js = callRelay([this, rid]() { return relay_->takeNmapResult(rid); });
            if (!js.empty()) break;
        }
        if (js.empty()) {
            ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
            ctx->send("{\"error\":\"扫描超时\",\"hint\":\"缩小网段、减少端口、降低版本探测强度，或提高总超时\"}");
            return;
        }
        auto j = json::parse(js, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            ctx->response->status_code = HTTP_STATUS_BAD_GATEWAY;
            ctx->send("{\"error\":\"bad nmap result\"}");
            return;
        }
        j["via_devid"] = devid;
        if (j.value("ok", false)) {
            auditEx("device.nmap", "agent", devid, "ok",
                    "profile=" + profile + " hosts=" + std::to_string(j["hosts"].size()));
        }
        ctx->send(j.dump());
    });
    return HTTP_STATUS_NEXT;
}

int AdminServer::proxyAgentProc(const HttpContextPtr& ctx, const std::string& devid, const json& req) {
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    bool online = callRelay([this, &devid]() {
                      return relay_->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device offline\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    int cap = -1;
    callRelay([this, &devid, &cap]() {
        cap = relay_->agentProcCap(devid.c_str());
        return std::string("1");
    });
    if (cap != 1) {
        ctx->response->status_code = HTTP_STATUS_NOT_IMPLEMENTED;
        ctx->send("{\"error\":\"agent does not support process snapshot\",\"caps_proc\":" +
                  std::to_string(cap) + "}");
        return HTTP_STATUS_NOT_IMPLEMENTED;
    }

    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelay([this, &devid, &payload, &rid, &err]() {
                    return relay_->startProcQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                     : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }

    bool signal = req.value("op", std::string()) == "signal";
    int wait_ms = settingInt(signal ? "proxy.proc_signal_wait_ms" : "proxy.proc_wait_ms", signal ? 2000 : 4000);
    if (wait_ms < 0) wait_ms = 0;
    hv::async([this, ctx, rid, wait_ms]() {
        std::string js;
        int waits = wait_ms / 50;
        for (int i = 0; i < waits; ++i) {
            usleep(50000);
            js = callRelay([this, rid]() { return relay_->takeProcResult(rid); });
            if (!js.empty()) break;
        }
        if (js.empty()) {
            ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
            ctx->send("{\"error\":\"timeout\"}");
            return;
        }
        ctx->send(js);
    });
    return HTTP_STATUS_NEXT;
}

// 同步执行并等待结果：exec 接口与 operations.apply/verify 共用。
// 必须在工作线程调用（最多阻塞 timeout_ms + 3s）。
bool execOnDeviceIn(const AdminDeps& d, const std::string& devid, const std::string& payload,
                    int timeout_ms, json& out, std::string& err) {
    uint32_t rid = 0;
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startExec(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                              : std::string("0");
                }) == "1";
    if (!sent) {
        if (err.empty()) err = "device offline";
        return false;
    }
    std::string meta, raw;
    bool got = false;
    int waits = (timeout_ms + 3000) / 50;
    for (int i = 0; i < waits; ++i) {
        usleep(50000);
        got = callRelayVia(d, [d, rid, &meta, &raw]() {
            return d.relay->takeExecResult(rid, meta, raw) ? std::string("1") : std::string("0");
        }) == "1";
        if (got) break;
    }
    if (!got) {
        err = "timeout waiting for device";
        return false;
    }
    json r = json::parse(meta, nullptr, false);
    if (r.is_discarded() || !r.is_object()) r = json::object();

    // 输出块格式：u8 tag + u32 大端长度 + 数据；按序拼成 stdout/stderr
    std::string outbuf, errbuf;
    size_t i = 0;
    while (i + 5 <= raw.size()) {
        unsigned char tag = (unsigned char)raw[i];
        size_t n = ((size_t)(unsigned char)raw[i + 1] << 24) |
                   ((size_t)(unsigned char)raw[i + 2] << 16) |
                   ((size_t)(unsigned char)raw[i + 3] << 8) |
                   (size_t)(unsigned char)raw[i + 4];
        i += 5;
        if (n > raw.size() - i) n = raw.size() - i;
        (tag == 1 ? errbuf : outbuf).append(raw, i, n);
        i += n;
    }
    out = json::object();
    out["ok"] = r.value("ok", false);
    out["exit_code"] = r.value("exit_code", -1);
    out["signal"] = r.value("signal", 0);
    out["duration_ms"] = r.value("duration_ms", (long long)0);
    out["truncated"] = r.value("truncated", false);
    out["timed_out"] = r.value("timed_out", false);
    out["stdout_bytes"] = r.value("stdout_bytes", (long long)outbuf.size());
    out["stderr_bytes"] = r.value("stderr_bytes", (long long)errbuf.size());
    if (r.contains("error")) out["error"] = r["error"];
    // 设备输出可能不是合法 UTF-8：替换而不是抛异常
    out["stdout"] = json::parse(json(outbuf).dump(-1, ' ', false, json::error_handler_t::replace));
    out["stderr"] = json::parse(json(errbuf).dump(-1, ' ', false, json::error_handler_t::replace));
    return true;
}

bool AdminServer::execOnDevice(const std::string& devid, const std::string& payload, int timeout_ms,
                              json& out, std::string& err) {
    return execOnDeviceIn(deps(), devid, payload, timeout_ms, out, err);
}

// 受控命令执行。请求体 {"argv":["df","-h"],"cwd":"/tmp","timeout_ms":5000,"max_bytes":65536}，
// 不接受 shell 字符串：agent 侧按白名单逐段匹配 argv，再做 fork/exec。
int AdminServer::handleAgentExec(const HttpContextPtr& ctx, const std::string& role) {
    (void)role;   // 审计主体由 actorLabel 自动带上，这里只需要权限已通过
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
        return HTTP_STATUS_FORBIDDEN;
    }
    json body = json::parse(ctx->body(), nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad json");
        return HTTP_STATUS_BAD_REQUEST;
    }
    if (body.contains("shell") && body["shell"].is_boolean() && body["shell"].get<bool>()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "不支持 shell 模式，请传 argv 数组");
        return HTTP_STATUS_BAD_REQUEST;
    }
    std::vector<std::string> argv;
    if (body.contains("argv") && body["argv"].is_array()) {
        for (auto& v : body["argv"]) {
            if (!v.is_string()) {
                apiError(ctx, HTTP_STATUS_BAD_REQUEST, "argv 必须是字符串数组");
                return HTTP_STATUS_BAD_REQUEST;
            }
            argv.push_back(v.get<std::string>());
        }
    }
    if (argv.empty() || argv.size() > 64) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "argv 不能为空且最多 64 段");
        return HTTP_STATUS_BAD_REQUEST;
    }
    size_t total = 0;
    for (auto& a : argv) total += a.size() + 1;
    if (total > 8192) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "argv 过长");
        return HTTP_STATUS_BAD_REQUEST;
    }
    int timeout_ms = body.value("timeout_ms", 30000);
    if (timeout_ms < 1000) timeout_ms = 1000;
    // 直接执行接口是同步等待的，上限压到 30s；长任务走终端或 operations
    if (timeout_ms > 30000) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "timeout_ms 上限 30000，长任务请用终端");
        return HTTP_STATUS_BAD_REQUEST;
    }
    long long max_bytes = body.value("max_bytes", (long long)65536);
    if (max_bytes < 1024) max_bytes = 1024;
    if (max_bytes > 1048576) max_bytes = 1048576;

    json payload;
    payload["argv"] = argv;
    payload["timeout_ms"] = timeout_ms;
    payload["max_bytes"] = max_bytes;
    if (body.contains("cwd") && body["cwd"].is_string()) payload["cwd"] = body["cwd"];
    std::string js = payload.dump();

    bool online = callRelay([this, &devid]() {
                      return relay_->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline");
        return HTTP_STATUS_NOT_FOUND;
    }
    int cap = -1;
    callRelay([this, &devid, &cap]() {
        cap = relay_->agentExecCap(devid.c_str());
        return std::string("1");
    });
    if (cap != 1) {
        apiError(ctx, HTTP_STATUS_NOT_IMPLEMENTED, "agent 未启用命令执行（需要 --allow-exec）");
        return HTTP_STATUS_NOT_IMPLEMENTED;
    }

    // 异步等待前先固化身份：审计线程里没有请求上下文，actorLabel() 会是空
    std::string who = actorLabel();
    if (who.empty()) who = "anonymous";

    // 单独起线程等待：命令可能跑满 30s，不能占 hv 的公共异步池
    std::thread([this, ctx, devid, js, timeout_ms, argv, who]() {
        json resp;
        std::string err;
        if (!execOnDevice(devid, js, timeout_ms, resp, err)) {
            ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
            apiError(ctx, HTTP_STATUS_GATEWAY_TIMEOUT, err);
            return;
        }
        std::string cmdline;
        for (size_t k = 0; k < argv.size(); ++k) {
            if (k) cmdline += ' ';
            cmdline += argv[k];
        }
        if (cmdline.size() > 300) cmdline = cmdline.substr(0, 300) + "…";
        std::string detail = devid + " `" + cmdline + "` exit=" +
                             std::to_string(resp["exit_code"].get<int>()) +
                             (resp["timed_out"].get<bool>() ? " timeout" : "");

        AuditEntry ae;
        ae.actor = who;
        ae.action = "device.exec";
        ae.target_type = "device";
        ae.target_id = devid;
        ae.result = resp["ok"].get<bool>() ? "ok" : "error";
        ae.detail = detail;
        audit_.writeEntry(ae);
        ctx->send(resp.dump(-1, ' ', false, json::error_handler_t::replace));
    }).detach();
    return HTTP_STATUS_NEXT;
}

int AdminServer::handleAgentPower(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    json body = json::parse(ctx->body(), nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    std::string action = body.value("action", std::string());
    if (action != "reboot" && action != "poweroff") {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"action must be reboot or poweroff\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    std::string password = body.value("password", std::string());
    if (password.empty() || password.size() > 256) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"root password required\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    int delay = body.value("delay_ms", 1000);
    if (delay < 0) delay = 0;
    if (delay > 60000) delay = 60000;
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    audit(currentActor().username, "agent.power", devid + " " + action);
    json req;
    req["action"] = action;
    req["delay_ms"] = delay;
    req["password"] = password; // 只透传给 agent 校验，不落审计/日志
    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelay([this, &devid, &payload, &rid, &err]() {
                    return relay_->startPowerAction(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                        : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    hv::async([this, ctx, rid]() {
        std::string js;
        for (int i = 0; i < 40; ++i) { // 最多 2s，agent 收到即回，实际远小于此
            usleep(50000);
            js = callRelay([this, rid]() { return relay_->takePowerResult(rid); });
            if (!js.empty()) break;
        }
        if (js.empty()) {
            ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
            ctx->send("{\"error\":\"timeout\"}");
            return;
        }
        ctx->send(js);
    });
    return HTTP_STATUS_NEXT;
}

int AdminServer::handleAgentDiag(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    audit(currentActor().username, "agent.diag", devid);
    json req;
    req["max_mb"] = 8;
    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelay([this, &devid, &payload, &rid, &err]() {
                    return relay_->startDiag(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                               : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    hv::async([this, ctx, rid]() {
        std::string meta, body;
        bool got = false;
        for (int i = 0; i < 600; ++i) { // 最多 30s：journal/tar 在单核设备上要几秒
            usleep(50000);
            got = callRelay([this, rid, &meta, &body]() { return relay_->takeDiag(rid, meta, body) ? std::string("1") : std::string("0"); }) == "1";
            if (got) break;
        }
        if (!got) {
            ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
            ctx->send("{\"error\":\"timeout\"}");
            return;
        }
        json m = json::parse(meta, nullptr, false);
        if (m.is_discarded() || !m.value("ok", false)) {
            ctx->response->status_code = HTTP_STATUS_BAD_GATEWAY;
            ctx->send("{\"error\":\"" +
                      (m.is_discarded() ? std::string("bad diag response") : m.value("error", std::string("diag failed"))) +
                      "\"}");
            return;
        }
        std::string name = m.value("name", std::string("diag.tar.gz"));
        // 文件名只保留安全字符，防止头注入
        std::string safe;
        for (char c : name) {
            if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') safe += c;
        }
        if (safe.empty()) safe = "diag.tar.gz";
        ctx->response->status_code = HTTP_STATUS_OK;
        ctx->response->SetHeader("Content-Type", "application/gzip");
        ctx->response->SetHeader("Content-Disposition", "attachment; filename=\"" + safe + "\"");
        ctx->response->SetHeader("X-Diag-Sha256", m.value("sha256", std::string()));
        ctx->send(body);
    });
    return HTTP_STATUS_NEXT;
}

int AdminServer::handleAgentStorage(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevid(devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    std::string mount = ctx->param("mount", "/");
    if (mount.empty() || mount[0] != '/' || mount.size() > 256) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad mount\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    // path 为空表示列分区根；depth 是相对 path 的回传层级
    std::string path = ctx->param("path");
    if (!path.empty()) {
        bool outside = mount != "/" && path != mount && path.rfind(mount + "/", 0) != 0;
        if (path[0] != '/' || path.size() > 1024 || outside ||
            path.find("/../") != std::string::npos ||
            (path.size() >= 3 && path.compare(path.size() - 3, 3, "/..") == 0)) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad path\"}");
            return HTTP_STATUS_BAD_REQUEST;
        }
    }
    int depth = atoi(ctx->param("depth", "1").c_str());
    if (depth < 0) depth = 0;
    if (depth > 64) depth = 64;
    json req;
    req["mount"] = mount;
    if (!path.empty()) req["path"] = path;
    req["depth"] = depth;
    if (ctx->param("force") == "1") req["force"] = true;
    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelay([this, &devid, &payload, &rid, &err]() {
                    return relay_->startStorageQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                       : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    hv::async([this, ctx, rid]() {
        std::string meta, body;
        bool got = false;
        // 单核设备整盘遍历约 1-2s，入口上限给 30s
        for (int i = 0; i < 600; ++i) {
            usleep(50000);
            got = callRelay([this, rid, &meta, &body]() {
                      return relay_->takeStorageResult(rid, meta, body) ? std::string("1") : std::string("0");
                  }) == "1";
            if (got) break;
        }
        if (!got) {
            ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
            ctx->send("{\"error\":\"timeout\"}");
            return;
        }
        json m = json::parse(meta, nullptr, false);
        if (m.is_discarded() || !m.value("ok", false)) {
            ctx->response->status_code = HTTP_STATUS_BAD_GATEWAY;
            ctx->send("{\"error\":\"" +
                      (m.is_discarded() ? std::string("bad storage response")
                                        : m.value("error", std::string("scan failed"))) +
                      "\"}");
            return;
        }
        // 新 agent 把整份响应压成 gzip 上传（首字节标记），这里不再解析 JSON，
        // 支持 gzip 的客户端直接原样转发压缩流，由浏览器解压。
        if (!body.empty() && body[0] == '\1') {
            std::string ae = ctx->header("Accept-Encoding");
            if (ae.find("gzip") != std::string::npos) {
                ctx->response->headers["Content-Encoding"] = "gzip";
                ctx->response->headers["Vary"] = "Accept-Encoding";
                ctx->response->content_type = APPLICATION_JSON;
                ctx->send(body.substr(1));
                return;
            }
            std::string plain;
            if (!gzipDecompress(body.data() + 1, body.size() - 1, plain)) {
                ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
                ctx->send("{\"error\":\"gunzip failed\"}");
                return;
            }
            ctx->response->content_type = APPLICATION_JSON;
            ctx->send(plain);
            return;
        }
        if (!body.empty() && body[0] == '\0') {
            ctx->response->content_type = APPLICATION_JSON;
            ctx->send(body.substr(1));
            return;
        }
        // 首字节只可能是 '\1'（gzip）或 '\0'（明文），其它都是协议错误
        ctx->response->status_code = HTTP_STATUS_BAD_GATEWAY;
        ctx->send("{\"error\":\"bad storage response\"}");
    });
    return HTTP_STATUS_NEXT;
}

int AdminServer::handleAgentProcs(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    callRelay([this, &devid]() {
        relay_->warmDevice(devid.c_str());
        return std::string("1");
    });
    json req;
    req["op"] = "list";
    std::string sort = ctx->param("sort");
    if (sort != "mem" && sort != "pid" && sort != "start" && sort != "threads" && sort != "user" &&
        sort != "comm")
        sort = "cpu";
    req["sort"] = sort;
    int dir = atoi(ctx->param("dir").c_str());
    req["dir"] = (dir == 1 || dir == -1) ? dir : 0;
    req["q"] = ctx->param("q");
    req["kernel"] = ctx->param("kernel") == "1";
    int page = atoi(ctx->param("page").c_str());
    if (page <= 0) page = 1;
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page_size <= 0) page_size = 10;
    if (page_size > 50) page_size = 50;
    req["page"] = page;
    req["page_size"] = page_size;
    req["refresh"] = ctx->param("refresh") == "1";
    return proxyAgentProc(ctx, devid, req);
}

int AdminServer::handleAgentProcDetail(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    int pid = atoi(ctx->param("pid").c_str());
    if (pid <= 0) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"invalid pid\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    json req;
    req["op"] = "detail";
    req["pid"] = pid;
    return proxyAgentProc(ctx, devid, req);
}

int AdminServer::handleAgentProcSignal(const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    json body = json::parse(ctx->body(), nullptr, false);
    if (body.is_discarded() || !body.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    int pid = body.value("pid", 0);
    int sig = body.value("signal", 15);
    if (pid <= 1) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"invalid pid\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    if (sig < 1 || sig > 64) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"invalid signal\"}");
        return HTTP_STATUS_BAD_REQUEST;
    }
    audit(currentActor().username, "agent.proc.signal",
          devid + " pid=" + std::to_string(pid) + " signal=" + std::to_string(sig));
    json req;
    req["op"] = "signal";
    req["pid"] = pid;
    req["signal"] = sig;
    return proxyAgentProc(ctx, devid, req);
}

void AdminServer::handleClients(const HttpContextPtr& ctx) {
    auto actor = currentActor();
    bool scoped = scopeRestricted();
    std::vector<std::string> mine = scoped ? myDevids() : std::vector<std::string>();
    std::string body = callRelay([this, actor, scoped, mine]() {
        json arr = json::array();
        for (const auto& c : relay_->clientStates()) {
            if (c.internal) continue;
            if ((actor.role == "operator" || actor.role == "viewer") && actor.username != c.user) continue;
            if (scoped && actor.username != c.user) {
                // 受限账号只看到与自己设备有活动会话的客户端，避免暴露全局接入账号
                bool relevant = false;
                for (const auto& d : c.devids) {
                    if (std::find(mine.begin(), mine.end(), d) != mine.end()) {
                        relevant = true;
                        break;
                    }
                }
                if (!relevant) continue;
            }
            json j;
            j["user"] = c.user;
            j["ip"] = peerIp(c.remote_addr);
            j["remote_addr"] = c.remote_addr;
            j["connected_at_ms"] = c.connected_at_ms;
            j["last_seen_ms"] = c.last_seen_ms;
            j["bytes_in"] = c.bytes_in;
            j["bytes_out"] = c.bytes_out;
            j["streams"] = c.streams;
            arr.push_back(j);
        }
        return arr.dump();
    });
    ctx->send(body);
}


// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerDeviceRoutes() {
    on("device.view", "GET", "/api/v1/agents", &AdminServer::handleAgents);
    // operator：详情/会话/文件读写/ACL 读
    on("device.view", "GET", "/api/v1/agents/:devid", &AdminServer::handleAgentDetail);
    // 设备命名：只改显示名，不影响 devid 与授权
    on("device.rename", "PUT", "/api/v1/agents/:devid/name", &AdminServer::handleAgentRename);
    on("device.view", "GET", "/api/v1/agents/:devid/metrics/series/config", &AdminServer::handleMetricSeriesCfgGet);
    on("device.metrics.write", "PUT", "/api/v1/agents/:devid/metrics/series/config", &AdminServer::handleMetricSeriesCfgPut);
    on("device.view", "GET", "/api/v1/agents/:devid/metrics/series", &AdminServer::handleMetricSeriesData);
    on("device.view", "GET", "/api/v1/agents/:devid/metrics/history",
           &AdminServer::handleMetricsHistory);
    // 事件流：按连接打开时的权限快照过滤（受限账号只收自己设备的事件）
    on("device.view", "GET", "/api/v1/events", &AdminServer::handleEvents);
    on("device.tty.read", "GET", "/api/v1/agents/:devid/ttys", &AdminServer::handleTtyList);
    on("device.tty.write", "PUT", "/api/v1/agents/:devid/ttys", &AdminServer::handleTtyPut);
    on("device.tty.write", "DELETE", "/api/v1/agents/:devid/ttys", &AdminServer::handleTtyDelete);
    on("device.tty.read", "GET", "/api/v1/agents/:devid/ttys/discovered", &AdminServer::handleTtyDiscovered);
    on("device.tty.read", "GET", "/api/v1/ttylogs/:name", &AdminServer::handleTtyLogDownload);
    // sysinfo 要等设备回帧，放到线程池里等，避免阻塞管理台唯一的 HTTP 线程
    service_.Handle("GET", "/api/v1/agents/:devid/sysinfo", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.view", role);
        if (rc) return rc;
        return handleAgentSysinfo(ctx);
    });
    service_.Handle("GET", "/api/v1/agents/:devid/net", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.view", role);
        if (rc) return rc;
        return handleAgentNet(ctx);
    });
    // 经设备扫它所在子网：扫描在设备上跑，结果异步回来，不能同步返回
    service_.Handle("POST", "/api/v1/agents/:devid/scan", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "deploy.read", role);
        if (rc) return rc;
        return handleAgentScan(ctx);
    });
    // 场景化 nmap：扫描可能跑几分钟，handler 内部异步等待，不能同步返回
    service_.Handle("POST", "/api/v1/agents/:devid/nmap", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "deploy.read", role);
        if (rc) return rc;
        return handleAgentNmap(ctx);
    });
    service_.Handle("GET", "/api/v1/agents/:devid/procs", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.proc.read", role);
        if (rc) return rc;
        return handleAgentProcs(ctx);
    });
    service_.Handle("GET", "/api/v1/agents/:devid/procs/:pid", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.proc.read", role);
        if (rc) return rc;
        return handleAgentProcDetail(ctx);
    });
    service_.Handle("POST", "/api/v1/agents/:devid/procs/signal", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.proc.signal", role);
        if (rc) return rc;
        return handleAgentProcSignal(ctx);
    });
    service_.Handle("POST", "/api/v1/agents/:devid/exec", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.exec", role);
        if (rc) return rc;
        return handleAgentExec(ctx, role);
    });
    service_.Handle("GET", "/api/v1/agents/:devid/storage", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.view", role);
        if (rc) return rc;
        return handleAgentStorage(ctx);
    });
    service_.Handle("POST", "/api/v1/agents/:devid/power", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.power", role);
        if (rc) return rc;
        return handleAgentPower(ctx);
    });
    service_.Handle("GET", "/api/v1/agents/:devid/diag", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.diag", role);
        if (rc) return rc;
        return handleAgentDiag(ctx);
    });
    service_.Handle("PUT", "/api/v1/agents/:devid/caps", [this](const HttpContextPtr& ctx) {
        std::string role;
        // 逐字段鉴权在 handler 内完成：能力/OTA/串口分别对应不同资源
        int rc = requirePerm(ctx, "auth", role);
        if (rc) return rc;
        handleAgentCaps(ctx, currentActor());
        return (int)ctx->response->status_code;
    });
    service_.Handle("POST", "/api/v1/agents/:devid/kick", [this](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, "device.kick", role);
        if (rc) return rc;
        handleKickAgent(ctx, role);
        return 200;
    });
}
