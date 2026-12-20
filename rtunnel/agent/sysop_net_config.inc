// ---------------------------------------------------------------- 回滚窗口

struct NetRollback {
    bool active = false;
    int64_t deadline = 0;
    std::string ifname;
    std::string backend;
    std::string path;       // networkd 配置文件；NM 为空
    bool had_file = false;
    std::string backup;
    std::vector<std::vector<std::string> > undo;
};

static NetRollback g_netRb;
static std::mutex g_netRbMu;
static bool g_netRbThread = false;
static std::mutex g_netApplyMu;   // 应用/回滚互斥，避免两个 reconfigure 交叉

static void netUndo(const NetRollback& rb) {
    if (rb.backend == "networkd" && !rb.path.empty()) {
        std::string err;
        if (rb.had_file)
            writeFileTrunc(rb.path, rb.backup, err);
        else
            unlink(rb.path.c_str());
    }
    for (size_t i = 0; i < rb.undo.size(); ++i) runCmd(rb.undo[i], 10000, 4096);
}

static void netRollbackLoop() {
    for (;;) {
        usleep(400000);
        NetRollback rb;
        {
            std::lock_guard<std::mutex> lk(g_netRbMu);
            if (!g_netRb.active || netMonoMs() < g_netRb.deadline) continue;
            rb = g_netRb;
            g_netRb.active = false;
        }
        {
            std::lock_guard<std::mutex> lk(g_netApplyMu);
            netUndo(rb);
        }
        fprintf(stderr, "[sysop-root] 网络配置已回滚：%s\n", rb.ifname.c_str());
    }
}

static void netStartRollback(const NetRollback& rb, int seconds) {
    if (seconds <= 0) return;
    std::lock_guard<std::mutex> lk(g_netRbMu);
    g_netRb = rb;
    g_netRb.active = true;
    g_netRb.deadline = netMonoMs() + (int64_t)seconds * 1000;
    if (!g_netRbThread) {
        g_netRbThread = true;
        std::thread(netRollbackLoop).detach();
    }
}

static json opNetConfirm(const json&) {
    std::lock_guard<std::mutex> lk(g_netRbMu);
    json d;
    d["pending"] = g_netRb.active;
    if (g_netRb.active) {
        d["ifname"] = g_netRb.ifname;
        g_netRb.active = false;
    }
    return okData("net_confirm", d);
}

static json opNetRollback(const json&) {
    NetRollback rb;
    {
        std::lock_guard<std::mutex> lk(g_netRbMu);
        if (!g_netRb.active) return fail("net_rollback", "没有待回滚的配置");
        rb = g_netRb;
        g_netRb.active = false;
    }
    std::lock_guard<std::mutex> lk(g_netApplyMu);
    netUndo(rb);
    json d;
    d["ifname"] = rb.ifname;
    return okData("net_rollback", d);
}

static bool netDnsList(const json& p, std::vector<std::string>& out, std::string& err) {
    out.clear();
    if (!p.is_object() || !p.contains("dns") || p["dns"].is_null()) return true;
    if (!p["dns"].is_array()) {
        err = "dns 需要是数组";
        return false;
    }
    if (p["dns"].size() > 4) {
        err = "最多填 4 个 DNS";
        return false;
    }
    for (size_t i = 0; i < p["dns"].size(); ++i) {
        if (!p["dns"][i].is_string()) {
            err = "DNS 必须是 IP 字符串";
            return false;
        }
        std::string one = trim(p["dns"][i].get<std::string>());
        if (one.empty()) continue;
        unsigned char buf[16];
        if (inet_pton(AF_INET, one.c_str(), buf) != 1 && inet_pton(AF_INET6, one.c_str(), buf) != 1) {
            err = "DNS 不是合法 IP：" + one;
            return false;
        }
        out.push_back(one);
    }
    return true;
}

static std::string networkdFileFor(const std::string& ifname) {
    return "/etc/systemd/network/10-rtunnel-" + ifname + ".network";
}

static std::string networkdBody(const std::string& ifname, bool dhcp, const std::string& cidr,
                                const std::string& gw, const std::vector<std::string>& dns) {
    std::string body = "[Match]\nName=" + ifname + "\n\n[Network]\n";
    if (dhcp)
        body += "DHCP=yes\n";
    else
        body += "Address=" + cidr + "\n";
    if (!gw.empty()) body += "Gateway=" + gw + "\n";
    if (!dns.empty()) {
        body += "DNS=";
        for (size_t i = 0; i < dns.size(); ++i) body += (i ? " " : "") + dns[i];
        body += "\n";
    }
    return body;
}

// 应用后重新加载；networkctl 缺失时退回重启 networkd
static bool networkdApply(const std::string& ifname, std::string& err) {
    std::vector<std::vector<std::string> > cmds;
    if (toolExists("networkctl")) {
        cmds.push_back(std::vector<std::string>{"networkctl", "reload"});
        cmds.push_back(std::vector<std::string>{"networkctl", "reconfigure", ifname});
    } else {
        cmds.push_back(std::vector<std::string>{"systemctl", "restart", "systemd-networkd"});
    }
    for (size_t i = 0; i < cmds.size(); ++i) {
        CmdOut r = runCmd(cmds[i], 15000, 8192);
        if (!r.ran || r.exit_code != 0) {
            err = trim(r.err.empty() ? r.out : r.err);
            if (err.empty()) err = "命令执行失败";
            return false;
        }
    }
    return true;
}

static json netApply(const std::string& op, const json& p, bool dhcp) {
    json out;
    if (!rootOnly(op, out)) return out;
    std::string ifname = getStr(p, "ifname", 64);
    if (!validIfaceName(ifname)) return fail(op, "接口不存在或名称不合法（lo 不允许修改）");
    long long rollbackSec = 120;
    if (p.is_object() && p.contains("rollback_sec") && !getInt(p, "rollback_sec", rollbackSec))
        return fail(op, "回滚窗口需要是秒数");
    if (rollbackSec < 0 || rollbackSec > 900) return fail(op, "回滚窗口需要在 0–900 秒之间");

    std::string cidr, addr;
    std::string gw = getStr(p, "gateway", 64);
    int prefix = 0;
    if (!dhcp) {
        cidr = getStr(p, "cidr", 64);
        if (cidr.empty()) return fail(op, "请填写地址/前缀，例如 192.168.1.20/24");
        if (!splitCidr(cidr, addr, prefix)) return fail(op, "地址需要写成 IPv4/IPv6 加前缀");
    }
    unsigned char abuf[16], gbuf[16];
    if (!gw.empty()) {
        bool is4 = inet_pton(AF_INET, gw.c_str(), gbuf) == 1;
        bool is6 = inet_pton(AF_INET6, gw.c_str(), gbuf) == 1;
        if (!is4 && !is6) return fail(op, "网关不是合法 IP");
        bool addr4 = inet_pton(AF_INET, addr.c_str(), abuf) == 1;
        if (!dhcp && is4 != addr4) return fail(op, "网关和地址的协议族不一致");
    }
    std::vector<std::string> dns;
    std::string derr;
    if (!netDnsList(p, dns, derr)) return fail(op, derr);

    std::string backend = netBackend();

    if (backend == "networkd") {
        std::string path = networkdFileFor(ifname);
        std::string body = networkdBody(ifname, dhcp, cidr, gw, dns);
        NetRollback rb;
        rb.ifname = ifname;
        rb.backend = backend;
        rb.path = path;
        rb.had_file = exists(path);
        if (rb.had_file) rb.backup = readFile(path, 65536);
        if (toolExists("networkctl")) {
            rb.undo.push_back(std::vector<std::string>{"networkctl", "reload"});
            rb.undo.push_back(std::vector<std::string>{"networkctl", "reconfigure", ifname});
        } else {
            rb.undo.push_back(std::vector<std::string>{"systemctl", "restart", "systemd-networkd"});
        }

        std::lock_guard<std::mutex> lk(g_netApplyMu);
        std::string werr;
        mkdir("/etc/systemd/network", 0755);
        if (!writeFileTrunc(path, body, werr)) return fail(op, "写配置失败：" + werr);
        std::string aerr;
        if (!networkdApply(ifname, aerr)) {
            netUndo(rb);   // 应用失败立刻恢复，别把设备留在半配置状态
            return fail(op, "应用配置失败：" + aerr);
        }
        netStartRollback(rb, (int)rollbackSec);

        json d;
        d["ifname"] = ifname;
        d["method"] = dhcp ? "dhcp" : "static";
        d["cidr"] = dhcp ? std::string() : cidr;
        d["gateway"] = gw;
        d["dns"] = dns;
        d["file"] = path;
        d["rollback_sec"] = rollbackSec;
        d["persistent"] = true;
        return okData(op, d);
    }

    if (backend == "network-manager") {
        std::string conn = nmConnFor(ifname);
        if (conn.empty()) return fail(op, "找不到接口对应的 NetworkManager 连接");
        // 先记住旧值，回滚时按原样写回去
        CmdOut cur = runCmd({"nmcli", "-t", "-f", "ipv4.method,ipv4.addresses,ipv4.gateway,ipv4.dns",
                             "con", "show", conn},
                            5000, 16384);
        std::string oldMethod = nmValue(cur.out, "ipv4.method");
        std::string oldAddrs = nmValue(cur.out, "ipv4.addresses");
        std::string oldGw = nmValue(cur.out, "ipv4.gateway");
        std::string oldDns = nmValue(cur.out, "ipv4.dns");
        if (oldMethod.empty()) oldMethod = "auto";

        NetRollback rb;
        rb.ifname = ifname;
        rb.backend = backend;
        {
            std::vector<std::string> undo = {"nmcli", "con", "mod", conn,
                                             "ipv4.method", oldMethod,
                                             "ipv4.addresses", oldAddrs,
                                             "ipv4.gateway", oldGw,
                                             "ipv4.dns", oldDns};
            rb.undo.push_back(undo);
            rb.undo.push_back(std::vector<std::string>{"nmcli", "con", "up", conn});
        }

        std::vector<std::string> mod = {"nmcli", "con", "mod", conn, "ipv4.method", dhcp ? "auto" : "manual",
                                        "ipv4.addresses", dhcp ? std::string() : cidr,
                                        "ipv4.gateway", gw, "ipv4.dns", ""};
        std::string dnsJoin;
        for (size_t i = 0; i < dns.size(); ++i) dnsJoin += (i ? " " : "") + dns[i];
        mod[mod.size() - 1] = dnsJoin;

        std::lock_guard<std::mutex> lk(g_netApplyMu);
        CmdOut r = runCmd(mod, 15000, 16384);
        if (!r.ran || r.exit_code != 0) {
            std::string msg = trim(r.err.empty() ? r.out : r.err);
            return fail(op, "修改连接失败：" + (msg.empty() ? std::string("nmcli 无输出") : msg));
        }
        CmdOut up = runCmd({"nmcli", "con", "up", conn}, 30000, 16384);
        if (!up.ran || up.exit_code != 0) {
            netUndo(rb);
            std::string msg = trim(up.err.empty() ? up.out : up.err);
            return fail(op, "启用连接失败：" + (msg.empty() ? std::string("nmcli 无输出") : msg));
        }
        netStartRollback(rb, (int)rollbackSec);

        json d;
        d["ifname"] = ifname;
        d["conn"] = conn;
        d["method"] = dhcp ? "dhcp" : "static";
        d["cidr"] = dhcp ? std::string() : cidr;
        d["gateway"] = gw;
        d["dns"] = dns;
        d["rollback_sec"] = rollbackSec;
        d["persistent"] = true;
        return okData(op, d);
    }

    std::string name = netBackendName(backend);
    return fail(op, "这台设备的网络由 " + name +
                          " 管理，界面不改写它的配置文件（避免和已有定义冲突）；"
                          "需要改地址请手工调整，或先用「添加地址」做临时配置。");
}

static json opNetStatic(const json& p) { return netApply("net_static", p, false); }
static json opNetDhcp(const json& p) { return netApply("net_dhcp", p, true); }

// ---------------------------------------------------------------- 路由

static json opRoute(const json& p, bool add) {
    const char* op = add ? "route_add" : "route_del";
    json out;
    if (!rootOnly(op, out)) return out;
    if (!toolExists("ip")) return fail(op, toolError("ip"));
    std::string dst = getStr(p, "dst", 64);
    std::string via = getStr(p, "via", 64);
    std::string dev = getStr(p, "dev", 64);
    long long metric = -1;
    if (p.is_object() && p.contains("metric") && !p["metric"].is_null()) {
        if (!getInt(p, "metric", metric) || metric < 0 || metric > 65535)
            return fail(op, "metric 需要在 0–65535 之间");
    }
    if (dst.empty()) dst = "default";
    std::string daddr;
    int prefix = 0;
    if (dst != "default" && !splitCidr(dst, daddr, prefix))
        return fail(op, "目标需要是 default 或 CIDR，例如 10.0.0.0/8");
    unsigned char buf[16];
    if (!via.empty() && inet_pton(AF_INET, via.c_str(), buf) != 1 &&
        inet_pton(AF_INET6, via.c_str(), buf) != 1)
        return fail(op, "网关不是合法 IP");
    if (!validIfaceName(dev)) return fail(op, "请选择合法的出口接口");

    std::vector<std::string> argv = {"ip", "route", add ? "replace" : "del", dst};
    if (!via.empty()) {
        argv.push_back("via");
        argv.push_back(via);
    }
    argv.push_back("dev");
    argv.push_back(dev);
    if (metric >= 0) {
        argv.push_back("metric");
        argv.push_back(std::to_string(metric));
    }
    CmdOut r = runCmd(argv, 6000, 8192);
    if (!r.ran) return fail(op, r.error.empty() ? "ip 启动失败" : r.error);
    if (r.exit_code != 0) {
        json f = cmdFail(op, r);
        std::string raw = r.err + r.out;
        if (raw.find("No such process") != std::string::npos ||
            raw.find("Cannot find device") != std::string::npos)
            f["error"] = std::string("路由不存在或接口已失效");
        return f;
    }
    json d;
    d["dst"] = dst;
    d["via"] = via;
    d["dev"] = dev;
    d["metric"] = metric;
    return okData(op, d);
}

static json opRouteAdd(const json& p) { return opRoute(p, true); }
static json opRouteDel(const json& p) { return opRoute(p, false); }

// ------------------------------------------------------------------ 控制（写）
//
// 只在 agent 以 root 运行时开放；参数与只读查询同样逐项校验，argv 全部在这里拼装。
// 网络改名/启停、地址增删、GPIO 导出与电平、RTC 校时都会直接影响设备，失败原因原样返回。

json opNetLink(const json& p) {
    json out;
    if (!rootOnly("net_link", out)) return out;
    std::string ifname = getStr(p, "ifname", 64);
    std::string action = getStr(p, "action", 8);
    if (!validIfaceName(ifname)) return fail("net_link", "接口不存在或名称不合法（lo 不允许操作）");
    if (action != "up" && action != "down") return fail("net_link", "action 只能是 up/down");
    if (!toolExists("ip")) return fail("net_link", toolError("ip"));
    CmdOut r = runCmd(std::vector<std::string>{"ip", "link", "set", "dev", ifname, action}, 5000, 8192);
    if (!r.ran) return fail("net_link", r.error.empty() ? "ip 启动失败" : r.error);
    if (r.exit_code != 0) return cmdFail("net_link", r);
    json d;
    d["ifname"] = ifname;
    d["action"] = action;
    d["state"] = trim(readFile("/sys/class/net/" + ifname + "/operstate", 16));
    return okData("net_link", d);
}

json opNetRename(const json& p) {
    json out;
    if (!rootOnly("net_rename", out)) return out;
    std::string ifname = getStr(p, "ifname", 64);
    std::string name = getStr(p, "name", 64);
    if (!validIfaceName(ifname)) return fail("net_rename", "接口不存在或名称不合法（lo 不允许改名）");
    if (!validNewIfaceName(name)) return fail("net_rename", "新名称已存在或含非法字符");
    if (!toolExists("ip")) return fail("net_rename", toolError("ip"));
    CmdOut r = runCmd(std::vector<std::string>{"ip", "link", "set", "dev", ifname, "name", name}, 5000, 8192);
    if (!r.ran) return fail("net_rename", r.error.empty() ? "ip 启动失败" : r.error);
    if (r.exit_code != 0) {
        json f = cmdFail("net_rename", r);
        std::string raw = r.err + r.out;
        if (raw.find("busy") != std::string::npos || raw.find("BUSY") != std::string::npos)
            f["error"] = std::string("接口处于启用状态，先停用再改名");
        return f;
    }
    json d;
    d["from"] = ifname;
    d["to"] = name;
    return okData("net_rename", d);
}

json opNetAddr(const json& p, bool add) {
    const char* op = add ? "net_addr_add" : "net_addr_del";
    json out;
    if (!rootOnly(op, out)) return out;
    std::string ifname = getStr(p, "ifname", 64);
    std::string cidr = getStr(p, "cidr", 64);
    if (!validIfaceName(ifname)) return fail(op, "接口不存在或名称不合法");
    std::string addr;
    int prefix = 0;
    if (cidr.size() > 64 || !splitCidr(cidr, addr, prefix))
        return fail(op, "地址需要写成 IPv4/IPv6 加前缀，例如 192.168.1.20/24");
    if (!toolExists("ip")) return fail(op, toolError("ip"));
    std::vector<std::string> argv;
    argv.push_back("ip");
    argv.push_back("addr");
    argv.push_back(add ? "add" : "del");
    argv.push_back(cidr);
    argv.push_back("dev");
    argv.push_back(ifname);
    CmdOut r = runCmd(argv, 5000, 8192);
    if (!r.ran) return fail(op, r.error.empty() ? "ip 启动失败" : r.error);
    if (r.exit_code != 0) return cmdFail(op, r);
    json d;
    d["ifname"] = ifname;
    d["cidr"] = cidr;
    d["action"] = add ? "add" : "del";
    return okData(op, d);
}
