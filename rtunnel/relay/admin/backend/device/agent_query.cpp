// 设备信息查询：sysinfo / net / scan / nmap / diag / storage / procs。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "device/agents_internal.hpp"
#include "device/device_poll.hpp"
#include "device/storage_cache.hpp"

#include "common/gzip_util.hpp"
#include "cpputil/hasync.h"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>

using nlohmann::json;

int handleAgentSysinfo(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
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
            apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline or no response");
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
            apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline or no response");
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
            apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline or no response");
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
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return HTTP_STATUS_FORBIDDEN;
    }
    std::string scope = ctx->param("scope");
    if (scope.empty()) scope = "tcp";
    if (scope != "tcp" && scope != "udp" && scope != "unix" && scope != "ipc" && scope != "all") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad scope");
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
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline or no response");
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
        apiError(ctx, HTTP_STATUS_NOT_FOUND, (err.empty() ? std::string("device offline") : err));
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
            apiError(ctx, HTTP_STATUS_GATEWAY_TIMEOUT, "timeout");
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
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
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
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline");
        return HTTP_STATUS_OK;
    }
    int cap = -1;
    callRelayVia(d, [d, &devid, &cap]() {
        cap = d.relay->agentScanCap(devid.c_str());
        return std::string("1");
    });
    if (cap == 0) {
        apiError(ctx, HTTP_STATUS_NOT_IMPLEMENTED, "agent 版本不支持局域网扫描，请先升级 agent");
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
        apiError(ctx, HTTP_STATUS_NOT_FOUND, (err.empty() ? std::string("device offline") : err));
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
            apiError(ctx, HTTP_STATUS_BAD_GATEWAY, "bad scan result");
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
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return HTTP_STATUS_FORBIDDEN;
    }
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad json");
        return HTTP_STATUS_BAD_REQUEST;
    }
    std::string target = req.value("target", std::string());
    if (target.empty()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "先填要扫描的网段，例如 192.168.1.0/24");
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
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline");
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
        apiError(ctx, HTTP_STATUS_NOT_FOUND, (err.empty() ? std::string("device offline") : err));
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
            apiError(ctx, HTTP_STATUS_BAD_GATEWAY, "bad nmap result");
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
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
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
        apiError(ctx, HTTP_STATUS_NOT_FOUND, (err.empty() ? std::string("device offline") : err));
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
            apiError(ctx, HTTP_STATUS_GATEWAY_TIMEOUT, "timeout");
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

// 把快照 body 回写给浏览器：首字节 '\1'=gzip、'\0'=明文（与 STORAGE_DATA 一致）。
// 浏览器支持 gzip 时原样透传压缩流，省一次解压再压缩。
static void sendStorageBody(const HttpContextPtr& ctx, const std::string& body) {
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
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "gunzip failed");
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
    apiError(ctx, HTTP_STATUS_BAD_GATEWAY, "bad storage response");
}

int handleAgentStorage(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return HTTP_STATUS_FORBIDDEN;
    }
    std::string mount = ctx->param("mount", "/");
    if (mount.empty() || mount[0] != '/' || mount.size() > 256) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad mount");
        return HTTP_STATUS_BAD_REQUEST;
    }
    // path 为空表示列分区根；depth 是相对 path 的回传层级
    std::string path = ctx->param("path");
    if (!path.empty()) {
        bool outside = mount != "/" && path != mount && path.rfind(mount + "/", 0) != 0;
        if (path[0] != '/' || path.size() > 1024 || outside ||
            path.find("/../") != std::string::npos ||
            (path.size() >= 3 && path.compare(path.size() - 3, 3, "/..") == 0)) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad path");
            return HTTP_STATUS_BAD_REQUEST;
        }
    }
    int depth = atoi(ctx->param("depth", "1").c_str());
    if (depth < 0) depth = 0;
    if (depth > 64) depth = 64;
    bool force = ctx->param("force") == "1";
    const std::string key = storage_cache::makeKey(mount, path, depth);

    // 缓存命中最优先：设备下线、relay 刚重启后 caps 都可能查不到，但结果在
    // relay 侧就是有效的。过期的不回，否则页面会把上一轮的 done 当成最新结果。
    storage_cache::Entry ce;
    bool cached = storage_cache::get(devid, key, ce) && ce.has;
    long long now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    bool fresh = cached && ce.recv_ms > 0 && now_ms - ce.recv_ms <= storage_cache::kStaleMs;

    // 已经有最终结果：直接回缓存，连设备都不用叫
    if (!force && fresh && ce.done) {
        sendStorageBody(ctx, ce.body);
        return HTTP_STATUS_OK;
    }

    // 支持的 agent 走「后台扫描 + 快照推送」：整盘遍历在设备上继续跑，
    // 这里只催一下任务并读管理面缓存，页面轮询拿进度。不支持的老 agent
    // 仍走一次请求一棵树的旧路径。
    int snap_cap = 0;
    callRelayVia(d, [d, &devid, &snap_cap]() {
        snap_cap = d.relay->agentStorageSnap(devid.c_str());
        return std::string("1");
    });
    if (snap_cap == 1) {
        // 正在扫：调一次 ensure 续期（agent 2 分钟没人问会取消），但立刻回当前进度，
        // 别让 2s 一次的轮询各等 4s。
        if (!force && fresh) {
            json req;
            req["mount"] = mount;
            if (!path.empty()) req["path"] = path;
            req["depth"] = depth;
            req["ensure"] = true;
            std::string payload = req.dump();
            std::string ignored;
            callRelayVia(d, [d, &devid, &payload, &ignored]() {
                return d.relay->ensureStorageJob(devid.c_str(), payload, ignored) ? std::string("1")
                                                                                 : std::string("0");
            });
            sendStorageBody(ctx, ce.body);
            return HTTP_STATUS_OK;
        }
        if (force) storage_cache::dropKey(devid, key);
        json req;
        req["mount"] = mount;
        if (!path.empty()) req["path"] = path;
        req["depth"] = depth;
        req["ensure"] = true;
        if (force) req["force"] = true;
        std::string payload = req.dump();
        std::string err;
        bool sent = callRelayVia(d, [d, &devid, &payload, &err]() {
                        return d.relay->ensureStorageJob(devid.c_str(), payload, err) ? std::string("1")
                                                                                      : std::string("0");
                    }) == "1";
        if (!sent) {
            // 设备离线：有旧结果就给最后一份，总比 404 好；没有才报离线
            if (cached) {
                sendStorageBody(ctx, ce.body);
                return HTTP_STATUS_OK;
            }
            apiError(ctx, HTTP_STATUS_NOT_FOUND, (err.empty() ? std::string("device offline") : err));
            return HTTP_STATUS_NOT_FOUND;
        }
        const uint32_t ce_gen = cached ? ce.gen : 0;
        const long long ce_ts = cached ? ce.ts_ms : 0;
        hv::async([ctx, devid, key, mount, path, cached, ce_gen, ce_ts]() {
            // 首次请求要等设备扫出第一份快照（progress_ms=1s，push 间隔 1.2s）；
            // 已经在扫或已有结果时下面第一次 get 就命中，不会真等。
            for (int i = 0; i < 40; ++i) {
                storage_cache::Entry e;
                if (storage_cache::get(devid, key, e) && e.has &&
                    (!cached || e.gen != ce_gen || e.ts_ms != ce_ts)) {
                    sendStorageBody(ctx, e.body);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            // 还没出快照：回骨架让页面显示「扫描中」并继续轮询
            json j;
            j["ok"] = true;
            j["state"] = "starting";
            j["mount"] = mount;
            j["path"] = path;
            j["total_kb"] = 0;
            j["used_kb"] = 0;
            j["free_kb"] = 0;
            j["reserved_kb"] = 0;
            j["bytes"] = 0;
            j["files"] = 0;
            j["dirs"] = 0;
            j["entries"] = 0;
            j["scan_ms"] = 0;
            j["ts_ms"] = 0;
            j["truncated"] = false;
            j["nodes"] = json::array();
            ctx->response->content_type = APPLICATION_JSON;
            ctx->send(j.dump());
        });
        return HTTP_STATUS_NEXT;
    }

    json req;
    req["mount"] = mount;
    if (!path.empty()) req["path"] = path;
    req["depth"] = depth;
    if (force) req["force"] = true;
    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startStorageQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                       : std::string("0");
                }) == "1";
    if (!sent) {
        // 设备离线（caps 也随断链清了，走到这条旧路径）：有旧结果就给最后一份，
        // 过期也比 404 有用；没有才报离线。
        if (cached) {
            sendStorageBody(ctx, ce.body);
            return HTTP_STATUS_OK;
        }
        apiError(ctx, HTTP_STATUS_NOT_FOUND, (err.empty() ? std::string("device offline") : err));
        return HTTP_STATUS_NOT_FOUND;
    }
    hv::async([d, ctx, rid]() {
        std::string meta, body;
        // 老 agent 在设备侧最多等 22s，入口上限给 30s
        bool got = device_poll::pollUntil(device_poll::kFastMs, 30000, [d, rid, &meta, &body]() {
            return callRelayVia(d, [d, rid, &meta, &body]() {
                       return d.relay->takeStorageResult(rid, meta, body) ? std::string("1") : std::string("0");
                   }) == "1";
        });
        if (!got) {
            apiError(ctx, HTTP_STATUS_GATEWAY_TIMEOUT, "timeout");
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
        sendStorageBody(ctx, body);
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
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "invalid pid");
        return HTTP_STATUS_BAD_REQUEST;
    }
    json req;
    req["op"] = "detail";
    req["pid"] = pid;
    return proxyAgentProc(d, ctx, devid, req);
}

// 系统运维只读查询：op 白名单在这里再挡一层，参数校验与 argv 拼装全在设备侧。
// 把 SYSOP 请求发到设备并等待结果。系统运维与插件两个入口共用这一段，
// 差异只在权限与审计，避免超时表/在线判断写两份。
static int forwardSysop(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& op,
                        const nlohmann::json& params) {
    std::string devid = ctx->param("devid");
    bool online = callRelayVia(d, [d, &devid]() {
                      return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline");
        return HTTP_STATUS_NOT_FOUND;
    }
    int cap = -1;
    callRelayVia(d, [d, &devid, &cap]() {
        cap = d.relay->agentSysopCap(devid.c_str());
        return std::string("1");
    });
    if (cap != 1) {
        apiError(ctx, HTTP_STATUS_NOT_IMPLEMENTED, "agent 不支持系统运维查询（版本过旧）");
        return HTTP_STATUS_NOT_IMPLEMENTED;
    }

    nlohmann::json payload;
    payload["op"] = op;
    payload["params"] = params;
    std::string js = payload.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelayVia(d, [d, &devid, &js, &rid, &err]() {
                    return d.relay->startSysopQuery(devid.c_str(), js, rid, err) ? std::string("1")
                                                                                : std::string("0");
                }) == "1";
    if (!sent) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, (err.empty() ? std::string("device offline") : err));
        return HTTP_STATUS_NOT_FOUND;
    }

    // strace 最多 20 秒、ping 最多 10 次，其他都在几秒内；超时给足余量
    int wait_ms = 9000;
    if (op == "strace") wait_ms = 24000;
    else if (op == "ping") wait_ms = 33000;
    else if (op == "firewall") wait_ms = 12000;
    else if (op == "diag") wait_ms = 20000;
    else if (op == "net_config" || op == "route_add" || op == "route_del") wait_ms = 12000;
    else if (op == "net_rollback") wait_ms = 30000;
    else if (op == "net_static" || op == "net_dhcp") wait_ms = 55000;
    else if (op == "plugin_call" || op == "plugin_call_write") wait_ms = 33000;
    d.spawn([d, ctx, rid, wait_ms]() {
        std::string out;
        device_poll::pollUntil(device_poll::kFastMs, wait_ms, [d, &out, rid]() {
            out = callRelayVia(d, [d, rid]() { return d.relay->takeSysopResult(rid); });
            return !out.empty();
        });
        if (out.empty()) {
            apiError(ctx, HTTP_STATUS_GATEWAY_TIMEOUT, "timeout");
            return;
        }
        sendIfRunning(d, ctx, out);
    });
    return HTTP_STATUS_NEXT;
}

int handleAgentSysop(const AdminDeps& d, const HttpContextPtr& ctx) {
    static const std::set<std::string> kOps = {
        "info", "limits", "coredump", "strace", "firewall", "ip", "ping", "users", "usb", "gpio", "wpa", "rtc",
        "net_link", "net_rename", "net_addr_add", "net_addr_del",
        "diag", "net_config", "net_static", "net_dhcp", "net_confirm", "net_rollback",
        "route_add", "route_del",
        "gpio_read", "gpio_apply", "gpio_release", "rtc_sync",
        "rlimit_set", "core_set", "user_lock", "fw_add", "fw_del",
        "host", "host_set", "time_set", "i2c", "spi",
        "wifi", "wifi_set", "modem", "modem_set", "ble", "ble_set",
        // 插件框架：插件列表/schema/调用与生命周期
        "plugin_list", "plugin_schema", "plugin_doc", "plugin_versions",
        "plugin_call", "plugin_call_write", "plugin_install", "plugin_load",
        "plugin_unload", "plugin_reload", "plugin_delete", "plugin_enable",
        "plugin_uninstall", "plugin_delete_version", "plugin_rollback", "plugin_activate",
        "plugin_batch",
    };
    static const std::set<std::string> kWriteOps = {
        "net_link", "net_rename", "net_addr_add", "net_addr_del",
        "net_static", "net_dhcp", "net_confirm", "net_rollback", "route_add", "route_del",
        "gpio_apply", "gpio_release", "rtc_sync",
        "rlimit_set", "core_set", "user_lock", "fw_add", "fw_del",
        "host_set", "time_set", "wifi_set", "modem_set", "ble_set",
        // 写 op 走 plugin_call_write（relay 校验写权限）；plugin_call 只放行只读 op
        "plugin_call_write", "plugin_install", "plugin_load", "plugin_unload",
        "plugin_reload", "plugin_delete", "plugin_enable", "plugin_uninstall",
        "plugin_delete_version", "plugin_rollback", "plugin_activate", "plugin_batch",
    };
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return HTTP_STATUS_FORBIDDEN;
    }
    json req = reqBodyObj(ctx);
    std::string op = req.value("op", std::string());
    if (!kOps.count(op)) {
        apiBad(ctx, "unsupported op");
        return HTTP_STATUS_BAD_REQUEST;
    }
    json params = json::object();
    if (req.contains("params") && req["params"].is_object()) params = req["params"];

    const bool plugin_op = op.compare(0, 7, "plugin_") == 0;
    if (plugin_op) {
        const char* res = kWriteOps.count(op) ? "device.plugin.write" : "device.plugin.read";
        if (!hasPermIn(d, res)) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
            return HTTP_STATUS_FORBIDDEN;
        }
    }
    if (kWriteOps.count(op)) {
        if (!plugin_op && !hasPermIn(d, "device.sysop.write")) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
            return HTTP_STATUS_FORBIDDEN;
        }
        // 写操作先落审计（异步等待结果前抓主体，后台线程没有请求上下文）
        std::string detail = devid + " " + op;
        for (const char* k : {"ifname", "name", "cidr", "to", "direction", "drive", "key", "spec", "pattern",
                              "gateway", "dst", "via", "dev", "cmd", "method"}) {
            if (params.contains(k) && params[k].is_string()) detail += std::string(" ") + k + "=" + params[k].get<std::string>();
        }
        if (params.contains("num") && params["num"].is_number_integer())
            detail += " num=" + std::to_string(params["num"].get<long long>());
        if (params.contains("dns") && params["dns"].is_array()) {
            std::string one;
            for (size_t i = 0; i < params["dns"].size() && i < 4; ++i) {
                if (!params["dns"][i].is_string()) continue;
                one += (one.empty() ? "" : ",") + params["dns"][i].get<std::string>();
            }
            if (!one.empty()) detail += " dns=" + one;
        }
        if (params.contains("action") && params["action"].is_string())
            detail += " action=" + params["action"].get<std::string>();
        if (params.contains("direction") && params["direction"].is_string())
            detail += " direction=" + params["direction"].get<std::string>();
        if (params.contains("value") && params["value"].is_number_integer())
            detail += " value=" + std::to_string(params["value"].get<long long>());
        if (params.contains("active_low") && params["active_low"].is_number_integer())
            detail += " active_low=" + std::to_string(params["active_low"].get<long long>());
        for (const char* k : {"soft", "hard"}) {
            if (!params.contains(k) || params[k].is_null()) continue;
            if (params[k].is_number_integer())
                detail += std::string(" ") + k + "=" + std::to_string(params[k].get<long long>());
            else if (params[k].is_string())
                detail += std::string(" ") + k + "=" + params[k].get<std::string>();
        }
        if (plugin_op) {
            if (params.contains("id") && params["id"].is_string())
                detail += " plugin=" + params["id"].get<std::string>();
            if (params.contains("op") && params["op"].is_string())
                detail += " plugin_op=" + params["op"].get<std::string>();
            if (params.contains("path") && params["path"].is_string())
                detail += " path=" + params["path"].get<std::string>();
        }
        if (detail.size() > 300) detail.resize(300);
        writeAudit(d, currentActorSnapshot().username, plugin_op ? "device.plugin.write" : "device.sysop.write", detail);
    }

    return forwardSysop(d, ctx, op, params);
}

static bool pluginOpWrite(const std::string& op) {
    return op == "plugin_call_write" || op == "plugin_install" || op == "plugin_load" ||
           op == "plugin_unload" || op == "plugin_reload" || op == "plugin_delete";
}

int handleAgentPlugin(const AdminDeps& d, const HttpContextPtr& ctx) {
    static const std::set<std::string> kOps = {
        "plugin_list", "plugin_schema", "plugin_doc", "plugin_versions",
        "plugin_call", "plugin_call_write", "plugin_install", "plugin_load",
        "plugin_unload", "plugin_reload", "plugin_delete", "plugin_enable",
        "plugin_uninstall", "plugin_delete_version", "plugin_rollback", "plugin_activate",
        "plugin_batch",
    };
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return HTTP_STATUS_FORBIDDEN;
    }
    json req = reqBodyObj(ctx);
    std::string op = req.value("op", std::string());
    if (!kOps.count(op)) {
        apiBad(ctx, "unsupported op");
        return HTTP_STATUS_BAD_REQUEST;
    }
    json params = json::object();
    if (req.contains("params") && req["params"].is_object()) params = req["params"];
    if (pluginOpWrite(op) && !hasPermIn(d, "device.plugin.write")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return HTTP_STATUS_FORBIDDEN;
    }
    if (pluginOpWrite(op)) {
        std::string detail = devid + " " + op;
        if (params.contains("id") && params["id"].is_string())
            detail += " plugin=" + params["id"].get<std::string>();
        if (params.contains("op") && params["op"].is_string())
            detail += " plugin_op=" + params["op"].get<std::string>();
        if (params.contains("path") && params["path"].is_string())
            detail += " path=" + params["path"].get<std::string>();
        if (detail.size() > 300) detail.resize(300);
        writeAudit(d, currentActorSnapshot().username, "device.plugin.write", detail);
    }
    return forwardSysop(d, ctx, op, params);
}
