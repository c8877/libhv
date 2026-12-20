// ------------------------------------------------------------- wifi / modem / ble
//
// 外设三类：Wi-Fi（wpa_supplicant）、蜂窝（ModemManager）、蓝牙（BlueZ）。
// 读操作只列状态，扫描是显式 action；写操作单独成 op，relay 按 device.sysop.write 拦。
// 没有硬件时也返回 ok，界面据此显示「未检测到」而不是报错。


static bool validPeripheralName(const std::string& s) {
    if (s.empty() || s.size() > 15) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == ':')) return false;
    }
    return true;
}

static std::string ifaceAddr4(const std::string& iface) {
    CmdOut r = runCmd(std::vector<std::string>{"ip", "-4", "-o", "addr", "show", "dev", iface}, 3000, 8192);
    size_t p = r.out.find("inet ");
    if (p == std::string::npos) return std::string();
    size_t e = r.out.find_first_of(" \t\n", p + 5);
    std::string cidr = r.out.substr(p + 5, e == std::string::npos ? std::string::npos : e - p - 5);
    size_t slash = cidr.find('/');
    return slash == std::string::npos ? cidr : cidr.substr(0, slash);
}

static json parseKvText(const std::string& text, char sep = '=') {
    json st = json::object();
    std::istringstream is(text);
    std::string line;
    while (std::getline(is, line)) {
        size_t eq = line.find(sep);
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq));
        if (k.empty()) continue;
        st[k] = trim(line.substr(eq + 1));
    }
    return st;
}

// /proc/net/wireless: wlan0: 0000  53.  -47.  -256 ...
static std::string wifiSignalOf(const std::string& iface) {
    std::istringstream is(readFile("/proc/net/wireless", 32768));
    std::string line;
    while (std::getline(is, line)) {
        if (line.compare(0, iface.size(), iface) != 0) continue;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::istringstream fs(line.substr(colon + 1));
        std::string status, link, level;
        if (!(fs >> status >> link >> level)) continue;
        if (!level.empty() && level[level.size() - 1] == '.') level.resize(level.size() - 1);
        return level;
    }
    return std::string();
}

static std::vector<std::string> wirelessIfaces() {
    std::vector<std::string> out;
    std::vector<std::string> names = listDir("/sys/class/net");
    for (size_t i = 0; i < names.size(); ++i) {
        if (isDir("/sys/class/net/" + names[i] + "/wireless")) out.push_back(names[i]);
    }
    return out;
}

static std::string lastLine(const std::string& s) {
    std::string t = trim(s);
    size_t p = t.find_last_of('\n');
    return p == std::string::npos ? t : trim(t.substr(p + 1));
}

json opWifi(const json& p) {
    std::string action = getStr(p, "action", 16);
    std::vector<std::string> names = wirelessIfaces();
    std::string iface = getStr(p, "iface", 32);
    if (iface.empty() && !names.empty()) iface = names[0];

    json d;
    d["iface"] = iface;
    d["tool"] = toolExists("wpa_cli") ? "wpa_cli" : (toolExists("iw") ? "iw" : "");

    json rows = json::array();
    for (size_t i = 0; i < names.size(); ++i) {
        json r;
        r["name"] = names[i];
        r["state"] = trim(readFile("/sys/class/net/" + names[i] + "/operstate", 32));
        r["ip"] = ifaceAddr4(names[i]);
        r["signal"] = wifiSignalOf(names[i]);
        r["ssid"] = "";
        r["bssid"] = "";
        r["wpa_state"] = "";
        if (toolExists("wpa_cli")) {
            CmdOut s = runCmd(std::vector<std::string>{"wpa_cli", "-i", names[i], "status"}, 3000, 16384);
            json st = parseKvText(s.out);
            r["ssid"] = st.value("ssid", std::string());
            r["bssid"] = st.value("bssid", std::string());
            r["wpa_state"] = st.value("wpa_state", std::string());
            r["key_mgmt"] = st.value("key_mgmt", std::string());
        } else if (toolExists("iw")) {
            CmdOut s = runCmd(std::vector<std::string>{"iw", "dev", names[i], "link"}, 3000, 8192);
            std::istringstream is(s.out);
            std::string line;
            while (std::getline(is, line)) {
                size_t c = line.find(':');
                if (c == std::string::npos) continue;
                std::string k = trim(line.substr(0, c));
                std::string v = trim(line.substr(c + 1));
                if (k == "SSID") r["ssid"] = v;
                else if (k == "Connected to") r["bssid"] = v;
            }
        }
        rows.push_back(r);
    }
    d["interfaces"] = rows;

    if (action != "scan") return okData("wifi", d);
    d["scan"] = json::array();
    if (iface.empty()) {
        // 没有硬件不是错误：界面显示「未检测到」，用户不用为别人的机器背一个红条
        d["text"] = "没有无线接口（/sys/class/net 下没有 wireless）";
        return okData("wifi", d);
    }
    if (!validPeripheralName(iface)) return fail("wifi", "接口名不合法");

    json found = json::array();
    if (toolExists("wpa_cli")) {
        CmdOut sc = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "scan"}, 6000, 8192);
        std::string out;
        for (int i = 0; i < 8; ++i) {
            usleep(400000);
            CmdOut r = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "scan_results"}, 4000, 65536);
            out = r.out;
            size_t first = out.find('\n');
            if (first != std::string::npos && out.find('\n', first + 1) != std::string::npos) break;
        }
        std::istringstream is(out);
        std::string line;
        bool header = true;
        while (std::getline(is, line)) {
            if (header) { header = false; if (line.rfind("bssid", 0) == 0) continue; }
            if (line.empty()) continue;
            std::vector<std::string> f;
            std::string cur;
            for (size_t i = 0; i <= line.size(); ++i) {
                if (i == line.size() || line[i] == '\t') { f.push_back(cur); cur.clear(); }
                else cur.push_back(line[i]);
            }
            if (f.size() < 5) continue;
            json r;
            r["bssid"] = trim(f[0]);
            r["freq"] = atoi(trim(f[1]).c_str());
            r["signal"] = atoi(trim(f[2]).c_str());
            r["flags"] = trim(f[3]);
            r["ssid"] = trim(f[4]);
            found.push_back(r);
        }
        if (found.empty() && !sc.ran) d["text"] = trim(sc.err.empty() ? sc.out : sc.err);
    } else if (toolExists("iw")) {
        CmdOut r = runCmd(std::vector<std::string>{"iw", "dev", iface, "scan"}, 15000, 131072);
        json cur;
        std::istringstream is(r.out);
        std::string line;
        while (std::getline(is, line)) {
            std::string t = trim(line);
            if (t.rfind("BSS ", 0) == 0) {
                if (!cur.is_null() && cur.contains("bssid")) found.push_back(cur);
                cur = json::object();
                std::string b = t.substr(4);
                size_t sp = b.find(' ');
                cur["bssid"] = sp == std::string::npos ? b : b.substr(0, sp);
                cur["ssid"] = "";
                cur["signal"] = 0;
                cur["freq"] = 0;
            } else if (!cur.is_null()) {
                if (t.rfind("freq:", 0) == 0) cur["freq"] = atoi(trim(t.substr(5)).c_str());
                else if (t.rfind("signal:", 0) == 0) cur["signal"] = (int)(atof(trim(t.substr(7)).c_str()));
                else if (t.rfind("SSID:", 0) == 0) cur["ssid"] = trim(t.substr(5));
            }
        }
        if (!cur.is_null() && cur.contains("bssid")) found.push_back(cur);
    } else {
        d["text"] = "没有 wpa_cli / iw，无法扫描";
    }
    d["scan"] = found;
    return okData("wifi", d);
}

json opWifiSet(const json& p) {
    std::string action = getStr(p, "action", 16);
    std::vector<std::string> names = wirelessIfaces();
    std::string iface = getStr(p, "iface", 32);
    if (iface.empty() && !names.empty()) iface = names[0];
    if (iface.empty()) return fail("wifi_set", "没有无线接口");
    if (!validPeripheralName(iface)) return fail("wifi_set", "接口名不合法");
    if (!toolExists("wpa_cli")) return fail("wifi_set", "设备上没有 wpa_cli（wpa_supplicant 未安装）");

    if (action == "disconnect") {
        CmdOut r = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "disconnect"}, 6000, 8192);
        std::string out = trim(r.out);
        if (out.find("FAIL") != std::string::npos)
            return fail("wifi_set", "断开失败：" + out);
        json d;
        d["iface"] = iface;
        d["text"] = out;
        return okData("wifi_set", d);
    }
    if (action != "connect") return fail("wifi_set", "action 只能是 connect / disconnect");

    std::string ssid = getStr(p, "ssid", 64);
    std::string psk = getStr(p, "psk", 128);
    if (ssid.empty()) return fail("wifi_set", "SSID 不能为空");
    if (ssid.size() > 32) return fail("wifi_set", "SSID 最长 32 字节");
    if (ssid.find('"') != std::string::npos || ssid.find('\n') != std::string::npos)
        return fail("wifi_set", "SSID 含有非法字符");
    bool open = psk.empty();
    bool hex = psk.size() == 64;
    if (!open) {
        if (psk.size() < 8 || psk.size() > 63)
            return fail("wifi_set", "密码需要 8–63 个字符（或 64 位十六进制）");
        if (hex) {
            for (size_t i = 0; i < psk.size(); ++i)
                if (!isxdigit((unsigned char)psk[i])) { hex = false; break; }
        }
        if (psk.find('"') != std::string::npos || psk.find('\n') != std::string::npos)
            return fail("wifi_set", "密码含有非法字符");
    }

    CmdOut add = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "add_network"}, 5000, 8192);
    std::string idText = lastLine(add.out);
    if (idText.empty() || idText.find("FAIL") != std::string::npos)
        return fail("wifi_set", "创建网络失败：" + (idText.empty() ? trim(add.err) : idText));
    int id = atoi(idText.c_str());
    if (id < 0) return fail("wifi_set", "创建网络失败：" + idText);

    auto run1 = [&](std::initializer_list<std::string> args, std::string& err) {
        CmdOut r = runCmd(std::vector<std::string>(args), 6000, 8192);
        std::string out = trim(r.out);
        if (out.find("FAIL") != std::string::npos || (!r.ran && !r.err.empty())) {
            err = out.empty() ? trim(r.err) : out;
            return false;
        }
        return true;
    };
    std::string err;
    if (!run1({"wpa_cli", "-i", iface, "set_network", std::to_string(id), "ssid", "\"" + ssid + "\""}, err))
        return fail("wifi_set", "设置 SSID 失败：" + err);
    if (open) {
        if (!run1({"wpa_cli", "-i", iface, "set_network", std::to_string(id), "key_mgmt", "NONE"}, err))
            return fail("wifi_set", "设置开放网络失败：" + err);
    } else if (!run1({"wpa_cli", "-i", iface, "set_network", std::to_string(id), "psk", "\"" + psk + "\""}, err)) {
        return fail("wifi_set", "设置密码失败：" + err);
    }
    if (!run1({"wpa_cli", "-i", iface, "enable_network", std::to_string(id)}, err))
        return fail("wifi_set", "启用网络失败：" + err);
    if (!run1({"wpa_cli", "-i", iface, "select_network", std::to_string(id)}, err))
        return fail("wifi_set", "连接失败：" + err);
    // save_config 失败不影响当前连接，只是重启后要重连
    CmdOut sv = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "save_config"}, 5000, 8192);
    json d;
    d["iface"] = iface;
    d["ssid"] = ssid;
    d["network"] = id;
    d["saved"] = trim(sv.out).find("OK") != std::string::npos;
    return okData("wifi_set", d);
}

static std::string modemProfilePath() {
    const char* p = getenv("RTUNNEL_MODEM_PROFILE");
    if (p != nullptr && p[0] != 0) return std::string(p);
    const char* fp = getenv("RTUNNEL_FP_FILE");
    if (fp != nullptr && fp[0] != 0) {
        std::string s(fp);
        size_t slash = s.find_last_of('/');
        if (slash != std::string::npos) return s.substr(0, slash) + "/rtunnel-modem.json";
    }
    return std::string("/opt/data/etc/rtunnel-modem.json");
}

static json modemProfileLoad() {
    std::string text = readFile(modemProfilePath(), 8192);
    json j = json::parse(text, nullptr, false);
    return j.is_discarded() || !j.is_object() ? json::object() : j;
}

static bool modemProfileSave(const json& prof, std::string& err) {
    std::string path = modemProfilePath();
    std::string body = prof.dump(2) + "\n";
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        err = path + "：" + strerror(errno);
        return false;
    }
    ssize_t n = write(fd, body.data(), body.size());
    int e = errno;
    close(fd);
    if (n != (ssize_t)body.size()) {
        err = std::string("写入失败：") + strerror(e);
        return false;
    }
    return true;
}

static std::vector<std::string> cellularIfaces() {
    std::vector<std::string> out;
    std::vector<std::string> names = listDir("/sys/class/net");
    for (size_t i = 0; i < names.size(); ++i) {
        const std::string& n = names[i];
        if (n.rfind("wwan", 0) == 0 || n.rfind("ppp", 0) == 0 || n.rfind("rmnet", 0) == 0)
            out.push_back(n);
    }
    return out;
}

// mmcli -m N -K 输出 key=value；值本身可能带 =，只切第一个。
static json modemDetail(int idx) {
    json m;
    m["index"] = idx;
    CmdOut r = runCmd(std::vector<std::string>{"mmcli", "-m", std::to_string(idx), "-K"}, 8000, 65536);
    json kv = parseKvText(r.out);
    auto pick = [&kv](const char* key) {
        auto it = kv.find(key);
        return it == kv.end() ? std::string() : it->get<std::string>();
    };
    m["manufacturer"] = pick("modem.generic.manufacturer");
    m["model"] = pick("modem.generic.model");
    m["state"] = pick("modem.generic.state");
    m["power"] = pick("modem.generic.power-state");
    m["operator"] = pick("modem.generic.operator-name");
    m["registration"] = pick("modem.3gpp.registration-state");
    m["access"] = pick("modem.generic.access-technologies");
    m["imei"] = pick("modem.3gpp.imei");
    m["signal"] = atoi(pick("modem.generic.signal-quality.value").c_str());
    m["sim"] = pick("modem.generic.sim");
    m["own_number"] = pick("modem.generic.own-numbers.value[1]");
    if (m["own_number"].get<std::string>().empty()) m["own_number"] = pick("modem.generic.own-numbers.value[0]");
    return m;
}

json opModem(const json&) {
    json d;
    d["tool"] = toolExists("mmcli") ? "mmcli" : "";
    json modems = json::array();
    if (toolExists("mmcli")) {
        CmdOut list = runCmd(std::vector<std::string>{"mmcli", "-L"}, 5000, 16384);
        std::istringstream is(list.out);
        std::string line;
        while (std::getline(is, line)) {
            size_t p = line.find("/Modem/");
            if (p == std::string::npos) continue;
            int idx = atoi(line.c_str() + p + 7);
            modems.push_back(modemDetail(idx));
        }
    }
    d["modems"] = modems;

    json ifs = json::array();
    std::vector<std::string> names = cellularIfaces();
    for (size_t i = 0; i < names.size(); ++i) {
        json r;
        r["name"] = names[i];
        r["state"] = trim(readFile("/sys/class/net/" + names[i] + "/operstate", 32));
        r["ip"] = ifaceAddr4(names[i]);
        ifs.push_back(r);
    }
    d["interfaces"] = ifs;

    json prof = modemProfileLoad();
    json out;
    out["apn"] = prof.value("apn", std::string());
    out["username"] = prof.value("username", std::string());
    out["has_password"] = !prof.value("password", std::string()).empty();
    out["saved"] = !out["apn"].get<std::string>().empty();
    d["profile"] = out;
    if (!toolExists("mmcli")) d["hint"] = "没有 mmcli（ModemManager），只能看到蜂窝网口，不能拨号";
    else if (modems.empty()) d["hint"] = "ModemManager 没发现模块；确认 4G 模块已上电、USB/PCIe 识别正常";
    return okData("modem", d);
}

json opModemSet(const json& p) {
    std::string action = getStr(p, "action", 16);
    if (!toolExists("mmcli")) return fail("modem_set", "设备上没有 mmcli（ModemManager）");

    int idx = -1;
    if (p.is_object() && p.contains("modem")) {
        if (p["modem"].is_number()) idx = p["modem"].get<int>();
        else idx = atoi(p["modem"].get<std::string>().c_str());
    }
    if (idx < 0) {
        CmdOut list = runCmd(std::vector<std::string>{"mmcli", "-L"}, 5000, 16384);
        size_t at = list.out.find("/Modem/");
        if (at != std::string::npos) idx = atoi(list.out.c_str() + at + 7);
    }

    json prof = modemProfileLoad();
    if (action == "save" || action == "connect") {
        std::string apn = getStr(p, "apn", 64);
        if (apn.empty()) apn = prof.value("apn", std::string());
        if (apn.empty()) return fail("modem_set", "APN 不能为空（例如 cmnet / 3gnet / internet）");
        for (size_t i = 0; i < apn.size(); ++i) {
            char c = apn[i];
            if (!(isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_'))
                return fail("modem_set", "APN 只允许字母、数字、点、连字符和下划线");
        }
        std::string user = getStr(p, "username", 64);
        std::string pass = getStr(p, "password", 64);
        if (user.find(',') != std::string::npos || pass.find(',') != std::string::npos)
            return fail("modem_set", "用户名/密码不能包含逗号");
        if (p.is_object() && p.contains("username")) prof["username"] = user;
        if (p.is_object() && p.contains("password")) prof["password"] = pass;
        prof["apn"] = apn;
        std::string serr;
        if (!modemProfileSave(prof, serr)) return fail("modem_set", "保存 APN 配置失败：" + serr);
        if (action == "save") {
            json d;
            d["apn"] = apn;
            d["saved"] = true;
            return okData("modem_set", d);
        }
    }

    if (action == "disconnect") {
        if (idx < 0) return fail("modem_set", "没有 4G 模块");
        CmdOut r = runCmd(std::vector<std::string>{"mmcli", "-m", std::to_string(idx), "--simple-disconnect"}, 20000, 16384);
        if (!r.ran || r.exit_code != 0)
            return fail("modem_set", "断开失败：" + trim(r.err.empty() ? r.out : r.err));
        json d;
        d["modem"] = idx;
        return okData("modem_set", d);
    }
    if (action != "connect") return fail("modem_set", "action 只能是 connect / disconnect / save");
    if (idx < 0) return fail("modem_set", "没有 4G 模块，无法拨号");

    std::string apn = prof.value("apn", std::string());
    std::string user = prof.value("username", std::string());
    std::string pass = prof.value("password", std::string());
    std::string spec = "apn=" + apn;
    if (!user.empty()) spec += ",user=" + user;
    if (!pass.empty()) spec += ",password=" + pass;
    spec += ",ip-type=ipv4";
    CmdOut r = runCmd(std::vector<std::string>{"mmcli", "-m", std::to_string(idx), "--simple-connect=" + spec}, 60000, 16384);
    if (!r.ran || r.exit_code != 0)
        return fail("modem_set", "拨号失败：" + trim(r.err.empty() ? r.out : r.err));
    json d;
    d["modem"] = idx;
    d["apn"] = apn;
    d["text"] = trim(r.out);
    return okData("modem_set", d);
}

static std::string stripAnsi(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if ((unsigned char)s[i] == 0x1b && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) ++i;
            continue;
        }
        out.push_back(s[i]);
    }
    return out;
}

static std::vector<std::string> bleAdapters() {
    std::vector<std::string> out;
    std::vector<std::string> names = listDir("/sys/class/bluetooth");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].rfind("hci", 0) == 0) out.push_back(names[i]);
    }
    return out;
}

static json bleAdapterInfo(const std::string& hci) {
    json a;
    a["hci"] = hci;
    a["address"] = trim(readFile("/sys/class/bluetooth/" + hci + "/address", 32));
    a["powered"] = false;
    a["name"] = "";
    a["discoverable"] = false;
    if (toolExists("hciconfig")) {
        CmdOut r = runCmd(std::vector<std::string>{"hciconfig", hci, "-a"}, 4000, 16384);
        if (r.ran) {
            a["powered"] = r.out.find("UP RUNNING") != std::string::npos;
            std::istringstream is(r.out);
            std::string line;
            while (std::getline(is, line)) {
                std::string t = trim(line);
                if (t.rfind("Name:", 0) == 0) {
                    std::string v = trim(t.substr(5));
                    if (v.size() >= 2 && v[0] == '\'' && v[v.size() - 1] == '\'') v = v.substr(1, v.size() - 2);
                    a["name"] = v;
                }
            }
        }
    }
    if (toolExists("bluetoothctl") && !a["address"].get<std::string>().empty()) {
        CmdOut r = runCmd(std::vector<std::string>{"bluetoothctl", "show", a["address"]}, 5000, 32768);
        if (r.ran) {
            std::string out = stripAnsi(r.out);
            if (out.find("Powered: yes") != std::string::npos) a["powered"] = true;
            if (out.find("Discoverable: yes") != std::string::npos) a["discoverable"] = true;
            std::istringstream is(out);
            std::string line;
            while (std::getline(is, line)) {
                std::string t = trim(line);
                if (a["name"].get<std::string>().empty() && t.rfind("Name:", 0) == 0)
                    a["name"] = trim(t.substr(5));
            }
        }
    }
    return a;
}

json opBle(const json& p) {
    std::string action = getStr(p, "action", 16);
    std::vector<std::string> names = bleAdapters();
    json adapters = json::array();
    for (size_t i = 0; i < names.size(); ++i) adapters.push_back(bleAdapterInfo(names[i]));

    json d;
    d["adapters"] = adapters;
    d["tool"] = toolExists("bluetoothctl") ? "bluetoothctl" : (toolExists("hciconfig") ? "hciconfig" : "");
    if (action != "scan") return okData("ble", d);

    std::string hci = getStr(p, "hci", 32);
    if (hci.empty() && !names.empty()) hci = names[0];
    if (hci.empty()) {
        d["devices"] = json::array();
        d["text"] = "没有蓝牙适配器（/sys/class/bluetooth 为空）";
        return okData("ble", d);
    }
    if (!validPeripheralName(hci)) return fail("ble", "适配器名不合法");
    if (!toolExists("bluetoothctl")) {
        d["devices"] = json::array();
        d["text"] = "没有 bluetoothctl，只能看适配器状态";
        return okData("ble", d);
    }

    CmdOut r = runCmd(std::vector<std::string>{"bluetoothctl", "--timeout", "6", "scan", "on"}, 15000, 131072);
    std::string out = stripAnsi(r.out + r.err);
    json devices = json::array();
    std::map<std::string, size_t> pos;
    std::istringstream is(out);
    std::string line;
    while (std::getline(is, line)) {
        size_t at = line.find("Device ");
        if (at == std::string::npos) continue;
        std::string rest = line.substr(at + 7);
        size_t sp = rest.find(' ');
        std::string addr = sp == std::string::npos ? rest : rest.substr(0, sp);
        if (addr.size() != 17 || addr[2] != ':') continue;
        std::string tail = sp == std::string::npos ? std::string() : trim(rest.substr(sp + 1));
        auto it = pos.find(addr);
        if (it == pos.end()) {
            json dev;
            dev["address"] = addr;
            dev["name"] = "";
            dev["rssi"] = 0;
            devices.push_back(dev);
            pos[addr] = devices.size() - 1;
            it = pos.find(addr);
        }
        if (tail.rfind("RSSI:", 0) == 0 && devices[it->second].contains("rssi"))
            devices[it->second]["rssi"] = atoi(trim(tail.substr(5)).c_str());
        else if (!tail.empty() && tail.rfind("RSSI:", 0) != 0 &&
                 devices[it->second]["name"].get<std::string>().empty())
            devices[it->second]["name"] = tail;
    }
    d["devices"] = devices;
    d["text"] = trim(r.err);
    return okData("ble", d);
}

json opBleSet(const json& p) {
    std::string action = getStr(p, "action", 16);
    if (action != "on" && action != "off") return fail("ble_set", "action 只能是 on / off");
    std::vector<std::string> names = bleAdapters();
    std::string hci = getStr(p, "hci", 32);
    if (hci.empty() && !names.empty()) hci = names[0];
    if (hci.empty()) return fail("ble_set", "没有蓝牙适配器");
    if (!validPeripheralName(hci)) return fail("ble_set", "适配器名不合法");

    CmdOut r;
    if (toolExists("hciconfig")) {
        r = runCmd(std::vector<std::string>{"hciconfig", hci, action == "on" ? "up" : "down"}, 8000, 16384);
    } else if (toolExists("bluetoothctl")) {
        r = runCmd(std::vector<std::string>{"bluetoothctl", "power", action}, 8000, 16384);
    } else {
        return fail("ble_set", "没有 hciconfig / bluetoothctl");
    }
    if (!r.ran || r.exit_code != 0)
        return fail("ble_set", "切换电源失败：" + trim(r.err.empty() ? r.out : r.err));
    json d;
    d["hci"] = hci;
    d["powered"] = action == "on";
    return okData("ble_set", d);
}
