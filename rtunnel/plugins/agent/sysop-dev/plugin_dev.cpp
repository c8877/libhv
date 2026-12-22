// 外设插件（sysop-dev）：包装 sysop_dev.cpp 的实现。
//
// 一个插件只负责一组 op，安装/卸载/重载互不影响；ABI 与调用约定见
// agent/plugin/rt_plugin.h，界面由 ui_json 描述。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"
#include "sysop_groups.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using nlohmann::json;

namespace {

// 界面与 op 清单较长（约 1400 行 JSON），单独放到 dev_ui.inc，逻辑在本文件。
#include "dev_ui.inc"

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysop_dev::id,
        rt_plugin_meta_sysop_dev::name,
        rt_plugin_meta_sysop_dev::version,
        rt_plugin_meta_sysop_dev::description,
    kUi,
    kOps,
    rt_plugin_meta_sysop_dev::arch,
    nullptr,
    rt_plugin_meta_sysop_dev::default_enabled,
    __DATE__,
    rt_plugin_meta_sysop_dev::kind,
    rt_plugin_meta_sysop_dev::host_min,
};


// ---------------------------------------------------------------- 串口配置
//
// 配置落在插件自己的数据目录（host->data_dir()/serial.json），管理台通过
// serial / serial_config_save / serial_config_delete 读写；控制台按配置参数
// 打开串口，也支持只读监听与强制接管（由 agent 建流并管理会话）。
std::string g_data_dir;
std::mutex g_serial_mu;

struct SerialCfg {
    std::string path;
    std::string alias;
    bool enabled = true;
    int baud = 115200;
    int data_bits = 8;
    char parity = 'N';
    int stop_bits = 1;
    long long updated_ms = 0;
};

json serialEnvelope(const char* op, json data) {
    json out;
    out["ok"] = true;
    out["op"] = op;
    out["data"] = std::move(data);
    return out;
}

json serialFail(const char* op, const std::string& err) {
    json out;
    out["ok"] = false;
    out["op"] = op;
    out["error"] = err;
    return out;
}

std::string trimS(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

bool validSerialPath(const std::string& p) {
    if (p.empty() || p.size() > 255 || p.find("..") != std::string::npos) return false;
    return p.rfind("/dev/tty", 0) == 0 || p.rfind("/dev/serial/", 0) == 0 ||
           p.rfind("/dev/rfcomm", 0) == 0 || p.rfind("/dev/pts/", 0) == 0;
}

bool validSerialAlias(const std::string& a) {
    if (a.empty()) return true;
    if (a.size() > 32) return false;
    for (unsigned char c : a)
        if (!(isalnum(c) || c == '_' || c == '-')) return false;
    return true;
}

bool validSerialBaud(int b) {
    static const int kOk[] = {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600};
    for (int v : kOk)
        if (v == b) return true;
    return false;
}

std::string parityStr(char p) {
    return std::string(1, p == 'E' ? 'E' : p == 'O' ? 'O' : 'N');
}

char parityChar(const std::string& s) {
    if (s == "E" || s == "e") return 'E';
    if (s == "O" || s == "o") return 'O';
    return 'N';
}

std::string serialParamsText(const SerialCfg& c) {
    return std::to_string(c.baud) + " " + std::to_string(c.data_bits) + parityStr(c.parity) +
           std::to_string(c.stop_bits);
}

std::string serialCfgFile() {
    return g_data_dir.empty() ? std::string() : g_data_dir + "/serial.json";
}

bool readSerialCfgLocked(std::vector<SerialCfg>& out) {
    out.clear();
    std::string f = serialCfgFile();
    if (f.empty()) return false;
    std::ifstream in(f.c_str(), std::ios::in | std::ios::binary);
    if (!in) return true;
    std::string body;
    char buf[4096];
    while (in.good()) {
        in.read(buf, sizeof(buf));
        body.append(buf, (size_t)in.gcount());
    }
    in.close();
    if (body.empty()) return true;
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded()) return false;
    json items = json::array();
    if (j.is_object() && j.contains("items") && j["items"].is_array()) items = j["items"];
    else if (j.is_array()) items = j;
    for (auto& it : items) {
        if (!it.is_object()) continue;
        SerialCfg c;
        if (!it.contains("path") || !it["path"].is_string()) continue;
        c.path = it["path"].get<std::string>();
        if (!validSerialPath(c.path)) continue;
        if (it.contains("alias") && it["alias"].is_string()) c.alias = it["alias"].get<std::string>();
        if (it.contains("enabled") && it["enabled"].is_boolean()) c.enabled = it["enabled"].get<bool>();
        if (it.contains("baud") && it["baud"].is_number_integer()) c.baud = it["baud"].get<int>();
        if (it.contains("data_bits") && it["data_bits"].is_number_integer()) c.data_bits = it["data_bits"].get<int>();
        if (it.contains("parity") && it["parity"].is_string()) c.parity = parityChar(it["parity"].get<std::string>());
        if (it.contains("stop_bits") && it["stop_bits"].is_number_integer()) c.stop_bits = it["stop_bits"].get<int>();
        if (it.contains("updated_ms") && it["updated_ms"].is_number_integer()) c.updated_ms = it["updated_ms"].get<long long>();
        if (!validSerialBaud(c.baud)) c.baud = 115200;
        if (c.data_bits < 5 || c.data_bits > 8) c.data_bits = 8;
        if (c.stop_bits != 1 && c.stop_bits != 2) c.stop_bits = 1;
        out.push_back(c);
    }
    std::sort(out.begin(), out.end(), [](const SerialCfg& a, const SerialCfg& b) { return a.path < b.path; });
    return true;
}

bool writeSerialCfgLocked(const std::vector<SerialCfg>& v) {
    std::string f = serialCfgFile();
    if (f.empty()) return false;
    json items = json::array();
    for (const auto& c : v) {
        json j;
        j["path"] = c.path;
        j["alias"] = c.alias;
        j["enabled"] = c.enabled;
        j["baud"] = c.baud;
        j["data_bits"] = c.data_bits;
        j["parity"] = parityStr(c.parity);
        j["stop_bits"] = c.stop_bits;
        j["updated_ms"] = c.updated_ms;
        items.push_back(j);
    }
    json doc;
    doc["items"] = items;
    std::string tmp = f + ".tmp";
    std::ofstream out(tmp.c_str(), std::ios::out | std::ios::trunc | std::ios::binary);
    if (!out) return false;
    out << doc.dump(2) << "\n";
    out.flush();
    if (!out.good()) {
        out.close();
        unlink(tmp.c_str());
        return false;
    }
    out.close();
    if (rename(tmp.c_str(), f.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::vector<std::string> listDevDir(const std::string& dir) {
    std::vector<std::string> out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        out.push_back(n);
    }
    closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

bool readTtyCountersS(const std::string& want, unsigned long long& rx, unsigned long long& tx) {
    int port = -1;
    if (want.size() > 6 && want.compare(0, 6, "ttySTM") == 0) port = atoi(want.c_str() + 6);
    else if (want.size() > 4 && want.compare(0, 4, "ttyS") == 0) port = atoi(want.c_str() + 4);
    DIR* d = opendir("/proc/tty/driver");
    if (!d) return false;
    bool found = false;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        std::ifstream in(std::string("/proc/tty/driver/") + e->d_name);
        std::string line;
        while (std::getline(in, line)) {
            bool match = false;
            if (port >= 0) {
                int n = -1;
                if (sscanf(line.c_str(), "%d:", &n) == 1 && n == port) match = true;
            }
            else if (line.find(want) != std::string::npos) {
                match = true;
            }
            if (!match) continue;
            size_t p1 = line.find("tx:"), p2 = line.find("rx:");
            if (p1 != std::string::npos) sscanf(line.c_str() + p1, "tx:%llu", &tx);
            if (p2 != std::string::npos) sscanf(line.c_str() + p2, "rx:%llu", &rx);
            found = true;
        }
    }
    closedir(d);
    return found;
}

json rawSerialPorts() {
    json ports = json::array();
    std::set<std::string> seen;
    auto addPort = [&](const std::string& path, const std::string& name) {
        if (seen.count(path)) return;
        seen.insert(path);
        json p;
        p["path"] = path;
        p["name"] = name;
        std::string driver;
        char buf[512] = {0};
        std::string link = "/sys/class/tty/" + name + "/device/driver";
        ssize_t n = readlink(link.c_str(), buf, sizeof(buf) - 1);
        if (n > 0) {
            std::string t(buf, (size_t)n);
            size_t slash = t.find_last_of('/');
            driver = slash == std::string::npos ? t : t.substr(slash + 1);
        }
        p["driver"] = driver;
        std::string base = name;
        char rp[PATH_MAX];
        if (realpath(path.c_str(), rp)) {
            std::string r(rp);
            size_t pos = r.find_last_of('/');
            if (pos != std::string::npos) base = r.substr(pos + 1);
        }
        unsigned long long rx = 0, tx = 0;
        readTtyCountersS(base, rx, tx);
        p["rx"] = rx;
        p["tx"] = tx;
        p["present"] = true;
        p["configured"] = false;
        p["alias"] = "";
        p["enabled"] = true;
        p["baud"] = 115200;
        p["data_bits"] = 8;
        p["parity"] = "N";
        p["stop_bits"] = 1;
        ports.push_back(p);
    };

    static const char* kPrefixes[] = {"/dev/ttyS", "/dev/ttyUSB", "/dev/ttyACM", "/dev/ttyAMA",
                                      "/dev/ttyXRUSB", "/dev/rfcomm"};
    std::vector<std::string> devs = listDevDir("/dev");
    for (size_t i = 0; i < devs.size(); ++i) {
        std::string full = std::string("/dev/") + devs[i];
        for (size_t k = 0; k < sizeof(kPrefixes) / sizeof(kPrefixes[0]); ++k) {
            if (full.rfind(kPrefixes[k], 0) == 0) {
                addPort(full, devs[i]);
                break;
            }
        }
    }
    if (getenv("RTUNNEL_SERIAL_ALLOW_PTS") != nullptr) {
        std::vector<std::string> ptss = listDevDir("/dev/pts");
        for (size_t i = 0; i < ptss.size(); ++i) {
            if (ptss[i].empty() || !isdigit((unsigned char)ptss[i][0])) continue;
            addPort("/dev/pts/" + ptss[i], "pts/" + ptss[i]);
        }
    }
    std::sort(ports.begin(), ports.end(), [](const json& a, const json& b) {
        return a.value("path", std::string()) < b.value("path", std::string());
    });
    return ports;
}

json serialListDataLocked() {
    std::vector<SerialCfg> cfgs;
    readSerialCfgLocked(cfgs);
    std::map<std::string, SerialCfg> cfgByPath;
    for (const auto& c : cfgs) cfgByPath[c.path] = c;
    json ports = rawSerialPorts();
    std::map<std::string, std::pair<unsigned long long, unsigned long long>> counters;
    for (auto& p : ports) {
        std::string path = p.value("path", std::string());
        unsigned long long rx = 0, tx = 0;
        if (p.contains("rx") && p["rx"].is_number_unsigned()) rx = p["rx"].get<unsigned long long>();
        if (p.contains("tx") && p["tx"].is_number_unsigned()) tx = p["tx"].get<unsigned long long>();
        counters[path] = {rx, tx};
        auto it = cfgByPath.find(path);
        if (it != cfgByPath.end()) {
            const SerialCfg& c = it->second;
            p["configured"] = true;
            p["alias"] = c.alias;
            p["enabled"] = c.enabled;
            p["baud"] = c.baud;
            p["data_bits"] = c.data_bits;
            p["parity"] = parityStr(c.parity);
            p["stop_bits"] = c.stop_bits;
        }
        std::string alias = p.value("alias", std::string());
        p["label"] = alias.empty() ? path : alias + " · " + path;
    }
    std::set<std::string> inPorts;
    for (const auto& p : ports) inPorts.insert(p.value("path", std::string()));
    for (const auto& c : cfgs) {
        if (inPorts.count(c.path)) continue;
        json p;
        p["path"] = c.path;
        p["name"] = "";
        p["driver"] = "";
        p["rx"] = 0;
        p["tx"] = 0;
        p["present"] = false;
        p["configured"] = true;
        p["alias"] = c.alias;
        p["enabled"] = c.enabled;
        p["baud"] = c.baud;
        p["data_bits"] = c.data_bits;
        p["parity"] = parityStr(c.parity);
        p["stop_bits"] = c.stop_bits;
        p["label"] = c.alias.empty() ? c.path : c.alias + " · " + c.path;
        ports.push_back(p);
    }
    std::sort(ports.begin(), ports.end(), [](const json& a, const json& b) {
        return a.value("path", std::string()) < b.value("path", std::string());
    });
    json config = json::array();
    for (const auto& c : cfgs) {
        json row;
        row["path"] = c.path;
        row["alias"] = c.alias;
        row["enabled"] = c.enabled;
        row["baud"] = c.baud;
        row["data_bits"] = c.data_bits;
        row["parity"] = parityStr(c.parity);
        row["stop_bits"] = c.stop_bits;
        row["params"] = serialParamsText(c);
        auto ci = counters.find(c.path);
        row["rx"] = ci == counters.end() ? 0ULL : ci->second.first;
        row["tx"] = ci == counters.end() ? 0ULL : ci->second.second;
        row["present"] = inPorts.count(c.path) > 0;
        row["updated_ms"] = c.updated_ms;
        config.push_back(row);
    }
    json d;
    d["ports"] = ports;
    d["config"] = config;
    d["count"] = (long long)ports.size();
    return d;
}

json serialList() {
    std::lock_guard<std::mutex> lk(g_serial_mu);
    if (serialCfgFile().empty()) {
        // 未初始化时仍返回当前枚举，配置字段为空
        json d = serialListDataLocked();
        return serialEnvelope("serial", d);
    }
    return serialEnvelope("serial", serialListDataLocked());
}

bool jsonIntField(const json& p, const char* k, int& out, bool& bad) {
    if (!p.contains(k)) return false;
    const json& v = p[k];
    if (v.is_number_integer()) { out = v.get<int>(); return true; }
    if (v.is_number_unsigned()) { out = (int)v.get<unsigned long long>(); return true; }
    bad = true;
    return false;
}

json serialConfigSave(const json& p) {
    std::string path = p.contains("path") && p["path"].is_string() ? trimS(p["path"].get<std::string>()) : std::string();
    if (!validSerialPath(path)) return serialFail("serial_config_save", "串口路径不合法");
    std::lock_guard<std::mutex> lk(g_serial_mu);
    std::vector<SerialCfg> cfgs;
    if (!readSerialCfgLocked(cfgs)) return serialFail("serial_config_save", "串口配置读取失败");
    SerialCfg c;
    bool exists = false;
    for (const auto& one : cfgs) {
        if (one.path == path) { c = one; exists = true; break; }
    }
    c.path = path;
    if (p.contains("alias")) {
        if (!p["alias"].is_string()) return serialFail("serial_config_save", "别名格式不正确");
        std::string alias = trimS(p["alias"].get<std::string>());
        if (!validSerialAlias(alias)) return serialFail("serial_config_save", "别名只能包含字母、数字、下划线和短横线，最多 32 个字符");
        for (const auto& one : cfgs) {
            if (one.path != path && !alias.empty() && one.alias == alias)
                return serialFail("serial_config_save", "别名已被其他串口使用");
        }
        c.alias = alias;
    }
    if (p.contains("enabled")) {
        if (!p["enabled"].is_boolean()) return serialFail("serial_config_save", "enabled 必须是布尔值");
        c.enabled = p["enabled"].get<bool>();
    }
    bool bad = false;
    int iv = 0;
    if (jsonIntField(p, "baud", iv, bad)) {
        if (!validSerialBaud(iv)) return serialFail("serial_config_save", "不支持的波特率");
        c.baud = iv;
    }
    else if (bad) return serialFail("serial_config_save", "波特率格式不正确");
    bad = false;
    if (jsonIntField(p, "data_bits", iv, bad)) {
        if (iv < 5 || iv > 8) return serialFail("serial_config_save", "数据位只能是 5–8");
        c.data_bits = iv;
    }
    else if (bad) return serialFail("serial_config_save", "数据位格式不正确");
    if (p.contains("parity")) {
        if (!p["parity"].is_string()) return serialFail("serial_config_save", "校验位格式不正确");
        std::string par = p["parity"].get<std::string>();
        if (par != "N" && par != "E" && par != "O") return serialFail("serial_config_save", "校验位只能是 N/E/O");
        c.parity = parityChar(par);
    }
    bad = false;
    if (jsonIntField(p, "stop_bits", iv, bad)) {
        if (iv != 1 && iv != 2) return serialFail("serial_config_save", "停止位只能是 1 或 2");
        c.stop_bits = iv;
    }
    else if (bad) return serialFail("serial_config_save", "停止位格式不正确");
    c.updated_ms = (long long)time(NULL) * 1000;
    if (exists) {
        for (auto& one : cfgs) {
            if (one.path == path) { one = c; break; }
        }
    }
    else {
        cfgs.push_back(c);
    }
    std::sort(cfgs.begin(), cfgs.end(), [](const SerialCfg& a, const SerialCfg& b) { return a.path < b.path; });
    if (!writeSerialCfgLocked(cfgs)) return serialFail("serial_config_save", "串口配置写入失败");
    json d;
    d["saved"] = true;
    d["path"] = c.path;
    d["alias"] = c.alias;
    d["enabled"] = c.enabled;
    d["baud"] = c.baud;
    d["data_bits"] = c.data_bits;
    d["parity"] = parityStr(c.parity);
    d["stop_bits"] = c.stop_bits;
    d["params"] = serialParamsText(c);
    d["text"] = "已保存 " + c.path + (c.alias.empty() ? "" : " (" + c.alias + ")") + " · " +
                serialParamsText(c) + (c.enabled ? " · 启用" : " · 禁用");
    return serialEnvelope("serial_config_save", d);
}

json serialConfigDelete(const json& p) {
    std::string path = p.contains("path") && p["path"].is_string() ? trimS(p["path"].get<std::string>()) : std::string();
    if (path.empty()) return serialFail("serial_config_delete", "缺少串口路径");
    std::lock_guard<std::mutex> lk(g_serial_mu);
    std::vector<SerialCfg> cfgs;
    if (!readSerialCfgLocked(cfgs)) return serialFail("serial_config_delete", "串口配置读取失败");
    size_t oldn = cfgs.size();
    cfgs.erase(std::remove_if(cfgs.begin(), cfgs.end(), [&](const SerialCfg& c) { return c.path == path; }),
               cfgs.end());
    if (cfgs.size() == oldn) return serialFail("serial_config_delete", "串口配置不存在");
    if (!writeSerialCfgLocked(cfgs)) return serialFail("serial_config_delete", "串口配置写入失败");
    json d;
    d["deleted"] = true;
    d["path"] = path;
    return serialEnvelope("serial_config_delete", d);
}

bool findSerialCfg(const std::string& path, const std::string& alias, SerialCfg& out) {
    std::lock_guard<std::mutex> lk(g_serial_mu);
    std::vector<SerialCfg> cfgs;
    if (!readSerialCfgLocked(cfgs)) return false;
    if (!path.empty()) {
        for (const auto& c : cfgs) if (c.path == path) { out = c; return true; }
    }
    if (!alias.empty()) {
        for (const auto& c : cfgs) if (!c.alias.empty() && c.alias == alias) { out = c; return true; }
    }
    // 也允许直接拿别名当路径/目标传入
    if (!path.empty()) {
        for (const auto& c : cfgs) if (!c.alias.empty() && c.alias == path) { out = c; return true; }
    }
    return false;
}

json serialOpenSpec(const json& p) {
    std::string path = p.contains("path") && p["path"].is_string() ? trimS(p["path"].get<std::string>()) : std::string();
    std::string alias = p.contains("alias") && p["alias"].is_string() ? trimS(p["alias"].get<std::string>()) : std::string();
    SerialCfg cfg;
    bool hasCfg = findSerialCfg(path, alias, cfg);
    if (hasCfg) path = cfg.path;
    if (!validSerialPath(path)) return json{{"ok", false}, {"error", "串口不存在或已移除"}};
    json raw = rawSerialPorts();
    bool present = false;
    for (auto& one : raw) {
        if (one.value("path", std::string()) == path) { present = true; break; }
    }
    if (!present && !hasCfg) return json{{"ok", false}, {"error", "串口不存在或已移除"}};
    if (hasCfg && !cfg.enabled) return json{{"ok", false}, {"error", "串口已禁用"}};

    std::string mode = p.contains("mode") && p["mode"].is_string() ? p["mode"].get<std::string>() : "normal";
    bool monitor = mode == "monitor" || (p.contains("monitor") && p["monitor"].is_boolean() && p["monitor"].get<bool>());
    bool takeover = mode == "takeover" || (p.contains("takeover") && p["takeover"].is_boolean() && p["takeover"].get<bool>());
    if (monitor && takeover) return json{{"ok", false}, {"error", "monitor 与 takeover 不能同时使用"}};
    bool readonly = (p.contains("readonly") && p["readonly"].is_boolean() && p["readonly"].get<bool>()) || monitor;
    bool use_config = true;
    if (p.contains("use_config") && p["use_config"].is_boolean()) use_config = p["use_config"].get<bool>();

    long long baud = hasCfg && use_config ? cfg.baud : 115200;
    int data_bits = hasCfg && use_config ? cfg.data_bits : 8;
    char parity = hasCfg && use_config ? cfg.parity : 'N';
    int stop_bits = hasCfg && use_config ? cfg.stop_bits : 1;
    if (!(hasCfg && use_config)) {
        bool bad = false;
        int iv = 0;
        if (jsonIntField(p, "baud", iv, bad)) baud = iv;
        else if (bad) return json{{"ok", false}, {"error", "波特率格式不正确"}};
        bad = false;
        if (jsonIntField(p, "data_bits", iv, bad)) data_bits = iv;
        else if (bad) return json{{"ok", false}, {"error", "数据位格式不正确"}};
        if (p.contains("parity") && p["parity"].is_string()) parity = parityChar(p["parity"].get<std::string>());
        bad = false;
        if (jsonIntField(p, "stop_bits", iv, bad)) stop_bits = iv;
        else if (bad) return json{{"ok", false}, {"error", "停止位格式不正确"}};
    }
    if (baud < 0 || baud > 100000000 || !validSerialBaud((int)baud))
        return json{{"ok", false}, {"error", "不支持的波特率"}};
    if (data_bits < 5 || data_bits > 8) return json{{"ok", false}, {"error", "数据位只能是 5–8"}};
    if (parity != 'N' && parity != 'E' && parity != 'O')
        return json{{"ok", false}, {"error", "校验位只能是 N/E/O"}};
    if (stop_bits != 1 && stop_bits != 2) return json{{"ok", false}, {"error", "停止位只能是 1 或 2"}};

    json out;
    out["ok"] = true;
    out["kind"] = "tty";
    out["path"] = path;
    out["baud"] = (long long)baud;
    out["data_bits"] = data_bits;
    out["parity"] = parityStr(parity);
    out["stop_bits"] = stop_bits;
    out["readonly"] = readonly;
    out["monitor"] = monitor;
    out["takeover"] = takeover;
    return out;
}

json runDevPlugin(const std::string& op, const json& p) {
    if (op == "serial") return serialList();
    if (op == "serial_config_save") return serialConfigSave(p);
    if (op == "serial_config_delete") return serialConfigDelete(p);
    return rtsysop::runGroupDev(op, p);
}
} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_data_dir = (host && host->data_dir) ? host->data_dir() : "";
    rtsysop::pluginInitHost(host);
    return 0;
}

RT_PLUGIN_INVOKE(runDevPlugin, "外设返回异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

// 流式 op：只返回“打开什么”，真正的 fd 由 agent 建，插件不持有进程/fd。
__attribute__((visibility("default"))) char* rt_plugin_stream(const char* op, const char* params_json) {
    json p = params_json ? json::parse(params_json, nullptr, false) : json::object();
    if (p.is_discarded() || !p.is_object()) p = json::object();
    std::string name = op ? op : "";
    if (name != "serial_open") return rtplugin::reply(json{{"ok", false}, {"error", "不支持的流操作"}});
    return rtplugin::reply(serialOpenSpec(p));
}

} // extern "C"
