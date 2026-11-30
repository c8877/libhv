// 设备信息查询：sysinfo / net / scan / nmap / diag / storage / procs。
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
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>

using nlohmann::json;

int handleAgentSysinfo(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    bool inc = ctx->param("mode") == "inc";
    std::string cached;
    uint64_t cache_ts = 0;
    cached = callRelayVia(d, [d, &devid, &cache_ts]() { return d.relay->sysinfoOf(devid.c_str(), &cache_ts); });
    if (cached.empty()) inc = false;
    bool online = callRelayVia(d, [d, &devid]() {
                      return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    // 离线（或还没拿到实时缓存）时回「最后一次全量快照」。实时缓存 sysinfoOf 在断开时
    // 就清了，这里必须回落到 sysinfoLastOf，否则设备一断线详情页立刻 404。
    // 增量帧只带部分字段，不能当全量返回，所以只认 full=true 的快照。
    auto offlineBody = [&](uint64_t& ts) -> std::string {
        if (!cached.empty()) { ts = cache_ts; return cached; }
        bool full = true;
        uint64_t lts = 0;
        std::string last = callRelayVia(d, [d, &devid, &full, &lts]() {
            return d.relay->sysinfoLastOf(devid.c_str(), &full, &lts);
        });
        if (last.empty() || !full) return std::string();
        ts = lts;
        return last;
    };
    if (!online) {
        // 设备离线：直接回缓存，不为一个不可能到达的请求等待
        uint64_t ts = 0;
        std::string body = offlineBody(ts);
        if (body.empty()) {
            ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
            ctx->send("{\"error\":\"device offline or no response\"}");
            return HTTP_STATUS_NOT_FOUND;
        }
        ctx->send("{\"ts\":" + std::to_string(ts) + ",\"mode\":\"full\",\"cached\":true,\"sysinfo\":" + body + "}");
        return HTTP_STATUS_OK;
    }

    uint64_t start_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    bool sent = callRelayVia(d, [d, &devid, inc]() {
                    return d.relay->sendSysinfoReq(devid.c_str(), inc ? 1 : 0) ? std::string("1") : std::string("0");
                }) == "1";
    if (!sent) {
        uint64_t ts = 0;
        std::string body = offlineBody(ts);
        if (body.empty()) {
            ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
            ctx->send("{\"error\":\"device offline or no response\"}");
            return HTTP_STATUS_NOT_FOUND;
        }
        ctx->send("{\"ts\":" + std::to_string(ts) + ",\"mode\":\"full\",\"cached\":true,\"sysinfo\":" + body + "}");
        return HTTP_STATUS_OK;
    }

    // 等 agent 回帧最多 sysinfo_wait_ms。管理台只有一个 HTTP 线程，这里不能阻塞，
    // 否则一个慢设备会卡住整个管理台；放到线程池等，回帧后直接写响应。
    int wait_ms = d.settings->intOf("proxy.sysinfo_wait_ms", 2000);
    if (wait_ms < 0) wait_ms = 0;
    hv::async([d, ctx, devid, inc, cached, cache_ts, start_ms, wait_ms]() {
        std::string js;
        uint64_t ts = 0;
        // 只认「本次请求之后」的采样；拿到的旧值丢掉继续等
        if (!device_poll::pollUntil(device_poll::kFastMs, wait_ms, [d, &devid, &js, &ts, start_ms]() {
                js = callRelayVia(d, [d, &devid, &ts]() { return d.relay->sysinfoOf(devid.c_str(), &ts); });
                return !js.empty() && ts >= start_ms;
            })) {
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
        std::string last = callRelayVia(d, [d, &devid, &last_full, &last_ts]() { return d.relay->sysinfoLastOf(devid.c_str(), &last_full, &last_ts); });
        if (inc && !stale && !last.empty() && !last_full) {
            ctx->send("{\"ts\":" + std::to_string(last_ts) + ",\"mode\":\"inc\",\"sysinfo\":" + last + "}");
            return;
        }
        ctx->send("{\"ts\":" + std::to_string(ts) + ",\"mode\":\"full\"" + (stale ? ",\"cached\":true" : "") +
                  ",\"sysinfo\":" + js + "}");
    });
    return HTTP_STATUS_NEXT;
}

int handleAgentNet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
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
        bool hit = callRelayVia(d, [d, &key, &cj, &cts]() {
                       return d.relay->netCacheGet(key, 3000, cj, cts) ? std::string("1") : std::string("0");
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

    bool online = callRelayVia(d, [d, &devid]() {
                      return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        // 离线时给最后一次快照，不限制时长，前端会标出数据时间
        std::string cj;
        uint64_t cts = 0;
        bool hit = callRelayVia(d, [d, &key, &cj, &cts]() {
                       return d.relay->netCacheGet(key, ~0ULL, cj, cts) ? std::string("1") : std::string("0");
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
    callRelayVia(d, [d, &devid, &cap]() {
        cap = d.relay->agentNetCap(devid.c_str());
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
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startNetQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                   : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }

    int wait_ms = d.settings->intOf("proxy.net_wait_ms", 3000);
    if (wait_ms < 0) wait_ms = 0;
    hv::async([d, ctx, key, rid, wait_ms]() {
        std::string js;
        device_poll::pollUntil(device_poll::kFastMs, wait_ms, [d, &js, rid]() {
            js = callRelayVia(d, [d, rid]() { return d.relay->takeNetResult(rid); });
            return !js.empty();
        });
        if (js.empty()) {
            std::string cj;
            uint64_t cts = 0;
            bool hit = callRelayVia(d, [d, &key, &cj, &cts]() {
                           return d.relay->netCacheGet(key, ~0ULL, cj, cts) ? std::string("1") : std::string("0");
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
        callRelayVia(d, [d, &key, &js]() {
            d.relay->netCachePut(key, js);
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
int handleAgentScan(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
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

    bool online = callRelayVia(d, [d, &devid]() {
                      return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device offline\"}");
        return HTTP_STATUS_OK;
    }
    int cap = -1;
    callRelayVia(d, [d, &devid, &cap]() {
        cap = d.relay->agentScanCap(devid.c_str());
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
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startScanQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                    : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_OK;
    }

    // /24 单端口在板子上通常几秒，给 20s 上限；扫描本身在 agent 的查询线程里跑
    hv::async([d, ctx, rid, devid, port, cidr]() {
        std::string js;
        device_poll::pollUntil(device_poll::kFastMs, 20000, [d, &js, rid]() {
            js = callRelayVia(d, [d, rid]() { return d.relay->takeScanResult(rid); });
            return !js.empty();
        });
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
        if (d.db->deployHostList(hosts_raw)) {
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
        writeAuditEx(d, "deploy.scan", "agent", devid, "ok",
                "via=" + devid + " found=" + std::to_string(j["items"].size()));
        ctx->send(j.dump());
    });
    return HTTP_STATUS_NEXT;
}

// 场景化 nmap：参数由设备端做完整校验与拼装，管理端只转发。
// 扫描可能跑几分钟，handler 异步等待，不占用 HTTP 工作线程做阻塞读。
int handleAgentNmap(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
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

    bool online = callRelayVia(d, [d, &devid]() {
                      return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device offline\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    int cap = -1;
    callRelayVia(d, [d, &devid, &cap]() {
        cap = d.relay->agentNmapCap(devid.c_str());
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
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startNmapQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                     : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }

    hv::async([d, ctx, rid, devid, profile, timeout_s]() {
        std::string js;
        // nmap 是秒级任务：250ms 取一次就够，总上限比 agent 自己的超时多留 10s
        device_poll::pollUntil(device_poll::kSlowMs, (timeout_s + 10) * 1000, [d, &js, rid]() {
            js = callRelayVia(d, [d, rid]() { return d.relay->takeNmapResult(rid); });
            return !js.empty();
        });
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
            writeAuditEx(d, "device.nmap", "agent", devid, "ok",
                    "profile=" + profile + " hosts=" + std::to_string(j["hosts"].size()));
        }
        ctx->send(j.dump());
    });
    return HTTP_STATUS_NEXT;
}


int handleAgentDiag(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    writeAudit(d, currentActorSnapshot().username, "agent.diag", devid);
    json req;
    req["max_mb"] = 8;
    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startDiag(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                               : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    hv::async([d, ctx, rid]() {
        std::string meta, body;
        // 30s 上限：journal/tar 在单核设备上要几秒
        bool got = device_poll::pollUntil(device_poll::kFastMs, 30000, [d, rid, &meta, &body]() {
            return callRelayVia(d, [d, rid, &meta, &body]() {
                       return d.relay->takeDiag(rid, meta, body) ? std::string("1") : std::string("0");
                   }) == "1";
        });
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

int handleAgentStorage(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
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
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startStorageQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                       : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    hv::async([d, ctx, rid]() {
        std::string meta, body;
        // 单核设备整盘遍历约 1-2s，入口上限给 30s
        bool got = device_poll::pollUntil(device_poll::kFastMs, 30000, [d, rid, &meta, &body]() {
            return callRelayVia(d, [d, rid, &meta, &body]() {
                       return d.relay->takeStorageResult(rid, meta, body) ? std::string("1") : std::string("0");
                   }) == "1";
        });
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

int handleAgentProcs(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    callRelayVia(d, [d, &devid]() {
        d.relay->warmDevice(devid.c_str());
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
    return proxyAgentProc(d, ctx, devid, req);
}

int handleAgentProcDetail(const AdminDeps& d, const HttpContextPtr& ctx) {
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
    return proxyAgentProc(d, ctx, devid, req);
}
