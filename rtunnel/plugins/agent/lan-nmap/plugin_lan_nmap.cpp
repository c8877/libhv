// 局域网 nmap 插件（lan-nmap）：把设备当跳板做场景化 nmap 扫描。
//
// 扫描可能跑几分钟，插件调用本身不能等：start 只做校验、起线程、返回作业号，
// 之后前端用 poll 拿进度与结果，cancel 立刻结束。结果走 plugin_call 的
// SYSOP 通道（单次 ≤30KB），所以文本与主机数在这里先收口。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"

#include "common/nmap_run.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cpputil/json.hpp"

using nlohmann::json;

namespace {

const char* kOps = R"JSON([
 {
  "name": "start",
  "title": "开始扫描",
  "write": true,
  "timeout_ms": 9000
 },
 {
  "name": "poll",
  "title": "扫描进度",
  "write": false,
  "timeout_ms": 9000
 },
 {
  "name": "cancel",
  "title": "停止扫描",
  "write": false,
  "timeout_ms": 5000
 },
 {
  "name": "info",
  "title": "nmap 状态",
  "write": false,
  "timeout_ms": 3000
 }
])JSON";

// ---------------------------------------------------------------- 表单构造
// 场景字段直接写成代码：字段名、默认值、校验与 argv 拼装都以 nmap_run 为准，
// 这里只描述「界面怎么摆」。写成一坨 JSON 字面量会很难改。
json opt(const std::string& label, const std::string& value) {
    return json{{"label", label}, {"value", value}};
}

json f_text(const char* key, const char* label, const char* ph, const char* hint = "") {
    json f{{"key", key}, {"label", label}, {"placeholder", ph}};
    if (*hint) f["hint"] = hint;
    return f;
}
json f_num(const char* key, const char* label, int def, int min, int max, const char* hint = "") {
    json f{{"key", key}, {"label", label}, {"type", "number"}, {"default", def},
           {"min", min}, {"max", max}};
    if (*hint) f["hint"] = hint;
    return f;
}
json f_switch(const char* key, const char* label, bool def, const char* hint = "") {
    json f{{"key", key}, {"label", label}, {"type", "switch"}, {"default", def}};
    if (*hint) f["hint"] = hint;
    return f;
}
json f_sel(const char* key, const char* label, const std::string& def, json options,
           const char* hint = "") {
    json f{{"key", key}, {"label", label}, {"type", "select"}, {"default", def},
           {"options", options}};
    if (*hint) f["hint"] = hint;
    return f;
}
json f_radio(const char* key, const char* label, const std::string& def, json options) {
    return json{{"key", key}, {"label", label}, {"type", "radio"}, {"default", def},
                {"options", options}};
}
json f_multi(const char* key, const char* label, json def, json options, const char* hint = "") {
    json f{{"key", key}, {"label", label}, {"type", "multi_select"}, {"default", def},
           {"options", options}};
    if (*hint) f["hint"] = hint;
    return f;
}

json scriptGroups() {
    return json::array({opt("default（常规信息）", "default"), opt("safe（不破坏目标）", "safe"),
                        opt("discovery（发现服务）", "discovery"), opt("version（版本细节）", "version"),
                        opt("vuln（漏洞探测）", "vuln"), opt("auth（认证相关）", "auth"),
                        opt("brute（口令猜解）", "brute"), opt("broadcast（广播发现）", "broadcast"),
                        opt("exploit（利用脚本）", "exploit")});
}

json timingField() {
    return f_num("timing", "时序 -T", 4, 0, 5, "越大越快，也越容易被防火墙记录");
}
json retriesField() { return f_num("max_retries", "重试次数", 2, 0, 5); }
json hostTimeoutField() {
    return f_sel("host_timeout_s", "单主机超时", "0",
                 json::array({opt("不限制", "0"), opt("10 秒", "10"), opt("30 秒", "30"),
                              opt("60 秒", "60"), opt("120 秒", "120")}));
}
json noDnsField() { return f_switch("no_dns", "跳过 DNS 解析", true, "即 -n；更快，结果里没有反查域名"); }
json reasonField() {
    return f_switch("reason", "显示判定原因", true, "即 --reason；说明端口为什么是 open / filtered");
}
json skipPingField() {
    return f_switch("skip_ping", "跳过主机发现", true, "即 -Pn；屏蔽 ICMP 的主机也能扫到");
}
json openOnlyField() {
    return f_switch("open_only", "只看开放端口", true, "关闭后表格里也会出现 closed / filtered");
}
json excludeField() {
    return f_text("exclude", "排除地址", "10.0.0.1,10.0.0.2/32", "多个用逗号分隔，只接受私有地址");
}
json scanTypeField() {
    return f_radio("scan_type", "扫描方式", "connect",
                   json::array({opt("TCP connect", "connect"), opt("SYN（需 root）", "syn")}));
}
void portModeFields(json& out) {
    out.push_back(f_radio("port_mode", "端口范围", "top",
                          json::array({opt("常用端口", "top"), opt("指定端口", "list")})));
    json top = f_sel("top_ports", "常用端口数", "1000",
                     json::array({opt("Top 100（最快）", "100"), opt("Top 1000（默认）", "1000"),
                                  opt("Top 5000（慢）", "5000")}));
    top["show_if"] = json{{"field", "port_mode"}, {"equals", "top"}};
    out.push_back(top);
    json list = f_text("port_list", "端口列表", "22,80,1-1024");
    list["default"] = "22,80,443";
    list["show_if"] = json{{"field", "port_mode"}, {"equals", "list"}};
    out.push_back(list);
}

json scenarios() {
    json arr = json::array();

    // ---- 主机发现
    {
        json fields = json::array();
        fields.push_back(f_sel("discovery_method", "探测方式", "default",
                               json::array({opt("默认（ARP + ICMP + TCP）", "default"),
                                            opt("仅 ICMP echo", "icmp"),
                                            opt("TCP SYN 22/80/443", "tcp"),
                                            opt("仅 ARP（同网段）", "arp")}),
                               "本网段默认走 ARP，跨网段用 ICMP/TCP"));
        fields.push_back(timingField());
        fields.push_back(retriesField());
        fields.push_back(noDnsField());
        fields.push_back(reasonField());
        fields.push_back(excludeField());
        arr.push_back(json{{"id", "discover"}, {"label", "主机发现"}, {"hint", "只找在线主机，不扫端口"},
                           {"timeout", 60}, {"fields", fields}});
    }
    // ---- 端口
    {
        json fields = json::array();
        fields.push_back(scanTypeField());
        portModeFields(fields);
        fields.push_back(openOnlyField());
        fields.push_back(skipPingField());
        fields.push_back(timingField());
        fields.push_back(retriesField());
        fields.push_back(hostTimeoutField());
        fields.push_back(noDnsField());
        fields.push_back(reasonField());
        fields.push_back(excludeField());
        arr.push_back(json{{"id", "ports"}, {"label", "端口扫描"}, {"hint", "先用 Top 1000，再对重点主机做服务识别"},
                           {"timeout", 180}, {"fields", fields}});
    }
    // ---- 服务
    {
        json fields = json::array();
        fields.push_back(scanTypeField());
        portModeFields(fields);
        fields.push_back(f_num("version_intensity", "版本强度", 7, 0, 9, "9 最全也最慢；7 是 nmap 默认"));
        fields.push_back(openOnlyField());
        fields.push_back(skipPingField());
        fields.push_back(timingField());
        fields.push_back(retriesField());
        fields.push_back(hostTimeoutField());
        fields.push_back(excludeField());
        arr.push_back(json{{"id", "service"}, {"label", "服务识别"}, {"hint", "在开放端口上探测服务与版本，比端口扫描慢"},
                           {"timeout", 240}, {"fields", fields}});
    }
    // ---- 系统识别
    {
        json fields = json::array();
        fields.push_back(scanTypeField());
        portModeFields(fields);
        fields.push_back(f_switch("os_guess", "激进系统猜测", true,
                                  "即 --osscan-guess；指纹不完整时也给出最可能的系统"));
        fields.push_back(skipPingField());
        fields.push_back(timingField());
        fields.push_back(retriesField());
        fields.push_back(excludeField());
        arr.push_back(json{{"id", "os"}, {"label", "系统识别"}, {"hint", "根据 TCP/IP 指纹猜操作系统，需要 root"},
                           {"timeout", 180}, {"fields", fields}});
    }
    // ---- 脚本
    {
        json fields = json::array();
        fields.push_back(f_multi("script_groups", "脚本分类", json::array({"default"}), scriptGroups(),
                                 "按需勾选；vuln / exploit / brute 只在内网授权范围使用"));
        fields.push_back(f_text("script_names", "脚本名", "http-title,ssh-hostkey,http-*",
                                "可留空；支持 http-* 这样的通配"));
        fields.push_back(f_text("script_args", "脚本参数", "可选，如 user=admin,pass=123"));
        portModeFields(fields);
        fields.push_back(scanTypeField());
        fields.push_back(skipPingField());
        fields.push_back(timingField());
        fields.push_back(hostTimeoutField());
        fields.push_back(excludeField());
        arr.push_back(json{{"id", "scripts"}, {"label", "脚本扫描"}, {"hint", "NSE 脚本取服务细节，最慢，可能触发告警"},
                           {"timeout", 300}, {"fields", fields}});
    }
    // ---- 综合
    {
        json fields = json::array();
        portModeFields(fields);
        fields.push_back(f_switch("os_guess", "激进系统猜测", true));
        // --traceroute 需要 root；agent 以普通账号运行，默认关，避免一跑就退出
        fields.push_back(f_switch("traceroute", "路由追踪", false, "即 --traceroute，需要 root"));
        fields.push_back(skipPingField());
        fields.push_back(timingField());
        fields.push_back(retriesField());
        fields.push_back(hostTimeoutField());
        fields.push_back(excludeField());
        arr.push_back(json{{"id", "intense"}, {"label", "综合扫描"}, {"hint", "版本 + 系统 + 默认脚本 + 路由追踪，最慢"},
                           {"timeout", 300}, {"fields", fields}});
    }
    // ---- 自定义
    {
        json fields = json::array();
        fields.push_back(f_radio("scan_type", "扫描方式", "connect",
                                 json::array({opt("TCP connect", "connect"), opt("SYN（需 root）", "syn"),
                                              opt("UDP（很慢）", "udp")})));
        portModeFields(fields);
        fields.push_back(f_switch("version", "服务版本 -sV", true));
        json vi = f_num("version_intensity", "版本强度", 7, 0, 9);
        vi["show_if"] = json{{"field", "version"}, {"equals", true}};
        fields.push_back(vi);
        fields.push_back(f_switch("os_scan", "系统识别 -O", false));
        json og = f_switch("os_guess", "激进系统猜测", false);
        og["show_if"] = json{{"field", "os_scan"}, {"equals", true}};
        fields.push_back(og);
        fields.push_back(f_switch("traceroute", "路由追踪", false));
        fields.push_back(openOnlyField());
        fields.push_back(skipPingField());
        fields.push_back(noDnsField());
        fields.push_back(reasonField());
        json groups = f_multi("script_groups", "脚本分类", json::array(), scriptGroups());
        fields.push_back(groups);
        fields.push_back(f_text("script_names", "脚本名", "http-title,ssh-hostkey"));
        fields.push_back(f_text("script_args", "脚本参数", "可选"));
        fields.push_back(timingField());
        fields.push_back(retriesField());
        fields.push_back(hostTimeoutField());
        fields.push_back(f_num("min_rate", "最小速率", 0, 0, 100000, "包/秒，0 表示不限制"));
        fields.push_back(f_num("max_rate", "最大速率", 0, 0, 100000, "板子上建议 200-1000"));
        fields.push_back(f_num("timeout_s", "总超时（秒）", 300, 30, 300));
        fields.push_back(excludeField());
        arr.push_back(json{{"id", "custom"}, {"label", "自定义"}, {"hint", "所有开关自己组合；出问题先降时序、减端口、加超时"},
                           {"timeout", 300}, {"fields", fields}});
    }
    // 每个场景都要先说要扫哪里：目标放在第一张字段，必填
    for (auto& sc : arr) {
        json target = f_text("target", "目标网段", "192.168.1.0/24",
                             "只允许私有 IPv4，最多 1024 个地址");
        target["required"] = true;
        target["min_width"] = 260;
        target["ai_skip"] = true;
        json fields = json::array({target});
        for (auto& f : sc["fields"]) fields.push_back(f);
        sc["fields"] = fields;
    }
    return arr;
}

json resultTable() {
    json cols = json::array({
        json{{"key", "host"}, {"label", "主机"}, {"format", "mono"}, {"min_width", 130}},
        json{{"key", "name"}, {"label", "名称"}, {"width", 120}, {"phone_hide", true}},
        json{{"key", "os"}, {"label", "系统"}, {"min_width", 130}},
        json{{"key", "open_ports"}, {"label", "开放端口"}, {"width", 90}, {"numeric", true}},
        json{{"key", "port_text"}, {"label", "端口"}, {"min_width", 220}},
    });
    json pc = json::array({
        json{{"key", "port"}, {"label", "端口"}, {"width", 80}, {"format", "mono"}},
        json{{"key", "proto"}, {"label", "协议"}, {"width", 70}},
        json{{"key", "state"}, {"label", "状态"}, {"width", 90}, {"format", "tag"}},
        json{{"key", "service"}, {"label", "服务"}, {"width", 110}},
        json{{"key", "version"}, {"label", "版本"}, {"min_width", 180}},
    });
    return json{{"path", "hosts"},
                {"empty", "没有扫到主机。先确认网段与 nmap 是否可用"},
                {"more_key", "hosts_dropped"},
                // 接入走 22 端口：按 host:22 与部署库比对
                {"known", json{{"port", 22}}},
                {"expand", json{{"path", "ports"}, {"columns", pc}, {"empty", "这个主机没有端口信息"}}},
                {"columns", cols},
                {"actions", json::array({json{{"label", "接入"}, {"client", "deploy_host"},
                                               {"perm", "deploy.write"},
                                               {"when", json{{"field", "ssh_open"}, {"equals", true}}},
                                               {"params", json{{"host", "$row.host"}, {"port", 22}}}}})}};
}

json uiJson() {
    // 场景不再拆成 7 个分组：同一页一个作业表单，场景作为页内选择，
    // 公共参数只填一次；字段按场景用 show_if 控制显隐（support all/any）。
    json merged = json::array();
    std::map<std::string, size_t> idx;
    std::map<std::string, std::vector<std::string>> profiles;
    std::map<std::string, json> firstCond;
    std::map<std::string, bool> condDiff;
    for (auto& sc : scenarios()) {
        std::string profile = sc["id"].get<std::string>();
        for (auto& f : sc["fields"]) {
            std::string k = f["key"].get<std::string>();
            if (k == "target") continue;
            if (!idx.count(k)) {
                json nf = f;
                json cond = f.contains("show_if") ? f["show_if"] : json();
                nf.erase("show_if");
                firstCond[k] = cond;
                idx[k] = merged.size();
                merged.push_back(nf);
            } else {
                json cond = f.contains("show_if") ? f["show_if"] : json();
                if (cond != firstCond[k]) condDiff[k] = true;
            }
            profiles[k].push_back(profile);
        }
    }
    // 扫描方式的选项以自定义场景为准（connect / syn / udp）
    auto addScenarioCond = [&](json& f, const std::string& k) {
        json need{{"field", "scenario"}, {"in", profiles[k]}};
        if (!condDiff[k] && firstCond[k].is_object() && !firstCond[k].empty()) {
            json all = json::array({need, firstCond[k]});
            f["show_if"] = json{{"all", all}};
        } else if (condDiff[k] || (firstCond[k].is_object() && !firstCond[k].empty())) {
            // 不同场景对同一字段的二级条件不一致（如自定义要求打开开关）：只在场景维度显隐
            f["show_if"] = need;
        } else {
            f["show_if"] = need;
        }
    };
    for (auto& kv : idx) {
        json& f = merged[kv.second];
        addScenarioCond(f, kv.first);
    }
    for (auto& f : merged) {
        if (f.value("key", std::string()) == "scan_type") {
            f["options"] = json::array({opt("TCP connect", "connect"), opt("SYN（需 root）", "syn"),
                                        opt("UDP（很慢）", "udp")});
        }
        if (f.value("key", std::string()) == "script_groups") {
            f["default"] = json::array({"default"});
        }
    }
    json fields = json::array();
    fields.push_back(json{{"key", "scenario"}, {"label", "扫描场景"}, {"type", "radio"},
                          {"required", true}, {"default", "discover"}, {"ai_skip", true},
                          {"options", json::array({opt("主机发现", "discover"), opt("端口扫描", "ports"),
                                                   opt("服务识别", "service"), opt("系统识别", "os"),
                                                   opt("脚本扫描", "scripts"), opt("综合扫描", "intense"),
                                                   opt("自定义", "custom")})}});
    json target = f_text("target", "目标网段", "192.168.1.0/24",
                         "只允许私有 IPv4，最多 1024 个地址");
    target["required"] = true;
    target["min_width"] = 260;
    target["ai_skip"] = true;
    fields.push_back(target);
    for (auto& f : merged) fields.push_back(f);

    json card;
    card["id"] = "run-scan";
    card["type"] = "form";
    card["title"] = "nmap 扫描";
    card["sub"] = "选择场景并填目标；一次只跑一个作业，长任务可停止；切换场景不会丢目标";
    card["span"] = 2;
    card["fields"] = fields;
    card["ai_form"] = "device.nmap.scan";
    card["submit"] = "start";
    card["submit_text"] = "开始扫描";
    card["params"] = json{{"profile", "$form.scenario"}};
    card["show_result"] = true;
    card["result_title"] = "扫描结果";
    card["result_op"] = "poll";
    card["result_job_key"] = "job";
    card["result_refresh_ms"] = 1500;
    card["cancel_op"] = "cancel";
    card["result_meta"] = json::array({
        json{{"label", "在线 "}, {"key", "hosts_up"}},
        json{{"label", "开放端口 "}, {"key", "open_ports"}},
        json{{"label", "用时 "}, {"key", "duration_ms"}, {"format", "ms"}},
        json{{"label", "命令 "}, {"key", "command"}},
    });
    card["result_table"] = resultTable();
    json nav = json::array({json{{"id", "scan"}, {"label", "扫描"}, {"cards", json::array({card})}}});
    return json{{"schema_version", 3}, {"order", 110}, {"category", "运维"},
                {"title", "nmap"}, {"nav", nav}};
}

// ---------------------------------------------------------------- 作业
struct Job {
    std::mutex mu;
    std::thread th;
    std::atomic<bool> stop{false};
    bool running = false;
    bool done = false;
    bool cancelled = false;
    uint64_t started_ms = 0;
    json result = json::object();
};

Job g_job;
std::once_flag g_ui_once;
std::string g_ui;

uint64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

json buildResult(const NmapRunResult& r, const NmapOptions& opt, long long elapsed_ms) {
    json o;
    o["ok"] = r.ok;
    o["state"] = r.ok ? "done" : "error";
    o["done"] = true;
    if (!r.error.empty()) o["error"] = r.error;
    o["profile"] = opt.profile;
    o["target"] = opt.target;
    o["command"] = r.command;
    o["duration_ms"] = elapsed_ms;
    o["scanned"] = r.scanned;
    o["hosts_up"] = r.hosts_up;
    o["truncated"] = r.truncated;
    int open_total = 0;
    json hs = json::array();
    for (auto& h : r.hosts) {
        json one;
        one["host"] = h.host;
        one["name"] = h.name;
        one["state"] = h.state;
        one["os"] = h.os;
        json ps = json::array();
        std::string portText;
        int open = 0;
        for (auto& p : h.ports) {
            json pp;
            pp["port"] = p.port;
            pp["proto"] = p.proto;
            pp["state"] = p.state;
            pp["service"] = p.service;
            pp["version"] = p.version;
            ps.push_back(pp);
            if (p.state == "open") {
                ++open;
                if (!portText.empty()) portText += "  ";
                portText += std::to_string(p.port) + "/" + p.proto +
                            (p.service.empty() ? "" : " " + p.service);
            }
        }
        open_total += open;
        one["ports"] = ps;
        one["open_ports"] = open;
        one["port_text"] = portText;
        // 接入走 SSH：只有 22/tcp 真的开着才给这个按钮，别让用户点进去才发现探不通
        bool ssh = false;
        for (auto& p : h.ports) {
            if (p.port == 22 && (p.proto == "tcp" || p.proto.empty()) && p.state == "open") ssh = true;
        }
        one["ssh_open"] = ssh;
        hs.push_back(one);
    }
    o["hosts"] = hs;
    o["open_ports"] = open_total;

    // SYSOP 通道单次 30KB：先收文本，再按台数裁主机，裁掉的用 hosts_dropped 说明
    const size_t kTextMax = 8 * 1024;
    std::string text = r.text;
    o["truncated"] = r.truncated;
    if (text.size() > kTextMax) {
        text = text.substr(0, kTextMax);
        o["truncated"] = true;
    }
    o["text"] = text;
    int dropped = 0;
    while (o.dump().size() > 28000 && o["hosts"].size() > 1) {
        o["hosts"].erase(o["hosts"].end() - 1);
        ++dropped;
    }
    if (dropped) {
        o["hosts_dropped"] = dropped;
        o["truncated"] = true;
    }
    if (o.dump().size() > 28000) o["text"] = "";   // 极端情况：单台主机端口太多
    return o;
}

void runJob(NmapOptions opt, uint64_t started) {
    NmapRunResult r;
    try {
        r = nmapRun(opt, &g_job.stop);
    } catch (const std::exception& e) {
        r.ok = false;
        r.error = std::string("nmap 执行失败：") + e.what();
    } catch (...) {
        r.ok = false;
        r.error = "nmap 执行失败";
    }
    long long elapsed = (long long)(nowMs() - started);
    json res = buildResult(r, opt, elapsed);
    if (g_job.stop.load()) {
        res["state"] = "cancelled";
        res["error"] = "已停止（设备上的 nmap 进程已结束）";
    }
    std::lock_guard<std::mutex> lk(g_job.mu);
    g_job.result = res;
    g_job.running = false;
    g_job.done = true;
    g_job.cancelled = g_job.stop.load();
}

// 表单里的数字可能以字符串到达（select 的 value 就是字符串，AI 回填也可能给
// "4"）。直接 value<int>() 会抛 type_error —— 异常穿过 ABI 会带走整个 agent。
int asInt(const json& p, const char* key, int def) {
    auto it = p.find(key);
    if (it == p.end() || it->is_null()) return def;
    if (it->is_number_integer()) return it->get<int>();
    if (it->is_number_unsigned()) return (int)it->get<unsigned long long>();
    if (it->is_number_float()) return (int)it->get<double>();
    if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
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
json asBool(const json& p, const char* key, bool def) {
    auto it = p.find(key);
    if (it == p.end() || it->is_null()) return def;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number()) return it->get<double>() != 0;
    if (it->is_string()) {
        const std::string& v = it->get_ref<const std::string&>();
        return v == "1" || v == "true" || v == "yes" || v == "on";
    }
    return def;
}

bool optionsFrom(const json& p, NmapOptions& opt, std::string& err) {
    opt.target = p.value("target", std::string());
    opt.profile = p.value("profile", std::string("ports"));
    opt.timing = asInt(p, "timing", 4);
    opt.skip_ping = asBool(p, "skip_ping", true);
    opt.no_dns = asBool(p, "no_dns", true);
    opt.open_only = asBool(p, "open_only", true);
    opt.reason = asBool(p, "reason", true);
    opt.traceroute = asBool(p, "traceroute", false);
    opt.os_guess = asBool(p, "os_guess", false);
    opt.max_retries = asInt(p, "max_retries", 2);
    opt.host_timeout_s = asInt(p, "host_timeout_s", 0);
    opt.discovery_method = p.value("discovery_method", std::string("default"));
    opt.scan_type = p.value("scan_type", std::string("connect"));
    opt.port_mode = p.value("port_mode", std::string("top"));
    opt.top_ports = asInt(p, "top_ports", 1000);
    opt.port_list = p.value("port_list", std::string());
    opt.version = asBool(p, "version", false);
    opt.version_intensity = asInt(p, "version_intensity", 7);
    opt.os_scan = asBool(p, "os_scan", false);
    opt.script_args = p.value("script_args", std::string());
    opt.exclude = p.value("exclude", std::string());
    opt.min_rate = asInt(p, "min_rate", 0);
    opt.max_rate = asInt(p, "max_rate", 0);
    opt.timeout_s = asInt(p, "timeout_s", 0);
    if (p.contains("script_groups") && p["script_groups"].is_array()) {
        for (auto& x : p["script_groups"])
            if (x.is_string()) opt.script_groups.push_back(x.get<std::string>());
    }
    if (p.contains("script_names")) {
        // 表单里是逗号分隔字符串，模型/接口也可能给数组
        if (p["script_names"].is_array()) {
            for (auto& x : p["script_names"])
                if (x.is_string()) opt.script_names.push_back(x.get<std::string>());
        } else if (p["script_names"].is_string()) {
            std::string s = p["script_names"].get<std::string>();
            size_t pos = 0;
            while (pos <= s.size()) {
                size_t comma = s.find(',', pos);
                std::string one = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                while (!one.empty() && (one.front() == ' ' || one.front() == '\t')) one.erase(one.begin());
                while (!one.empty() && (one.back() == ' ' || one.back() == '\t')) one.pop_back();
                if (!one.empty()) opt.script_names.push_back(one);
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        }
    }
    return nmapValidate(opt, err);
}

json start(const json& p) {
    std::thread prev;
    {
        std::lock_guard<std::mutex> lk(g_job.mu);
        if (g_job.running) return json{{"ok", false}, {"error", "已经有一次扫描在跑，等它结束或先停止"}};
        prev = std::move(g_job.th);
    }
    // 上一次的线程可能正要拿 g_job.mu 收尾，join 必须在锁外做，否则会互相等
    if (prev.joinable()) prev.join();

    NmapOptions opt;
    std::string err;
    if (!optionsFrom(p, opt, err)) return json{{"ok", false}, {"error", err}};
    std::string ver;
    if (!nmapAvailable(ver)) {
        return json{{"ok", false},
                    {"error", "设备上没有可用的 nmap，先装 nmap（apt-get install nmap / opkg install nmap）"}};
    }
    std::lock_guard<std::mutex> lk(g_job.mu);
    if (g_job.running) return json{{"ok", false}, {"error", "已经有一次扫描在跑，等它结束或先停止"}};
    g_job.stop.store(false);
    g_job.running = true;
    g_job.done = false;
    g_job.cancelled = false;
    g_job.started_ms = nowMs();
    g_job.result = json{{"state", "running"}, {"profile", opt.profile}, {"target", opt.target},
                        {"nmap", ver}};
    uint64_t started = g_job.started_ms;
    g_job.th = std::thread(runJob, opt, started);
    uint64_t job = started;
    return json{{"ok", true},
                {"data", json{{"job", std::to_string(job)}, {"state", "running"},
                              {"nmap", ver}, {"target", opt.target}, {"profile", opt.profile}}}};
}

json poll(const json& p) {
    std::lock_guard<std::mutex> lk(g_job.mu);
    std::string want = p.value("job", std::string());
    std::string cur = std::to_string(g_job.started_ms);
    if (!want.empty() && !g_job.running && g_job.started_ms && want != cur) {
        return json{{"ok", false}, {"error", "作业已不存在（插件重启或已开始新的扫描）"}, {"done", true}};
    }
    if (g_job.running) {
        json o = g_job.result.is_object() ? g_job.result : json::object();
        o["state"] = "running";
        o["done"] = false;
        o["elapsed_ms"] = (long long)(nowMs() - g_job.started_ms);
        o["job"] = cur;
        return json{{"ok", true}, {"data", o}};
    }
    if (!g_job.done) {
        return json{{"ok", true}, {"data", json{{"state", "idle"}, {"done", true},
                                                {"note", "还没有扫描结果"}}}};
    }
    json o = g_job.result;
    o["job"] = cur;
    return json{{"ok", true}, {"data", o}};
}

json cancel() {
    std::lock_guard<std::mutex> lk(g_job.mu);
    if (!g_job.running) return json{{"ok", true}, {"data", json{{"state", "idle"}}}};
    g_job.stop.store(true);
    return json{{"ok", true}, {"data", json{{"state", "cancelling"}}}};
}

json info() {
    std::string ver;
    bool has = nmapAvailable(ver);
    std::lock_guard<std::mutex> lk(g_job.mu);
    return json{{"ok", true},
                {"data", json{{"available", has},
                              {"version", ver},
                              {"path", nmapPath()},
                              {"running", g_job.running},
                              {"elapsed_ms", g_job.running ? (long long)(nowMs() - g_job.started_ms) : 0}}}};
}

} // namespace

extern "C" __attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    std::call_once(g_ui_once, [] { g_ui = uiJson().dump(); });
    static const rt_plugin_desc kDesc = {
        RT_PLUGIN_ABI,
        rt_plugin_meta_lan_nmap::id,
        rt_plugin_meta_lan_nmap::name,
        rt_plugin_meta_lan_nmap::version,
        rt_plugin_meta_lan_nmap::description,
        nullptr,   // ui_json 在 entry 里填，见下
        kOps,
        rt_plugin_meta_lan_nmap::arch,
        nullptr,
        rt_plugin_meta_lan_nmap::default_enabled,
        __DATE__,
        rt_plugin_meta_lan_nmap::kind,
        rt_plugin_meta_lan_nmap::host_min,
    };
    static rt_plugin_desc d = kDesc;
    d.ui_json = g_ui.c_str();
    return &d;
}

static json runPlugin(const std::string& name, const json& p) {
    if (name == "start") return start(p);
    if (name == "poll") return poll(p);
    if (name == "cancel") return cancel();
    if (name == "info") return info();
    return json{{"ok", false}, {"error", "unsupported op: " + name}};
}

RT_PLUGIN_INVOKE(runPlugin, "插件执行失败")

extern "C" __attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    (void)host;
    std::call_once(g_ui_once, [] { g_ui = uiJson().dump(); });
    return 0;
}

extern "C" __attribute__((visibility("default"))) void rt_plugin_shutdown(void) {
    g_job.stop.store(true);
    // join 必须在锁外：作业线程收尾时要拿 g_job.mu，持锁等它会互相卡死
    std::thread t;
    {
        std::lock_guard<std::mutex> lk(g_job.mu);
        t = std::move(g_job.th);
    }
    if (t.joinable()) t.join();
}

// 扫描作业在跑：宿主空闲回收必须跳过，否则作业会被卸载打断
extern "C" __attribute__((visibility("default"))) int rt_plugin_busy(void) {
    std::lock_guard<std::mutex> lk(g_job.mu);
    return g_job.running ? 1 : 0;
}

extern "C" __attribute__((visibility("default"))) void rt_plugin_free(char* s) { free(s); }
