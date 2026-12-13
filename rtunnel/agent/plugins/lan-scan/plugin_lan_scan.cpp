// 局域网发现插件（lan-scan）：用设备当探针，找同网段里开着某个端口的主机。
//
// 只做「发现」：内置 TCP connect 扫描（不需要 root），装了 nmap 时优先用 nmap。
// 深度的端口/服务/脚本扫描在 lan-nmap 插件里。两件事分开的理由：一个零依赖、
// 几秒出结果；一个依赖 nmap、可能跑几分钟。
#include "rt_plugin.h"

#include "common/net_scan.hpp"
#include "common/nmap_run.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

#include "cpputil/json.hpp"

using nlohmann::json;

namespace {

const char* kOps = R"JSON([
 {
  "name": "scan",
  "title": "扫描网段",
  "write": false,
  "timeout_ms": 30000
 },
 {
  "name": "local",
  "title": "本机网段",
  "write": false,
  "timeout_ms": 3000
 },
 {
  "name": "about",
  "title": "说明",
  "write": false
 }
])JSON";

const char* kUi = R"JSON({
 "schema_version": 1,
 "order": 100,
 "category": "运维",
 "title": "局域网发现",
 "nav": [
  {
   "id": "scan",
   "label": "发现",
   "cards": [
    {
     "id": "scan-form",
     "type": "form",
     "title": "扫描主机",
     "sub": "找出同网段里开着指定端口的主机；扫到的主机可以直接接入",
     "span": 2,
     "fields": [
      {
       "key": "cidr",
       "label": "网段",
       "placeholder": "留空扫本机所在网段，如 192.168.1.0/24",
       "hint": "只允许私有 IPv4 网段，最多 1024 个地址",
       "ai_skip": true
      },
      {
       "key": "port",
       "label": "端口",
       "type": "number",
       "min": 1,
       "max": 65535,
       "default": 22,
       "hint": "找 SSH 用 22；接了 Web 服务的设备可以扫 80 / 8080",
       "ai_skip": true
      },
      {
       "key": "engine",
       "label": "引擎",
       "type": "select",
       "default": "auto",
       "options": [
        {
         "label": "自动（有 nmap 就用）",
         "value": "auto"
        },
        {
         "label": "内置 TCP",
         "value": "tcp"
        },
        {
         "label": "nmap",
         "value": "nmap"
        }
       ],
       "hint": "内置引擎只做 TCP 连接，不需要 root",
       "ai_skip": true
      },
      {
       "key": "timeout_ms",
       "label": "单地址超时",
       "type": "number",
       "min": 100,
       "max": 2000,
       "default": 600,
       "hint": "毫秒。板子上 600 比较稳；跨网段可以调到 1000",
       "ai_skip": true
      }
     ],
     "submit": "scan",
     "submit_text": "扫描",
     "show_result": true,
     "result_title": "扫描结果",
     "result_meta": [
      {
       "label": "目标 ",
       "key": "cidr"
      },
      {
       "label": "扫描 ",
       "key": "scanned"
      },
      {
       "label": "用时 ",
       "key": "duration_ms",
       "format": "ms"
      },
      {
       "label": "引擎 ",
       "key": "engine"
      }
     ],
     "result_table": {
      "path": "items",
      "empty": "这个网段没扫到开着该端口的主机",
      "note": "「接入」只在扫 22 端口时出现：装 agent 要走 SSH，别的端口探不通。",
      "known": {},
      "columns": [
       {
        "key": "host",
        "label": "地址",
        "format": "mono",
        "min_width": 130
       },
       {
        "key": "port",
        "label": "端口",
        "width": 70
       },
       {
        "key": "service",
        "label": "服务",
        "width": 90
       },
       {
        "key": "rtt_ms",
        "label": "RTT",
        "width": 80,
        "format": "ms",
        "numeric": true
       }
      ],
      "actions": [
       {
        "label": "接入",
        "client": "deploy_host",
        "perm": "deploy.write",
        "when": {
         "field": "ssh_open",
         "equals": true
        },
        "params": {
         "host": "$row.host",
         "port": 22
        }
       }
      ]
     }
    },
    {
     "id": "scan-about",
     "type": "text",
     "title": "说明",
     "load": "about",
     "key": "text",
     "plain": true,
     "no_refresh": true
    }
   ]
  }
 ]
})JSON";

std::string dump(const json& j) { return j.dump(); }

char* dupStr(const std::string& s) {
    char* p = (char*)malloc(s.size() + 1);
    if (!p) return nullptr;
    memcpy(p, s.data(), s.size());
    p[s.size()] = 0;
    return p;
}

json about() {
    std::string ver;
    bool nmap = nmapAvailable(ver);
    std::string text =
        "扫描由设备发起：它就在那个子网里，管理台只负责把结果带回来。\n"
        "内置引擎对每个地址做一次 TCP 连接，不做包构造，不需要 root；"
        "\"自动\" 在设备装了 nmap 时改用 nmap。\n"
        "范围限制在私有网段（10/8、172.16/12、192.168/16、回环、CGNAT），最多 1024 个地址。\n"
        "扫到的主机点「接入」会打开部署对话框：凭据只保存在 relay，安装包也在 relay 上选取。\n"
        "\n"
        "深度扫描（端口、服务版本、系统识别、NSE 脚本）在「局域网 · nmap」插件里。\n";
    text += nmap ? ("\n设备上的 nmap：" + (ver.empty() ? std::string("已安装") : ver) + "\n")
                 : "\n设备上没装 nmap，只能用内置引擎。装好 nmap 后深度扫描才可用。\n";
    return json{{"ok", true}, {"data", json{{"text", text}}}};
}

int asInt(const json& p, const char* key, int def) {
    auto it = p.find(key);
    if (it == p.end() || it->is_null()) return def;
    if (it->is_number_integer()) return it->get<int>();
    if (it->is_number_unsigned()) return (int)it->get<unsigned long long>();
    if (it->is_number_float()) return (int)it->get<double>();
    if (it->is_string()) {
        const std::string& v = it->get_ref<const std::string&>();
        if (v.empty()) return def;
        char* end = nullptr;
        long n = strtol(v.c_str(), &end, 10);
        if (end == v.c_str()) return def;
        return (int)n;
    }
    return def;
}

json doScan(const json& p) {
    std::string cidr = p.value("cidr", std::string());
    int port = asInt(p, "port", 22);
    int timeout_ms = asInt(p, "timeout_ms", 600);
    std::string engine = p.value("engine", std::string("auto"));
    if (engine != "nmap" && engine != "tcp") engine = "auto";
    if (port < 1 || port > 65535) port = 22;
    if (timeout_ms < 100) timeout_ms = 100;
    if (timeout_ms > 2000) timeout_ms = 2000;

    std::string target = cidr.empty() ? netScanLocalCidr() : cidr;
    if (target.empty()) {
        return json{{"ok", false}, {"error", "设备没有可用的私有 IPv4 地址，请手动填网段"}};
    }
    NetScanResult r = netScanSubnet(target, port, timeout_ms, engine);
    json items = json::array();
    for (auto& h : r.items) {
        json it;
        it["host"] = h.host;
        it["port"] = h.port;
        it["service"] = h.service;
        it["rtt_ms"] = h.rtt_ms;
        // 这一轮只探了一个端口：只有它就是 22 时才能确定 SSH 开着
        it["ssh_open"] = (h.port == 22);
        items.push_back(it);
    }
    json o;
    o["ok"] = r.ok;
    o["cidr"] = target;
    o["port"] = port;
    o["engine"] = r.engine;
    o["scanned"] = r.scanned;
    o["duration_ms"] = r.duration_ms;
    if (!r.error.empty()) o["error"] = r.error;
    o["items"] = items;
    // 插件结果统一是 {ok, data} 信封：WS 与 HTTP 两条通道都按 data 取
    return json{{"ok", r.ok}, {"data", o}, {"error", r.error}};
}

} // namespace

extern "C" __attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    static const rt_plugin_desc kDesc = {
        2,
        "lan-scan",
        "局域网发现",
        "1.0.2",
        "经设备扫描其所在网段，找出开着指定端口的主机",
        kUi,
        kOps,
        "all",
        nullptr,
        1,
        __DATE__,
    };
    return &kDesc;
}

extern "C" __attribute__((visibility("default"))) char* rt_plugin_invoke(const char* op,
                                                                         const char* params_json) {
    std::string name = op ? op : "";
    json p = json::object();
    if (params_json && *params_json) {
        json j = json::parse(params_json, nullptr, false);
        if (j.is_object()) p = j;
    }
    try {
    if (name == "scan") return dupStr(dump(doScan(p)));
    if (name == "local") {
        std::string c = netScanLocalCidr();
        return dupStr(dump(json{{"ok", true}, {"data", json{{"cidr", c}}}}));
    }
    if (name == "about") return dupStr(dump(about()));
    return dupStr(dump(json{{"ok", false}, {"error", "unsupported op: " + name}}));
    }
    catch (const std::exception& e) {
        return dupStr(dump(json{{"ok", false}, {"error", std::string("插件执行失败：") + e.what()}}));
    }
    catch (...) {
        return dupStr(dump(json{{"ok", false}, {"error", "插件执行失败"}}));
    }
}

extern "C" __attribute__((visibility("default"))) void rt_plugin_free(char* s) { free(s); }
