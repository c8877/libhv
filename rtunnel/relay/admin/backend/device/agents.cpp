// 设备列表、命名、详情与接入会话列表。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "device/agents_internal.hpp"
#include "device/device_poll.hpp"

#include "common/gzip_util.hpp"
#include "cpputil/hasync.h"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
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
    j["caps_sysop"] = d.caps_sysop;
    // 最近一次 SYSINFO 的 CPU/内存采样；没采到时给 null，前端显示 —。
    j["cpu_usage"] = d.cpu_usage >= 0 ? json(d.cpu_usage) : json(nullptr);
    j["mem_total_kb"] = d.mem_total_kb;
    j["mem_available_kb"] = d.mem_available_kb;
    j["metrics_ts"] = d.metrics_ts;
    return j;
}

namespace {

std::string lowerAscii(std::string v) {
    for (auto& c : v) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return v;
}

// 版本号比较键：1.4.270 -> [1,4,270]，用于「按版本排序」
long long versionKey(const std::string& v) {
    long long acc = 0;
    int parts = 0;
    long long cur = 0;
    bool has = false;
    for (size_t i = 0; i <= v.size(); ++i) {
        char c = i < v.size() ? v[i] : '.';
        if (c >= '0' && c <= '9') {
            cur = cur * 10 + (c - '0');
            has = true;
        } else if (has) {
            if (parts < 4) acc = acc * 1000 + std::min(cur, 999LL);
            ++parts;
            cur = 0;
            has = false;
        }
    }
    while (parts++ < 4) acc *= 1000;
    return acc;
}

long long ipKey(const std::string& ip) {
    int a = 0, b = 0, c = 0, d0 = 0;
    if (sscanf(ip.c_str(), "%d.%d.%d.%d", &a, &b, &c, &d0) != 4) return 0;
    return ((long long)a << 24) | (b << 16) | (c << 8) | d0;
}

struct AgentRow {
    std::string devid, name, version, ip;
    long long   last_seen_ms = 0;
    bool        online = false;
    bool        enabled = true;
    std::string sort_name;             // 小写，排序与搜索都用它
};

}  // namespace

// 设备列表：默认 20 条一页。10 万台一次性返回是 38MB，libhv 的写缓冲上限 16MB，
// 直接会被服务端关连接；浏览器拿到几十万个对象也会卡死。
// 参数：page / per_page / q / status(all|online|offline) / sort / dir。
// 不带 page 和 per_page 时仍返回完整数组（脚本与老调用方）。
int handleAgents(const AdminDeps& d, const HttpContextPtr& ctx) {
    bool all = !devScopeRestricted();
    std::vector<std::string> mine = myDevidsOf(d);
    // 命名/停用/离线这些只存在库里，先取出来；relay 线程里不查库。
    // 直接填结构体：整表转 JSON 再解析回来，10 万行要 369ms（列表总耗时 520ms 的 73%）。
    std::vector<DeviceMeta> metas;
    d.db->resDevicesMetaList(metas);
    std::unordered_map<std::string, DeviceMeta*> meta_of;
    meta_of.reserve(metas.size() * 2);
    for (auto& m : metas) meta_of[m.devid] = &m;
    // 在线集合只取简报：10 万在线时构造完整 DeviceState 要几十毫秒，
    // 而 relay 线程这段时间不转发任何帧。详情等分页后再按 devid 取。
    std::vector<DeviceBrief> briefs;
    callRelayVia(d, [d, &briefs]() {
        briefs = d.relay->deviceBriefs();
        return std::string("1");
    });
    std::vector<std::pair<std::string, std::string>> online_pairs;
    online_pairs.reserve(briefs.size());
    std::vector<AgentRow> rows;
    rows.reserve(briefs.size() + metas.size());
    for (auto& s : briefs) {
        if (!all && std::find(mine.begin(), mine.end(), s.devid) == mine.end()) continue;
        online_pairs.emplace_back(s.devid, s.version);
        AgentRow r;
        r.devid = s.devid;
        r.version = s.version;
        r.ip = peerIp(s.remote_addr);
        r.last_seen_ms = (long long)s.last_seen_ms;
        r.online = true;
        auto it = meta_of.find(s.devid);
        if (it != meta_of.end()) {
            r.name = it->second->name;
            r.enabled = it->second->enabled;
            it->second->online_now = true;
        }
        r.sort_name = lowerAscii(r.name.empty() ? r.devid : r.name);
        rows.push_back(std::move(r));
    }
    // 设备资源表跟随全量在线列表刷新；受限账号只看到部分设备，不能据此标记其它设备离线。
    // 在线集合（devid + 版本）没变时只把 last_seen 推到当前：10 万台完整同步要持
    // DB 锁 ~90ms，而页面 5 秒刷一次、集合通常几分钟才变。签名用哈希和，与顺序无关。
    if (all) {
        uint64_t sig = 0;
        for (const auto& kv : online_pairs) {
            sig += std::hash<std::string>()(kv.first) * 0x9e3779b97f4a7c15ULL +
                   std::hash<std::string>()(kv.second);
        }
        sig += (uint64_t)online_pairs.size() << 1;
        static std::mutex sync_mu;
        static bool  have_sig = false;
        static uint64_t last_sig = 0;
        static long long last_ms = 0;
        const long long now = AdminDb::nowMs();
        std::lock_guard<std::mutex> lk(sync_mu);
        if (have_sig && sig == last_sig) {
            // 多个页面同时刷新时会落在同一时刻，2 秒内只做一次
            if (now - last_ms >= 2000 && d.db->resDevicesRefreshSeen(now)) last_ms = now;
        } else if (d.db->resDevicesSyncOnline(online_pairs, now)) {
            last_sig = sig;
            last_ms = now;
            have_sig = true;
        }
    }

    // 已知但离线的设备也要列出来，否则「在线状态」这一列没有意义
    for (auto& m : metas) {
        if (m.online_now) continue;
        if (!all && std::find(mine.begin(), mine.end(), m.devid) == mine.end()) continue;
        AgentRow r;
        r.devid = m.devid;
        r.name = m.name;
        r.version = m.version;
        r.last_seen_ms = m.last_seen_ms;
        r.enabled = m.enabled;
        r.online = false;
        r.sort_name = lowerAscii(r.name.empty() ? r.devid : r.name);
        rows.push_back(std::move(r));
    }

    int online_total = 0;
    for (auto& r : rows) if (r.online) ++online_total;
    int all_total = (int)rows.size();

    // 过滤
    std::string q = lowerAscii(ctx->param("q"));
    std::string status = ctx->param("status");
    std::vector<const AgentRow*> view;
    view.reserve(rows.size());
    for (auto& r : rows) {
        if (status == "online" && !r.online) continue;
        if (status == "offline" && r.online) continue;
        if (!q.empty()) {
            bool hit = r.sort_name.find(q) != std::string::npos ||
                       lowerAscii(r.devid).find(q) != std::string::npos ||
                       lowerAscii(r.ip).find(q) != std::string::npos;
            if (!hit) continue;
        }
        view.push_back(&r);
    }

    // 排序：默认在线优先、其次命名
    std::string sort = ctx->param("sort");
    int dir = ctx->param("dir") == "1" ? 1 : -1;
    if (sort == "name" || sort == "devid" || sort == "version" || sort == "ip" || sort == "online") {
        std::stable_sort(view.begin(), view.end(), [&](const AgentRow* a, const AgentRow* b) {
            int r = 0;
            if (sort == "name") r = a->sort_name.compare(b->sort_name);
            else if (sort == "devid") r = a->devid.compare(b->devid);
            else if (sort == "version") r = versionKey(a->version) < versionKey(b->version) ? -1 : 1;
            else if (sort == "ip") { long long x = ipKey(a->ip), y = ipKey(b->ip); r = x < y ? -1 : (x > y ? 1 : 0); }
            else r = (a->online ? 1 : 0) - (b->online ? 1 : 0);
            if (r == 0) r = a->sort_name.compare(b->sort_name);
            return dir > 0 ? r < 0 : r > 0;
        });
    } else {
        std::stable_sort(view.begin(), view.end(), [](const AgentRow* a, const AgentRow* b) {
            if (a->online != b->online) return a->online;
            return a->sort_name < b->sort_name;
        });
    }

    // 只有要发出去的这些行才去 relay 取完整状态：排序、过滤、分页都在简报上做，
    // 一页 20 台就只构造 20 个 DeviceState。
    auto fetchStates = [&](const std::vector<const AgentRow*>& page_rows) {
        std::vector<std::string> want;
        want.reserve(page_rows.size());
        for (const AgentRow* r : page_rows) {
            if (r->online) want.push_back(r->devid);
        }
        std::unordered_map<std::string, DeviceState> full;
        if (want.empty()) return full;
        callRelayVia(d, [d, &want, &full]() {
            for (auto& st : d.relay->deviceStatesFor(want)) full.emplace(st.devid, std::move(st));
            return std::string("1");
        });
        return full;
    };

    auto rowJson = [](const AgentRow& r, const std::unordered_map<std::string, DeviceState>& full) {
        if (r.online) {
            auto it = full.find(r.devid);
            if (it != full.end()) {
                json j = deviceStateJson(it->second);
                j["name"] = r.name;
                j["enabled"] = r.enabled;
                return j;
            }
            // 取简报后、取详情前掉线：按离线的字段返回，结构保持一致
        }
        json j;
        j["devid"] = r.devid;
        j["name"] = r.name;
        j["enabled"] = r.enabled;
        j["online"] = false;
        j["version"] = r.version;
        j["last_seen_ms"] = r.last_seen_ms;
        j["ip"] = "";
        j["remote_addr"] = "";
        j["connected_at_ms"] = 0;
        j["boot_ms"] = 0;
        j["streams"] = 0;
        j["bytes_in"] = 0;
        j["bytes_out"] = 0;
        j["caps_shell"] = -1;
        j["cpu_usage"] = nullptr;
        j["mem_total_kb"] = 0;
        j["mem_available_kb"] = 0;
        j["metrics_ts"] = 0;
        return j;
    };

    bool paged = !ctx->param("page").empty() || !ctx->param("per_page").empty();
    if (!paged) {
        auto full = fetchStates(view);
        json arr = json::array();
        for (auto* r : view) arr.push_back(rowJson(*r, full));
        apiJson(ctx, arr);
        return HTTP_STATUS_OK;
    }

    int per_page = atoi(ctx->param("per_page").c_str());
    if (per_page <= 0) per_page = 20;
    if (per_page > 200) per_page = 200;
    int page = atoi(ctx->param("page").c_str());
    if (page < 1) page = 1;
    int total = (int)view.size();
    size_t begin = (size_t)(page - 1) * (size_t)per_page;
    std::vector<const AgentRow*> page_rows;
    for (size_t i = begin; i < view.size() && (int)page_rows.size() < per_page; ++i) {
        page_rows.push_back(view[i]);
    }

    json out;
    out["total"] = total;
    out["online"] = online_total;
    out["offline"] = all_total - online_total;
    out["page"] = page;
    out["per_page"] = per_page;

    // 当前页在线设备缺 CPU/内存采样（或超过 4s）时，向 agent 要一次增量 SYSINFO。
    // 只查当前页，不为全量在线设备发请求；等回帧最多 800ms 且放到后台线程，
    // 不阻塞管理台唯一的 HTTP 线程。页面 5s 轮询刷新，值随后自动更新。
    std::vector<std::string> want;
    for (const AgentRow* r : page_rows) {
        if (r->online) want.push_back(r->devid);
    }
    uint64_t start_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    std::vector<std::string> requested;
    if (!want.empty()) {
        callRelayVia(d, [d, &want, &requested]() {
            requested = d.relay->sampleDeviceMetrics(want, 4000);
            return std::string("1");
        });
    }

    if (requested.empty()) {
        auto full = fetchStates(page_rows);
        json items = json::array();
        for (auto* r : page_rows) items.push_back(rowJson(*r, full));
        out["items"] = std::move(items);
        apiJson(ctx, out);
        return HTTP_STATUS_OK;
    }

    std::vector<AgentRow> page_copy;
    page_copy.reserve(page_rows.size());
    for (const AgentRow* r : page_rows) page_copy.push_back(*r);

    hv::async([d, ctx, page_copy, want, requested, start_ms, out]() mutable {
        auto ready = [&]() {
            std::vector<DeviceMetrics> ms;
            callRelayVia(d, [d, &requested, &ms]() {
                ms = d.relay->deviceMetricsFor(requested);
                return std::string("1");
            });
            size_t fresh = 0;
            for (const auto& m : ms) {
                if (m.ts >= start_ms) ++fresh;
            }
            return fresh >= requested.size();
        };
        device_poll::pollUntil(device_poll::kFastMs, 800, ready);
        std::vector<DeviceState> states;
        callRelayVia(d, [d, &want, &states]() {
            states = d.relay->deviceStatesFor(want);
            return std::string("1");
        });
        std::unordered_map<std::string, DeviceState> full;
        for (auto& st : states) full.emplace(st.devid, std::move(st));
        json items = json::array();
        for (const auto& r : page_copy) {
            if (r.online) {
                auto it = full.find(r.devid);
                if (it != full.end()) {
                    json j = deviceStateJson(it->second);
                    j["name"] = r.name;
                    j["enabled"] = r.enabled;
                    items.push_back(std::move(j));
                    continue;
                }
            }
            json j;
            j["devid"] = r.devid;
            j["name"] = r.name;
            j["enabled"] = r.enabled;
            j["online"] = false;
            j["version"] = r.version;
            j["last_seen_ms"] = r.last_seen_ms;
            j["ip"] = "";
            j["remote_addr"] = "";
            j["connected_at_ms"] = 0;
            j["boot_ms"] = 0;
            j["streams"] = 0;
            j["bytes_in"] = 0;
            j["bytes_out"] = 0;
            j["caps_shell"] = -1;
            j["cpu_usage"] = nullptr;
            j["mem_total_kb"] = 0;
            j["mem_available_kb"] = 0;
            j["metrics_ts"] = 0;
            items.push_back(std::move(j));
        }
        out["items"] = std::move(items);
        apiJson(ctx, out);
    });
    return HTTP_STATUS_NEXT;
}

// 设备命名：只改显示名（默认展示 MAC），ID 不变
void handleAgentRename(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
        return;
    }
    json req;
    if (!reqObj(ctx, req)) return;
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
    apiJson(ctx, out);
}

void handleAgentDetail(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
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
            apiError(ctx, HTTP_STATUS_NOT_FOUND, "device not found");
            return;
        }
        json j = json::parse(meta, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            apiError(ctx, HTTP_STATUS_NOT_FOUND, "device not found");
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
        apiJson(ctx, j);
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
    apiJson(ctx, out);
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
