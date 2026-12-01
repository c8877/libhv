#include "device_fp.hpp"
#include "sha256.hpp"

#include "cpputil/json.hpp"

#include <dirent.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace rtfp {

namespace {

std::string readFirstLine(const char* path) {
    std::ifstream in(path);
    if (!in) return std::string();
    std::string line;
    std::getline(in, line);
    return line;
}

bool skippedNic(const std::string& n) {
    static const char* prefixes[] = {"docker", "veth", "br-", "virbr", "cni", "flannel",
                                     "tun",   "tap",  "wg",  "tailscale", "zt"};
    if (n == "lo") return true;
    for (const char* p : prefixes) {
        size_t len = strlen(p);
        if (n.size() >= len && n.compare(0, len, p) == 0) {
            // wg 需要精确匹配开头，tun/tap 也一样
            return true;
        }
    }
    return false;
}

}  // namespace

std::string normalize(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        if (isalnum(c) || c == '.' || c == '_' || c == ':' || c == '/' || c == '-') {
            out += (char)tolower(c);
            if (out.size() >= 128) break;
        }
    }
    return out;
}

std::string firstMac(std::string* name) {
    DIR* d = opendir("/sys/class/net");
    if (!d) return std::string();
    std::vector<std::string> names;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        if (de->d_name[0] == '.') continue;
        names.emplace_back(de->d_name);
    }
    closedir(d);
    // 与安装脚本的 glob 一样按字典序，保证多网卡时选同一块
    std::sort(names.begin(), names.end());
    for (const auto& n : names) {
        if (skippedNic(n)) continue;
        std::string addr = readFirstLine(("/sys/class/net/" + n + "/address").c_str());
        std::string mac;
        mac.reserve(addr.size());
        for (unsigned char c : addr) {
            if (isxdigit(c)) mac += (char)tolower(c);
            else if (c == ':' || c == '-') mac += ':';
        }
        if (mac.empty() || mac == "00:00:00:00:00:00") continue;
        if (name) *name = n;
        return mac;
    }
    return std::string();
}

std::string hashOf(const std::string& machine_id, const std::string& product_uuid,
                   const std::string& board_serial, const std::string& product_serial,
                   const std::string& mac) {
    std::string mid = normalize(machine_id);
    std::string uuid = normalize(product_uuid);
    std::string board = normalize(board_serial);
    std::string serial = normalize(product_serial);
    std::string m = normalize(mac);
    // 分隔符（: / -）不影响身份，统一去掉，避免不同系统读出来的格式差异
    m.erase(std::remove_if(m.begin(), m.end(), [](char c) { return c == ':' || c == '-'; }),
            m.end());
    // MAC 是最后兜底：没有它说明这台机器连网卡都读不到，指纹没有意义
    if (m.empty()) return std::string();
    std::string canon = "fp1\n";
    canon += "machine_id=" + mid + "\n";
    canon += "product_uuid=" + uuid + "\n";
    canon += "board_serial=" + board + "\n";
    canon += "product_serial=" + serial + "\n";
    canon += "mac=" + m + "\n";
    return rtutil::sha256Hex(canon);
}

DeviceFp collect() {
    DeviceFp fp;
    fp.machine_id = readFirstLine("/etc/machine-id");
    if (fp.machine_id.empty()) fp.machine_id = readFirstLine("/var/lib/dbus/machine-id");
    fp.product_uuid = readFirstLine("/sys/class/dmi/id/product_uuid");
    fp.board_serial = readFirstLine("/sys/class/dmi/id/board_serial");
    fp.product_serial = readFirstLine("/sys/class/dmi/id/product_serial");
    fp.mac = firstMac();

    struct utsname u;
    if (uname(&u) == 0) {
        fp.arch = normalize(u.machine);
    }
    char host[256] = {0};
    if (gethostname(host, sizeof(host) - 1) == 0) fp.hostname = normalize(host);

    fp.hash = hashOf(fp.machine_id, fp.product_uuid, fp.board_serial, fp.product_serial, fp.mac);
    auto add = [&fp](const char* name, const std::string& v) {
        if (normalize(v).empty()) return;
        if (!fp.source.empty()) fp.source += "+";
        fp.source += name;
    };
    add("machine-id", fp.machine_id);
    add("dmi", fp.product_uuid + fp.board_serial + fp.product_serial);
    add("mac", fp.mac);
    if (fp.source.empty()) fp.source = "none";
    return fp;
}

std::string hashOfJson(const std::string& body) {    auto j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return std::string();
    auto str = [&j](const char* k) {
        return j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string();
    };
    return hashOf(str("machine_id"), str("product_uuid"), str("board_serial"),
                  str("product_serial"), str("mac"));
}

std::string DeviceFp::json() const {
    nlohmann::json j;
    j["machine_id"] = normalize(machine_id);
    j["product_uuid"] = normalize(product_uuid);
    j["board_serial"] = normalize(board_serial);
    j["product_serial"] = normalize(product_serial);
    j["mac"] = normalize(mac);
    j["arch"] = normalize(arch);
    j["hostname"] = normalize(hostname);
    return j.dump();
}

bool saveTo(const DeviceFp& fp, const std::string& path) {
    if (fp.hash.empty()) return false;
    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << fp.json() << "\n";
        if (!out.good()) return false;
    }
    // 先写临时文件再 rename：OTA 中断不会留下半截指纹
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

bool loadFrom(const std::string& path, DeviceFp& out) {
    std::ifstream in(path);
    if (!in) return false;
    std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    auto str = [&j](const char* k) {
        return j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string();
    };
    DeviceFp fp;
    fp.machine_id = str("machine_id");
    fp.product_uuid = str("product_uuid");
    fp.board_serial = str("board_serial");
    fp.product_serial = str("product_serial");
    fp.mac = str("mac");
    fp.hash = hashOf(fp.machine_id, fp.product_uuid, fp.board_serial, fp.product_serial, fp.mac);
    if (fp.hash.empty()) return false;
    fp.source.clear();
    if (!normalize(fp.machine_id).empty()) fp.source += "machine-id";
    if (!normalize(fp.product_uuid).empty() || !normalize(fp.board_serial).empty() ||
        !normalize(fp.product_serial).empty()) {
        if (!fp.source.empty()) fp.source += "+";
        fp.source += "dmi";
    }
    if (!normalize(fp.mac).empty()) {
        if (!fp.source.empty()) fp.source += "+";
        fp.source += "mac";
    }
    fp.source += "(saved)";
    out = fp;
    return true;
}

DeviceFp collectPersistent(const std::string& path) {
    DeviceFp live = collect();
    DeviceFp saved;
    if (!path.empty() && loadFrom(path, saved)) {
        // 展示字段用实时值，摘要用落盘分量：主机名/内核变了不影响认设备
        saved.arch = live.arch;
        saved.hostname = live.hostname;
        return saved;
    }
    return live;
}

}  // namespace rtfp
