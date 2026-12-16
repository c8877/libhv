// 插件流 WebSocket 桥（串口控制台、日志跟随等）
//
// 浏览器 <-> relay-admin <-> RTNP(OPEN_PLUGIN) <-> agent -> 插件声明的 cmd/tty
// relay 不解析插件业务，只负责鉴权、搬运字节与审计；插件决定打开什么。
#include "core/admin_server.hpp"
#include "core/ws_hub.hpp"
#include "device/proxy_util.hpp"
#include "rtnp/codec.hpp"
#include "cpputil/json.hpp"
#include "common/logging.hpp"
#include "util/base64.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

using nlohmann::json;

namespace {

struct PluginWsSession {
    WebSocketChannelPtr ws;
    int fd = -1;
    bool readonly = false;
    std::string devid;
    std::string role;
    std::string plugin;
    std::string op;
    std::thread th;
    std::mutex io_mu;   // 保护 fd 上的帧发送/关闭，避免帧头与数据交错
    std::atomic<bool> closed{false};
};

WsHub<PluginWsSession> g_plugin_ws;

} // namespace

bool handlePluginWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req) {
    // /ws/plugin/<devid>/<plugin>/<op>?params=<json>&write=1
    std::string rest = req->path.substr(11);
    size_t q = rest.find('?');
    if (q != std::string::npos) rest = rest.substr(0, q);
    size_t s1 = rest.find('/');
    size_t s2 = s1 == std::string::npos ? std::string::npos : rest.find('/', s1 + 1);
    if (s2 == std::string::npos) {
        channel->send("{\"op\":\"error\",\"msg\":\"bad plugin stream path\"}");
        channel->close();
        return true;
    }
    std::string devid = urlDecode(rest.substr(0, s1));
    std::string plugin = urlDecode(rest.substr(s1 + 1, s2 - s1 - 1));
    std::string op = urlDecode(rest.substr(s2 + 1));
    bool want_write = req->GetParam("write") == "1";

    AdminActor actor;
    std::string role;
    if (!wsAuthorizeIn(d, req, actor, role) || !ownsDevidIn(d, devid) ||
        !hasPermIn(d, "device.plugin.read") || (want_write && !hasPermIn(d, "device.plugin.write"))) {
        channel->close();
        return true;
    }

    json params = json::object();
    std::string raw = req->GetParam("params");
    if (!raw.empty()) {
        json p = json::parse(raw, nullptr, false);
        if (p.is_discarded() || !p.is_object()) {
            channel->send("{\"op\":\"error\",\"msg\":\"params 不是 JSON 对象\"}");
            channel->close();
            return true;
        }
        params = std::move(p);
    }
    json payload;
    payload["id"] = plugin;
    payload["op"] = op;
    payload["params"] = params;

    std::string err;
    bool device_readonly = false;
    int fd = openPluginStream(proxyDepsOf(d), devid, payload.dump(), err, &device_readonly);
    if (fd < 0) {
        json e;
        e["op"] = "error";
        e["msg"] = err;
        channel->send(e.dump());
        channel->close();
        return true;
    }
    writeAudit(d, role, "plugin.stream_open", devid + " " + plugin + "/" + op + (want_write ? " rw" : " ro"));

    auto s = std::make_shared<PluginWsSession>();
    s->ws = channel;
    s->fd = fd;
    s->readonly = !want_write || device_readonly;
    s->devid = devid;
    s->role = role;
    s->plugin = plugin;
    s->op = op;
    channel->send("{\"op\":\"open_ok\",\"readonly\":" + std::string(s->readonly ? "true" : "false") + "}");
    g_plugin_ws.add(channel.get(), s);
    registerConsoleWsOf(d, channel, actor, "plugin");

    s->th = std::thread([s, channel]() {
        uint8_t t;
        uint32_t sid;
        std::string p;
        while (!s->closed.load()) {
            if (!recvFrame(s->fd, t, sid, p)) break;
            if (t == rtnp::DATA) {
                {
                    std::lock_guard<std::mutex> lk(s->io_mu);
                    if (s->fd >= 0) sendWindow(s->fd, 1, (uint32_t)p.size());
                }
                if (channel->isConnected()) channel->send(p, WS_OPCODE_BINARY);
            }
            else if (t == rtnp::CLOSE || t == rtnp::RESET) {
                break;
            }
        }
        s->closed = true;
        {
            std::lock_guard<std::mutex> lk(s->io_mu);
            if (s->fd >= 0) {
                close(s->fd);
                s->fd = -1;
            }
        }
        if (channel->isConnected()) channel->close();
        logf_("[plugin] stream closed %s %s/%s", s->devid.c_str(), s->plugin.c_str(), s->op.c_str());
    });
    s->th.detach();
    return true;
}

bool handlePluginWsMessageIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg) {
    (void)d;
    std::shared_ptr<PluginWsSession> s = g_plugin_ws.get(channel.get());
    if (!s) return false;
    if (s->closed.load() || s->readonly) return true;
    json j = json::parse(msg, nullptr, false);
    if (j.is_discarded() || j.value("op", "") != "write") return true;
    std::string enc = j.value("data", "");
    std::string data = hv::Base64Decode(enc.c_str(), (unsigned)enc.size());
    if (!data.empty()) {
        std::lock_guard<std::mutex> lk(s->io_mu);
        if (s->fd >= 0) sendData(s->fd, 1, data);
    }
    return true;
}

bool handlePluginWsCloseIn(const AdminDeps& d, const WebSocketChannelPtr& channel) {
    std::shared_ptr<PluginWsSession> s = g_plugin_ws.take(channel.get());
    if (!s) return false;
    s->closed = true;
    {
        std::lock_guard<std::mutex> lk(s->io_mu);
        if (s->fd >= 0) {
            sendFrame(s->fd, rtnp::CLOSE, 1, std::string());
            shutdown(s->fd, SHUT_RDWR);
        }
    }
    writeAudit(d, s->role, "plugin.stream_close", s->devid + " " + s->plugin + "/" + s->op);
    return true;
}
