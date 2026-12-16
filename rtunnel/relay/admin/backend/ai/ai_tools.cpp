// AI 工具：工具清单、按权限裁剪、只读工具执行（设备/任务/账号/证书查询与提议）。
#include "ai/ai_internal.hpp"

#include "common/gzip_util.hpp"
#include "common/logging.hpp"
#include "cpputil/json.hpp"
#include "hversion.h"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;

json toolDefs() {
    auto fn = [](const char* name, const char* desc, json props, json required) {
        json t;
        t["type"] = "function";
        t["function"]["name"] = name;
        t["function"]["description"] = desc;
        t["function"]["parameters"]["type"] = "object";
        t["function"]["parameters"]["properties"] = std::move(props);
        if (!required.empty()) t["function"]["parameters"]["required"] = std::move(required);
        return t;
    };
    json arr = json::array();
    arr.push_back(fn("list_devices",
                     "列出设备及在线状态、版本、架构、所属租户。回答“有哪些设备/哪台离线”先用它。",
                     {{"online_only", {{"type", "boolean"}, {"description", "只看在线设备"}}}}, json::array()));
    arr.push_back(fn("device_detail",
                     "单台设备的运行详情：在线状态、版本、负载、内存、磁盘、网卡、已开放能力、当前会话数。",
                     {{"devid", {{"type", "string"}, {"description", "设备 ID"}}}}, json::array({"devid"})));
    arr.push_back(fn("device_metrics",
                     "设备的采样曲线（CPU/内存/负载），数据来自 agent 本地环形缓冲，仅在线设备可查；"
                     "用于回答“过去一段时间怎么样”。默认只保留最近约 1 小时，具体取决于采样配置。",
                     {{"devid", {{"type", "string"}}},
                      {"hours", {{"type", "integer"}, {"description", "回看小时数，1-168，默认 6（实际受设备缓冲长度限制）"}}}},
                     json::array({"devid"})));
    arr.push_back(fn("recent_audit",
                     "最近的审计记录（谁在什么时候做了什么）。回答“谁改过配置/谁连过设备”用。",
                     {{"limit", {{"type", "integer"}, {"description", "1-50，默认 20"}}},
                      {"action_prefix", {{"type", "string"},
                                         {"description", "只看某类动作，例如 permission. / device. / certs."}}}},
                     json::array()));
    arr.push_back(fn("recent_operations",
                     "最近的操作作业（含人工与自愈规则触发的命令执行、审批状态、结果）。",
                     {{"devid", {{"type", "string"}, {"description", "只看该设备"}}},
                      {"limit", {{"type", "integer"}, {"description", "1-50，默认 20"}}}},
                     json::array()));
    arr.push_back(fn("usage_summary",
                     "按指标汇总的用量（流量/会话/在线时长），可按租户。用于回答“用了多少”。",
                     {{"days", {{"type", "integer"}, {"description", "最近天数，1-90，默认 7"}}},
                      {"tenant_id", {{"type", "integer"}, {"description", "只看该租户，0=全部"}}}},
                     json::array()));
    arr.push_back(fn("list_playbooks",
                     "自愈规则及其最近触发记录。回答“有没有自动处理/为什么没自动重启”用。",
                     json::object(), json::array()));
    // —— 平台自身：任务、租户、费用、账号、权限、证书、中继、文件仓库 ——
    arr.push_back(fn("platform_overview",
                     "平台总览：版本、运行时长、mTLS/ACL 状态、在线设备与客户端、活跃会话、"
                     "累计流量、告警状态。回答“平台现在怎么样/有没有异常”先看它。",
                     json::object(), json::array()));
    arr.push_back(fn("list_streams",
                     "当前活跃会话：设备、接入用户、状态、建立时间。回答“谁正连着设备/有多少会话”。",
                     {{"devid", {{"type", "string"}, {"description", "只看该设备"}}}}, json::array()));
    arr.push_back(fn("list_clients",
                     "当前接入客户端连接：用户名、来源地址、涉及设备、流量。回答“谁在线/谁在连”。",
                     json::object(), json::array()));
    arr.push_back(fn("list_tasks",
                     "分发与 OTA 任务：状态、设备、文件、版本、失败原因、重试次数。"
                     "回答“升级到哪了/为什么失败/有多少卡住”。",
                     {{"status", {{"type", "string"},
                                  {"enum", {"active", "done", "failed_group", "all"}},
                                  {"description", "active=进行中 done=成功 failed_group=失败超时；默认 all"}}},
                      {"limit", {{"type", "integer"}, {"description", "1-50，默认 20"}}}},
                     json::array()));
    arr.push_back(fn("list_tenants",
                     "租户及其套餐（设备/并发/月流量上限）与当月用量。"
                     "回答“有几个客户/谁的额度快满了”。",
                     json::object(), json::array()));
    arr.push_back(fn("billing_summary",
                     "按租户的费用试算（用量×价目，单位 1e-6 元）。回答“这个月大概多少钱”。",
                     {{"days", {{"type", "integer"}, {"description", "最近天数，1-90，默认 30"}}},
                      {"tenant_id", {{"type", "integer"}, {"description", "只看该租户，0=全部"}}}},
                     json::array()));
    arr.push_back(fn("list_accounts",
                     "接入账号（客户侧）：用户名、租户、状态、令牌数、最近使用。"
                     "回答“有哪些客户账号/谁被停用”。",
                     {{"q", {{"type", "string"}, {"description", "按用户名或展示名搜索"}}}},
                     json::array()));
    arr.push_back(fn("list_users",
                     "管理台账号：用户名、角色、状态、所属权限组。回答“谁有管理台账号/谁是管理员”。",
                     json::object(), json::array()));
    arr.push_back(fn("list_permission_groups",
                     "权限组：勾选的资源键、设备范围、端口范围、成员数。"
                     "回答“谁能做什么/这个组给了什么权限”。",
                     json::object(), json::array()));
    arr.push_back(fn("list_certs",
                     "证书台账：设备身份、签发/到期时间、状态（valid/expiring/expired/revoked）。"
                     "回答“哪些证书快过期/有没有被吊销”。",
                     json::object(), json::array()));
    arr.push_back(fn("list_relays",
                     "中继下发列表：地址、名称、优先级顺序。回答“设备会连哪台 relay/故障切换顺序”。",
                     json::object(), json::array()));
    arr.push_back(fn("list_files",
                     "文件仓库某一层的条目（目录/文件、大小）。回答“仓库里有没有某个包/文件”。",
                     {{"dir", {{"type", "string"},
                               {"description", "相对仓库根的目录，如 packages/agent；空=根"}}}},
                     json::array()));
    // 写操作只“提议”：生成一个待确认的 operation，绝不在工具里执行
    arr.push_back(fn(
        "propose_exec",
        "当用户明确要求对设备做变更（重启服务、清理文件、跑修复/巡检命令）时调用。"
        "只会生成一个待用户确认的作业，不会执行；返回 id/风险/是否需要审批。",
        {{"devid", {{"type", "string"}, {"description", "目标设备 ID"}}},
         {"argv", {{"type", "array"}, {"items", {{"type", "string"}}},
                    {"description", "命令参数数组，不经过 shell；例如 [\"systemctl\",\"restart\",\"nginx\"]"}}},
         {"reason", {{"type", "string"}, {"description", "为什么要这么做，一句话，会显示给用户"}}},
         {"timeout_ms", {{"type", "integer"}, {"description", "1000-30000，默认 30000"}}},
         {"max_bytes", {{"type", "integer"}, {"description", "输出上限，默认 65536"}}}},
        json::array({"devid", "argv"})));
    arr.push_back(fn(
        "draft_playbook",
        "把排障结论固化成自愈规则草稿（不落库、不启用）：什么事件、哪类设备、执行什么、怎么复核。"
        "用户确认后由页面创建为停用规则。",
        {{"name", {{"type", "string"}, {"description", "规则名，例如 磁盘告警清理"}}},
         {"event", {{"type", "string"}, {"enum", {"device.online", "device.offline", "task.failed", "cert.expiring"}}}},
         {"devid_glob", {{"type", "string"}, {"description", "设备通配，默认 *"}}},
         {"argv", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "触发后执行的命令"}}},
         {"verify_argv", {{"type", "array"}, {"items", {{"type", "string"}}},
                          {"description", "复核命令，exit 0 视为成功，可空"}}},
         {"reason", {{"type", "string"}, {"description", "适用场景，一句话"}}}},
        json::array({"name", "event", "argv"})));
    return arr;
}

// 每个工具要求的资源键。列出来而不是塞进 schema，避免把权限信息发给模型。
static const char* toolPerm(const std::string& name) {
    if (name == "usage_summary") return "usage.read";
    if (name == "billing_summary") return "billing.read";
    if (name == "list_tenants") return "tenant.read";
    if (name == "list_tasks") return "dist.read";
    if (name == "list_accounts" || name == "list_users") return "account.read";
    if (name == "list_permission_groups") return "group.read";
    if (name == "list_certs") return "cert.read";
    if (name == "list_relays") return "relay.read";
    if (name == "list_files") return "repo.read";
    if (name == "propose_exec") return "device.exec";
    if (name == "draft_playbook") return "playbook.write";
    return "device.view";   // 设备/会话/客户端/平台总览/审计/作业/自愈
}

// 只把当前账号真正能用的工具交给模型：少一个工具就少一次“没权限”的往返，
// 也不会让模型以为它能碰费率、证书或别人的账号。
json toolDefsFor(const AiActor& a) {
    json out = json::array();
    for (auto& t : toolDefs()) {
        std::string n = t["function"].value("name", std::string());
        if (aiCan(a, toolPerm(n))) out.push_back(t);
    }
    return out;
}

bool aiRunToolIn(const AdminDeps& d, const AiActor& a, const std::string& name, const json& args,
                            std::string& out, std::string& err) {
    // 权限按工具逐个判定（toolDefsFor 已经过滤过一次，这里仍然要查：
    // 模型可以编造工具名，不能指望它只用列表里的）。
    if (!aiCan(a, toolPerm(name))) {
        err = std::string("当前账号没有 ") + toolPerm(name) + " 权限，无法使用 " + name;
        return false;
    }
    auto owns = [&](const std::string& devid) {
        if (a.super || a.all_devices) {
            if (!a.is_client) return true;
        }
        if (a.is_client) {
            long long t = 0;
            if (!d.db->deviceTenant(devid, t) || t != a.tenant_id) return false;
        }
        if (a.super || a.all_devices) return true;
        return a.devices.count(devid) > 0;
    };

    if (name == "list_devices") {
        bool online_only = args.value("online_only", false);
        json online = json::parse(callRelayVia(d, [d]() { return d.relay->onlineAgentDevids(); }),
                                  nullptr, false);
        std::set<std::string> on;
        if (online.is_array()) {
            for (auto& one : online) {
                if (one.is_string()) on.insert(one.get<std::string>());
            }
        }
        std::vector<std::string> all;
        d.db->deviceList(all);
        json arr = json::array();
        for (const auto& dev : all) {
            if (!owns(dev)) continue;
            bool is_on = on.count(dev) > 0;
            if (online_only && !is_on) continue;
            json item;
            item["devid"] = dev;
            item["online"] = is_on;
            long long t = 1;
            if (d.db->deviceTenant(dev, t)) item["tenant_id"] = t;
            if (is_on) {
                std::string ver = callRelayVia(d, [d, dev]() { return d.relay->agentVersion(dev.c_str()); });
                std::string arch = callRelayVia(d, [d, dev]() { return d.relay->agentArch(dev.c_str()); });
                if (!ver.empty()) item["version"] = ver;
                if (!arch.empty()) item["arch"] = arch;
            }
            arr.push_back(item);
        }
        json r;
        r["total"] = (int)arr.size();
        r["online"] = (int)on.size();
        r["devices"] = arr;
        out = r.dump();
        return true;
    }

    if (name == "device_detail" || name == "device_metrics") {
        std::string devid = args.value("devid", std::string());
        if (devid.empty()) {
            err = "缺少 devid";
            return false;
        }
        if (!owns(devid)) {
            err = "设备不在授权范围内: " + devid;
            return false;
        }
        if (name == "device_metrics") {
            int hours = args.value("hours", 6);
            if (hours < 1) hours = 1;
            if (hours > 168) hours = 168;
            long long to = AdminDb::nowMs();
            long long from = to - (long long)hours * 3600 * 1000;
            if (!d.relay) {
                err = "采样曲线不可用";
                return false;
            }
            static const char* kSeries[] = {"cpu", "mem", "load"};
            struct PendingQuery {
                std::string name;
                uint32_t rid;
            };
            std::vector<PendingQuery> pending;
            for (const char* sn : kSeries) {
                json q;
                q["series"] = sn;
                q["since_ts"] = from;
                uint32_t rid = 0;
                std::string e;
                std::string ok = callRelayVia(d, [d, &devid, &q, &rid, &e]() {
                    return d.relay->startMetricQuery(devid.c_str(), q.dump(), rid, e) ? "1" : "0";
                });
                if (ok != "1") {
                    err = e.empty() ? "设备离线，无法查询采样曲线" : e;
                    return false;
                }
                pending.push_back({sn, rid});
            }
            std::vector<std::string> results(pending.size());
            size_t remaining = pending.size();
            for (int i = 0; i < 30 && remaining > 0; ++i) {
                usleep(100000);
                for (size_t j = 0; j < pending.size(); ++j) {
                    if (!results[j].empty()) continue;
                    uint32_t rid = pending[j].rid;
                    std::string data = callRelayVia(
                        d, [d, rid]() { return d.relay->takeMetricData(rid); });
                    if (!data.empty()) {
                        results[j] = std::move(data);
                        --remaining;
                    }
                }
            }
            auto round2 = [](double v) { return std::round(v * 100.0) / 100.0; };
            json seriesOut = json::object();
            for (size_t j = 0; j < pending.size(); ++j) {
                const std::string& data = results[j];
                if (data.empty()) continue;
                std::string body;
                if (data[0] == '\1' && data.size() > 1) {
                    if (!gzipDecompress(data.data() + 1, data.size() - 1, body)) continue;
                } else if (data[0] == '\0') {
                    body = data.substr(1);
                } else {
                    body = data;
                }
                json sj = json::parse(body, nullptr, false);
                if (sj.is_discarded() || !sj.is_object()) continue;

                std::vector<std::pair<long long, double>> vals;
                if (sj.contains("points") && sj["points"].is_array()) {
                    for (auto& p : sj["points"]) {
                        if (!p.is_object() || !p.contains("ts") || !p["ts"].is_number()) continue;
                        long long ts = p["ts"].get<long long>();
                        if (ts <= 0) continue;
                        double v = p.contains("v") && p["v"].is_number() ? p["v"].get<double>() : 0.0;
                        vals.emplace_back(ts, v);
                    }
                }
                json so = json::object();
                if (pending[j].name == "cpu") so["unit"] = "%";
                else if (pending[j].name == "mem") so["unit"] = "%";
                else if (pending[j].name == "load") so["unit"] = "load1";
                so["count"] = (int)vals.size();
                if (!vals.empty()) {
                    double sum = 0, mn = vals[0].second, mx = vals[0].second;
                    for (const auto& p : vals) {
                        sum += p.second;
                        if (p.second < mn) mn = p.second;
                        if (p.second > mx) mx = p.second;
                    }
                    so["from_ts"] = vals.front().first;
                    so["to_ts"] = vals.back().first;
                    so["min"] = round2(mn);
                    so["max"] = round2(mx);
                    so["avg"] = round2(sum / (double)vals.size());
                    // 最多 30 个桶，避免大结果被上下文截断；points 为 [ts_ms, 平均值]
                    size_t nb = std::min<size_t>(30, vals.size());
                    json buckets = json::array();
                    for (size_t b = 0; b < nb; ++b) {
                        size_t lo = b * vals.size() / nb;
                        size_t hi = (b + 1) * vals.size() / nb;
                        double bsum = 0;
                        long long bts = 0;
                        for (size_t i = lo; i < hi; ++i) {
                            bsum += vals[i].second;
                            bts += vals[i].first;
                        }
                        size_t n = hi > lo ? hi - lo : 1;
                        json pair = json::array();
                        pair.push_back(bts / (long long)n);
                        pair.push_back(round2(bsum / (double)n));
                        buckets.push_back(std::move(pair));
                    }
                    so["points"] = std::move(buckets);
                } else {
                    so["points"] = json::array();
                }
                seriesOut[pending[j].name] = std::move(so);
            }
            json r;
            r["devid"] = devid;
            r["hours"] = hours;
            r["series"] = std::move(seriesOut);
            r["note"] = "数据来自设备端采样环形缓冲（不是管理面历史库）；points 为 [ts_ms, 平均值]，"
                         "最多 30 个等分桶；设备离线或超出缓冲窗口的点不可查";
            out = r.dump();
            return true;
        }
        // 详情：只用 relay 的公开查询，不依赖 api_agents.cpp 里的 static 辅助
        std::string body = callRelayVia(d, [d, &devid]() {
            json j;
            j["devid"] = devid;
            DeviceState st;
            bool online = d.relay->deviceState(devid.c_str(), st);
            j["online"] = online;
            if (online) {
                uint64_t now = d.relay->nowMs();
                j["peer_proto"] = st.peer_proto;
                j["connected_ms"] = now > st.connected_at_ms ? (long long)(now - st.connected_at_ms) : 0;
                j["remote_addr"] = st.remote_addr;
                j["streams"] = st.streams;
                j["bytes_in"] = (long long)st.bytes_in;
                j["bytes_out"] = (long long)st.bytes_out;
            }
            std::string ver = d.relay->agentVersion(devid.c_str());
            if (!ver.empty()) j["version"] = ver;
            std::string arch = d.relay->agentArch(devid.c_str());
            if (!arch.empty()) j["arch"] = arch;
            j["caps_ports"] = d.relay->agentPorts(devid.c_str());
            j["caps_proc"] = d.relay->agentProcCap(devid.c_str());
            j["caps_exec"] = d.relay->agentExecCap(devid.c_str());
            bool full = false;
            uint64_t ts = 0;
            std::string si_json = d.relay->sysinfoLastOf(devid.c_str(), &full, &ts);
            if (!si_json.empty()) {
                json si = json::parse(si_json, nullptr, false);
                if (!si.is_discarded()) j["sysinfo"] = si;
                j["sysinfo_age_ms"] = ts > 0 ? (long long)(d.relay->nowMs() - ts) : 0;
            }
            return j.dump();
        });
        out = body;
        return true;
    }

    if (name == "recent_audit") {
        int limit = args.value("limit", 20);
        if (limit < 1) limit = 1;
        if (limit > 50) limit = 50;
        std::string prefix = args.value("action_prefix", std::string());
        json arr = json::parse(d.audit->tailJson(limit * 4), nullptr, false);   // 留过滤余量
        json keep = json::array();
        if (arr.is_array()) {
            for (auto& e : arr) {
                if (!e.is_object()) continue;
                std::string act = e.value("action", std::string());
                if (!prefix.empty() && act.rfind(prefix, 0) != 0) continue;
                // 受限账号只看自己设备相关的记录
                if (!a.super && !a.all_devices) {
                    std::string tt = e.value("target_type", std::string());
                    std::string tid = e.value("target_id", std::string());
                    if (tt == "device" && !owns(tid)) continue;
                    if (tt != "device") continue;
                }
                keep.push_back(e);
                if ((int)keep.size() >= limit) break;
            }
        }
        out = keep.dump();
        return true;
    }

    if (name == "recent_operations") {
        int limit = args.value("limit", 20);
        if (limit < 1) limit = 1;
        if (limit > 50) limit = 50;
        std::string devid = args.value("devid", std::string());
        if (!devid.empty() && !owns(devid)) {
            err = "设备不在授权范围内: " + devid;
            return false;
        }
        std::string js;
        if (!d.db->opsList(devid, std::string(), limit, js)) {
            err = "查询失败";
            return false;
        }
        json doc = json::parse(js, nullptr, false);
        if (!doc.is_discarded() && doc.contains("items") && (!a.super && !a.all_devices)) {
            json keep = json::array();
            for (auto& x : doc["items"]) {
                if (owns(x.value("target_id", std::string()))) keep.push_back(x);
            }
            doc["items"] = keep;
        }
        out = doc.is_discarded() ? js : doc.dump();
        return true;
    }

    if (name == "usage_summary") {
        if (!aiCan(a, "usage.read")) {
            err = "当前账号没有 usage.read 权限";
            return false;
        }
        int days = args.value("days", 7);
        if (days < 1) days = 1;
        if (days > 90) days = 90;
        long long tenant_id = args.value("tenant_id", (long long)0);
        if (a.is_client) tenant_id = a.tenant_id;
        char from[16], to[16];
        time_t now = time(nullptr);
        struct tm tmv;
        localtime_r(&now, &tmv);
        strftime(to, sizeof(to), "%Y-%m-%d", &tmv);
        time_t back = now - (time_t)(days - 1) * 86400;
        localtime_r(&back, &tmv);
        strftime(from, sizeof(from), "%Y-%m-%d", &tmv);
        std::string js;
        std::string e;
        if (!d.db->usageQuery(from, to, std::string(), std::string(), std::string(), tenant_id, true, js, e)) {
            err = e.empty() ? "查询失败" : e;
            return false;
        }
        out = js;
        return true;
    }

    if (name == "list_playbooks") {
        std::string js;
        if (!d.db->playbookList(js)) {
            err = "查询失败";
            return false;
        }
        json doc = json::parse(js, nullptr, false);
        std::string fires;
        d.db->playbookFires(10, fires);
        json r;
        r["playbooks"] = doc.is_discarded() ? json::array() : doc.value("items", json::array());
        json fj = json::parse(fires, nullptr, false);
        r["recent_fires"] = fj.is_discarded() ? json::array() : fj.value("items", json::array());
        out = r.dump();
        return true;
    }

    if (name == "platform_overview") {
        // relay 线程只做一次原始快照（不碰 DB），过滤放到管理面线程
        std::string raw = callRelayVia(d, [d]() {
            json j;
            json agents = json::array();
            for (const auto& d : d.relay->deviceBriefs()) {
                json x;
                x["devid"] = d.devid;
                x["streams"] = d.streams;
                x["bytes_in"] = (long long)d.bytes_in;
                x["bytes_out"] = (long long)d.bytes_out;
                agents.push_back(x);
            }
            json clients = json::array();
            for (const auto& c : d.relay->clientStates()) {
                if (c.internal) continue;
                json x;
                x["user"] = c.user;
                x["devids"] = c.devids;
                x["bytes_in"] = (long long)c.bytes_in;
                x["bytes_out"] = (long long)c.bytes_out;
                clients.push_back(x);
            }
            j["agents"] = agents;
            j["clients"] = clients;
            RelayTotals tot = d.relay->totals();
            j["uptime_ms"] = (long long)tot.uptime_ms;
            j["mtls"] = (bool)tot.mtls;
            j["allow_all"] = (bool)tot.allow_all;
            return j.dump();
        });
        json r = json::parse(raw, nullptr, false);
        if (r.is_discarded()) {
            err = "查询失败";
            return false;
        }
        bool scoped = !(a.super || a.all_devices);
        int nagent = 0, nstream = 0, nclient = 0;
        long long bin = 0, bout = 0;
        for (auto& x : r["agents"]) {
            if (!owns(x.value("devid", std::string()))) continue;
            nagent++;
            nstream += x.value("streams", 0);
            bin += x.value("bytes_in", (long long)0);
            bout += x.value("bytes_out", (long long)0);
        }
        for (auto& c : r["clients"]) {
            bool rel = !scoped;
            for (auto& d : c["devids"]) {
                if (d.is_string() && owns(d.get<std::string>())) {
                    rel = true;
                    break;
                }
            }
            if (!rel) continue;
            nclient++;
            bin += c.value("bytes_in", (long long)0);
            bout += c.value("bytes_out", (long long)0);
        }
        json o;
        o["version"] = hv_version();
        o["uptime_ms"] = r.value("uptime_ms", (long long)0);
        o["mtls"] = r.value("mtls", false);
        o["allow_all"] = r.value("allow_all", false);
        o["agents_online"] = nagent;
        o["clients_online"] = nclient;
        o["streams"] = nstream;
        o["bytes_in"] = bin;
        o["bytes_out"] = bout;
        o["scoped"] = scoped;
        json al = json::parse(alertStatusJsonIn(d), nullptr, false);
        if (!al.is_discarded()) o["alerts"] = al;
        out = o.dump();
        return true;
    }

    if (name == "list_streams") {
        std::string only = args.value("devid", std::string());
        if (!only.empty() && !owns(only)) {
            err = "设备不在授权范围内: " + only;
            return false;
        }
        std::string raw = callRelayVia(d, [d]() {
            json arr = json::array();
            for (const auto& st : d.relay->streamStates()) {
                json x;
                x["devid"] = st.c_devid;
                x["user"] = st.a_user;
                x["state"] = st.state;
                x["opened_at_ms"] = (long long)st.opened_at_ms;
                x["bytes_up"] = (long long)st.bytes_up;
                x["bytes_down"] = (long long)st.bytes_down;
                arr.push_back(x);
            }
            return arr.dump();
        });
        json arr = json::parse(raw, nullptr, false);
        json keep = json::array();
        if (arr.is_array()) {
            for (auto& x : arr) {
                std::string d = x.value("devid", std::string());
                if (!owns(d)) continue;
                if (!only.empty() && d != only) continue;
                keep.push_back(x);
            }
        }
        json o;
        o["count"] = (int)keep.size();
        o["streams"] = keep;
        out = o.dump();
        return true;
    }

    if (name == "list_clients") {
        bool scoped = !(a.super || a.all_devices);
        std::string raw = callRelayVia(d, [d]() {
            json arr = json::array();
            for (const auto& c : d.relay->clientStates()) {
                if (c.internal) continue;
                json x;
                x["user"] = c.user;
                x["remote_addr"] = c.remote_addr;
                x["devids"] = c.devids;
                x["bytes_in"] = (long long)c.bytes_in;
                x["bytes_out"] = (long long)c.bytes_out;
                arr.push_back(x);
            }
            return arr.dump();
        });
        json arr = json::parse(raw, nullptr, false);
        json keep = json::array();
        if (arr.is_array()) {
            for (auto& x : arr) {
                bool rel = !scoped;
                for (auto& d : x["devids"]) {
                    if (d.is_string() && owns(d.get<std::string>())) {
                        rel = true;
                        break;
                    }
                }
                if (!rel) continue;
                keep.push_back(x);
            }
        }
        json o;
        o["count"] = (int)keep.size();
        o["clients"] = keep;
        out = o.dump();
        return true;
    }

    if (name == "list_tasks") {
        std::string status = args.value("status", std::string("all"));
        if (status == "all") status.clear();
        int limit = args.value("limit", 20);
        if (limit < 1) limit = 1;
        if (limit > 50) limit = 50;
        std::string js;
        int total = 0;
        if (!d.db->distList(status, std::string(), std::string(), std::string(),
                          std::vector<std::string>(), std::string("created_ms"), -1, 1, limit, js,
                          total)) {
            err = "查询失败";
            return false;
        }
        json arr = json::parse(js, nullptr, false);
        if (arr.is_discarded()) {
            err = "查询失败";
            return false;
        }
        json keep = json::array();
        for (auto& x : arr) {
            if (!owns(x.value("devid", std::string()))) continue;
            json y;
            y["id"] = x.value("id", (long long)0);
            y["batch_id"] = x.value("batch_id", std::string());
            y["devid"] = x.value("devid", std::string());
            y["kind"] = x.value("kind", std::string());
            y["file"] = x.value("file_name", std::string());
            y["status"] = x.value("status", std::string());
            y["retry"] = x.value("retry_count", 0);
            if (x.contains("target_version")) y["target_version"] = x["target_version"];
            if (x.contains("error") && x["error"].is_string() && !x["error"].get<std::string>().empty())
                y["error"] = x["error"];
            y["created_ms"] = x.value("created_ms", (long long)0);
            keep.push_back(y);
        }
        json o;
        o["total"] = total;
        o["shown"] = (int)keep.size();
        o["tasks"] = keep;
        out = o.dump();
        return true;
    }

    if (name == "list_tenants") {
        std::string js;
        if (!d.db->tenantList(js)) {
            err = "查询失败";
            return false;
        }
        json doc = json::parse(js, nullptr, false);
        if (doc.is_discarded()) {
            err = "查询失败";
            return false;
        }
        json items = doc.value("items", json::array());
        if (a.is_client) {
            // 接入令牌只看自己所属的租户（与 /api/v1/tenants 一致）
            json keep = json::array();
            for (auto& t : items)
                if (t.value("id", (long long)0) == a.tenant_id) keep.push_back(t);
            items = keep;
        }
        json o;
        o["items"] = items;
        out = o.dump();
        return true;
    }

    if (name == "billing_summary") {
        int days = args.value("days", 30);
        if (days < 1) days = 1;
        if (days > 90) days = 90;
        long long tenant_id = args.value("tenant_id", (long long)0);
        if (a.is_client) tenant_id = a.tenant_id;
        char from[16], to[16];
        time_t now = time(nullptr);
        struct tm tmv;
        localtime_r(&now, &tmv);
        strftime(to, sizeof(to), "%Y-%m-%d", &tmv);
        time_t back = now - (time_t)(days - 1) * 86400;
        localtime_r(&back, &tmv);
        strftime(from, sizeof(from), "%Y-%m-%d", &tmv);
        std::string js;
        std::string e;
        if (!d.db->billingSummary(from, to, tenant_id, js, e)) {
            err = e.empty() ? "查询失败" : e;
            return false;
        }
        out = js;
        return true;
    }

    if (name == "list_accounts") {
        std::string q = args.value("q", std::string());
        std::string js;
        if (!d.db->clientAccountList(q, js)) {
            err = "查询失败";
            return false;
        }
        json arr = json::parse(js, nullptr, false);
        if (arr.is_discarded()) {
            err = "查询失败";
            return false;
        }
        json keep = json::array();
        for (auto& x : arr) {
            if (a.is_client && x.value("tenant_id", (long long)1) != a.tenant_id) continue;
            json y;
            y["id"] = x.value("id", (long long)0);
            y["username"] = x.value("username", std::string());
            if (x.contains("display_name")) y["display_name"] = x["display_name"];
            y["status"] = x.value("status", std::string());
            y["tenant_id"] = x.value("tenant_id", (long long)1);
            y["tokens"] = x.value("token_count", 0);
            y["last_used_ms"] = x.value("last_used_ms", (long long)0);
            keep.push_back(y);
        }
        json o;
        o["count"] = (int)keep.size();
        o["accounts"] = keep;
        out = o.dump();
        return true;
    }

    if (name == "list_users") {
        if (a.is_client) {
            // 控制台账号不对接入令牌暴露（和 /permission/subjects 一致）
            err = "接入令牌看不到管理台账号";
            return false;
        }
        std::vector<DbUser> users;
        if (!d.db->listUsers(users)) {
            err = "查询失败";
            return false;
        }
        json arr = json::array();
        for (const auto& u : users) {
            json y;
            y["id"] = u.id;
            y["username"] = u.username;
            y["role"] = u.role;
            y["status"] = u.status;
            std::vector<long long> gids;
            if (d.db->permGroupsOfUser(u.id, gids)) {
                y["groups"] = (int)gids.size();
                y["group_ids"] = gids;
            }
            arr.push_back(y);
        }
        json o;
        o["count"] = (int)arr.size();
        o["users"] = arr;
        out = o.dump();
        return true;
    }

    if (name == "list_permission_groups") {
        std::string js;
        if (!d.db->permGroups(js)) {
            err = "查询失败";
            return false;
        }
        json arr = json::parse(js, nullptr, false);
        if (arr.is_discarded()) {
            err = "查询失败";
            return false;
        }
        json keep = json::array();
        for (auto& g : arr) {
            json y;
            y["id"] = g.value("id", (long long)0);
            y["name"] = g.value("name", std::string());
            y["builtin_key"] = g.value("builtin_key", std::string());
            y["super"] = g.value("super", false);
            y["all_devices"] = g.value("all_devices", false);
            y["ports"] = g.value("ports", std::string());
            y["members"] = g.value("member_count", 0);
            y["devices"] = g.value("device_count", 0);
            y["resources"] = g.value("resources", json::array());
            keep.push_back(y);
        }
        json o;
        o["count"] = (int)keep.size();
        o["groups"] = keep;
        out = o.dump();
        return true;
    }

    if (name == "list_certs") {
        json arr = json::parse(certsJson(d), nullptr, false);
        if (arr.is_discarded()) {
            err = "查询失败";
            return false;
        }
        // 只保留状态摘要 + 快到期/失效的条目，避免台账把上下文撑满
        int valid = 0, expiring = 0, expired = 0, revoked = 0;
        json bad = json::array();
        for (auto& c : arr) {
            std::string st = c.value("status", std::string());
            if (st == "valid") valid++;
            else if (st == "expiring") expiring++;
            else if (st == "expired") expired++;
            else if (st == "revoked") revoked++;
            if (st != "valid") bad.push_back(c);
        }
        json o;
        o["valid"] = valid;
        o["expiring"] = expiring;
        o["expired"] = expired;
        o["revoked"] = revoked;
        o["attention"] = bad;
        out = o.dump();
        return true;
    }

    if (name == "list_relays") {
        std::string js;
        if (!d.db->relayListJson(js)) {
            err = "查询失败";
            return false;
        }
        out = js;
        return true;
    }

    if (name == "list_files") {
        std::string dir = args.value("dir", std::string());
        out = repoListJsonIn(d, dir, 200);
        return true;
    }

    if (name == "propose_exec") {
        if (!aiCan(a, "device.exec")) {
            err = "当前账号没有 device.exec 权限，不能生成变更作业";
            return false;
        }
        std::string devid = args.value("devid", std::string());
        if (devid.empty()) {
            err = "缺少 devid";
            return false;
        }
        if (!owns(devid)) {
            err = "设备不在授权范围内: " + devid;
            return false;
        }
        std::vector<std::string> argv;
        if (args.contains("argv") && args["argv"].is_array()) {
            for (auto& v : args["argv"]) {
                if (!v.is_string()) {
                    err = "argv 必须是字符串数组";
                    return false;
                }
                argv.push_back(v.get<std::string>());
            }
        }
        if (argv.empty()) {
            err = "argv 不能为空";
            return false;
        }
        // 设备没开受控执行时，作业发下去必然失败；提前说清楚比让用户点两下更好
        std::string caps = callRelayVia(d, 
            [d, &devid]() { return std::to_string(d.relay->agentExecCap(devid.c_str())); });
        int cap = atoi(caps.c_str());
        if (cap != 1) {
            err = "设备 " + devid +
                  " 未启用受控执行（agent 需要配置 --allow-exec），无法生成可执行作业";
            return false;
        }
        long long id = 0;
        std::string opjs, e2;
        std::string actor = "ai:assistant|" + a.label;
        if (!opsCreateExecPlanIn(d, actor, "ai", devid, argv, std::string(),
                               args.value("timeout_ms", 30000),
                               args.value("max_bytes", (long long)65536), std::string(), id, opjs,
                               e2)) {
            err = e2.empty() ? "生成作业失败" : e2;
            return false;
        }
        json op = json::parse(opjs, nullptr, false);
        int risk = op.is_discarded() ? 2 : op.value("risk", 2);
        json r;
        r["id"] = id;
        r["devid"] = devid;
        r["argv"] = argv;
        r["risk"] = risk;
        r["status"] = op.is_discarded() ? std::string("planned")
                                        : op.value("status", std::string("planned"));
        r["plan_hash"] = op.is_discarded() ? std::string()
                                           : op.value("plan_hash", std::string());
        r["need_approval"] = r["status"] == "pending_approval";
        r["reason"] = args.value("reason", std::string());
        r["hint"] = "作业已生成，尚未执行：需要用户在对话里点确认（必要时还要另一账号批准）";
        aiAudit(*d.audit, actor, "ai.propose", "device", devid, "ok",
                "op=" + std::to_string(id) + " risk=" + std::to_string(risk) + " cmd=" +
                    (argv.empty() ? std::string() : argv[0]),
                std::to_string(id));
        out = r.dump();
        return true;
    }

    if (name == "draft_playbook") {
        if (!aiCan(a, "playbook.write")) {
            err = "当前账号没有 playbook.write 权限，不能创建规则草稿";
            return false;
        }
        std::string ev = args.value("event", std::string());
        static const char* kEvents[] = {"device.online", "device.offline", "task.failed",
                                        "cert.expiring"};
        bool ok_ev = false;
        for (const char* k : kEvents)
            if (ev == k) ok_ev = true;
        if (!ok_ev) {
            err = "event 只能是 device.online / device.offline / task.failed / cert.expiring";
            return false;
        }
        std::vector<std::string> argv;
        if (args.contains("argv") && args["argv"].is_array()) {
            for (auto& v : args["argv"])
                if (v.is_string()) argv.push_back(v.get<std::string>());
        }
        if (argv.empty()) {
            err = "argv 不能为空";
            return false;
        }
        std::vector<std::string> verify;
        if (args.contains("verify_argv") && args["verify_argv"].is_array()) {
            for (auto& v : args["verify_argv"])
                if (v.is_string()) verify.push_back(v.get<std::string>());
        }
        std::string nm = args.value("name", std::string("AI 规则"));
        if (nm.size() > 64) nm = nm.substr(0, 64);
        std::string glob = args.value("devid_glob", std::string("*"));
        if (glob.empty() || glob.size() > 128) glob = "*";
        json d;
        d["name"] = nm;
        d["event"] = ev;
        d["devid_glob"] = glob;
        d["argv"] = argv;
        d["verify_argv"] = verify;
        d["note"] = args.value("reason", std::string("由 AI 助手生成"));
        json r;
        r["draft"] = d;
        r["risk"] = opsArgvRiskIn(argv);
        r["hint"] = "草稿不会自动生效：用户在页面上创建后默认停用，需要显式启用";
        out = r.dump();
        return true;
    }

    err = "未知工具: " + name;
    return false;
}

// ---------------------------------------------------------------- 对话
