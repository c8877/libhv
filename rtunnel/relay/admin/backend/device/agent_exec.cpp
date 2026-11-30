// 设备执行：Shell、电源、进程信号，以及进程查询代理。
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

int proxyAgentProc(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& devid, const json& req) {
    if (!ownsDevidIn(d, devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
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
        cap = d.relay->agentProcCap(devid.c_str());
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
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startProcQuery(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                     : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }

    bool signal = req.value("op", std::string()) == "signal";
    int wait_ms = d.settings->intOf(signal ? "proxy.proc_signal_wait_ms" : "proxy.proc_wait_ms", signal ? 2000 : 4000);
    if (wait_ms < 0) wait_ms = 0;
    hv::async([d, ctx, rid, wait_ms]() {
        std::string js;
        int waits = wait_ms / 50;
        for (int i = 0; i < waits; ++i) {
            usleep(50000);
            js = callRelayVia(d, [d, rid]() { return d.relay->takeProcResult(rid); });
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

// 受控命令执行。请求体 {"argv":["df","-h"],"cwd":"/tmp","timeout_ms":5000,"max_bytes":65536}，
// 不接受 shell 字符串：agent 侧按白名单逐段匹配 argv，再做 fork/exec。
int handleAgentExec(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    (void)role;   // 审计主体由 actorLabel 自动带上，这里只需要权限已通过
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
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

    bool online = callRelayVia(d, [d, &devid]() {
                      return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
                  }) == "1";
    if (!online) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline");
        return HTTP_STATUS_NOT_FOUND;
    }
    int cap = -1;
    callRelayVia(d, [d, &devid, &cap]() {
        cap = d.relay->agentExecCap(devid.c_str());
        return std::string("1");
    });
    if (cap != 1) {
        apiError(ctx, HTTP_STATUS_NOT_IMPLEMENTED, "agent 未启用命令执行（需要 --allow-exec）");
        return HTTP_STATUS_NOT_IMPLEMENTED;
    }

    // 异步等待前先固化身份：审计线程里没有请求上下文，currentActorLabel() 会是空
    std::string who = currentActorLabel();
    if (who.empty()) who = "anonymous";

    // 单独起线程等待：命令可能跑满 30s，不能占 hv 的公共异步池
    d.spawn([d, ctx, devid, js, timeout_ms, argv, who]() {
        json resp;
        std::string err;
        if (!execOnDeviceIn(d, devid, js, timeout_ms, resp, err)) {
            json e;
            e["error"] = err;
            sendIfRunning(d, ctx, HTTP_STATUS_GATEWAY_TIMEOUT, e.dump());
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
        d.audit->writeEntry(ae);
        sendIfRunning(d, ctx, resp.dump(-1, ' ', false, json::error_handler_t::replace));
    });
    return HTTP_STATUS_NEXT;
}

int handleAgentPower(const AdminDeps& d, const HttpContextPtr& ctx) {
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
    if (!ownsDevidIn(d, devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return HTTP_STATUS_FORBIDDEN;
    }
    writeAudit(d, currentActorSnapshot().username, "agent.power", devid + " " + action);
    json req;
    req["action"] = action;
    req["delay_ms"] = delay;
    req["password"] = password; // 只透传给 agent 校验，不落审计/日志
    std::string payload = req.dump();
    uint32_t rid = 0;
    std::string err;
    bool sent = callRelayVia(d, [d, &devid, &payload, &rid, &err]() {
                    return d.relay->startPowerAction(devid.c_str(), payload, rid, err) ? std::string("1")
                                                                                        : std::string("0");
                }) == "1";
    if (!sent) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"" + (err.empty() ? std::string("device offline") : err) + "\"}");
        return HTTP_STATUS_NOT_FOUND;
    }
    hv::async([d, ctx, rid]() {
        std::string js;
        for (int i = 0; i < 40; ++i) { // 最多 2s，agent 收到即回，实际远小于此
            usleep(50000);
            js = callRelayVia(d, [d, rid]() { return d.relay->takePowerResult(rid); });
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


int handleAgentProcSignal(const AdminDeps& d, const HttpContextPtr& ctx) {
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
    writeAudit(d, currentActorSnapshot().username, "agent.proc.signal",
          devid + " pid=" + std::to_string(pid) + " signal=" + std::to_string(sig));
    json req;
    req["op"] = "signal";
    req["pid"] = pid;
    req["signal"] = sig;
    return proxyAgentProc(d, ctx, devid, req);
}
