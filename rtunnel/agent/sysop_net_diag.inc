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
