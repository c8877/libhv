// 表单建议的确定性校验：模型给的值得先过这里，再决定是交给页面还是重试/拒绝。
//
// 为什么要有这一层：提示词只能“劝”，劝不住的时候模型照样会给出一个看着很像的值
// （把设备地址写成已占用的、把管理端口放行给 0.0.0.0/0）。这些判断是纯规则的，
// 放在代码里比放在提示词里可靠，也不受模型换版本影响。
//
// 返回空串 = 通过；返回非空 = 失败原因（会拼进重试提示，也会回给前端）。
#include "ai/ai_internal.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

bool parseIpv4(const std::string& s, unsigned& out) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    char tail = 0;
    if (std::sscanf(s.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    out = (a << 24) | (b << 16) | (c << 8) | d;
    return true;
}

// "192.168.1.20/24" → net=192.168.1.0, prefix=24
bool parseCidr(const std::string& s, unsigned& net, int& prefix) {
    size_t slash = s.find('/');
    if (slash == std::string::npos) return false;
    unsigned ip = 0;
    if (!parseIpv4(s.substr(0, slash), ip)) return false;
    int p = atoi(s.c_str() + slash + 1);
    if (p < 0 || p > 32) return false;
    unsigned mask = p == 0 ? 0u : (0xFFFFFFFFu << (32 - p));
    net = ip & mask;
    prefix = p;
    return true;
}

bool ipInNet(unsigned ip, unsigned net, int prefix) {
    unsigned mask = prefix == 0 ? 0u : (0xFFFFFFFFu << (32 - prefix));
    return (ip & mask) == net;
}

std::string hostOf(const std::string& cidr) {
    size_t slash = cidr.find('/');
    return slash == std::string::npos ? cidr : cidr.substr(0, slash);
}

std::string typeOf(const json& defs, const std::string& key) {
    if (!defs.is_array()) return std::string();
    for (auto& f : defs) {
        if (f.value("key", std::string()) == key) return f.value("type", std::string("text"));
    }
    return std::string();
}

bool isNum(const std::string& s) {
    if (s.empty() || s.size() > 12) return false;
    for (char c : s)
        if (!(c >= '0' && c <= '9')) return false;
    return true;
}

// 接口地址里的所有网段（"ip/prefix" 形式）
bool cidrInAnyInterface(const json& ctx, const std::string& ifname, unsigned net, int prefix) {
    if (!ctx.contains("interfaces") || !ctx["interfaces"].is_array()) return true;  // 没给上下文就不拦
    for (auto& i : ctx["interfaces"]) {
        if (!ifname.empty() && i.value("ifname", std::string()) != ifname) continue;
        for (auto& a : i["addresses"]) {
            if (!a.is_string()) continue;
            unsigned n = 0;
            int p = 0;
            if (parseCidr(a.get<std::string>(), n, p) && n == net && p == prefix) return true;
        }
    }
    return false;
}

// 按 cidr 反查它属于哪个接口：静态地址表单的 ifname 是弹窗上下文，不一定在 fields 里
std::string ifnameOfCidr(const json& ctx, const std::string& cidr) {
    unsigned net = 0;
    int prefix = 0;
    if (!parseCidr(cidr, net, prefix)) return std::string();
    if (!ctx.contains("interfaces") || !ctx["interfaces"].is_array()) return std::string();
    for (auto& i : ctx["interfaces"]) {
        if (!i.contains("addresses") || !i["addresses"].is_array()) continue;
        for (auto& a : i["addresses"]) {
            if (!a.is_string()) continue;
            unsigned n = 0;
            int p = 0;
            if (parseCidr(a.get<std::string>(), n, p) && n == net && p == prefix)
                return i.value("ifname", std::string());
        }
    }
    return std::string();
}

bool ipInList(const json& ctx, const char* arr, const char* field, const std::string& ip) {
    if (!ctx.contains(arr) || !ctx[arr].is_array()) return false;
    for (auto& x : ctx[arr]) {
        if (x.is_string() && hostOf(x.get<std::string>()) == ip) return true;
        if (x.is_object() && x.value(field, std::string()) == ip) return true;
    }
    return false;
}

// 该接口现有的地址（含 /prefix）
std::string existingIfaceAddr(const json& ctx, const std::string& ifname, const std::string& ip) {
    if (!ctx.contains("interfaces") || !ctx["interfaces"].is_array()) return std::string();
    for (auto& i : ctx["interfaces"]) {
        for (auto& a : i["addresses"]) {
            if (a.is_string() && hostOf(a.get<std::string>()) == ip)
                return i.value("ifname", std::string()) + " 已有 " + a.get<std::string>();
        }
    }
    (void)ifname;
    return std::string();
}

std::string defaultRouteDev(const json& ctx) {
    if (!ctx.contains("default_routes") || !ctx["default_routes"].is_array()) return std::string();
    for (auto& r : ctx["default_routes"]) {
        if (r.value("dst", std::string()) == "default") return r.value("dev", std::string());
    }
    return std::string();
}

std::string defaultGateway(const json& ctx) {
    if (!ctx.contains("default_routes") || !ctx["default_routes"].is_array()) return std::string();
    for (auto& r : ctx["default_routes"]) {
        if (r.value("dst", std::string()) == "default") return r.value("gateway", std::string());
    }
    return std::string();
}

// 地址类表单（添加地址 / 静态地址）
std::string checkAddressForm(const json& defs, const json& out, const json& values, const json& ctx,
                             bool allow_gateway) {
    std::string ifname = out.value("ifname", values.value("ifname", ctx.value("ifname", std::string())));
    std::string cidr = out.value("cidr", values.value("cidr", std::string()));
    // 静态地址的接口是弹窗上下文：字段里没有 ifname 时按 cidr 反查，
    // 否则下面「不是默认路由出口就别给网关」这条会静默跳过。
    if (ifname.empty()) ifname = ifnameOfCidr(ctx, cidr);

    if (out.contains("cidr")) {
        unsigned net = 0;
        int prefix = 0;
        if (!parseCidr(cidr, net, prefix)) return "cidr 不是合法的 地址/前缀";
        if (!cidrInAnyInterface(ctx, ifname, net, prefix))
            return ifname.empty() ? "cidr 不在任何接口的已有网段里；追加/修改地址必须沿用原网段"
                                  : ("cidr 不在 " + ifname + " 的已有网段里；追加/修改地址必须沿用原网段");
        std::string ip = hostOf(cidr);
        std::string dup = existingIfaceAddr(ctx, ifname, ip);
        if (!dup.empty()) return "cidr 与现有地址重复：" + dup;
        if (ipInList(ctx, "neighbors", "ip", ip)) return "cidr 已被邻居表里的主机占用：" + ip;
        if (ip == defaultGateway(ctx)) return "cidr 不能使用默认网关地址 " + ip;
    }

    if (allow_gateway && out.contains("gateway") && !out["gateway"].get<std::string>().empty()) {
        std::string gw = out["gateway"].get<std::string>();
        unsigned gip = 0;
        if (!parseIpv4(gw, gip)) return "gateway 不是合法 IPv4";
        unsigned net = 0;
        int prefix = 0;
        if (!cidr.empty() && parseCidr(cidr, net, prefix) && !ipInNet(gip, net, prefix))
            return "gateway 与地址不在同一网段";
        std::string dev = defaultRouteDev(ctx);
        if (!dev.empty() && !ifname.empty() && dev != ifname)
            return "该接口不是默认路由出口（当前是 " + dev + "），给网关会抢掉现有默认路由";
    }
    return std::string();
}

std::string checkFirewall(const json& out) {
    if (!out.contains("spec")) return std::string();
    std::string spec = lower(out["spec"].get<std::string>());
    if (spec.find("flush") != std::string::npos || spec.find(" -f") != std::string::npos ||
        spec.find("-x") != std::string::npos || spec.find("delete") != std::string::npos)
        return "规则里不能有 flush/删除动作，加规则只允许追加";
    bool accept = spec.find("accept") != std::string::npos;
    if (accept) {
        bool has_src = spec.find("-s ") != std::string::npos ||
                       spec.find("saddr") != std::string::npos ||
                       spec.find("iif") != std::string::npos;
        if (!has_src) return "放行规则必须带来源限制（-s / saddr / iif），不能对所有人开放";
        if (spec.find("0.0.0.0/0") != std::string::npos || spec.find(" any") != std::string::npos)
            return "放行规则不能用 0.0.0.0/0 或 any 作为来源";
    }
    return std::string();
}

long long numOrUnlimited(const std::string& s, bool& ok) {
    std::string t = lower(s);
    ok = true;
    if (t == "unlimited" || t == "-1") return -1;
    if (!isNum(t)) {
        ok = false;
        return 0;
    }
    return atoll(t.c_str());
}

std::string checkRlimit(const json& out, const json& values) {
    std::string soft = out.value("soft", values.value("soft", std::string()));
    std::string hard = out.value("hard", values.value("hard", std::string()));
    bool ok1 = false, ok2 = false;
    long long s = numOrUnlimited(soft, ok1);
    long long h = numOrUnlimited(hard, ok2);
    if (!soft.empty() && !ok1) return "soft 只能是数字或 unlimited";
    if (!hard.empty() && !ok2) return "hard 只能是数字或 unlimited";
    if (ok1 && ok2 && s >= 0 && h >= 0 && s > h) return "soft 不能大于 hard";
    return std::string();
}

std::string checkStrace(const json& out, const json& values, const json& ctx) {
    std::string pid = out.value("pid", values.value("pid", std::string()));
    if (!pid.empty() && isNum(pid) && ctx.contains("processes") && ctx["processes"].is_array() &&
        !ctx["processes"].empty()) {
        bool found = false;
        for (auto& p : ctx["processes"]) {
            long long v = p.is_object() ? p.value("pid", 0LL) : 0;
            if (std::to_string(v) == pid) found = true;
        }
        if (!found) return "pid " + pid + " 不在进程列表里，别猜进程号";
    }
    std::string sec = out.value("seconds", std::string());
    if (!sec.empty() && isNum(sec) && (atoll(sec.c_str()) < 1 || atoll(sec.c_str()) > 20))
        return "seconds 只能在 1-20";
    return std::string();
}

std::string checkCert(const json& out) {
    if (out.contains("cn")) {
        std::string cn = out["cn"].get<std::string>();
        if (cn.empty() || cn.size() > 64) return "cn 长度 1-64";
        for (char c : cn) {
            bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '.' || c == '_' || c == '-';
            if (!ok) return "cn 只能包含字母/数字/._-（不能有空格或中文）";
        }
    }
    if (out.contains("days")) {
        std::string d = out["days"].get<std::string>();
        if (!isNum(d) || atoll(d.c_str()) < 1 || atoll(d.c_str()) > 3650) return "有效期只能是 1-3650 天";
    }
    if (out.contains("key_bits")) {
        std::string b = out["key_bits"].get<std::string>();
        if (b != "2048" && b != "3072" && b != "4096") return "RSA 位数只能是 2048/3072/4096";
    }
    if (out.contains("key_type")) {
        std::string t = lower(out["key_type"].get<std::string>());
        if (t != "ec" && t != "rsa") return "密钥算法只能是 ec 或 rsa";
    }
    return std::string();
}

std::string checkRoute(const json& out, const json& values, const json& ctx) {
    std::string dst = out.value("dst", values.value("dst", std::string()));
    std::string via = out.value("via", values.value("via", std::string()));
    std::string dev = out.value("dev", values.value("dev", std::string()));
    unsigned net = 0;
    int prefix = 0;
    if (!dst.empty() && dst != "default" && !parseCidr(dst, net, prefix)) return "dst 要是 default 或 CIDR";
    if (!via.empty()) {
        unsigned vip = 0;
        if (!parseIpv4(via, vip)) return "via 不是合法 IPv4";
        if (!dev.empty() && ctx.contains("interfaces") && ctx["interfaces"].is_array()) {
            bool inDev = false, foundDev = false;
            for (auto& i : ctx["interfaces"]) {
                if (i.value("ifname", std::string()) != dev) continue;
                foundDev = true;
                for (auto& a : i["addresses"]) {
                    unsigned n = 0;
                    int p = 0;
                    if (a.is_string() && parseCidr(a.get<std::string>(), n, p) && ipInNet(vip, n, p))
                        inDev = true;
                }
            }
            if (foundDev && !inDev) return "via 不在 " + dev + " 的网段里";
        }
    }
    return std::string();
}

std::string checkRename(const json& out, const json& values, const json& ctx) {
    std::string name = out.value("name", values.value("name", std::string()));
    if (name.empty()) return std::string();
    if (name.size() > 15) return "接口名最长 15 字符";
    for (char c : name) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return "接口名只能用小写字母/数字/-/_";
    }
    if (ctx.contains("interfaces") && ctx["interfaces"].is_array()) {
        for (auto& i : ctx["interfaces"]) {
            if (i.value("ifname", std::string()) == name) return "接口名 " + name + " 已被占用";
        }
    }
    return std::string();
}

const json* findDef(const json& defs, const std::string& key) {
    if (!defs.is_array()) return nullptr;
    for (auto& f : defs)
        if (f.value("key", std::string()) == key) return &f;
    return nullptr;
}

bool charsOk(const std::string& s, const char* allowed) {
    for (char c : s) {
        if (!strchr(allowed, c)) return false;
    }
    return true;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::vector<std::string> splitList(const std::string& v) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : v) {
        if (c == ',' || c == ' ' || c == '\n' || c == '\t') {
            std::string t = trim(cur);
            if (!t.empty()) out.push_back(t);
            cur.clear();
        } else {
            cur += c;
        }
    }
    std::string t = trim(cur);
    if (!t.empty()) out.push_back(t);
    return out;
}

// context 里某个字符串数组的成员判断：existing / existing_usernames / existing_hostport …
bool inCtxList(const json& ctx, const char* key, const std::string& v) {
    if (!ctx.contains(key) || !ctx[key].is_array()) return false;
    for (auto& x : ctx[key]) {
        if (x.is_string() && x.get<std::string>() == v) return true;
    }
    return false;
}

bool isPort(const std::string& s) {
    if (!isNum(s)) return false;
    long long p = atoll(s.c_str());
    return p >= 1 && p <= 65535;
}

// 通用类型校验：无论哪张表，cidr/ip/dns/int/bool/enum/list/argv 的写法先过一遍
std::string checkTypes(const json& defs, const json& out) {
    for (auto it = out.begin(); it != out.end(); ++it) {
        std::string t = typeOf(defs, it.key());
        std::string v = it.value().is_string() ? it.value().get<std::string>() : std::string();
        if (v.empty()) continue;
        const json* def = findDef(defs, it.key());
        // 有候选值就只能从候选里选（int 也一样：有效期只允许 0/7/30/90/365 这种）
        if (def && def->contains("options") && (*def)["options"].is_array()) {
            bool found = false;
            for (auto& o : (*def)["options"]) {
                if (o.is_string() && o.get<std::string>() == v) found = true;
                if (o.is_number_integer() && std::to_string(o.get<long long>()) == v) found = true;
            }
            if (!found) return it.key() + "=" + v + " 不在可选项里";
        }
        if (t == "cidr") {
            unsigned n = 0;
            int p = 0;
            if (!parseCidr(v, n, p)) return it.key() + " 不是合法的地址/前缀";
        } else if (t == "ip") {
            unsigned ip = 0;
            if (!parseIpv4(v, ip)) return it.key() + " 不是合法 IPv4";
        } else if (t == "int") {
            if (!isNum(v) && !(v.size() > 1 && v[0] == '-' && isNum(v.substr(1))))
                return it.key() + " 应该是整数";
            if (def && def->contains("min") && (*def)["min"].is_number() &&
                atoll(v.c_str()) < (*def)["min"].get<long long>())
                return it.key() + " 不能小于 " + std::to_string((*def)["min"].get<long long>());
            if (def && def->contains("max") && (*def)["max"].is_number() &&
                atoll(v.c_str()) > (*def)["max"].get<long long>())
                return it.key() + " 不能大于 " + std::to_string((*def)["max"].get<long long>());
        } else if (t == "bool") {
            std::string b = lower(v);
            if (b != "true" && b != "false" && b != "0" && b != "1")
                return it.key() + " 应该是 true/false";
        } else if (t == "list") {
            auto items = splitList(v);
            if (items.empty() || items.size() > 32) return it.key() + " 应该是逗号分隔的列表";
        } else if (t == "argv") {
            size_t start = 0;
            int lines = 0;
            while (start <= v.size() && lines < 64) {
                size_t nl = v.find('\n', start);
                std::string line =
                    trim(v.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
                if (!line.empty()) {
                    lines++;
                    if (line.size() > 400) return it.key() + " 里有一行太长";
                }
                if (nl == std::string::npos) break;
                start = nl + 1;
            }
        }
    }
    return std::string();
}

// 自动处置规则：命令真的会在设备上跑，这一层拦的是「看着像命令、实际是灾难」的写法
std::string checkPlaybook(const json& out, const json& values, const json& ctx) {
    // 这些程序在这里一律不收：shell、提权、删除、重启。用户真要做得自己手填
    static const char* kDeny[] = {"sh",     "bash",    "dash",   "zsh",     "su",      "sudo",
                                  "rm",     "dd",      "mkfs",   "reboot",  "shutdown", "halt",
                                  "poweroff", "init"};
    auto val = [&](const char* k) { return out.value(k, values.value(k, std::string())); };

    if (out.contains("name")) {
        std::string n = trim(out["name"].get<std::string>());
        if (n.empty() || n.size() > 64) return "name 长度 1-64";
    }
    if (out.contains("event")) {
        std::string e = out["event"].get<std::string>();
        if (e != "device.online" && e != "device.offline" && e != "task.failed" &&
            e != "cert.expiring" && e != "*")
            return "event 只能是 device.online / device.offline / task.failed / cert.expiring / *";
    }
    if (out.contains("devid_glob")) {
        std::string g = out["devid_glob"].get<std::string>();
        if (g.empty()) return "devid_glob 留空请写 *";
        if (!charsOk(g, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789*?._-"))
            return "devid_glob 只能用字母/数字和 * ? . _ -";
    }
    // 命令可以留空（用户自己填）：给一条错命令比留空更糟，所以这里只校验「给出来的」
    std::string argv = val("argvText");
    if (!argv.empty() && strpbrk(argv.c_str(), ";|`$><") != nullptr)
        return "命令不经过 shell，不能带 ; | ` $ > <；要管道或重定向，这里做不到";
    if (!argv.empty()) {
        size_t start = 0;
        while (start <= argv.size()) {
            size_t nl = argv.find('\n', start);
            std::string line =
                trim(argv.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
            if (!line.empty()) {
                if (line[0] == '-') return "每一行必须是「程序 参数」，不能以 - 开头";
                std::string prog = line.substr(0, line.find(' '));
                size_t slash = prog.rfind('/');
                std::string base = lower(slash == std::string::npos ? prog : prog.substr(slash + 1));
                for (const char* d : kDeny) {
                    if (base == d)
                        return "命令不能以 " + base +
                               " 开头：这里只能跑单个程序，不接受 shell/提权/删除/重启";
                }
                if (ctx.contains("allow_exec") && ctx["allow_exec"].is_array() &&
                    !ctx["allow_exec"].empty()) {
                    bool ok = false;
                    for (auto& a : ctx["allow_exec"])
                        if (a.is_string() &&
                            (a.get<std::string>() == prog || a.get<std::string>() == base))
                            ok = true;
                    if (!ok) return prog + " 不在设备的 --allow-exec 白名单里，执行会被拒绝";
                }
            }
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
    }
    if (out.contains("verifyText")) {
        std::string vf = out["verifyText"].get<std::string>();
        if (strpbrk(vf.c_str(), ";|`$><") != nullptr)
            return "复核命令同样不经过 shell，不能带 ; | ` $ > <";
    }
    bool autoApply =
        out.contains("auto_apply") && lower(out["auto_apply"].get<std::string>()) == "true";
    std::string mph = val("max_per_hour");
    if (autoApply && (mph.empty() || !isNum(mph) || atoll(mph.c_str()) == 0))
        return "自动执行必须给每小时上限（max_per_hour > 0），否则事件反复触发会无限执行";
    return std::string();
}

// nmap 参数：范围与写法；侵入式脚本必须用户点名（页面在 context.intrusive 里说明）
std::string checkNmap(const json& out, const json& ctx) {
    auto range = [&](const char* k, long long lo, long long hi) -> std::string {
        if (!out.contains(k)) return std::string();
        std::string v = out[k].get<std::string>();
        if (!isNum(v) || atoll(v.c_str()) < lo || atoll(v.c_str()) > hi)
            return std::string(k) + " 只能在 " + std::to_string(lo) + "-" + std::to_string(hi);
        return std::string();
    };
    std::string e = range("timing", 0, 5);
    if (e.empty()) e = range("max_retries", 0, 5);
    if (e.empty()) e = range("version_intensity", 0, 9);
    if (e.empty()) e = range("timeout_s", 30, 300);
    if (e.empty()) e = range("min_rate", 0, 100000);
    if (e.empty()) e = range("max_rate", 0, 100000);
    if (!e.empty()) return e;
    if (out.contains("min_rate") && out.contains("max_rate") &&
        isNum(out["min_rate"].get<std::string>()) && isNum(out["max_rate"].get<std::string>()) &&
        atoll(out["max_rate"].get<std::string>().c_str()) > 0 &&
        atoll(out["min_rate"].get<std::string>().c_str()) >
            atoll(out["max_rate"].get<std::string>().c_str()))
        return "min_rate 不能大于 max_rate";
    if (out.contains("port_list")) {
        std::string pl = out["port_list"].get<std::string>();
        if (!pl.empty() && !charsOk(pl, "0123456789,- \t")) return "port_list 只能是数字、逗号和 -";
    }
    if (out.contains("exclude")) {
        std::string ex = out["exclude"].get<std::string>();
        if (!ex.empty() && !charsOk(ex, "0123456789.,/- \t")) return "exclude 只能是 IPv4 地址或网段";
    }
    if (out.contains("scan_type") && out["scan_type"].get<std::string>() == "syn" &&
        ctx.contains("priv") && ctx["priv"].is_string() && ctx["priv"].get<std::string>() != "root")
        return "SYN 扫描需要设备上有 root，这台设备不是";
    if (out.contains("script_groups")) {
        static const char* kGroups[] = {"default", "safe",    "discovery", "version", "vuln",
                                        "auth",    "brute",   "broadcast", "exploit"};
        bool intrusive = ctx.value("intrusive", false);
        for (auto& g : splitList(out["script_groups"].get<std::string>())) {
            bool known = false;
            for (const char* k : kGroups)
                if (g == k) known = true;
            if (!known) return "script_groups 里有不认识的分类：" + g;
            if ((g == "brute" || g == "exploit" || g == "auth") && !intrusive)
                return "script_groups 里的 " + g + " 是侵入式脚本，只有用户明确要求时才能给";
        }
    }
    for (const char* k : {"script_names", "script_args"}) {
        if (!out.contains(k)) continue;
        std::string v = out[k].get<std::string>();
        if (!v.empty() && strpbrk(v.c_str(), ";|`$") != nullptr)
            return std::string(k) + " 不能带 ; | ` $";
    }
    return std::string();
}

// 部署选项：设备 ID 的写法、端口列表、安装目录不能落在系统目录
std::string checkDeploy(const json& out, const json& values, const json& ctx) {
    std::string devid = out.value("devid", values.value("devid", std::string()));
    if (out.contains("devid") && !devid.empty()) {
        // 留空表示安装时用设备 MAC，只有显式命名时才校验
        if (devid.size() > 64 ||
            !charsOk(devid, "abcdefghijklmnopqrstuvwxyz0123456789._-"))
            return "devid 只能用小写字母/数字/._-，长度 1-64";
        if (devid[0] == '.' || devid[0] == '-') return "devid 不能以 . 或 - 开头";
        if (inCtxList(ctx, "existing_devids", devid)) return "devid " + devid + " 已经存在";
    }
    if (out.contains("allow")) {
        std::string v = out["allow"].get<std::string>();
        for (auto& p : splitList(v)) {
            if (!isPort(p)) return "allow 里只能是 1-65535 的端口号：" + p;
        }
    }
    if (out.contains("prefix")) {
        std::string pf = out["prefix"].get<std::string>();
        if (!pf.empty()) {
            if (pf[0] != '/' || pf.find("..") != std::string::npos ||
                !charsOk(pf, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._/-"))
                return "prefix 必须是不含 .. 的绝对路径";
            static const char* kSys[] = {"/",     "/bin", "/boot", "/dev", "/etc",
                                          "/lib",  "/proc", "/root", "/sbin", "/sys",
                                          "/usr",  "/var"};
            for (const char* d : kSys)
                if (pf == d) return std::string("prefix 不能直接用系统目录 ") + d;
        }
    }
    if (out.contains("variant")) {
        std::string v = out["variant"].get<std::string>();
        if (v != "web" && v != "lite") return "variant 只能是 web 或 lite";
    }
    return std::string();
}

std::string checkRelayAddr(const json& out, const json& ctx) {
    if (out.contains("host")) {
        std::string h = out["host"].get<std::string>();
        if (h.empty() || h.size() > 253) return "host 长度 1-253";
        if (h.find("://") != std::string::npos || h.find('/') != std::string::npos)
            return "host 不能带协议或路径，端口写进 port";
        unsigned ip = 0;
        bool v4 = parseIpv4(h, ip);
        bool v6 = h.find(':') != std::string::npos && charsOk(lower(h), "0123456789abcdef:");
        bool name = h[0] != '.' && h[h.size() - 1] != '.' &&
                    charsOk(h, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-");
        if (!v4 && !v6 && !name) return "host 只能是 IPv4、裸 IPv6 或域名";
        std::string port = out.contains("port") ? out["port"].get<std::string>() : std::string("18443");
        if (inCtxList(ctx, "existing", h + ":" + port)) return "这条地址已经在字典里：" + h + ":" + port;
    }
    if (out.contains("port")) {
        std::string p = out["port"].get<std::string>();
        if (!isPort(p)) return "port 只能在 1-65535";
    }
    if (out.contains("name") && out["name"].get<std::string>().size() > 64) return "name 最长 64";
    return std::string();
}

std::string checkDictEntry(const json& out, const json& ctx, bool is_port) {
    if (!out.contains("value")) return std::string();
    std::string v = trim(out["value"].get<std::string>());
    if (v.empty()) return "value 不能为空";
    if (inCtxList(ctx, "existing", v)) return "这条已经在字典里：" + v;
    if (is_port) {
        size_t dash = v.find('-');
        std::string a = dash == std::string::npos ? v : v.substr(0, dash);
        std::string b = dash == std::string::npos ? std::string() : v.substr(dash + 1);
        if (!isPort(a) || (!b.empty() && !isPort(b))) return "端口写成 22 或 8000-8100";
        if (!b.empty() && atoll(a.c_str()) >= atoll(b.c_str())) return "端口范围要从小到大";
    } else {
        std::string path = v.rfind("/dev/", 0) == 0 ? v.substr(5) : v;
        if (path.empty() || path.size() > 64 ||
            !charsOk(path, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._*[]-"))
            return "串口路径写成 /dev/ttyS0 或 ttyUSB*";
    }
    if (out.contains("name") && out["name"].get<std::string>().size() > 64) return "name 最长 64";
    return std::string();
}

// 起名类表单：账号/接入账号/令牌/租户/设备，格式 + 不与已有的重名
std::string checkNaming(const std::string& form_key, const json& out, const json& ctx) {
    auto dup = [&](const char* field, const char* list) -> std::string {
        if (!out.contains(field)) return std::string();
        std::string v = trim(out[field].get<std::string>());
        if (inCtxList(ctx, list, v)) return std::string(field) + " " + v + " 已经存在";
        return std::string();
    };
    auto nameOk = [&](const char* field, size_t maxlen) -> std::string {
        if (!out.contains(field)) return std::string();
        std::string v = trim(out[field].get<std::string>());
        if (v.empty()) return std::string(field) + " 不能为空";
        if (v.size() > maxlen) return std::string(field) + " 最长 " + std::to_string(maxlen) + " 字节";
        return std::string();
    };
    if (form_key == "accounts.create" || form_key == "access.account.create") {
        if (out.contains("username")) {
            std::string u = out["username"].get<std::string>();
            if (u.size() < 2 || u.size() > 64 ||
                !charsOk(u, "abcdefghijklmnopqrstuvwxyz0123456789._-"))
                return "username 只能用小写字母/数字/._-，长度 2-64";
            if (u[0] == '.' || u[0] == '-' || u[0] == '_') return "username 不能以 . _ - 开头";
            std::string d = dup("username", "existing_usernames");
            if (!d.empty()) return d;
        }
    }
    if (form_key == "accounts.create" && out.contains("role")) {
        std::string r = out["role"].get<std::string>();
        if (r != "viewer" && r != "operator" && r != "manager")
            return "role 只能是 viewer / operator / manager";
        // 页面给出当前操作者能授予的角色；超出范围的给了也会被接口拒，不如这里就说清
        if (ctx.contains("roles_available") && ctx["roles_available"].is_array() &&
            !ctx["roles_available"].empty()) {
            bool ok = false;
            for (auto& x : ctx["roles_available"])
                if (x.is_string() && x.get<std::string>() == r) ok = true;
            if (!ok) return "role " + r + " 超出你能授予的范围";
        }
    }
    if (form_key == "tenants.create") {
        std::string e = nameOk("name", 64);
        if (!e.empty()) return e;
        std::string d = dup("name", "existing");
        if (!d.empty()) return d;
    }
    if (form_key == "tokens.create" || form_key == "access.token.create") {
        std::string e = nameOk("name", 64);
        if (!e.empty()) return e;
        if (out.contains("quota_gb")) {
            std::string q = out["quota_gb"].get<std::string>();
            if (q.empty()) return "quota_gb 留空请给 0";
            bool digits = true;
            int dots = 0;
            for (char c : q) {
                if (c == '.') dots++;
                else if (!(c >= '0' && c <= '9')) digits = false;
            }
            if (!digits || dots > 1) return "quota_gb 只能是非负数字";
        }
        if (out.contains("quota_period")) {
            std::string p = out["quota_period"].get<std::string>();
            if (p != "monthly" && p != "daily" && p != "total")
                return "quota_period 只能是 monthly/daily/total";
        }
    }
    if (form_key == "agents.rename") {
        std::string e = nameOk("name", 64);
        if (!e.empty()) return e;
    }
    if (form_key == "lan.deploy.host" && out.contains("username")) {
        std::string u = out["username"].get<std::string>();
        if (u.empty() || u.size() > 32 ||
            !charsOk(u, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"))
            return "username 只能用字母/数字/._-，长度 1-32";
    }
    return std::string();
}

std::string checkRequired(const json& defs, const json& out) {
    if (!defs.is_array()) return std::string();
    std::string miss;
    for (auto& f : defs) {
        if (!f.value("required", false)) continue;
        std::string k = f.value("key", std::string());
        std::string v = (out.contains(k) && out[k].is_string()) ? out[k].get<std::string>() : std::string();
        if (!v.empty()) continue;
        miss += (miss.empty() ? "" : "、") + k + "(" + f.value("label", k) + ")";
    }
    if (miss.empty()) return std::string();
    return "缺少必填字段：" + miss;
}

}  // namespace

std::string aiValidateSuggestion(const std::string& form_key, const json& field_defs,
                                 const json& suggested, const json& values, const json& context) {
    if (!suggested.is_object() || suggested.empty()) return "没有给出任何字段";

    std::string req = checkRequired(field_defs, suggested);
    if (!req.empty()) return req;

    std::string err = checkTypes(field_defs, suggested);
    if (!err.empty()) return err;

    if (form_key == "sysop.addr.add_addr")
        return checkAddressForm(field_defs, suggested, values, context, false);
    if (form_key == "sysop.network.net_static")
        return checkAddressForm(field_defs, suggested, values, context, true);
    if (form_key == "sysop.network.net_dhcp") {
        if (suggested.contains("rollback")) {
            std::string rb = suggested["rollback"].get<std::string>();
            if (!isNum(rb) || atoll(rb.c_str()) > 900) return "回滚窗口只能在 0-900 秒";
        }
        return std::string();
    }
    if (form_key == "sysop.fw.fw_add") return checkFirewall(suggested);
    if (form_key == "sysop.rlimit.rlimit_set") return checkRlimit(suggested, values);
    if (form_key == "sysop.diag.strace") return checkStrace(suggested, values, context);
    if (form_key == "certs.manual.issue") return checkCert(suggested);
    if (form_key == "sysop.network.route_add") return checkRoute(suggested, values, context);
    if (form_key == "sysop.network.iface_rename") return checkRename(suggested, values, context);
    if (form_key == "playbooks.rule.edit") return checkPlaybook(suggested, values, context);
    if (form_key == "device.nmap.scan") return checkNmap(suggested, context);
    if (form_key == "deploy.agent.options") return checkDeploy(suggested, values, context);
    if (form_key == "relay.dict.add") return checkRelayAddr(suggested, context);
    if (form_key == "dicts.ports.add") return checkDictEntry(suggested, context, true);
    if (form_key == "dicts.ttys.add") return checkDictEntry(suggested, context, false);
    if (form_key == "accounts.create" || form_key == "access.account.create" ||
        form_key == "tenants.create" || form_key == "tokens.create" ||
        form_key == "access.token.create" || form_key == "agents.rename" ||
        form_key == "lan.deploy.host")
        return checkNaming(form_key, suggested, context);
    // 诊断命令：只能在页面给出的 id 里选
    if (form_key == "sysop.diag.diag_cmd" && suggested.contains("cmd")) {
        std::string cmd = suggested["cmd"].get<std::string>();
        if (context.contains("commands") && context["commands"].is_array() &&
            !context["commands"].empty()) {
            bool found = false;
            for (auto& c : context["commands"])
                if (c.value("id", std::string()) == cmd) found = true;
            if (!found) return "cmd " + cmd + " 不在可选命令列表里";
        }
    }
    return std::string();
}
