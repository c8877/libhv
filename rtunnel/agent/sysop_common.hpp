// 系统运维各功能插件的公共部分：外部依赖、通用 helper、root helper 转发与异常兜底。
//
// 这里全部放在匿名命名空间里，每个插件 .so 各自编译一份；helper 是把所有
// sysop_*.inc 合到一个 TU 里编译，因此不会出现重复符号。
#pragma once

#include "sysop_service.hpp"
#include "root_helper.hpp"

#include "exec_service.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <arpa/inet.h>
#include <poll.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <crypt.h>
#include <shadow.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <thread>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>


#include <functional>

using nlohmann::json;

namespace {

const size_t kTextCap = 14000;   // 单个文本块上限，帧上限 32KB，留出 JSON 转义余量
// CMake 对 helper 源码及其公共依赖生成内容指纹；版本号与 web-only 资源变更不影响它。
const long long kMaxPid = 4194304;

std::vector<std::string> splitWs(const std::string& s);   // 定义在防火墙段
bool validIfaceName(const std::string& s);                // 定义在控制段
bool splitCidr(const std::string& s, std::string& addr, int& prefix);   // 定义在控制段
bool rootOnly(const std::string& op, json& out);          // 定义在控制段

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

std::string readFile(const std::string& path, size_t max = 1 << 20) {
    std::ifstream f(path.c_str(), std::ios::in | std::ios::binary);
    if (!f) return std::string();
    std::string s;
    s.resize(max);
    f.read(&s[0], (std::streamsize)max);
    s.resize((size_t)f.gcount());
    return s;
}

bool writeText(const std::string& path, const std::string& val, std::string& err) {
    int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        err = std::string(path) + "：" + strerror(errno);
        return false;
    }
    ssize_t n = write(fd, val.data(), val.size());
    int e = errno;
    close(fd);
    if (n != (ssize_t)val.size()) {
        err = std::string("写入失败：") + strerror(e);
        return false;
    }
    return true;
}

bool exists(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

bool isDir(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::vector<std::string> listDir(const std::string& dir) {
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

bool toolExists(const std::string& name) {
    const char* env = getenv("PATH");
    std::string paths = env ? env : "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    size_t i = 0;
    while (i <= paths.size()) {
        size_t j = paths.find(':', i);
        if (j == std::string::npos) j = paths.size();
        std::string d = paths.substr(i, j - i);
        if (!d.empty() && access((d + "/" + name).c_str(), X_OK) == 0) return true;
        i = j + 1;
    }
    return false;
}

struct CmdOut {
    bool ran = false;          // fork/exec 成功（不代表退出码为 0）
    int exit_code = -1;
    std::string out;
    std::string err;
    bool timed_out = false;
    bool truncated = false;
    std::string error;         // 未能启动时的原因
};

CmdOut runCmd(const std::vector<std::string>& argv, int timeout_ms, size_t max_bytes = 65536) {
    CmdOut r;
    rtexec::Options opt;
    opt.max_timeout_ms = timeout_ms + 5000;
    opt.max_bytes = (int)max_bytes;
    rtexec::Result rr;
    rtexec::run(opt, argv, std::string(), timeout_ms, max_bytes, rr);
    r.ran = rr.ok;
    r.exit_code = rr.exit_code;
    r.out = rr.out;
    r.err = rr.err;
    r.timed_out = rr.timed_out;
    r.truncated = rr.truncated;
    r.error = rr.error;
    return r;
}

std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out;
    std::string line;
    std::istringstream is(s);
    while (std::getline(is, line)) {
        if (!line.empty() && line[line.size() - 1] == '\r') line.resize(line.size() - 1);
        out.push_back(line);
    }
    return out;
}

std::string clip(const std::string& s, size_t n) {
    if (s.size() <= n) return s;
    return s.substr(0, n) + "\n…(已截断)";
}

std::string joinLines(const std::vector<std::string>& lines, size_t from) {
    std::string out;
    for (size_t i = from; i < lines.size(); ++i) {
        out += lines[i];
        out += '\n';
    }
    return out;
}

bool getInt(const json& p, const char* k, long long& out) {
    if (!p.is_object() || !p.contains(k)) return false;
    const json& v = p[k];
    if (v.is_number_integer()) {
        out = v.get<long long>();
        return true;
    }
    if (v.is_number_unsigned()) {
        out = (long long)v.get<unsigned long long>();
        return true;
    }
    if (v.is_string()) {
        std::string s = trim(v.get<std::string>());
        if (s.empty()) return false;
        char* end = NULL;
        long long n = strtoll(s.c_str(), &end, 10);
        if (end == NULL || *end != '\0') return false;
        out = n;
        return true;
    }
    return false;
}

std::string getStr(const json& p, const char* k, size_t max_len = 256) {
    if (!p.is_object() || !p.contains(k) || !p[k].is_string()) return std::string();
    std::string s = trim(p[k].get<std::string>());
    if (s.size() > max_len) s.resize(max_len);
    return s;
}

bool validHost(const std::string& h) {
    if (h.empty() || h.size() > 253) return false;
    if (h[0] == '-') return false;   // 不能变成 ping 的选项
    for (size_t i = 0; i < h.size(); ++i) {
        char c = h[i];
        if (isalnum((unsigned char)c) || c == '.' || c == ':' || c == '-' || c == '_') continue;
        return false;
    }
    return true;
}

bool validTraceFilter(const std::string& f) {
    if (f.empty()) return true;
    if (f.size() > 120) return false;
    for (size_t i = 0; i < f.size(); ++i) {
        char c = f[i];
        if (isalnum((unsigned char)c)) continue;
        if (strchr("_,%!?@[]:*+-", c) != NULL) continue;
        return false;
    }
    return true;
}

json fail(const std::string& op, const std::string& err) {
    json j;
    j["ok"] = false;
    j["op"] = op;
    j["error"] = err;
    return j;
}

json okData(const std::string& op, json data) {
    json j;
    j["ok"] = true;
    j["op"] = op;
    j["data"] = std::move(data);
    return j;
}

std::string commOf(long long pid) {
    return trim(readFile("/proc/" + std::to_string(pid) + "/comm", 128));
}

std::string toolError(const std::string& tool) {
    return "设备上找不到 " + tool + "（可能未安装或不在 PATH）";
}

// ------------------------------------------------------------------ info

std::vector<std::string> splitWs(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream is(s);
    std::string w;
    while (is >> w) out.push_back(w);
    return out;
}

static std::string osPrettyName() {
    std::vector<std::string> lines = splitLines(readFile("/etc/os-release", 8192));
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].rfind("PRETTY_NAME=", 0) != 0) continue;
        std::string v = lines[i].substr(12);
        if (!v.empty() && v[0] == '"' && v[v.size() - 1] == '"') v = v.substr(1, v.size() - 2);
        return v;
    }
    return std::string();
}

bool rootOnly(const std::string& op, json& out) {
    if (geteuid() == 0) return true;
    out = fail(op, "需要 root 权限：agent 当前以非 root 运行");
    return false;
}

bool validIfaceChars(const std::string& s) {
    if (s.empty() || s.size() > 15) return false;
    if (s[0] == '-' || s[0] == '.') return false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}

// 已存在的接口；lo 不允许停用/改名（会把本机回环弄断）
bool validIfaceName(const std::string& s) {
    if (!validIfaceChars(s) || s == "lo") return false;
    return isDir("/sys/class/net/" + s);
}

bool validNewIfaceName(const std::string& s) {
    if (!validIfaceChars(s) || s == "lo") return false;
    return !exists("/sys/class/net/" + s);
}

bool splitCidr(const std::string& s, std::string& addr, int& prefix) {
    size_t p = s.find('/');
    if (p == std::string::npos || p == 0 || p + 1 >= s.size()) return false;
    addr = s.substr(0, p);
    std::string ps = s.substr(p + 1);
    if (ps.size() > 3 || ps.find_first_not_of("0123456789") != std::string::npos) return false;
    prefix = atoi(ps.c_str());
    unsigned char buf[16];
    if (inet_pton(AF_INET, addr.c_str(), buf) == 1) return prefix >= 0 && prefix <= 32;
    if (inet_pton(AF_INET6, addr.c_str(), buf) == 1) return prefix >= 0 && prefix <= 128;
    return false;
}

json cmdFail(const std::string& op, const CmdOut& r) {
    std::string msg = trim(r.err);
    if (msg.empty()) msg = trim(r.out);
    if (msg.empty()) msg = "exit " + std::to_string(r.exit_code);
    return fail(op, "执行失败：" + msg);
}
} // namespace

namespace rtsysop {

// 需要 root 的动作：非 root 时转给 rtunnel-agent-root，helper 再做一遍参数校验。
inline bool isRootWriteOp(const std::string& op) {
    static const std::set<std::string> s = {
        "net_link", "net_rename", "net_addr_add", "net_addr_del",
        "net_static", "net_dhcp", "net_confirm", "net_rollback", "route_add", "route_del",
        "gpio_apply", "gpio_release", "rtc_sync",
        "rlimit_set", "core_set", "user_lock", "fw_add", "fw_del",
        "host_set", "time_set", "wifi_set", "modem_set", "ble_set",
        "svc_action", "proc_signal", "power",
    };
    return s.count(op) > 0;
}

inline bool isRootReadOp(const std::string& op) {
    static const std::set<std::string> s = {
        "firewall", "fw", "gpio", "gpio_read", "users", "limits", "coredump", "rtc", "wpa", "diag",
        "i2c", "wifi", "modem", "ble",
        "svc_logs", "strace", "check_password",
    };
    return s.count(op) > 0;
}

// helper 不可用时不能本地降级的 op：降级结果看起来像业务结果（journal 空文本、
// 口令校验失败），比直接报错更难排查。
inline bool needsHelperStrictly(const std::string& op) {
    return isRootWriteOp(op) || op == "firewall" || op == "fw" || op == "gpio" ||
           op == "gpio_read" || op == "svc_logs" || op == "check_password";
}

// 每个功能插件共用的入口包装：先走 helper 转发，再统一捕获异常。
inline json runGuarded(const std::string& op, const json& params, const std::function<json()>& fn) {
    if (geteuid() != 0 && !inRootHelper() && (isRootWriteOp(op) || isRootReadOp(op))) {
        std::string err;
        json r = callRootHelper(op, params, err);
        if (!r.is_null()) return r;
        if (needsHelperStrictly(op)) return fail(op, "需要 root 权限：" + err);
    }
    try {
        return fn();
    } catch (const std::exception& e) {
        return fail(op, std::string("执行失败：") + e.what());
    } catch (...) {
        return fail(op, "执行失败");
    }
}

} // namespace rtsysop
