// 表单建议的确定性校验：模型给的值得先过这里，再决定是交给页面还是重试/拒绝。
//
// 为什么要有这一层：提示词只能“劝”，劝不住的时候模型照样会给出一个看着很像的值
// （把设备地址写成已占用的、把管理端口放行给 0.0.0.0/0）。这些判断是纯规则的，
// 放在代码里比放在提示词里可靠，也不受模型换版本影响。
//
// 返回空串 = 通过；返回非空 = 失败原因（会拼进重试提示，也会回给前端）。
#include "ai/ai_internal.hpp"

#include <cstdio>
#include <string>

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
    std::string ifname = out.value("ifname", values.value("ifname", std::string()));
    std::string cidr = out.value("cidr", values.value("cidr", std::string()));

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

// 通用类型校验：无论哪张表，cidr/ip/dns/int/bool 的写法先过一遍
std::string checkTypes(const json& defs, const json& out) {
    for (auto it = out.begin(); it != out.end(); ++it) {
        std::string t = typeOf(defs, it.key());
        std::string v = it.value().is_string() ? it.value().get<std::string>() : std::string();
        if (v.empty()) continue;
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
        } else if (t == "bool") {
            std::string b = lower(v);
            if (b != "true" && b != "false" && b != "0" && b != "1")
                return it.key() + " 应该是 true/false";
        }
    }
    return std::string();
}

}  // namespace

std::string aiValidateSuggestion(const std::string& form_key, const json& field_defs,
                                 const json& suggested, const json& values, const json& context) {
    if (!suggested.is_object() || suggested.empty()) return "没有给出任何字段";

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
