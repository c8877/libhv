// /sys 里的计数器是小整数，读不到按 0 处理
static unsigned long long sysUll(const std::string& path) {
    std::string v = readFile(path, 64);
    if (v.empty()) return 0;
    return strtoull(v.c_str(), nullptr, 10);
}

json opIp(const json& p) {
    std::string scope = getStr(p, "scope", 16);
    if (scope.empty()) scope = "addr";
    if (scope != "addr" && scope != "route" && scope != "link" && scope != "neigh")
        return fail("ip", "不支持的 scope");
    if (!toolExists("ip")) return fail("ip", toolError("ip"));

    std::vector<std::string> argv;
    argv.push_back("ip");
    argv.push_back("-j");
    argv.push_back(scope);
    argv.push_back("show");
    CmdOut r = runCmd(argv, 4000, 65536);

    json rows = json::array();
    bool parsed = false;
    if (r.ran && r.exit_code == 0 && !r.out.empty()) {
        json doc = json::parse(r.out, nullptr, false);
        if (!doc.is_discarded() && doc.is_array()) {
            parsed = true;
            for (size_t i = 0; i < doc.size(); ++i) {
                const json& e = doc[i];
                if (scope == "addr") {
                    std::string ifname = e.value("ifname", std::string());
                    const json& ai = e.contains("addr_info") ? e["addr_info"] : json::array();
                    for (size_t k = 0; k < ai.size(); ++k) {
                        json row;
                        row["ifname"] = ifname;
                        row["family"] = ai[k].value("family", std::string());
                        row["address"] = ai[k].value("local", std::string());
                        int plen = ai[k].value("prefixlen", 0);
                        row["prefixlen"] = plen;
                        // 删除地址时直接用这一份，不必让前端再拼一次
                        row["cidr"] = row["address"].get<std::string>() + "/" + std::to_string(plen);
                        row["scope"] = ai[k].value("scope", std::string());
                        rows.push_back(row);
                    }
                } else if (scope == "link") {
                    json row;
                    row["ifname"] = e.value("ifname", std::string());
                    row["state"] = e.value("operstate", std::string());
                    row["mtu"] = e.value("mtu", 0);
                    row["mac"] = e.value("address", std::string());
                    // 计数器与速率只在 /sys 里，ip -j 不带。现场排查掉包/限速时要用到。
                    const std::string base = "/sys/class/net/" + row["ifname"].get<std::string>();
                    row["rx_bytes"] = sysUll(base + "/statistics/rx_bytes");
                    row["tx_bytes"] = sysUll(base + "/statistics/tx_bytes");
                    row["rx_errors"] = sysUll(base + "/statistics/rx_errors");
                    row["tx_errors"] = sysUll(base + "/statistics/tx_errors");
                    long speed = (long)sysUll(base + "/speed");
                    row["speed_mbps"] = speed > 0 ? speed : 0;
                    // 表格只放一列「错误」：收/发错误之和，点开详情才知道是哪边
                    row["errors"] = row["rx_errors"].get<unsigned long long>() +
                                    row["tx_errors"].get<unsigned long long>();
                    rows.push_back(row);
                } else if (scope == "route") {
                    json row;
                    row["dst"] = e.value("dst", std::string("default"));
                    row["gateway"] = e.value("gateway", std::string());
                    row["dev"] = e.value("dev", std::string());
                    row["protocol"] = e.value("protocol", std::string());
                    row["metric"] = e.value("metric", 0);
                    rows.push_back(row);
                } else {
                    json row;
                    row["ip"] = e.value("dst", std::string());
                    row["dev"] = e.value("dev", std::string());
                    row["lladdr"] = e.value("lladdr", std::string());
                    // ip -j neigh 的 state 是数组（如 ["STALE"]），旧内核可能是字符串
                    if (e.contains("state")) {
                        if (e["state"].is_array() && !e["state"].empty())
                            row["state"] = e["state"][0].is_string() ? e["state"][0].get<std::string>() : std::string();
                        else if (e["state"].is_string())
                            row["state"] = e["state"].get<std::string>();
                        else
                            row["state"] = std::string();
                    } else {
                        row["state"] = std::string();
                    }
                    rows.push_back(row);
                }
            }
        }
    }

    json d;
    d["scope"] = scope;
    d["rows"] = rows;
    d["parsed"] = parsed;
    if (!parsed) {
        CmdOut t = runCmd(std::vector<std::string>{"ip", scope, "show"}, 4000, 32768);
        d["text"] = clip(t.out.empty() ? t.err : t.out, 12000);
    }
    return okData("ip", d);
}

// ------------------------------------------------------------------ ping

json opPing(const json& p) {
    std::string host = getStr(p, "host", 253);
    if (host.empty()) return fail("ping", "请填写目标地址");
    if (!validHost(host)) return fail("ping", "目标地址不合法（只支持 IP 或主机名）");
    long long count = 4;
    if (getInt(p, "count", count) && (count < 1 || count > 10))
        return fail("ping", "次数需要在 1–10 之间");
    if (count <= 0) count = 4;
    if (!toolExists("ping")) return fail("ping", toolError("ping"));

    std::vector<std::string> argv;
    argv.push_back("ping");
    argv.push_back("-n");
    argv.push_back("-c");
    argv.push_back(std::to_string(count));
    argv.push_back("-W");
    argv.push_back("2");
    argv.push_back(host);
    CmdOut r = runCmd(argv, (int)count * 2500 + 3000, 32768);
    std::string text = r.out + r.err;

    json d;
    d["host"] = host;
    d["count"] = count;
    d["exit_code"] = r.exit_code;
    d["reachable"] = r.exit_code == 0;
    d["text"] = clip(text, 8000);
    size_t pos = text.find("packet loss");
    if (pos != std::string::npos) {
        size_t begin = text.rfind('\n', pos);
        std::string line = text.substr(begin == std::string::npos ? 0 : begin + 1,
                                       text.find('\n', pos) - (begin == std::string::npos ? 0 : begin + 1));
        d["summary"] = trim(line);
    }
    return okData("ping", d);
}

// ------------------------------------------------------------------ users

// shadow 里密码字段以 ! 或 * 开头即视为锁定（passwd -l 会在前面加 !）。
// has_password 表示「去掉 ! 之后还有真实密码」：* 与空密码的账号无法解锁
// （passwd 会报 passwordless），界面上只给已锁定且有密码的账号显示「解锁」。

struct NetCfgRaw {
    std::string path;
    std::string ifname;
    bool match_other = false;    // [Match] 里还有 Type=/WLAN= 之类，光看 Name 判断不了
    // [Match] KernelCommandLine= 的条目：! 前缀表示「cmdline 里不能有」
    std::vector<std::pair<std::string, bool> > kcl;
    std::string address;
    std::string gateway;
    std::vector<std::string> dns;
    bool dhcp = false;
    bool has_addr = false;
};

static int64_t netMonoMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool writeFileTrunc(const std::string& path, const std::string& val, std::string& err) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        err = std::string(path) + "：" + strerror(errno);
        return false;
    }
    size_t off = 0;
    while (off < val.size()) {
        ssize_t n = write(fd, val.data() + off, val.size() - off);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        err = std::string("写入失败：") + strerror(errno);
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

static bool hasNetplan() {
    if (!isDir("/etc/netplan")) return false;
    std::vector<std::string> names = listDir("/etc/netplan");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].size() > 5 && names[i].compare(names[i].size() - 5, 5, ".yaml") == 0) return true;
    }
    return false;
}

static std::string netBackend() {
    // netplan 会把 /etc/systemd/network 里的东西覆盖掉，改我们的文件等于白改，先挡掉
    if (hasNetplan()) return "netplan";
    if (exists("/run/NetworkManager/NetworkManager.pid") && toolExists("nmcli")) return "network-manager";
    if (exists("/run/systemd/netif/state") || (isDir("/etc/systemd/network") && toolExists("networkctl")))
        return "networkd";
    if (exists("/etc/network/interfaces") || isDir("/etc/network/interfaces.d")) return "ifupdown";
    if (isDir("/run/connman")) return "connman";
    return "none";
}

static std::string netBackendName(const std::string& id) {
    if (id == "networkd") return "systemd-networkd";
    if (id == "network-manager") return "NetworkManager";
    if (id == "ifupdown") return "ifupdown";
    if (id == "connman") return "ConnMan";
    if (id == "netplan") return "netplan";
    return "未识别";
}

static void parseNetworkdFile(const std::string& path, NetCfgRaw& c) {
    c.path = path;
    std::vector<std::string> lines = splitLines(readFile(path, 65536));
    std::string sec;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string line = trim(lines[i]);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[' && line[line.size() - 1] == ']') {
            sec = line.substr(1, line.size() - 2);
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq));
        std::string v = trim(line.substr(eq + 1));
        if (v.empty()) continue;
        if (sec == "Match") {
            if (k == "Name") {
                if (!c.ifname.empty()) c.ifname += " ";
                c.ifname += v;
            } else if (k == "KernelCommandLine") {
                std::vector<std::string> toks = splitWs(v);
                for (size_t t = 0; t < toks.size(); ++t) {
                    if (toks[t].empty()) continue;
                    if (toks[t][0] == '!')
                        c.kcl.push_back(std::make_pair(toks[t].substr(1), true));
                    else
                        c.kcl.push_back(std::make_pair(toks[t], false));
                }
            } else {
                c.match_other = true;
            }
        } else if (sec == "Network") {
            if (k == "Address") {
                if (c.address.empty()) c.address = v;
                c.has_addr = true;
            } else if (k == "Gateway") {
                c.gateway = v;
            } else if (k == "DNS") {
                std::vector<std::string> toks = splitWs(v);
                for (size_t t = 0; t < toks.size(); ++t) c.dns.push_back(toks[t]);
            } else if (k == "DHCP") {
                if (v == "yes" || v == "true" || v == "ipv4" || v == "both") c.dhcp = true;
            }
        } else if (sec == "DHCP") {
            // 只写了 [DHCP] 段（发行版 80-wired.network 就是这种）等价 DHCP=yes
            c.dhcp = true;
        } else if (sec == "Address" && k == "Address") {
            if (c.address.empty()) c.address = v;
            c.has_addr = true;
        } else if (sec == "Route" && k == "Gateway") {
            c.gateway = v;
        }
    }
}

// 收集 networkd 的 .network 文件：同名文件按 /etc > /run > /usr/lib > /lib 覆盖，
// 不同名按文件名字典序（networkd 也是先匹配者生效）。
static std::vector<NetCfgRaw> collectNetworkd() {
    const char* dirs[] = {"/etc/systemd/network", "/run/systemd/network", "/usr/lib/systemd/network",
                          "/lib/systemd/network"};
    std::map<std::string, std::string> byName;
    for (size_t i = 0; i < 4; ++i) {
        std::vector<std::string> names = listDir(dirs[i]);
        for (size_t k = 0; k < names.size(); ++k) {
            if (names[k].size() < 9 || names[k].compare(names[k].size() - 8, 8, ".network") != 0) continue;
            if (byName.count(names[k])) continue;   // 前面的目录优先
            byName[names[k]] = std::string(dirs[i]) + "/" + names[k];
        }
    }
    std::vector<NetCfgRaw> out;
    for (std::map<std::string, std::string>::iterator it = byName.begin(); it != byName.end(); ++it) {
        NetCfgRaw c;
        parseNetworkdFile(it->second, c);
        if (c.ifname.empty()) {
            // 没有 Name= 但有 Type=/WLAN= 的文件（wifi 模板）不能当成匹配所有接口
            if (c.match_other) continue;
            c.ifname = "*";
        }
        // KernelCommandLine= 条件不满足的文件不生效（如 nfsroot 专用配置）
        if (!c.kcl.empty()) {
            std::string cmdline = readFile("/proc/cmdline", 4096);
            bool ok = true;
            for (size_t k = 0; k < c.kcl.size() && ok; ++k) {
                bool found = cmdline.find(c.kcl[k].first) != std::string::npos;
                if (c.kcl[k].second ? found : !found) ok = false;
            }
            if (!ok) continue;
        }
        out.push_back(c);
    }
    return out;
}

// networkd 的 Name= 是一串空格分隔的 glob，! 前缀表示排除；只有排除项时表示「除它以外都匹配」
static bool networkdNameMatch(const std::string& pattern, const std::string& ifname) {
    std::vector<std::string> toks = splitWs(pattern);
    bool hasPos = false, pos = false;
    for (size_t i = 0; i < toks.size(); ++i) {
        if (!toks[i].empty() && toks[i][0] == '!') {
            if (fnmatch(toks[i].c_str() + 1, ifname.c_str(), 0) == 0) return false;
            continue;
        }
        hasPos = true;
        if (fnmatch(toks[i].c_str(), ifname.c_str(), 0) == 0) pos = true;
    }
    return hasPos ? pos : true;
}

static std::string netMaskToPrefix(const std::string& mask) {
    unsigned char buf[4];
    if (inet_pton(AF_INET, mask.c_str(), buf) != 1) return std::string();
    unsigned int v = ((unsigned)buf[0] << 24) | ((unsigned)buf[1] << 16) | ((unsigned)buf[2] << 8) | buf[3];
    if (v == 0) return "0";
    unsigned int inv = ~v;
    if ((inv & (inv + 1)) != 0) return std::string();   // 不是连续掩码
    int bits = 0;
    while (v) {
        bits += (int)(v & 1u);
        v >>= 1;
    }
    return std::to_string(bits);
}

static std::string unescapeNm(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            out += s[++i];
            continue;
        }
        out += s[i];
    }
    return out;
}

static std::string nmConnFor(const std::string& ifname) {
    CmdOut r = runCmd({"nmcli", "-t", "-f", "NAME,DEVICE", "con", "show"}, 5000, 32768);
    if (!r.ran || r.exit_code != 0) return std::string();
    std::vector<std::string> lines = splitLines(r.out);
    for (size_t i = 0; i < lines.size(); ++i) {
        size_t p = lines[i].rfind(':');
        if (p == std::string::npos) continue;
        if (lines[i].substr(p + 1) != ifname) continue;
        return unescapeNm(lines[i].substr(0, p));
    }
    return std::string();
}

static std::string nmValue(const std::string& text, const std::string& key) {
    std::vector<std::string> lines = splitLines(text);
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].rfind(key + ":", 0) == 0) return lines[i].substr(key.size() + 1);
    }
    return std::string();
}

struct NetIface {
    int ifindex = 0;
    std::string ifname;
    std::string state;
    std::string mac;
    std::vector<std::string> addrs;
};

static std::vector<NetIface> netIfaces() {
    std::vector<NetIface> out;
    CmdOut r = runCmd({"ip", "-j", "link", "show"}, 4000, 262144);
    json links = r.ran ? json::parse(r.out, nullptr, false) : json();
    CmdOut a = runCmd({"ip", "-j", "addr", "show"}, 4000, 262144);
    json addrs = a.ran ? json::parse(a.out, nullptr, false) : json();
    if (links.is_discarded() || !links.is_array()) links = json::array();
    if (addrs.is_discarded() || !addrs.is_array()) addrs = json::array();
    for (size_t i = 0; i < links.size(); ++i) {
        NetIface it;
        it.ifindex = links[i].value("ifindex", 0);
        it.ifname = links[i].value("ifname", std::string());
        it.state = links[i].value("operstate", std::string());
        it.mac = links[i].value("address", std::string());
        for (size_t k = 0; k < addrs.size(); ++k) {
            if (addrs[k].value("ifname", std::string()) != it.ifname) continue;
            const json& ai = addrs[k].contains("addr_info") ? addrs[k]["addr_info"] : json::array();
            for (size_t n = 0; n < ai.size(); ++n) {
                if (ai[n].value("family", std::string()) != "inet") continue;
                it.addrs.push_back(ai[n].value("local", std::string()) + "/" +
                                   std::to_string(ai[n].value("prefixlen", 0)));
            }
        }
        out.push_back(it);
    }
    return out;
}

static std::string kvField(const std::string& text, const std::string& key) {
    std::vector<std::string> lines = splitLines(text);
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].rfind(key + "=", 0) == 0) return lines[i].substr(key.size() + 1);
    }
    return std::string();
}

static json opNetConfig(const json&) {
    std::string backend = netBackend();
    std::string cfgDir = "/etc/systemd/network";
    std::vector<NetCfgRaw> raws;
    if (backend == "networkd") raws = collectNetworkd();

    json ifaces = json::array();
    std::vector<NetIface> list = netIfaces();
    for (size_t i = 0; i < list.size(); ++i) {
        json row;
        row["ifname"] = list[i].ifname;
        row["state"] = list[i].state;
        row["mac"] = list[i].mac;
        json addrs = json::array();
        for (size_t k = 0; k < list[i].addrs.size(); ++k) addrs.push_back(list[i].addrs[k]);
        row["addresses"] = addrs;
        std::string method = "unknown", gateway, source;
        json dns = json::array();
        if (backend == "network-manager") {
            std::string conn = nmConnFor(list[i].ifname);
            row["conn"] = conn;
            if (!conn.empty()) {
                CmdOut r = runCmd({"nmcli", "-t", "-f", "ipv4.method,ipv4.addresses,ipv4.gateway,ipv4.dns",
                                   "con", "show", conn},
                                  5000, 16384);
                if (r.ran && r.exit_code == 0) {
                    std::string m = nmValue(r.out, "ipv4.method");
                    method = (m == "manual") ? "static" : (m == "auto" ? "dhcp" : "unknown");
                    gateway = nmValue(r.out, "ipv4.gateway");
                    std::string d = nmValue(r.out, "ipv4.dns");
                    size_t off = 0;
                    while (off < d.size()) {
                        size_t comma = d.find(',', off);
                        std::string one = trim(d.substr(off, comma == std::string::npos ? std::string::npos : comma - off));
                        if (!one.empty()) dns.push_back(one);
                        if (comma == std::string::npos) break;
                        off = comma + 1;
                    }
                }
            }
        } else if (backend == "networkd") {
            // networkd 自己记录了每条链路用的是哪个 .network 文件，比按 Name= 猜准确
            std::string st;
            if (list[i].ifindex > 0)
                st = readFile("/run/systemd/netif/links/" + std::to_string(list[i].ifindex), 16384);
            std::string admin = kvField(st, "ADMIN_STATE");
            std::string nf = kvField(st, "NETWORK_FILE");
            if (!admin.empty()) {
                if (admin == "unmanaged" || nf.empty()) {
                    method = "none";
                } else {
                    NetCfgRaw rc;
                    parseNetworkdFile(nf, rc);
                    method = rc.has_addr ? "static" : (rc.dhcp ? "dhcp" : "none");
                    gateway = rc.gateway;
                    for (size_t n = 0; n < rc.dns.size(); ++n) dns.push_back(rc.dns[n]);
                    if (method == "dhcp" && dns.empty()) {
                        std::vector<std::string> toks = splitWs(kvField(st, "DNS"));
                        for (size_t n = 0; n < toks.size(); ++n) dns.push_back(toks[n]);
                    }
                    source = nf;
                }
            } else {
                for (size_t k = 0; k < raws.size(); ++k) {
                    if (!networkdNameMatch(raws[k].ifname, list[i].ifname)) continue;
                    method = raws[k].has_addr ? "static" : (raws[k].dhcp ? "dhcp" : "none");
                    gateway = raws[k].gateway;
                    for (size_t n = 0; n < raws[k].dns.size(); ++n) dns.push_back(raws[k].dns[n]);
                    source = raws[k].path;
                    break;
                }
            }
        }
        row["method"] = method;
        row["gateway"] = gateway;
        row["dns"] = dns;
        row["source"] = source;
        // 我们自己的文件才能改；厂家文件只读展示
        row["managed"] = (backend == "networkd" &&
                          source.find("/etc/systemd/network/10-rtunnel-") == 0)
                         || backend == "network-manager";
        ifaces.push_back(row);
    }

    // 系统 DNS
    std::string resolv = readFile("/etc/resolv.conf", 16384);
    json nameservers = json::array();
    std::vector<std::string> rl = splitLines(resolv);
    for (size_t i = 0; i < rl.size(); ++i) {
        std::string line = trim(rl[i]);
        if (line.rfind("nameserver", 0) != 0) continue;
        nameservers.push_back(trim(line.substr(10)));
    }

    // DHCP 拿到的网关不在 .network 里，用默认路由补上
    json defRoutes = json::array();
    {
        CmdOut rt0 = runCmd({"ip", "-j", "route", "show", "default"}, 4000, 65536);
        json rr = rt0.ran ? json::parse(rt0.out, nullptr, false) : json();
        if (rr.is_discarded() || !rr.is_array()) rr = json::array();
        for (size_t i = 0; i < rr.size(); ++i) {
            json one;
            one["dst"] = rr[i].value("dst", std::string("default"));
            one["gateway"] = rr[i].value("gateway", std::string());
            one["dev"] = rr[i].value("dev", std::string());
            one["metric"] = rr[i].value("metric", 0);
            one["protocol"] = rr[i].value("protocol", std::string());
            defRoutes.push_back(one);
        }
    }
    for (size_t i = 0; i < ifaces.size(); ++i) {
        if (!ifaces[i]["gateway"].get<std::string>().empty()) continue;
        for (size_t k = 0; k < defRoutes.size(); ++k) {
            if (defRoutes[k]["dev"].get<std::string>() != ifaces[i]["ifname"].get<std::string>()) continue;
            ifaces[i]["gateway"] = defRoutes[k]["gateway"];
            break;
        }
    }

    json d;
    d["backend"] = backend;
    d["backend_name"] = netBackendName(backend);
    if (backend == "networkd") {
        json src = json::array();
        for (size_t i = 0; i < raws.size(); ++i) {
            json one;
            one["file"] = raws[i].path;
            one["match"] = raws[i].ifname;
            one["dhcp"] = raws[i].dhcp;
            one["addr"] = raws[i].address;
            src.push_back(one);
        }
        d["sources"] = src;
    }
    d["persistent"] = (backend == "networkd" || backend == "network-manager");
    d["config_dir"] = (backend == "networkd") ? cfgDir : std::string();
    d["interfaces"] = ifaces;
    d["default_routes"] = defRoutes;
    d["nameservers"] = nameservers;
    d["resolv"] = clip(resolv, 4000);
    if (backend == "netplan")
        d["note"] = "设备用 netplan 管网络，改 /etc/systemd/network 会被 netplan apply 覆盖；"
                    "请直接改 /etc/netplan/*.yaml，界面暂不代写。";
    else if (backend == "ifupdown")
        d["note"] = "设备用 ifupdown 管网络，界面不改写 /etc/network/interfaces；可以用「添加地址」做临时配置。";
    else if (backend == "connman")
        d["note"] = "设备用 ConnMan 管网络，界面暂不支持持久化改地址。";
    else if (backend == "none")
        d["note"] = "没有识别到网络管理服务，只能做临时地址配置。";
    return okData("net_config", d);
}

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
