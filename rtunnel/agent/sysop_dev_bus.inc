// ------------------------------------------------------------------ rtc

json opI2c(const json& p) {
    json d;
    json buses = json::array();
    std::set<std::string> seen;
    std::vector<std::string> devs = listDir("/dev");
    for (size_t i = 0; i < devs.size(); ++i) {
        if (devs[i].rfind("i2c-", 0) != 0) continue;
        std::string num = devs[i].substr(4);
        if (num.empty() || !isdigit((unsigned char)num[0])) continue;
        json b;
        b["bus"] = atoi(num.c_str());
        b["dev"] = "/dev/" + devs[i];
        b["name"] = trim(readFile("/sys/class/i2c-dev/" + devs[i] + "/name", 128));
        if (b["name"].get<std::string>().empty())
            b["name"] = trim(readFile("/sys/bus/i2c/devices/" + devs[i] + "/name", 128));
        buses.push_back(b);
        seen.insert(num);
    }
    // 没建 i2c-dev 节点的适配器也列出来，至少能看出硬件有几条总线
    std::vector<std::string> adapters = listDir("/sys/class/i2c-dev");
    for (size_t i = 0; i < adapters.size(); ++i) {
        if (adapters[i].rfind("i2c-", 0) != 0) continue;
        std::string num = adapters[i].substr(4);
        if (seen.count(num)) continue;
        json b;
        b["bus"] = atoi(num.c_str());
        b["dev"] = std::string();
        b["name"] = trim(readFile("/sys/class/i2c-dev/" + adapters[i] + "/name", 128));
        if (b["name"].get<std::string>().empty()) b["name"] = "i2c-" + num;
        buses.push_back(b);
    }
    d["buses"] = buses;
    d["tool"] = toolExists("i2cdetect");

    long long bus = -1;
    if (p.contains("bus") && !p["bus"].is_null()) {
        if (!getInt(p, "bus", bus) || bus < 0 || bus > 4096)
            return fail("i2c", "bus 需要是 0–4096 的数字");
    }
    if (bus >= 0) {
        if (!toolExists("i2cdetect")) return fail("i2c", "设备没有 i2cdetect（安装 i2c-tools 后可用）");
        CmdOut r = runCmd(std::vector<std::string>{"i2cdetect", "-y", "-r", std::to_string(bus)}, 8000, 16384);
        if (!r.ran) return fail("i2c", r.error.empty() ? "i2cdetect 启动失败" : r.error);
        if (r.exit_code != 0 && trim(r.out).empty()) return cmdFail("i2c", r);
        // 表格行形如 "30: -- -- UU 1e -- ..."：行首是基址，后面 16 格按列递增
        json addrs = json::array();
        std::vector<std::string> lines = splitLines(r.out);
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string ln = lines[i];
            size_t colon = ln.find(':');
            if (colon == std::string::npos || colon < 2) continue;
            std::string head = trim(ln.substr(0, colon));
            if (head.size() != 2 || !isxdigit((unsigned char)head[0]) || !isxdigit((unsigned char)head[1]))
                continue;
            int base = (int)strtol(head.c_str(), NULL, 16);
            std::vector<std::string> cells = splitWs(ln.substr(colon + 1));
            for (size_t c = 0; c < cells.size() && c < 16; ++c) {
                if (cells[c] == "--") continue;
                int addr = base + (int)c;
                char hex[8];
                snprintf(hex, sizeof hex, "%02x", addr);
                json a;
                a["addr"] = addr;
                a["hex"] = std::string(hex);
                a["busy"] = cells[c] == "UU";
                addrs.push_back(a);
            }
        }
        d["scanned_bus"] = bus;
        d["addresses"] = addrs;
        if (r.truncated) d["truncated"] = true;
    }
    return okData("i2c", d);
}

json opSpi() {
    json d;
    json devs = json::array();
    std::vector<std::string> names = listDir("/sys/class/spidev");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].rfind("spidev", 0) != 0) continue;
        std::string rest = names[i].substr(6);
        size_t dot = rest.find('.');
        json s;
        s["node"] = "/dev/" + names[i];
        s["bus"] = atoi(rest.c_str());
        s["cs"] = dot == std::string::npos ? -1 : atoi(rest.c_str() + dot + 1);
        s["modalias"] = trim(readFile("/sys/class/spidev/" + names[i] + "/modalias", 128));
        devs.push_back(s);
    }
    d["devices"] = devs;
    json masters = json::array();
    names = listDir("/sys/class/spi_master");
    for (size_t i = 0; i < names.size(); ++i) {
        json m;
        m["name"] = names[i];
        m["modalias"] = trim(readFile("/sys/class/spi_master/" + names[i] + "/modalias", 128));
        masters.push_back(m);
    }
    d["masters"] = masters;
    return okData("spi", d);
}
