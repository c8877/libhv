// 设备列表、命名、详情与接入会话列表。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "device/agents_internal.hpp"

#include "common/gzip_util.hpp"
#include "cpputil/hasync.h"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <algorithm>
#include <atomic>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>

using nlohmann::json;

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

void handleAgents(const AdminDeps& d, const HttpContextPtr& ctx) {
    bool all = !devScopeRestricted();
    std::vector<std::string> mine = myDevidsOf(d);
    // 命名/停用/离线这些只存在库里，先取出来；relay 线程里不查库
    std::string meta_json;
    d.db->resDevicesMeta(meta_json);
    std::map<std::string, json> meta;
    {
        auto mj = json::parse(meta_json, nullptr, false);
        if (mj.is_array()) {
            for (auto& m : mj) meta[m.value("devid", std::string())] = m;
        }
    }
    std::vector<std::tuple<std::string, std::string>> seen;
    std::string body = callRelayVia(d, [d, all, mine, &seen]() {
        json arr = json::array();
        for (const auto& d : d.relay->deviceStates()) {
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
            d.db->resDeviceSync(std::get<0>(s), "", std::get<1>(s), 1, now);
            online.push_back(std::get<0>(s));
        }
        d.db->resDevicesMarkOffline(online);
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
void handleAgentRename(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
        return;
    }
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        apiBad(ctx, "bad json");
        return;
    }
    // 去掉首尾空白；中间控制字符会让列表与日志都难看
    std::string name = hv::trim(req.value("name", std::string()));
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
    if (!d.db->resDeviceRename(devid, name, err)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, err.empty() ? "保存失败" : err);
        return;
    }
    writeAuditEx(d, "device.rename", "agent", devid, "ok", name.empty() ? "cleared" : "name=" + name);
    json out;
    out["ok"] = true;
    out["devid"] = devid;
    out["name"] = name;
    ctx->send(out.dump());
}

void handleAgentDetail(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    int found = 0;
    std::string body = callRelayVia(d, [d, &devid, &found]() {
        DeviceState st;
        if (!d.relay->deviceState(devid.c_str(), st)) return std::string("{}");
        found = 1;
        // 详情页（含 5s 轮询）打开期间让 agent 预热进程与服务缓存
        d.relay->warmDevice(devid.c_str());
        json j = deviceStateJson(st);
        // 详情要的是每个流的明细，数量已经由快照给出
        j["streams"] = json::array();
        for (const auto& s : d.relay->streamStates(devid.c_str())) {
            json sj;
            sj["a_user"] = s.a_user;
            sj["a_sid"] = s.a_sid;
            sj["c_sid"] = s.c_sid;
            sj["opened"] = s.opened;
            sj["opened_at_ms"] = s.opened_at_ms;
            sj["a_closed"] = s.a_closed;
            sj["c_closed"] = s.c_closed;
            j["streams"].push_back(sj);
        }
        return j.dump();
    });
    if (!found) {
        // 离线设备仍返回元信息（命名/版本/最后活跃），详情页据此展示「离线」与历史
        std::string meta;
        if (!d.db->resDeviceGet(devid, meta)) {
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
        if (d.db->deviceCredGet(devid, cred)) {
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
    if (d.db->deviceCredGet(devid, cred)) {
        auto cj = json::parse(cred, nullptr, false);
        if (cj.is_object()) {
            for (auto& kv : cj.items()) out[kv.key()] = kv.value();
        }
    }
    ctx->send(out.dump());
}

void handleClients(const AdminDeps& d, const HttpContextPtr& ctx) {
    auto actor = currentActorSnapshot();
    bool scoped = devScopeRestricted();
    std::vector<std::string> mine = scoped ? myDevidsOf(d) : std::vector<std::string>();
    std::string body = callRelayVia(d, [d, actor, scoped, mine]() {
        json arr = json::array();
        for (const auto& c : d.relay->clientStates()) {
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
