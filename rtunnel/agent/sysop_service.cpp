// 系统运维：strace / limits / coredump / 防火墙 / ip / ping / 用户 / USB / GPIO / WPA / RTC，
// 以及需要 root 的控制操作（网口、地址、GPIO、RTC、rlimit、core_pattern、账号锁定、防火墙规则）。
//
// 所有 argv 都由本文件拼装，参数只接受数字、枚举和受限字符集，不经过 shell。
// agent 以非 root 运行时，需要特权的 op（网口、GPIO、RTC、账号、防火墙、strace、
// 服务启停/日志、进程信号、电源、口令校验）通过 unix socket 转给 rtunnel-agent-root，
// 由它以 root 执行；helper 侧对每个 op 再做一遍参数校验。
#include "sysop_service.hpp"

#include "exec_service.hpp"

#include <algorithm>
#include <cctype>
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

using nlohmann::json;

namespace {

const size_t kTextCap = 14000;   // 单个文本块上限，帧上限 32KB，留出 JSON 转义余量
bool g_rootHelper = false;       // 当前进程是 root 辅助进程
// CMake 对 helper 源码及其公共依赖生成内容指纹；版本号与 web-only 资源变更不影响它。
#ifndef RTUNNEL_HELPER_ID
#error "RTUNNEL_HELPER_ID must be provided by the build"
#endif
const char* const kHelperId = RTUNNEL_HELPER_ID;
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

json cmdFail(const std::string& op, const CmdOut& r);   // 定义在控制段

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

json opInfo() {
    json d;
    bool isRoot = geteuid() == 0;
    bool helper = false;
    if (!isRoot) {
        std::string ignored;
        helper = rtsysop::rootHelperReady(ignored);
    }
    d["uid"] = (int)geteuid();
    d["root"] = isRoot || helper;
    d["priv"] = isRoot ? "root" : (helper ? "helper" : "none");
    d["agent_pid"] = (int)getpid();
    d["kernel"] = trim(readFile("/proc/sys/kernel/osrelease", 128));
    d["now"] = (long long)time(NULL);
    json tools = json::object();
    static const char* kTools[] = {"strace", "ip", "ping", "nft", "iptables",
                                   "ufw", "firewall-cmd", "wpa_cli", "iw", "w"};
    for (size_t i = 0; i < sizeof(kTools) / sizeof(kTools[0]); ++i) tools[kTools[i]] = toolExists(kTools[i]);
    d["tools"] = tools;
    return okData("info", d);
}

// ------------------------------------------------------------------ limits

struct RlimitItem {
    const char* key;
    const char* label;
    int res;
};

// 与 /proc/<pid>/limits 的条目一一对应，key 供前端回传
const RlimitItem kRlimitItems[] = {
    {"cpu", "Max cpu time", RLIMIT_CPU},
    {"fsize", "Max file size", RLIMIT_FSIZE},
    {"data", "Max data size", RLIMIT_DATA},
    {"stack", "Max stack size", RLIMIT_STACK},
    {"core", "Max core file size", RLIMIT_CORE},
    {"rss", "Max resident set", RLIMIT_RSS},
    {"nproc", "Max processes", RLIMIT_NPROC},
    {"nofile", "Max open files", RLIMIT_NOFILE},
    {"memlock", "Max locked memory", RLIMIT_MEMLOCK},
    {"as", "Max address space", RLIMIT_AS},
    {"locks", "Max file locks", RLIMIT_LOCKS},
    {"sigpending", "Max pending signals", RLIMIT_SIGPENDING},
    {"msgqueue", "Max msgqueue size", RLIMIT_MSGQUEUE},
    {"nice", "Max nice priority", RLIMIT_NICE},
    {"rtprio", "Max realtime priority", RLIMIT_RTPRIO},
    {"rttime", "Max realtime timeout", RLIMIT_RTTIME},
};

std::string rlimitKeyOf(const std::string& label) {
    for (size_t i = 0; i < sizeof(kRlimitItems) / sizeof(kRlimitItems[0]); ++i)
        if (label == kRlimitItems[i].label) return kRlimitItems[i].key;
    return std::string();
}

bool readLimitsRows(long long pid, json& rows) {
    std::string text = readFile("/proc/" + std::to_string(pid) + "/limits", 65536);
    if (text.empty()) return false;
    rows = json::array();
    std::vector<std::string> lines = splitLines(text);
    for (size_t i = 1; i < lines.size(); ++i) {
        const std::string& ln = lines[i];
        if (ln.size() < 30) continue;
        // 内核格式：name(25) + 空格 + soft(20) + 空格 + hard(20) + 空格 + units
        json r;
        r["item"] = trim(ln.substr(0, 25));
        r["soft"] = ln.size() > 26 ? trim(ln.substr(26, 20)) : std::string();
        r["hard"] = ln.size() > 47 ? trim(ln.substr(47, 20)) : std::string();
        r["unit"] = ln.size() > 68 ? trim(ln.substr(68)) : std::string();
        if (r["item"].get<std::string>().empty()) continue;
        r["key"] = rlimitKeyOf(r["item"].get<std::string>());
        rows.push_back(r);
    }
    return true;
}

json opLimits(const json& p) {
    long long pid = 0;
    if (!getInt(p, "pid", pid)) {
        pid = (long long)getpid();
    } else if (pid < 1 || pid > kMaxPid) {
        return fail("limits", "pid 不合法");
    }
    if (!isDir("/proc/" + std::to_string(pid)))
        return fail("limits", "进程 " + std::to_string(pid) + " 不存在");
    json rows;
    if (!readLimitsRows(pid, rows))
        return fail("limits", "读取 /proc/" + std::to_string(pid) + "/limits 失败（权限不足）");
    json d;
    d["pid"] = pid;
    d["comm"] = commOf(pid);
    d["rows"] = rows;
    return okData("limits", d);
}

// "unlimited" / "-1" / 数字
bool parseRlimitValue(const json& v, unsigned long long& out) {
    if (v.is_number_integer()) {
        long long n = v.get<long long>();
        if (n < -1) return false;
        out = (n < 0) ? (unsigned long long)RLIM_INFINITY : (unsigned long long)n;
        return true;
    }
    if (v.is_string()) {
        std::string s = trim(v.get<std::string>());
        if (s.empty()) return false;
        if (s == "unlimited" || s == "infinity" || s == "-1") {
            out = (unsigned long long)RLIM_INFINITY;
            return true;
        }
        char* e = NULL;
        unsigned long long n = strtoull(s.c_str(), &e, 10);
        if (e == NULL || *e != '\0') return false;
        out = n;
        return true;
    }
    return false;
}

json opRlimitSet(const json& p) {
    json out;
    if (!rootOnly("rlimit_set", out)) return out;
    long long pid = 0;
    if (!getInt(p, "pid", pid) || pid < 1 || pid > kMaxPid)
        return fail("rlimit_set", "请填写要修改的 pid");
    if (!isDir("/proc/" + std::to_string(pid)))
        return fail("rlimit_set", "进程 " + std::to_string(pid) + " 不存在");
    std::string key = getStr(p, "key", 24);
    const RlimitItem* item = NULL;
    for (size_t i = 0; i < sizeof(kRlimitItems) / sizeof(kRlimitItems[0]); ++i)
        if (key == kRlimitItems[i].key) item = &kRlimitItems[i];
    if (!item) return fail("rlimit_set", "不支持的限制项");

    bool hasSoft = p.contains("soft") && !p["soft"].is_null();
    bool hasHard = p.contains("hard") && !p["hard"].is_null();
    if (!hasSoft && !hasHard) return fail("rlimit_set", "软限制和硬限制至少要填一个");

    // 当前值作为未提供一方的基准
    struct rlimit cur;
    if (prlimit((pid_t)pid, (__rlimit_resource)item->res, NULL, &cur) != 0)
        return fail("rlimit_set", std::string("读取当前限制失败：") + strerror(errno));

    struct rlimit nr = cur;
    unsigned long long v = 0;
    if (hasSoft) {
        if (!parseRlimitValue(p["soft"], v))
            return fail("rlimit_set", "软限制只能是数字或 unlimited");
        nr.rlim_cur = (rlim_t)v;
    }
    if (hasHard) {
        if (!parseRlimitValue(p["hard"], v))
            return fail("rlimit_set", "硬限制只能是数字或 unlimited");
        nr.rlim_max = (rlim_t)v;
    }
    if (nr.rlim_max != RLIM_INFINITY && nr.rlim_cur != RLIM_INFINITY &&
        nr.rlim_cur > nr.rlim_max)
        return fail("rlimit_set", "软限制不能大于硬限制");

    // 统一用 glibc 的 prlimit：32 位平台上它会替我们处理 rlimit / rlimit64 的宽度差异
    if (prlimit((pid_t)pid, (__rlimit_resource)item->res, &nr, NULL) != 0) {
        int e = errno;
        std::string msg;
        if (e == EPERM) msg = "权限不足：提高硬限制需要 CAP_SYS_RESOURCE，或目标进程不允许修改";
        else if (e == ESRCH) msg = "进程不存在或已退出";
        else if (e == EINVAL) msg = "限制值不被内核接受";
        else msg = strerror(e);
        return fail("rlimit_set", "修改失败：" + msg);
    }

    json d;
    d["pid"] = pid;
    d["key"] = key;
    json rows = json::array();
    if (readLimitsRows(pid, rows)) {
        for (size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].value("key", std::string()) == key) {
                d["soft"] = rows[i]["soft"];
                d["hard"] = rows[i]["hard"];
                break;
            }
        }
    }
    return okData("rlimit_set", d);
}

// ------------------------------------------------------------------ coredump

json opCoredump(const json&) {
    json d;
    d["pattern"] = trim(readFile("/proc/sys/kernel/core_pattern", 512));
    d["uses_pid"] = trim(readFile("/proc/sys/kernel/core_uses_pid", 16));
    d["suid_dumpable"] = trim(readFile("/proc/sys/fs/suid_dumpable", 16));
    d["systemd"] = isDir("/var/lib/systemd/coredump");

    json files = json::array();
    const char* dirs[] = {"/var/lib/systemd/coredump", "/var/crash", "/var/spool/abrt"};
    int total = 0;
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]) && total < 30; ++i) {
        std::vector<std::string> names = listDir(dirs[i]);
        for (size_t k = 0; k < names.size() && total < 30; ++k) {
            std::string path = std::string(dirs[i]) + "/" + names[k];
            struct stat st;
            if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
            json f;
            f["dir"] = dirs[i];
            f["name"] = names[k];
            f["size"] = (long long)st.st_size;
            f["mtime_ms"] = (long long)st.st_mtime * 1000;
            files.push_back(f);
            ++total;
        }
    }
    d["files"] = files;
    return okData("coredump", d);
}

json opCoreSet(const json& p) {
    json out;
    if (!rootOnly("core_set", out)) return out;
    std::string pattern = getStr(p, "pattern", 128);
    if (pattern.empty()) return fail("core_set", "请填写 core_pattern");
    for (size_t i = 0; i < pattern.size(); ++i) {
        unsigned char c = (unsigned char)pattern[i];
        if (c < 0x20 || c == 0x7f) return fail("core_set", "core_pattern 不能包含控制字符或换行");
    }
    // 经由 root 辅助进程写入时，管道模式等于「崩溃时以 root 执行任意程序」。
    // 只允许设备上已有的、root 拥有且他人不可写的程序（如 systemd-coredump）。
    if (rtsysop::inRootHelper() && pattern[0] == '|') {
        std::string prog = splitWs(pattern.substr(1)).empty()
                               ? std::string()
                               : splitWs(pattern.substr(1))[0];
        struct stat st;
        if (prog.empty() || prog[0] != '/' || stat(prog.c_str(), &st) != 0 ||
            !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) != 0)
            return fail("core_set", "管道程序必须是 root 拥有、组/其他不可写的可执行文件");
    }
    long long usesPid = -1;
    if (p.contains("uses_pid") && !p["uses_pid"].is_null()) {
        if (!getInt(p, "uses_pid", usesPid) || (usesPid != 0 && usesPid != 1))
            return fail("core_set", "uses_pid 只能是 0 或 1");
    }
    std::string err;
    if (!writeText("/proc/sys/kernel/core_pattern", pattern + "\n", err))
        return fail("core_set", "写入 core_pattern 失败：" + err);
    if (usesPid >= 0 &&
        !writeText("/proc/sys/kernel/core_uses_pid", std::to_string(usesPid) + "\n", err))
        return fail("core_set", "写入 core_uses_pid 失败：" + err);

    json d;
    d["pattern"] = trim(readFile("/proc/sys/kernel/core_pattern", 512));
    d["uses_pid"] = trim(readFile("/proc/sys/kernel/core_uses_pid", 16));
    return okData("core_set", d);
}

// ------------------------------------------------------------------ strace

json opStrace(const json& p) {
    long long pid = 0;
    if (!getInt(p, "pid", pid) || pid <= 0) return fail("strace", "请填写要跟踪的 pid");
    if (pid < 1 || pid > kMaxPid) return fail("strace", "pid 不合法");
    long long seconds = 5;
    if (getInt(p, "seconds", seconds) && (seconds < 1 || seconds > 20))
        return fail("strace", "持续秒数需要在 1–20 之间");
    if (seconds <= 0) seconds = 5;
    long long lines = 200;
    if (getInt(p, "lines", lines) && (lines < 20 || lines > 800))
        return fail("strace", "输出行数需要在 20–800 之间");
    if (lines <= 0) lines = 200;
    std::string filter = getStr(p, "filter", 120);
    if (!validTraceFilter(filter)) return fail("strace", "syscall 过滤表达式含非法字符");
    if (!toolExists("strace")) return fail("strace", toolError("strace"));
    if (!isDir("/proc/" + std::to_string(pid))) return fail("strace", "进程不存在或已退出");

    std::vector<std::string> argv;
    argv.push_back("strace");
    argv.push_back("-f");
    argv.push_back("-q");
    argv.push_back("-tt");
    argv.push_back("-T");
    argv.push_back("-s");
    argv.push_back("256");
    if (!filter.empty()) {
        argv.push_back("-e");
        argv.push_back("trace=" + filter);
    }
    argv.push_back("-p");
    argv.push_back(std::to_string(pid));

    CmdOut r = runCmd(argv, (int)seconds * 1000, 131072);
    // 到时间强杀属于正常结束，err 里的 timeout 不该盖掉已经抓到的 syscall
    if (!r.error.empty() && !r.timed_out) return fail("strace", r.error);
    std::string trace = r.err.empty() ? r.out : r.err;
    if (trace.empty()) {
        if (r.exit_code != 0)
            return fail("strace", "strace 退出码 " + std::to_string(r.exit_code) + "，没有输出");
        return fail("strace", "在 " + std::to_string(seconds) + " 秒内没有捕获到系统调用");
    }
    if (trace.find("Operation not permitted") != std::string::npos ||
        trace.find("ptrace") != std::string::npos) {
        return fail("strace", "没有 ptrace 权限：需要 root，或放宽 kernel.yama.ptrace_scope");
    }

    std::vector<std::string> all = splitLines(trace);
    size_t keep = (size_t)lines;
    size_t from = all.size() > keep ? all.size() - keep : 0;
    json arr = json::array();
    size_t bytes = 0;
    for (size_t i = from; i < all.size(); ++i) {
        std::string s = all[i];
        if (s.size() > 480) s = s.substr(0, 477) + "…";
        bytes += s.size() + 2;
        if (bytes > kTextCap) break;
        arr.push_back(s);
    }
    json d;
    d["pid"] = pid;
    d["comm"] = commOf(pid);
    d["seconds"] = seconds;
    d["filter"] = filter;
    d["timed_out"] = r.timed_out;
    d["truncated"] = r.truncated || arr.size() < all.size() - from;
    d["total_lines"] = (long long)all.size();
    d["lines"] = arr;
    return okData("strace", d);
}

// ------------------------------------------------------------------ firewall

// 防火墙：读取时把 nftables / iptables 的规则拆成结构化条目，写操作只接受这里列出的
// 链 id 和受限字符集的规则表达式，argv 由本文件拼装，不经过 shell。
// ufw / firewalld 只做只读展示：它们的规则模型与 nft/iptables 不同，强行映射容易误删。

struct FwChain {
    std::string id;
    std::string table;
    std::string chain;
    std::string hint;
};
struct FwRule {
    std::string id;
    std::string chain;
    std::string spec;
};

std::string fwJoin(const std::vector<std::string>& parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += '|';
        out += parts[i];
    }
    return out;
}

std::vector<std::string> fwSplit(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find('|', i);
        if (j == std::string::npos) j = s.size();
        out.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}

std::vector<std::string> splitWs(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream is(s);
    std::string w;
    while (is >> w) out.push_back(w);
    return out;
}

bool validFwTokens(const std::string& spec, std::vector<std::string>& toks) {
    if (spec.empty() || spec.size() > 240) return false;
    if (spec.find('"') != std::string::npos || spec.find('\'') != std::string::npos) return false;
    toks = splitWs(spec);
    if (toks.empty() || toks.size() > 24) return false;
    for (size_t i = 0; i < toks.size(); ++i) {
        for (size_t k = 0; k < toks[i].size(); ++k) {
            char c = toks[i][k];
            if (isalnum((unsigned char)c)) continue;
            if (strchr("_.:/%!<>=+,-@", c) != NULL) continue;
            return false;
        }
    }
    return true;
}

bool collectIptables(std::vector<FwChain>& chains, std::vector<FwRule>& rules,
                     json& sections, std::string& err) {
    const char* tables[] = {"filter", "nat"};
    std::string text;
    for (size_t t = 0; t < sizeof(tables) / sizeof(tables[0]); ++t) {
        CmdOut r = runCmd(std::vector<std::string>{"iptables", "-t", tables[t], "-S"}, 4000, 32768);
        if (!r.ran || r.exit_code != 0) {
            if (err.empty()) err = trim(r.err.empty() ? r.out : r.err);
            continue;
        }
        text += "# " + std::string(tables[t]) + "\n" + r.out;
        std::vector<std::string> lines = splitLines(r.out);
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string ln = trim(lines[i]);
            if (ln.compare(0, 3, "-P ") == 0) {
                std::vector<std::string> w = splitWs(ln);
                if (w.size() < 3) continue;
                FwChain c;
                c.id = fwJoin(std::vector<std::string>{"ipt", tables[t], w[1]});
                c.table = tables[t];
                c.chain = w[1];
                c.hint = "policy " + w[2];
                chains.push_back(c);
            } else if (ln.compare(0, 3, "-N ") == 0) {
                std::string name = trim(ln.substr(3));
                if (name.empty()) continue;
                FwChain c;
                c.id = fwJoin(std::vector<std::string>{"ipt", tables[t], name});
                c.table = tables[t];
                c.chain = name;
                c.hint = "自定义链";
                chains.push_back(c);
            } else if (ln.compare(0, 3, "-A ") == 0) {
                std::vector<std::string> w = splitWs(ln.substr(3));
                if (w.size() < 2) continue;
                std::string spec = trim(ln.substr(3 + w[0].size()));
                FwRule rule;
                rule.id = fwJoin(std::vector<std::string>{"ipt", tables[t], w[0], spec});
                rule.chain = w[0];
                rule.spec = spec;
                rules.push_back(rule);
            }
        }
    }
    if (!text.empty()) {
        json s;
        s["title"] = "iptables -S";
        s["text"] = clip(text, 12000);
        sections.push_back(s);
    }
    return !text.empty();
}

bool collectNft(std::vector<FwChain>& chains, std::vector<FwRule>& rules,
                json& sections, std::string& err) {
    CmdOut r = runCmd(std::vector<std::string>{"nft", "-a", "list", "ruleset"}, 5000, 65536);
    if (!r.ran || r.exit_code != 0) {
        err = trim(r.err.empty() ? r.out : r.err);
        return false;
    }
    std::string family, table, chain;
    int depth = 0;   // table=1, chain=2，set/map 等嵌套块再加深
    std::vector<std::string> lines = splitLines(r.out);
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string ln = trim(lines[i]);
        if (ln.empty()) continue;
        if (ln.compare(0, 6, "table ") == 0) {
            std::vector<std::string> w = splitWs(ln);
            if (w.size() >= 3) {
                family = w[1];
                table = w[2];
                if (!table.empty() && table[table.size() - 1] == '{')
                    table.resize(table.size() - 1);
                chain.clear();
            }
        } else if (ln.compare(0, 6, "chain ") == 0 && !table.empty()) {
            std::string name = trim(ln.substr(6));
            if (!name.empty() && name[name.size() - 1] == '{')
                name = trim(name.substr(0, name.size() - 1));
            if (!name.empty()) {
                chain = name;
                FwChain c;
                c.id = fwJoin(std::vector<std::string>{"nft", family, table, chain});
                c.table = table;
                c.chain = chain;
                c.hint = family;
                chains.push_back(c);
            }
        } else if (!chain.empty()) {
            size_t h = ln.find("# handle ");
            if (h != std::string::npos) {
                std::string spec = trim(ln.substr(0, h));
                std::string handle = trim(ln.substr(h + 9));
                if (!spec.empty() && !handle.empty() &&
                    handle.find_first_not_of("0123456789") == std::string::npos) {
                    FwRule rule;
                    rule.id = fwJoin(std::vector<std::string>{"nft", family, table, chain, handle});
                    rule.chain = chain;
                    rule.spec = spec;
                    rules.push_back(rule);
                }
            }
        }
        for (size_t k = 0; k < ln.size(); ++k) {
            if (ln[k] == '{') ++depth;
            else if (ln[k] == '}') --depth;
        }
        if (depth < 2) chain.clear();
        if (depth < 1) {
            family.clear();
            table.clear();
            depth = 0;
        }
    }
    json s;
    s["title"] = "nft -a list ruleset";
    s["text"] = clip(r.out, 12000);
    sections.push_back(s);
    return true;
}

// backend 为空表示没有可用后端；err 里是失败原因
std::string collectFirewall(std::vector<FwChain>& chains, std::vector<FwRule>& rules,
                            json& sections, std::string& err) {
    if (toolExists("nft") && collectNft(chains, rules, sections, err)) return "nftables";
    chains.clear();
    rules.clear();
    sections = json::array();
    if (toolExists("iptables") && collectIptables(chains, rules, sections, err)) return "iptables";
    chains.clear();
    rules.clear();
    sections = json::array();
    return std::string();
}

json opFirewall(const json&) {
    json sections = json::array();
    std::string err;
    std::vector<FwChain> chains;
    std::vector<FwRule> rules;
    std::string backend = collectFirewall(chains, rules, sections, err);

    if (backend.empty()) {
        const char* probes[] = {"ufw", "firewall-cmd"};
        for (size_t i = 0; i < 2 && backend.empty(); ++i) {
            if (!toolExists(probes[i])) continue;
            std::vector<std::string> argv;
            argv.push_back(probes[i]);
            if (i == 0) {
                argv.push_back("status");
                argv.push_back("verbose");
            } else {
                argv.push_back("--list-all");
            }
            CmdOut r = runCmd(argv, 4000, 32768);
            if (!r.ran || r.exit_code != 0) continue;
            backend = (i == 0) ? "ufw" : "firewalld";
            json s;
            s["title"] = (i == 0) ? "ufw status verbose" : "firewall-cmd --list-all";
            s["text"] = clip(r.out.empty() ? r.err : r.out, 12000);
            sections.push_back(s);
        }
    }
    if (backend.empty())
        return fail("firewall", "没有可用的防火墙工具，或读取规则需要 root（nft/iptables/ufw/firewalld 均失败）");

    json chainArr = json::array();
    for (size_t i = 0; i < chains.size(); ++i) {
        json c;
        c["id"] = chains[i].id;
        c["table"] = chains[i].table;
        c["chain"] = chains[i].chain;
        c["hint"] = chains[i].hint;
        chainArr.push_back(c);
    }
    json ruleArr = json::array();
    for (size_t i = 0; i < rules.size(); ++i) {
        json r;
        r["id"] = rules[i].id;
        r["chain"] = rules[i].chain;
        r["spec"] = rules[i].spec;
        ruleArr.push_back(r);
    }

    json d;
    d["backend"] = backend;
    d["root"] = geteuid() == 0;
    d["editable"] = (backend == "nftables" || backend == "iptables");
    d["chains"] = chainArr;
    d["rules"] = ruleArr;
    d["sections"] = sections;
    return okData("firewall", d);
}

// 写操作：链必须来自刚刚读到的列表，表达式只允许字母数字和少量符号
json opFwAdd(const json& p) {
    json out;
    if (!rootOnly("fw_add", out)) return out;
    std::string chainId = getStr(p, "chain", 96);
    std::string spec = getStr(p, "spec", 260);
    std::vector<std::string> toks;
    if (!validFwTokens(spec, toks)) return fail("fw_add", "规则表达式为空、过长或含非法字符");
    std::vector<std::string> parts = fwSplit(chainId);
    if (parts.size() != 3 && parts.size() != 4) return fail("fw_add", "链标识不合法");

    std::vector<FwChain> chains;
    std::vector<FwRule> rules;
    json sections = json::array();
    std::string err;
    std::string backend = collectFirewall(chains, rules, sections, err);
    if (backend.empty()) return fail("fw_add", "读取现有规则失败，未做修改");

    bool okChain = false;
    for (size_t i = 0; i < chains.size(); ++i)
        if (chains[i].id == chainId) okChain = true;
    if (!okChain) return fail("fw_add", "链不存在或已变化，请刷新后重试");

    std::vector<std::string> argv;
    if (parts[0] == "nft" && parts.size() == 4) {
        argv.push_back("nft");
        argv.push_back("add");
        argv.push_back("rule");
        argv.push_back(parts[1]);
        argv.push_back(parts[2]);
        argv.push_back(parts[3]);
    } else if (parts[0] == "ipt" && parts.size() == 3) {
        argv.push_back("iptables");
        argv.push_back("-t");
        argv.push_back(parts[1]);
        argv.push_back("-A");
        argv.push_back(parts[2]);
    } else {
        return fail("fw_add", "链标识不合法");
    }
    for (size_t i = 0; i < toks.size(); ++i) argv.push_back(toks[i]);

    CmdOut r = runCmd(argv, 6000, 16384);
    if (!r.ran) return fail("fw_add", r.error.empty() ? "命令启动失败" : r.error);
    if (r.exit_code != 0) return cmdFail("fw_add", r);
    json d;
    d["chain"] = chainId;
    d["spec"] = spec;
    return okData("fw_add", d);
}

json opFwDel(const json& p) {
    json out;
    if (!rootOnly("fw_del", out)) return out;
    std::string id = getStr(p, "id", 512);
    std::vector<std::string> parts = fwSplit(id);
    if (parts.size() < 4) return fail("fw_del", "规则标识不合法");

    std::vector<FwChain> chains;
    std::vector<FwRule> rules;
    json sections = json::array();
    std::string err;
    std::string backend = collectFirewall(chains, rules, sections, err);
    if (backend.empty()) return fail("fw_del", "读取现有规则失败，未做修改");

    bool found = false;
    std::string spec;
    for (size_t i = 0; i < rules.size(); ++i) {
        if (rules[i].id == id) {
            found = true;
            spec = rules[i].spec;
        }
    }
    if (!found) return fail("fw_del", "规则已不存在，请刷新");

    std::vector<std::string> argv;
    if (parts[0] == "nft" && parts.size() == 5) {
        if (parts[4].find_first_not_of("0123456789") != std::string::npos)
            return fail("fw_del", "规则标识不合法");
        argv.push_back("nft");
        argv.push_back("delete");
        argv.push_back("rule");
        argv.push_back(parts[1]);
        argv.push_back(parts[2]);
        argv.push_back(parts[3]);
        argv.push_back("handle");
        argv.push_back(parts[4]);
    } else if (parts[0] == "ipt" && parts.size() >= 4) {
        std::vector<std::string> toks;
        if (!validFwTokens(spec, toks)) return fail("fw_del", "该规则含引号或特殊字符，请在设备上手工删除");
        argv.push_back("iptables");
        argv.push_back("-t");
        argv.push_back(parts[1]);
        argv.push_back("-D");
        argv.push_back(parts[2]);
        for (size_t i = 0; i < toks.size(); ++i) argv.push_back(toks[i]);
    } else {
        return fail("fw_del", "规则标识不合法");
    }

    CmdOut r = runCmd(argv, 6000, 16384);
    if (!r.ran) return fail("fw_del", r.error.empty() ? "命令启动失败" : r.error);
    if (r.exit_code != 0) return cmdFail("fw_del", r);
    json d;
    d["id"] = id;
    return okData("fw_del", d);
}

// ------------------------------------------------------------------ ip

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
                        row["prefixlen"] = ai[k].value("prefixlen", 0);
                        row["scope"] = ai[k].value("scope", std::string());
                        rows.push_back(row);
                    }
                } else if (scope == "link") {
                    json row;
                    row["ifname"] = e.value("ifname", std::string());
                    row["state"] = e.value("operstate", std::string());
                    row["mtu"] = e.value("mtu", 0);
                    row["mac"] = e.value("address", std::string());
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
void readShadowLock(std::map<std::string, bool>& locked, std::map<std::string, bool>& hasPass,
                    bool& known) {
    std::string shadow = readFile("/etc/shadow", 262144);
    known = !shadow.empty();
    std::vector<std::string> lines = splitLines(shadow);
    for (size_t i = 0; i < lines.size(); ++i) {
        size_t a = lines[i].find(':');
        if (a == std::string::npos) continue;
        size_t b = lines[i].find(':', a + 1);
        if (b == std::string::npos) continue;
        std::string name = lines[i].substr(0, a);
        std::string hash = lines[i].substr(a + 1, b - a - 1);
        size_t k = 0;
        while (k < hash.size() && hash[k] == '!') ++k;
        std::string body = hash.substr(k);
        locked[name] = !hash.empty() && (hash[0] == '!' || hash[0] == '*');
        hasPass[name] = !body.empty() && body[0] != '*' && body[0] != 'x';
    }
}

json opUsers(const json&) {
    std::string passwd = readFile("/etc/passwd", 262144);
    std::map<std::string, bool> locked;
    std::map<std::string, bool> hasPass;
    bool shadowKnown = false;
    readShadowLock(locked, hasPass, shadowKnown);
    json users = json::array();
    std::vector<std::string> lines = splitLines(passwd);
    for (size_t i = 0; i < lines.size() && i < 400; ++i) {
        std::vector<std::string> f;
        std::string cur;
        std::istringstream is(lines[i]);
        while (std::getline(is, cur, ':')) f.push_back(cur);
        if (f.size() < 7) continue;
        long long uid = atoll(f[2].c_str());
        json u;
        u["name"] = f[0];
        u["uid"] = uid;
        u["gid"] = atoll(f[3].c_str());
        u["home"] = f[5];
        u["shell"] = f[6];
        u["system"] = uid < 1000 || f[6].find("nologin") != std::string::npos ||
                      f[6].find("/false") != std::string::npos;
        auto it = locked.find(f[0]);
        if (shadowKnown && it != locked.end()) u["locked"] = it->second;
        else u["locked"] = nullptr;
        auto it2 = hasPass.find(f[0]);
        if (shadowKnown && it2 != hasPass.end()) u["has_password"] = it2->second;
        else u["has_password"] = nullptr;
        users.push_back(u);
    }

    json d;
    d["users"] = users;
    d["count"] = (long long)users.size();
    if (toolExists("w")) {
        CmdOut r = runCmd(std::vector<std::string>{"w", "-h"}, 3000, 16384);
        d["sessions_text"] = clip(r.out.empty() ? r.err : r.out, 6000);
    } else {
        d["sessions_text"] = std::string();
    }
    return okData("users", d);
}

bool validUserName(const std::string& s) {
    if (s.empty() || s.size() > 32) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
    }
    return s[0] != '-' && s[0] != '.';
}

json opUserLock(const json& p) {
    json out;
    if (!rootOnly("user_lock", out)) return out;
    std::string name = getStr(p, "name", 48);
    std::string action = getStr(p, "action", 8);
    if (!validUserName(name)) return fail("user_lock", "用户名不合法");
    if (action != "lock" && action != "unlock") return fail("user_lock", "action 只能是 lock/unlock");

    std::vector<std::string> lines = splitLines(readFile("/etc/passwd", 262144));
    bool found = false;
    long long uid = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].compare(0, name.size() + 1, name + ":") != 0) continue;
        std::vector<std::string> f;
        std::string cur;
        std::istringstream is(lines[i]);
        while (std::getline(is, cur, ':')) f.push_back(cur);
        if (f.size() >= 3) {
            found = true;
            uid = atoll(f[2].c_str());
        }
        break;
    }
    if (!found) return fail("user_lock", "用户不存在");
    if (uid == 0) return fail("user_lock", "不允许锁定或解锁 root 账号");

    std::map<std::string, bool> locked;
    std::map<std::string, bool> hasPass;
    bool known = false;
    readShadowLock(locked, hasPass, known);
    if (!known) return fail("user_lock", "读取 /etc/shadow 失败（需要 root）");
    bool cur = locked[name];
    bool want = (action == "lock");
    if (!want && !hasPass[name])
        return fail("user_lock", "该账号没有可用密码（或已禁用登录），解锁会变成空密码账号");
    if (cur == want) {
        json d;
        d["name"] = name;
        d["locked"] = cur;
        d["changed"] = false;
        return okData("user_lock", d);
    }

    std::vector<std::string> argv;
    if (toolExists("passwd")) {
        argv.push_back("passwd");
        argv.push_back(want ? "-l" : "-u");
        argv.push_back(name);
    } else if (toolExists("usermod")) {
        argv.push_back("usermod");
        argv.push_back(want ? "-L" : "-U");
        argv.push_back(name);
    } else {
        return fail("user_lock", "设备上没有 passwd / usermod，无法修改账号状态");
    }
    CmdOut r = runCmd(argv, 5000, 8192);
    if (!r.ran) return fail("user_lock", r.error.empty() ? "命令启动失败" : r.error);
    if (r.exit_code != 0) {
        std::string msg = trim(r.err.empty() ? r.out : r.err);
        if (msg.empty()) msg = "exit " + std::to_string(r.exit_code);
        return fail("user_lock", std::string(want ? "锁定" : "解锁") + "失败：" + msg);
    }
    json d;
    d["name"] = name;
    d["locked"] = want;
    d["changed"] = true;
    return okData("user_lock", d);
}

// ------------------------------------------------------------------ usb

json opUsb(const json&) {
    const std::string base = "/sys/bus/usb/devices";
    json rows = json::array();
    std::vector<std::string> names = listDir(base);
    for (size_t i = 0; i < names.size(); ++i) {
        std::string dir = base + "/" + names[i];
        std::string vid = trim(readFile(dir + "/idVendor", 32));
        if (vid.empty()) continue;   // 只有接口节点没有 idVendor
        json r;
        r["node"] = names[i];
        r["vendor_id"] = vid;
        r["product_id"] = trim(readFile(dir + "/idProduct", 32));
        std::string product = trim(readFile(dir + "/product", 256));
        r["product"] = product.empty() ? trim(readFile(dir + "/manufacturer", 256)) : product;
        r["manufacturer"] = trim(readFile(dir + "/manufacturer", 256));
        r["bus"] = atoll(trim(readFile(dir + "/busnum", 16)).c_str());
        r["dev"] = atoll(trim(readFile(dir + "/devnum", 16)).c_str());
        r["speed"] = trim(readFile(dir + "/speed", 16));
        rows.push_back(r);
    }
    json d;
    d["rows"] = rows;
    d["count"] = (long long)rows.size();
    return okData("usb", d);
}

// ------------------------------------------------------------------ gpio

// ---------------------------------------------------------------- GPIO
//
// 统一走 /dev/gpiochipN 的 linehandle：sysfs export 在 STM32 这类板子上会先 claim
// pinctrl、再因 EXTI 冲突失败，把引脚漏在已申请状态，还挡住后来的字符设备申请。
// 句柄必须一直持有，关闭即释放，所以申请到的句柄按引脚号存在 map 里。
// uapi 结构自己定义：交叉工具链的 sysroot 不一定带 <linux/gpio.h>。

struct gpiohandle_request {
    unsigned int lineoffsets[64];
    unsigned int flags;
    unsigned char default_values[64];
    char consumer_label[32];
    unsigned int lines;
    int fd;
};
struct gpiohandle_data {
    unsigned char values[64];
};
struct gpioline_info {
    unsigned int line_offset;
    unsigned int flags;
    char name[32];
    char consumer[32];
};

#define RT_GPIO_GET_LINEHANDLE_IOCTL _IOWR(0xB4, 0x03, struct gpiohandle_request)
#define RT_GPIO_GET_LINEINFO_IOCTL _IOWR(0xB4, 0x02, struct gpioline_info)
#define RT_GPIOHANDLE_GET_LINE_VALUES_IOCTL _IOWR(0xB4, 0x08, struct gpiohandle_data)
#define RT_GPIOHANDLE_SET_LINE_VALUES_IOCTL _IOWR(0xB4, 0x09, struct gpiohandle_data)

#define RT_GPIOHANDLE_REQUEST_INPUT 1u
#define RT_GPIOHANDLE_REQUEST_OUTPUT 2u
#define RT_GPIOHANDLE_REQUEST_ACTIVE_LOW 4u
#define RT_GPIOHANDLE_REQUEST_OPEN_DRAIN 8u
#define RT_GPIOHANDLE_REQUEST_OPEN_SOURCE 16u

#define RT_GPIO_LINE_USED (1u << 0)
#define RT_GPIO_LINE_ACTIVE_LOW (1u << 1)
#define RT_GPIO_LINE_INPUT (1u << 2)
#define RT_GPIO_LINE_OUTPUT (1u << 3)
#define RT_GPIO_LINE_OPEN_DRAIN (1u << 6)
#define RT_GPIO_LINE_OPEN_SOURCE (1u << 7)

struct GpioHeld {
    int fd = -1;
    bool out = false;
    int value = 0;
    bool active_low = false;
    std::string drive = "push-pull";
};

struct GpioChip {
    int index = 0;
    std::string name;
    std::string label;
    long long base = 0;
    long long ngpio = 0;
};

std::mutex g_gpioMu;
std::map<long long, GpioHeld> g_gpioHeld;

std::vector<GpioChip> gpioChips() {
    std::vector<GpioChip> out;
    std::vector<std::string> names = listDir("/sys/class/gpio");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].rfind("gpiochip", 0) != 0) continue;
        std::string dir = "/sys/class/gpio/" + names[i];
        GpioChip c;
        c.index = atoi(names[i].substr(8).c_str());
        c.name = names[i];
        c.label = trim(readFile(dir + "/label", 128));
        c.base = atoll(trim(readFile(dir + "/base", 16)).c_str());
        c.ngpio = atoll(trim(readFile(dir + "/ngpio", 16)).c_str());
        if (c.ngpio > 0) out.push_back(c);
    }
    return out;
}

bool gpioChipAt(long long num, GpioChip& chip, long long& off) {
    std::vector<GpioChip> chips = gpioChips();
    for (size_t i = 0; i < chips.size(); ++i) {
        if (num >= chips[i].base && num < chips[i].base + chips[i].ngpio) {
            chip = chips[i];
            off = num - chips[i].base;
            return true;
        }
    }
    return false;
}

bool gpioChipNamed(const std::string& name, GpioChip& chip) {
    std::vector<GpioChip> chips = gpioChips();
    for (size_t i = 0; i < chips.size(); ++i) {
        if (chips[i].name == name) {
            chip = chips[i];
            return true;
        }
    }
    return false;
}

bool gpioLineInfo(const GpioChip& chip, long long off, gpioline_info& li) {
    char path[32];
    snprintf(path, sizeof path, "/dev/gpiochip%d", chip.index);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    memset(&li, 0, sizeof li);
    li.line_offset = (unsigned int)off;
    int rc = ioctl(fd, RT_GPIO_GET_LINEINFO_IOCTL, &li);
    close(fd);
    return rc >= 0;
}

std::string gpioDriveOf(unsigned flags) {
    if (flags & RT_GPIO_LINE_OPEN_DRAIN) return "open-drain";
    if (flags & RT_GPIO_LINE_OPEN_SOURCE) return "open-source";
    return "push-pull";
}

// 申请并返回持有的 fd；失败返回 -1 并写可读原因
int gpioChardevOpen(long long num, bool outMode, int initValue, bool activeLow,
                    const std::string& drive, std::string& err) {
    GpioChip chip;
    long long off = 0;
    if (!gpioChipAt(num, chip, off)) {
        err = "引脚不在任何 gpiochip 范围内";
        return -1;
    }
    char path[32];
    snprintf(path, sizeof path, "/dev/gpiochip%d", chip.index);
    int cfd = open(path, O_RDWR | O_CLOEXEC);
    if (cfd < 0) {
        err = std::string(path) + "：" + strerror(errno);
        return -1;
    }
    gpiohandle_request req;
    memset(&req, 0, sizeof req);
    req.lineoffsets[0] = (unsigned int)off;
    req.lines = 1;
    req.flags = outMode ? RT_GPIOHANDLE_REQUEST_OUTPUT : RT_GPIOHANDLE_REQUEST_INPUT;
    if (activeLow) req.flags |= RT_GPIOHANDLE_REQUEST_ACTIVE_LOW;
    if (outMode && drive == "open-drain") req.flags |= RT_GPIOHANDLE_REQUEST_OPEN_DRAIN;
    if (outMode && drive == "open-source") req.flags |= RT_GPIOHANDLE_REQUEST_OPEN_SOURCE;
    req.default_values[0] = (unsigned char)(initValue ? 1 : 0);
    snprintf(req.consumer_label, sizeof req.consumer_label, "rtunnel-agent");
    int rc = ioctl(cfd, RT_GPIO_GET_LINEHANDLE_IOCTL, &req);
    int e = errno;
    close(cfd);
    if (rc < 0) {
        if (e == EBUSY) err = "引脚被其他程序占用";
        else if (e == EINVAL) err = "引脚不能作为 GPIO 使用（可能被复用为其他功能）";
        else err = strerror(e);
        return -1;
    }
    return req.fd;
}

bool gpioChardevSet(int fd, int value, std::string& err) {
    gpiohandle_data d;
    memset(&d, 0, sizeof d);
    d.values[0] = (unsigned char)(value ? 1 : 0);
    if (ioctl(fd, RT_GPIOHANDLE_SET_LINE_VALUES_IOCTL, &d) < 0) {
        err = std::string("写电平失败：") + strerror(errno);
        return false;
    }
    return true;
}

bool gpioChardevGet(int fd, int& value, std::string& err) {
    gpiohandle_data d;
    memset(&d, 0, sizeof d);
    if (ioctl(fd, RT_GPIOHANDLE_GET_LINE_VALUES_IOCTL, &d) < 0) {
        err = std::string("读电平失败：") + strerror(errno);
        return false;
    }
    value = d.values[0] ? 1 : 0;
    return true;
}

bool gpioChardevHeld(long long num, GpioHeld* outCopy) {
    std::lock_guard<std::mutex> lk(g_gpioMu);
    auto it = g_gpioHeld.find(num);
    if (it == g_gpioHeld.end()) return false;
    if (outCopy) *outCopy = it->second;
    return true;
}

void gpioChardevRelease(long long num) {
    std::lock_guard<std::mutex> lk(g_gpioMu);
    auto it = g_gpioHeld.find(num);
    if (it == g_gpioHeld.end()) return;
    if (it->second.fd >= 0) close(it->second.fd);
    g_gpioHeld.erase(it);
}

json opGpio(const json& p) {
    std::vector<GpioChip> chips = gpioChips();
    if (chips.empty()) return fail("gpio", "没有可用的 gpiochip（需要 /dev/gpiochipN）");
    std::map<long long, GpioHeld> held;
    {
        std::lock_guard<std::mutex> lk(g_gpioMu);
        held = g_gpioHeld;
    }
    json chipArr = json::array();
    for (size_t i = 0; i < chips.size(); ++i) {
        long long n = 0;
        for (auto it = held.begin(); it != held.end(); ++it)
            if (it->first >= chips[i].base && it->first < chips[i].base + chips[i].ngpio) ++n;
        json c;
        c["name"] = chips[i].name;
        c["label"] = chips[i].label;
        c["base"] = chips[i].base;
        c["ngpio"] = chips[i].ngpio;
        c["held"] = n;
        chipArr.push_back(c);
    }

    std::string want = getStr(p, "chip", 32);
    json lines = json::array();
    if (!want.empty()) {
        GpioChip chip;
        if (!gpioChipNamed(want, chip)) return fail("gpio", "没有这个 gpiochip");
        for (long long off = 0; off < chip.ngpio; ++off) {
            long long num = chip.base + off;
            gpioline_info li;
            json l;
            l["num"] = num;
            l["offset"] = off;
            l["name"] = "";
            l["consumer"] = "";
            l["direction"] = "";
            l["active_low"] = false;
            l["drive"] = "push-pull";
            l["busy"] = false;
            if (gpioLineInfo(chip, off, li)) {
                l["name"] = trim(std::string(li.name, strnlen(li.name, sizeof li.name)));
                l["consumer"] = trim(std::string(li.consumer, strnlen(li.consumer, sizeof li.consumer)));
                if (li.flags & RT_GPIO_LINE_OUTPUT) l["direction"] = "out";
                else if (li.flags & RT_GPIO_LINE_INPUT) l["direction"] = "in";
                l["active_low"] = (li.flags & RT_GPIO_LINE_ACTIVE_LOW) != 0;
                l["drive"] = gpioDriveOf(li.flags);
                l["busy"] = (li.flags & RT_GPIO_LINE_USED) != 0;
            }
            auto hit = held.find(num);
            l["ours"] = (hit != held.end());
            if (hit != held.end()) {
                int v = hit->second.value;
                std::string ignored;
                gpioChardevGet(hit->second.fd, v, ignored);
                l["value"] = v;
                l["direction"] = hit->second.out ? "out" : "in";
                l["active_low"] = hit->second.active_low;
                l["drive"] = hit->second.drive;
                l["busy"] = true;
            } else {
                l["value"] = nullptr;
            }
            lines.push_back(l);
        }
    }
    json d;
    d["chips"] = chipArr;
    d["lines"] = lines;
    d["chip"] = want;
    return okData("gpio", d);
}

json opGpioRead(const json& p) {
    long long num = 0;
    if (!getInt(p, "num", num) || num < 0 || num > 1048575)
        return fail("gpio_read", "GPIO 编号不合法");
    GpioChip chip;
    long long off = 0;
    if (!gpioChipAt(num, chip, off)) return fail("gpio_read", "引脚不在任何 gpiochip 范围内");
    std::string err;
    GpioHeld h;
    if (gpioChardevHeld(num, &h)) {
        int v = h.value;
        if (!gpioChardevGet(h.fd, v, err)) return fail("gpio_read", err);
        json d;
        d["num"] = num;
        d["value"] = v;
        d["direction"] = h.out ? "out" : "in";
        d["ours"] = true;
        return okData("gpio_read", d);
    }
    // 没有句柄时临时按输入读一次，读完立即释放
    int fd = gpioChardevOpen(num, false, 0, false, "push-pull", err);
    if (fd < 0) return fail("gpio_read", "读取失败：" + err);
    int v = 0;
    bool ok = gpioChardevGet(fd, v, err);
    close(fd);
    if (!ok) return fail("gpio_read", err);
    json d;
    d["num"] = num;
    d["value"] = v;
    d["direction"] = "in";
    d["ours"] = false;
    return okData("gpio_read", d);
}

json opGpioApply(const json& p) {
    json out;
    if (!rootOnly("gpio_apply", out)) return out;
    long long num = 0;
    if (!getInt(p, "num", num) || num < 0 || num > 1048575)
        return fail("gpio_apply", "GPIO 编号不合法");
    GpioChip chip;
    long long off = 0;
    if (!gpioChipAt(num, chip, off)) return fail("gpio_apply", "引脚不在任何 gpiochip 范围内");
    std::string dir = getStr(p, "direction", 8);
    if (dir != "in" && dir != "out") return fail("gpio_apply", "direction 只能是 in/out");
    long long value = 0;
    if (!getInt(p, "value", value)) value = 0;
    if (value != 0 && value != 1) return fail("gpio_apply", "value 只能是 0 或 1");
    long long activeLow = 0;
    getInt(p, "active_low", activeLow);
    std::string drive = getStr(p, "drive", 16);
    if (drive.empty()) drive = "push-pull";
    if (drive != "push-pull" && drive != "open-drain" && drive != "open-source")
        return fail("gpio_apply", "drive 只能是 push-pull/open-drain/open-source");
    bool outMode = (dir == "out");

    GpioHeld h;
    bool wasHeld = gpioChardevHeld(num, &h);
    if (wasHeld && h.out == outMode && h.active_low == (activeLow != 0) &&
        (!outMode || h.drive == drive)) {
        // 只改了电平：不重新申请，直接写值
        int now = h.value;
        std::string err;
        if (outMode) {
            if (!gpioChardevSet(h.fd, (int)value, err)) return fail("gpio_apply", err);
            now = (int)value;
        } else {
            gpioChardevGet(h.fd, now, err);
        }
        {
            std::lock_guard<std::mutex> lk(g_gpioMu);
            auto it = g_gpioHeld.find(num);
            if (it != g_gpioHeld.end()) it->second.value = now;
        }
        json d;
        d["num"] = num;
        d["direction"] = dir;
        d["value"] = now;
        d["active_low"] = (activeLow != 0);
        d["drive"] = drive;
        d["ours"] = true;
        return okData("gpio_apply", d);
    }

    if (wasHeld) gpioChardevRelease(num);
    std::string err;
    int fd = gpioChardevOpen(num, outMode, (int)value, activeLow != 0, drive, err);
    if (fd < 0)
        return fail("gpio_apply", std::string("申请失败：") + err + (wasHeld ? "（引脚已释放）" : ""));
    int now = (int)value;
    if (!outMode) gpioChardevGet(fd, now, err);
    GpioHeld nh;
    nh.fd = fd;
    nh.out = outMode;
    nh.value = now;
    nh.active_low = (activeLow != 0);
    nh.drive = drive;
    {
        std::lock_guard<std::mutex> lk(g_gpioMu);
        g_gpioHeld[num] = nh;
    }
    json d;
    d["num"] = num;
    d["direction"] = dir;
    d["value"] = now;
    d["active_low"] = (activeLow != 0);
    d["drive"] = drive;
    d["ours"] = true;
    return okData("gpio_apply", d);
}

json opGpioRelease(const json& p) {
    json out;
    if (!rootOnly("gpio_release", out)) return out;
    long long num = 0;
    if (!getInt(p, "num", num) || num < 0 || num > 1048575)
        return fail("gpio_release", "GPIO 编号不合法");
    if (!gpioChardevHeld(num, NULL)) return fail("gpio_release", "该引脚没有被本 agent 申请");
    gpioChardevRelease(num);
    json d;
    d["num"] = num;
    return okData("gpio_release", d);
}


json opWpa(const json& p) {
    json ifaces = json::array();
    std::vector<std::string> names = listDir("/sys/class/net");
    for (size_t i = 0; i < names.size(); ++i) {
        if (isDir("/sys/class/net/" + names[i] + "/wireless")) ifaces.push_back(names[i]);
    }
    std::string iface = getStr(p, "iface", 32);
    if (iface.empty() && ifaces.size() > 0) iface = ifaces[0].get<std::string>();
    json d;
    d["ifaces"] = ifaces;
    d["iface"] = iface;
    d["status"] = json::object();
    d["text"] = "";
    if (iface.empty()) return okData("wpa", d);
    if (iface.size() > 15 || iface.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != std::string::npos)
        return fail("wpa", "接口名不合法");

    if (toolExists("wpa_cli")) {
        CmdOut r = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "status"}, 4000, 16384);
        if (r.ran && !trim(r.out).empty()) {
            json st = json::object();
            std::istringstream is(r.out);
            std::string line;
            while (std::getline(is, line)) {
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                st[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
            }
            d["status"] = st;
            return okData("wpa", d);
        }
        std::string msg = trim(r.err.empty() ? r.out : r.err);
        if (!msg.empty()) d["text"] = msg;
        return okData("wpa", d);
    }
    if (toolExists("iw")) {
        CmdOut r = runCmd(std::vector<std::string>{"iw", "dev", iface, "link"}, 4000, 16384);
        d["text"] = r.ran ? trim(r.out + r.err) : "iw 启动失败";
        return okData("wpa", d);
    }
    d["text"] = "找不到 wpa_cli / iw，只能列出无线接口";
    return okData("wpa", d);
}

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
    if (iface.empty()) return fail("wifi", "没有无线接口（/sys/class/net 下没有 wireless）");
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
    if (hci.empty()) return fail("ble", "没有蓝牙适配器（/sys/class/bluetooth 为空）");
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

// ------------------------------------------------------------------ rtc

json opRtc(const json&) {
    std::string base;
    std::vector<std::string> names = listDir("/sys/class/rtc");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].rfind("rtc", 0) == 0) {
            base = "/sys/class/rtc/" + names[i];
            break;
        }
    }
    if (base.empty()) return fail("rtc", "没有找到 RTC 设备");
    json d;
    d["name"] = base.substr(base.rfind('/') + 1);
    d["sysfs"] = base;
    d["date"] = trim(readFile(base + "/date", 32));
    d["time"] = trim(readFile(base + "/time", 32));
    d["since_epoch"] = trim(readFile(base + "/since_epoch", 32));
    d["wakealarm"] = trim(readFile(base + "/wakealarm", 32));
    d["now"] = (long long)time(NULL);
    return okData("rtc", d);
}

// ------------------------------------------------------------------ 诊断
//
// 诊断项是固定白名单：cmd 只用来查表，argv 全部在本文件拼装，用户参数只作为
// 目标地址 / 接口名 / 日志过滤词，不参与命令解析。输出统一截到 kDiagCap。

const size_t kDiagCap = 14000;

static std::string lowerAscii(std::string s) {
    for (size_t i = 0; i < s.size(); ++i) s[i] = (char)tolower((unsigned char)s[i]);
    return s;
}

static std::string tailOf(const std::string& text, size_t n) {
    std::vector<std::string> all = splitLines(text);
    size_t from = all.size() > n ? all.size() - n : 0;
    return joinLines(all, from);
}

// 日志过滤在本地做：dmesg/journal 的 bus 不认 -g，也不必起 shell。
static std::string grepText(const std::string& text, const std::string& pattern) {
    if (pattern.empty()) return text;
    std::string low = lowerAscii(pattern);
    std::vector<std::string> lines = splitLines(text);
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lowerAscii(lines[i]).find(low) == std::string::npos) continue;
        out += lines[i];
        out += '\n';
    }
    return out;
}

static json diagOut(const std::string& cmd, const std::string& title, const CmdOut& r,
                    const std::string& tool = std::string()) {
    // 输出达到上限时 exec 会强杀子进程（ran=false + truncated=true），
    // 这种「截断」照常把已读到的内容返回，不要当失败。
    if (!r.ran && !r.truncated) {
        std::string why = r.error.empty() ? std::string("命令启动失败") : r.error;
        return fail("diag", tool.empty() ? why : toolError(tool));
    }
    if (r.ran && r.exit_code != 0 && r.out.empty() && !trim(r.err).empty())
        return fail("diag", trim(r.err));
    json d;
    d["cmd"] = cmd;
    d["title"] = title;
    d["exit_code"] = r.exit_code;
    d["timed_out"] = r.timed_out;
    d["truncated"] = r.truncated;
    std::string text = r.out;
    if (!r.err.empty()) text += (text.empty() ? "" : "\n") + r.err;
    if (text.size() > kDiagCap) d["truncated"] = true;
    d["text"] = clip(text, kDiagCap);
    return okData("diag", d);
}

static CmdOut fileOut(const std::string& text) {
    CmdOut r;
    r.ran = true;
    r.exit_code = 0;
    r.out = text;
    return r;
}

static std::string fmtUptime(long long sec) {
    long long d = sec / 86400, h = (sec % 86400) / 3600, m = (sec % 3600) / 60;
    char buf[80];
    if (d > 0)
        snprintf(buf, sizeof buf, "%lld 天 %lld 小时 %lld 分", d, h, m);
    else if (h > 0)
        snprintf(buf, sizeof buf, "%lld 小时 %lld 分", h, m);
    else
        snprintf(buf, sizeof buf, "%lld 分", m);
    return buf;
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

static long long meminfoKb(const std::string& text, const std::string& key) {
    std::vector<std::string> lines = splitLines(text);
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].rfind(key, 0) != 0) continue;
        size_t p = lines[i].find(':');
        if (p == std::string::npos) continue;
        return atoll(lines[i].c_str() + p + 1);
    }
    return 0;
}

static json opDiagSysInfo() {
    struct utsname u;
    memset(&u, 0, sizeof u);
    uname(&u);
    char host[256] = {0};
    gethostname(host, sizeof host - 1);

    json d;
    d["cmd"] = "sysinfo";
    d["hostname"] = std::string(host);
    d["os"] = osPrettyName();
    d["kernel"] = std::string(u.release);
    d["arch"] = std::string(u.machine);
    d["now"] = (long long)time(NULL);
    // 不带 pid/uid：这条 op 会转发给 root 辅助进程执行，报出来的会是辅助进程自己

    double upsec = atof(trim(readFile("/proc/uptime", 128)).c_str());
    d["uptime_sec"] = (long long)upsec;
    d["uptime"] = fmtUptime((long long)upsec);

    std::vector<std::string> la = splitWs(trim(readFile("/proc/loadavg", 128)));
    json load = json::array();
    for (size_t i = 0; i < la.size() && i < 3; ++i) load.push_back(atof(la[i].c_str()));
    d["load"] = load;

    std::string mi = readFile("/proc/meminfo", 65536);
    json mem;
    mem["total_kb"] = meminfoKb(mi, "MemTotal");
    mem["free_kb"] = meminfoKb(mi, "MemFree");
    mem["avail_kb"] = meminfoKb(mi, "MemAvailable");
    mem["buffers_kb"] = meminfoKb(mi, "Buffers");
    mem["cached_kb"] = meminfoKb(mi, "Cached");
    mem["swap_total_kb"] = meminfoKb(mi, "SwapTotal");
    mem["swap_free_kb"] = meminfoKb(mi, "SwapFree");
    d["mem"] = mem;

    std::vector<std::string> ci = splitLines(readFile("/proc/cpuinfo", 262144));
    int cores = 0;
    std::string model;
    for (size_t i = 0; i < ci.size(); ++i) {
        if (ci[i].rfind("processor", 0) == 0) ++cores;
        if (model.empty() && (ci[i].rfind("model name", 0) == 0 || ci[i].rfind("Model", 0) == 0)) {
            size_t p = ci[i].find(':');
            if (p != std::string::npos) model = trim(ci[i].substr(p + 1));
        }
    }
    d["cpu_count"] = cores;
    d["cpu_model"] = model;

    struct statvfs sv;
    if (statvfs("/", &sv) == 0) {
        long long total = (long long)sv.f_blocks * (long long)sv.f_frsize;
        long long avail = (long long)sv.f_bavail * (long long)sv.f_frsize;
        json root;
        root["total"] = total;
        root["avail"] = avail;
        root["used"] = total - (long long)sv.f_bfree * (long long)sv.f_frsize;
        d["root_fs"] = root;
    }

    // 主板温度：thermal_zone 里取最高值，嵌入式板卡上就是 SoC 温度
    double maxTemp = 0;
    std::string maxZone;
    std::vector<std::string> zones = listDir("/sys/class/thermal");
    for (size_t i = 0; i < zones.size(); ++i) {
        if (zones[i].rfind("thermal_zone", 0) != 0) continue;
        std::string base = "/sys/class/thermal/" + zones[i];
        double t = atof(trim(readFile(base + "/temp", 32)).c_str()) / 1000.0;
        if (t > maxTemp) {
            maxTemp = t;
            maxZone = trim(readFile(base + "/type", 64));
        }
    }
    if (maxTemp > 0) {
        json th;
        th["temp_c"] = maxTemp;
        th["zone"] = maxZone;
        d["thermal"] = th;
    }
    return okData("diag", d);
}

// ------------------------------------------------------------------ 主机与时间
//
// 设备管理页要的是一份「设备是谁、现在几点、时区对不对」的快照。
// 读用 timedatectl + sysfs，写（主机名/时区/校时）需要 root。

static std::string tzFromLocaltime() {
    char buf[PATH_MAX] = {0};
    ssize_t n = readlink("/etc/localtime", buf, sizeof(buf) - 1);
    if (n > 0) {
        std::string p(buf, (size_t)n);
        size_t pos = p.find("/zoneinfo/");
        if (pos != std::string::npos) return p.substr(pos + strlen("/zoneinfo/"));
    }
    return trim(readFile("/etc/timezone", 128));
}

static bool tzValid(const std::string& tz) {
    if (tz.empty() || tz.size() > 63) return false;
    if (tz[0] == '/' || tz.find("..") != std::string::npos) return false;
    for (size_t i = 0; i < tz.size(); ++i) {
        char c = tz[i];
        if (!isalnum((unsigned char)c) && c != '/' && c != '_' && c != '-' && c != '+') return false;
    }
    return isDir("/usr/share/zoneinfo/" + tz);
}

static std::string timedateValue(const char* prop) {
    if (!toolExists("timedatectl")) return std::string();
    CmdOut r = runCmd(std::vector<std::string>{"timedatectl", "show", "-p", prop, "--value"}, 3000, 512);
    if (!r.ran || r.exit_code != 0) return std::string();
    return trim(r.out);
}

json opHost() {
    json d;
    char host[256] = {0};
    gethostname(host, sizeof host - 1);
    d["hostname"] = std::string(host);
    struct utsname u;
    memset(&u, 0, sizeof u);
    if (uname(&u) == 0) {
        d["kernel"] = std::string(u.release);
        d["arch"] = std::string(u.machine);
    }
    else {
        d["kernel"] = trim(readFile("/proc/sys/kernel/osrelease", 128));
    }
    d["os"] = osPrettyName();
    d["now"] = (long long)time(NULL);
    double upsec = atof(trim(readFile("/proc/uptime", 128)).c_str());
    d["uptime_sec"] = (long long)upsec;
    d["boot_epoch"] = (long long)time(NULL) - (long long)upsec;
    d["timezone"] = timedateValue("Timezone");
    if (d["timezone"].get<std::string>().empty()) d["timezone"] = tzFromLocaltime();
    // NTP 状态：yes/no 之外还有一种「没有 systemd 时间服务」，用 -1 表示未知
    std::string ntp = timedateValue("NTPSynchronized");
    d["ntp_synced"] = ntp == "yes" ? 1 : (ntp == "no" ? 0 : -1);
    d["ntp"] = timedateValue("NTP");
    d["timedatectl"] = toolExists("timedatectl");
    d["hwclock"] = toolExists("hwclock");
    // RTC 走 sysfs：只读，不需要 root，也不依赖 hwclock
    std::vector<std::string> rtc = listDir("/sys/class/rtc");
    for (size_t i = 0; i < rtc.size(); ++i) {
        if (rtc[i].rfind("rtc", 0) != 0) continue;
        std::string base = "/sys/class/rtc/" + rtc[i];
        json r;
        r["name"] = rtc[i];
        r["date"] = trim(readFile(base + "/date", 32));
        r["time"] = trim(readFile(base + "/time", 32));
        r["since_epoch"] = trim(readFile(base + "/since_epoch", 32));
        d["rtc"] = r;
        break;
    }
    return okData("host", d);
}

static bool validHostname(const std::string& s) {
    if (s.empty() || s.size() > 63) return false;
    if (s[0] == '-' || s[s.size() - 1] == '-') return false;
    if (s.find("..") != std::string::npos) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (!isalnum((unsigned char)c) && c != '-' && c != '.') return false;
    }
    return true;
}

json opHostSet(const json& p) {
    json out;
    if (!rootOnly("host_set", out)) return out;
    std::string name = getStr(p, "hostname", 63);
    if (!validHostname(name)) return fail("host_set", "主机名只能是字母、数字、点与连字符，长度 1–63");
    // 先落 /etc/hostname（重启后仍生效），再改运行时名字；两步分开报，避免「看起来成功了」。
    int fd = open("/etc/hostname", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return fail("host_set", std::string("/etc/hostname：") + strerror(errno));
    std::string line = name + "\n";
    ssize_t n = write(fd, line.data(), line.size());
    int e = errno;
    close(fd);
    if (n != (ssize_t)line.size()) return fail("host_set", std::string("写入 /etc/hostname 失败：") + strerror(e));
    CmdOut r = runCmd(std::vector<std::string>{"hostname", name}, 3000, 4096);
    json d;
    d["hostname"] = name;
    d["persisted"] = true;
    d["runtime_changed"] = r.ran && r.exit_code == 0;
    if (!d["runtime_changed"].get<bool>()) {
        d["warning"] = "已写入 /etc/hostname，但运行中主机名未改成功：" + trim(r.err.empty() ? r.out : r.err);
    }
    return okData("host_set", d);
}

json opTimeSet(const json& p) {
    json out;
    if (!rootOnly("time_set", out)) return out;
    bool has_tz = p.contains("timezone") && p["timezone"].is_string();
    bool has_epoch = p.contains("epoch");
    bool has_ntp = p.contains("ntp") && p["ntp"].is_boolean();
    if (!has_tz && !has_epoch && !has_ntp) return fail("time_set", "没有要修改的时间项");
    json d;
    d["changed"] = json::array();

    if (has_tz) {
        std::string tz = getStr(p, "timezone", 63);
        if (!tzValid(tz)) return fail("time_set", "时区不存在：" + tz);
        bool ok = false;
        if (toolExists("timedatectl")) {
            CmdOut r = runCmd(std::vector<std::string>{"timedatectl", "set-timezone", tz}, 8000, 8192);
            ok = r.ran && r.exit_code == 0;
        }
        if (!ok) {
            // 没有 systemd 时直接换 /etc/localtime 软链
            unlink("/etc/localtime");
            ok = symlink(("/usr/share/zoneinfo/" + tz).c_str(), "/etc/localtime") == 0;
        }
        if (!ok) return fail("time_set", "设置时区失败（需要 root 与 /usr/share/zoneinfo）");
        d["changed"].push_back("timezone");
        d["timezone"] = tz;
    }

    if (has_ntp) {
        bool on = p["ntp"].get<bool>();
        if (!toolExists("timedatectl")) return fail("time_set", "设备没有 timedatectl，无法切换 NTP");
        CmdOut r = runCmd(std::vector<std::string>{"timedatectl", "set-ntp", on ? "true" : "false"}, 10000, 8192);
        if (!r.ran || r.exit_code != 0) return cmdFail("time_set", r);
        d["changed"].push_back("ntp");
        d["ntp"] = on;
    }

    if (has_epoch) {
        long long epoch = 0;
        if (!getInt(p, "epoch", epoch)) return fail("time_set", "epoch 需要是数字");
        if (epoch < 946684800LL || epoch > 4102444800LL)
            return fail("time_set", "时间超出范围（2000-01-01 至 2100-01-01）");
        // NTP 开着时 date -s 会被立刻同步回去，所以先临时关掉再恢复。
        bool ntpOn = timedateValue("NTP") == "yes";
        if (ntpOn) runCmd(std::vector<std::string>{"timedatectl", "set-ntp", "false"}, 8000, 8192);
        CmdOut r = runCmd(std::vector<std::string>{"date", "-s", "@" + std::to_string(epoch)}, 5000, 8192);
        if (ntpOn) runCmd(std::vector<std::string>{"timedatectl", "set-ntp", "true"}, 8000, 8192);
        if (!r.ran || r.exit_code != 0) return cmdFail("time_set", r);
        d["changed"].push_back("time");
    }

    d["now"] = (long long)time(NULL);
    return okData("time_set", d);
}

// ------------------------------------------------------------------ 外设总线
//
// I2C/SPI 只做「列出与探测」，不做读写寄存器：那需要按芯片语义拼时序，
// 放在通用运维接口里容易被误用。探测结果给外设调试页定位地址是否在线。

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

json opDiag(const json& p) {
    std::string cmd = getStr(p, "cmd", 32);
    if (cmd.empty()) return fail("diag", "请选择要执行的诊断项");
    long long lines = 200;
    if (p.is_object() && p.contains("lines") && !getInt(p, "lines", lines))
        return fail("diag", "行数需要是数字");
    if (lines < 10 || lines > 2000) return fail("diag", "行数需要在 10–2000 之间");
    std::string pattern = getStr(p, "pattern", 64);
    std::string host = getStr(p, "host", 253);
    std::string ifname = getStr(p, "ifname", 64);

    if (cmd == "sysinfo") return opDiagSysInfo();

    if (cmd == "uname") {
        CmdOut r = runCmd({"uname", "-a"}, 3000, 8192);
        return diagOut(cmd, "uname -a", r);
    }
    if (cmd == "uptime") {
        CmdOut r = runCmd({"uptime"}, 3000, 8192);
        return diagOut(cmd, "uptime", r);
    }
    if (cmd == "free") {
        if (!toolExists("free")) return diagOut(cmd, "free", runCmd({"free", "-h"}, 1, 1), "free");
        CmdOut r = runCmd({"free", "-h"}, 3000, 8192);
        if (r.exit_code != 0) r = runCmd({"free"}, 3000, 8192);
        return diagOut(cmd, "free -h", r);
    }
    if (cmd == "df") {
        CmdOut r = runCmd({"df", "-h"}, 4000, 32768);
        return diagOut(cmd, "df -h", r);
    }
    if (cmd == "df_inode") {
        CmdOut r = runCmd({"df", "-i"}, 4000, 32768);
        return diagOut(cmd, "df -i", r);
    }
    if (cmd == "meminfo") return diagOut(cmd, "/proc/meminfo", fileOut(readFile("/proc/meminfo", 65536)));
    if (cmd == "cpuinfo") return diagOut(cmd, "/proc/cpuinfo", fileOut(readFile("/proc/cpuinfo", 262144)));
    if (cmd == "mounts") return diagOut(cmd, "/proc/mounts", fileOut(readFile("/proc/mounts", 131072)));
    if (cmd == "cmdline") return diagOut(cmd, "/proc/cmdline", fileOut(readFile("/proc/cmdline", 4096)));
    if (cmd == "interrupts") return diagOut(cmd, "/proc/interrupts", fileOut(readFile("/proc/interrupts", 131072)));
    if (cmd == "softirqs") return diagOut(cmd, "/proc/softirqs", fileOut(readFile("/proc/softirqs", 65536)));
    if (cmd == "modules") {
        if (!toolExists("lsmod")) return fail("diag", toolError("lsmod"));
        return diagOut(cmd, "lsmod", runCmd({"lsmod"}, 3000, 32768));
    }
    if (cmd == "dmesg") {
        if (!toolExists("dmesg")) return fail("diag", toolError("dmesg"));
        CmdOut r = runCmd({"dmesg"}, 5000, 1 << 21);
        if (!r.ran) return diagOut(cmd, "dmesg", r);
        std::string text = grepText(r.out, pattern);
        r.out = tailOf(text, (size_t)lines);
        r.truncated = r.truncated || text.size() != r.out.size();
        return diagOut(cmd, "dmesg（最后 " + std::to_string(lines) + " 行）", r);
    }
    if (cmd == "journal") {
        if (!toolExists("journalctl")) return fail("diag", toolError("journalctl"));
        std::vector<std::string> argv = {"journalctl", "--no-pager", "-n", std::to_string(lines), "-o", "short-iso"};
        CmdOut r = runCmd(argv, 6000, 1 << 20);
        if (!r.ran) return diagOut(cmd, "journalctl", r);
        if (!pattern.empty()) {
            r.out = tailOf(grepText(r.out, pattern), (size_t)lines);
        }
        return diagOut(cmd, "journalctl 最近 " + std::to_string(lines) + " 行", r);
    }
    if (cmd == "ps") {
        CmdOut r = runCmd({"ps", "-eo", "pid,ppid,user,stat,pcpu,pmem,etime,args"}, 4000, 262144);
        if (!r.ran || r.exit_code != 0) r = runCmd({"ps", "aux"}, 4000, 262144);
        return diagOut(cmd, "ps（按启动顺序）", r);
    }
    if (cmd == "top") {
        if (!toolExists("top")) return fail("diag", toolError("top"));
        CmdOut r = runCmd({"top", "-b", "-n", "1"}, 6000, 131072);
        return diagOut(cmd, "top -b -n 1", r);
    }
    if (cmd == "vmstat") {
        if (!toolExists("vmstat")) return fail("diag", toolError("vmstat"));
        CmdOut r = runCmd({"vmstat", "1", "3"}, 7000, 16384);
        return diagOut(cmd, "vmstat 1 3", r);
    }
    if (cmd == "iostat") {
        if (!toolExists("iostat")) return fail("diag", toolError("iostat"));
        CmdOut r = runCmd({"iostat", "-x", "1", "2"}, 7000, 32768);
        return diagOut(cmd, "iostat -x 1 2", r);
    }
    if (cmd == "sensors") {
        if (!toolExists("sensors")) return fail("diag", toolError("sensors"));
        return diagOut(cmd, "sensors", runCmd({"sensors"}, 4000, 16384));
    }
    if (cmd == "thermal") {
        json rows = json::array();
        std::vector<std::string> zones = listDir("/sys/class/thermal");
        for (size_t i = 0; i < zones.size(); ++i) {
            if (zones[i].rfind("thermal_zone", 0) != 0) continue;
            std::string base = "/sys/class/thermal/" + zones[i];
            json row;
            row["zone"] = zones[i];
            row["type"] = trim(readFile(base + "/type", 64));
            row["temp_c"] = atof(trim(readFile(base + "/temp", 32)).c_str()) / 1000.0;
            std::string tripp = trim(readFile(base + "/trip_point_0_temp", 32));
            if (!tripp.empty()) row["trip_c"] = atof(tripp.c_str()) / 1000.0;
            rows.push_back(row);
        }
        std::vector<std::string> cool = listDir("/sys/class/thermal");
        std::string fans;
        for (size_t i = 0; i < cool.size(); ++i) {
            if (cool[i].rfind("cooling_device", 0) != 0) continue;
            std::string base = "/sys/class/thermal/" + cool[i];
            fans += cool[i] + " type=" + trim(readFile(base + "/type", 64)) +
                    " cur=" + trim(readFile(base + "/cur_state", 32)) + "\n";
        }
        json d;
        d["cmd"] = cmd;
        d["title"] = "thermal_zone";
        d["rows"] = rows;
        d["text"] = fans.empty() ? std::string("（没有 cooling_device）") : fans;
        return okData("diag", d);
    }
    if (cmd == "lsblk") {
        if (!toolExists("lsblk")) return fail("diag", toolError("lsblk"));
        CmdOut r = runCmd({"lsblk", "-o", "NAME,SIZE,TYPE,FSTYPE,MOUNTPOINT,MODEL"}, 4000, 32768);
        if (r.exit_code != 0) r = runCmd({"lsblk"}, 4000, 32768);
        return diagOut(cmd, "lsblk", r);
    }
    if (cmd == "lspci") {
        if (!toolExists("lspci")) return fail("diag", toolError("lspci"));
        return diagOut(cmd, "lspci -nnk", runCmd({"lspci", "-nnk"}, 4000, 32768));
    }
    if (cmd == "lsusb") {
        if (!toolExists("lsusb")) return fail("diag", toolError("lsusb"));
        return diagOut(cmd, "lsusb", runCmd({"lsusb"}, 4000, 32768));
    }
    if (cmd == "sockets") {
        if (toolExists("ss")) return diagOut(cmd, "ss -tulpn", runCmd({"ss", "-tulpn"}, 4000, 262144));
        if (toolExists("netstat")) {
            // busybox 的 netstat 没有 -p；先按可移植的参数取，失败再退回带进程号的写法
            CmdOut r = runCmd({"netstat", "-tuln"}, 4000, 262144);
            if (!r.ran || r.exit_code != 0) r = runCmd({"netstat", "-tulpn"}, 4000, 262144);
            return diagOut(cmd, "netstat -tuln", r);
        }
        return fail("diag", "设备上找不到 ss / netstat");
    }
    if (cmd == "ethtool") {
        if (!validIfaceName(ifname)) return fail("diag", "请选择要查看的接口");
        if (!toolExists("ethtool")) return fail("diag", toolError("ethtool"));
        CmdOut r = runCmd({"ethtool", ifname}, 4000, 16384);
        if (!r.ran) return diagOut(cmd, "ethtool " + ifname, r);
        CmdOut s = runCmd({"ethtool", "-S", ifname}, 4000, 32768);
        std::string text = r.out;
        if (s.ran && s.exit_code == 0) text += "\n" + s.out;
        json d;
        d["cmd"] = cmd;
        d["title"] = "ethtool " + ifname;
        d["text"] = clip(text, kDiagCap);
        d["exit_code"] = r.exit_code;
        return okData("diag", d);
    }
    if (cmd == "iw") {
        if (!toolExists("iw")) return fail("diag", toolError("iw"));
        return diagOut(cmd, "iw dev", runCmd({"iw", "dev"}, 4000, 32768));
    }
    if (cmd == "dns") {
        if (host.empty()) return fail("diag", "请填写要解析的域名");
        if (!validHost(host)) return fail("diag", "域名不合法");
        std::string text;
        std::string title;
        if (toolExists("getent")) {
            CmdOut r = runCmd({"getent", "ahosts", host}, 5000, 32768);
            text = r.out + r.err;
            title = "getent ahosts " + host;
        } else if (toolExists("nslookup")) {
            CmdOut r = runCmd({"nslookup", host}, 5000, 32768);
            text = r.out + r.err;
            title = "nslookup " + host;
        } else if (toolExists("ping")) {
            CmdOut r = runCmd({"ping", "-n", "-c", "1", "-W", "2", host}, 5000, 16384);
            text = r.out + r.err;
            title = "ping -c 1 " + host;
        } else {
            return fail("diag", "设备上找不到 getent / nslookup / ping");
        }
        json d;
        d["cmd"] = cmd;
        d["title"] = title;
        d["text"] = clip(text, kDiagCap);
        d["resolv"] = clip(readFile("/etc/resolv.conf", 8192), 4000);
        return okData("diag", d);
    }
    if (cmd == "traceroute") {
        if (host.empty()) return fail("diag", "请填写目标地址");
        if (!validHost(host)) return fail("diag", "目标地址不合法");
        CmdOut r;
        std::string title;
        if (toolExists("tracepath")) {
            r = runCmd({"tracepath", "-n", "-m", "6", host}, 9000, 32768);
            title = "tracepath -n -m 6 " + host;
        } else if (toolExists("traceroute")) {
            r = runCmd({"traceroute", "-n", "-m", "6", "-w", "2", "-q", "1", host}, 9000, 32768);
            title = "traceroute -n " + host;
        } else {
            return fail("diag", "设备上找不到 tracepath / traceroute");
        }
        return diagOut(cmd, title, r);
    }
    if (cmd == "units_failed") {
        if (!toolExists("systemctl")) return fail("diag", toolError("systemctl"));
        return diagOut(cmd, "systemctl --failed", runCmd({"systemctl", "--failed", "--no-pager"}, 5000, 32768));
    }
    if (cmd == "units_running") {
        if (!toolExists("systemctl")) return fail("diag", toolError("systemctl"));
        return diagOut(cmd, "运行中的 service",
                       runCmd({"systemctl", "list-units", "--type=service", "--state=running", "--no-pager"}, 5000, 32768));
    }
    if (cmd == "timedate") {
        if (!toolExists("timedatectl")) return fail("diag", toolError("timedatectl"));
        return diagOut(cmd, "timedatectl", runCmd({"timedatectl", "status", "--no-pager"}, 4000, 16384));
    }
    if (cmd == "kernel_taint") {
        return diagOut(cmd, "/proc/sys/kernel/tainted",
                       fileOut(readFile("/proc/sys/kernel/tainted", 64)));
    }
    return fail("diag", "不支持的诊断项");
}

// ------------------------------------------------------------------ 地址与路由配置
//
// 持久化只碰两种网络栈：systemd-networkd 写
// /etc/systemd/network/10-rtunnel-<if>.network，NetworkManager 用 nmcli 改连接。
// 其它栈（ifupdown / connman / 厂家脚本）一律不改配置文件——手写 stanza 很容易和
// 已有 iface 定义冲突，改完还不知道谁生效；这些设备只提供当前状态，改地址走「添加地址」。
//
// 改地址有可能把管理通道自己切断，所以应用后默认留一个回滚窗口：窗口内没有
// 点「保留」就恢复原配置并重新应用。窗口状态留在 root 辅助进程里，主进程重连后
// 仍然有效。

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

json opRtcSync(const json& p) {
    json out;
    if (!rootOnly("rtc_sync", out)) return out;
    std::string to = getStr(p, "to", 8);
    if (to != "hw" && to != "system")
        return fail("rtc_sync", "to 只能是 hw（系统→RTC）或 system（RTC→系统）");
    if (!toolExists("hwclock")) return fail("rtc_sync", toolError("hwclock"));
    CmdOut r = runCmd(std::vector<std::string>{"hwclock", to == "hw" ? "-w" : "-s"}, 5000, 4096);
    if (!r.ran) return fail("rtc_sync", r.error.empty() ? "hwclock 启动失败" : r.error);
    if (r.exit_code != 0) return cmdFail("rtc_sync", r);

    json d;
    d["to"] = to;
    d["now"] = (long long)time(NULL);
    std::vector<std::string> names = listDir("/sys/class/rtc");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].rfind("rtc", 0) != 0) continue;
        std::string base = "/sys/class/rtc/" + names[i];
        d["name"] = names[i];
        d["date"] = trim(readFile(base + "/date", 32));
        d["time"] = trim(readFile(base + "/time", 32));
        break;
    }
    return okData("rtc_sync", d);
}

} // namespace

namespace rtsysop {

std::string defaultRootSocket() {
    const char* p = getenv("RTUNNEL_SYSOP_SOCKET");
    if (p != NULL && p[0] != 0) return std::string(p);
    return std::string("/run/rtunnel-agent/sysop.sock");
}

bool inRootHelper() { return g_rootHelper; }
const char* rootHelperId() { return kHelperId; }

// ---------------------------------------------------------------- socket 工具

static int64_t monoMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int unixConnect(const std::string& path, int timeout_ms) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof(a.sun_path)) {
        close(fd);
        return -1;
    }
    strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int rc = connect(fd, (struct sockaddr*)&a, sizeof a);
    if (rc == 0) {
        rc = 1;
    } else if (errno == EINPROGRESS) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        rc = poll(&pfd, 1, timeout_ms);
        if (rc > 0) {
            int e = 0;
            socklen_t l = sizeof e;
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) != 0 || e != 0) rc = -1;
        }
    } else {
        rc = -1;
    }
    fcntl(fd, F_SETFL, fl);
    if (rc <= 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool fdWriteAll(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

static bool fdReadLine(int fd, std::string& out, int timeout_ms) {
    out.clear();
    char buf[4096];
    while (out.size() < 65536) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, timeout_ms);
        if (rc <= 0) return false;
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) return false;
        out.append(buf, (size_t)n);
        size_t nl = out.find('\n');
        if (nl != std::string::npos) {
            out.resize(nl);
            return true;
        }
    }
    return false;
}

static json helperRequest(const std::string& path, const json& req, int timeout_ms, std::string& err) {
    int fd = unixConnect(path, 800);
    if (fd < 0) {
        err = "root 辅助服务未运行（rtunnel-agent-root）";
        return json();
    }
    if (!fdWriteAll(fd, req.dump() + "\n")) {
        close(fd);
        err = "写入 root 辅助服务失败";
        return json();
    }
    std::string line;
    if (!fdReadLine(fd, line, timeout_ms)) {
        close(fd);
        err = "root 辅助服务无响应";
        return json();
    }
    close(fd);
    json r = json::parse(line, nullptr, false);
    if (r.is_discarded()) {
        err = "root 辅助服务返回了非法 JSON";
        return json();
    }
    return r;
}

static bool rootHelperCheck(std::string& err, bool fresh) {
    static std::mutex mu;
    static int64_t ok_ms = 0;
    // 只缓存成功：辅助服务刚装好/刚重启时，下一次调用就应该能连上，
    // 不能被失败缓存挡住（否则界面要等半分钟才从「非 root」变回 root）。
    std::lock_guard<std::mutex> lk(mu);
    if (!fresh && ok_ms != 0 && monoMs() - ok_ms < 30000) return true;
    err.clear();
    json r = helperRequest(defaultRootSocket(), json{{"op", "__ping"}}, 800, err);
    if (!r.is_object() || r.value("ok", false) != true) {
        ok_ms = 0;
        return false;
    }
    std::string helper_id;
    if (r.contains("data") && r["data"].is_object())
        helper_id = r["data"].value("helper_id", std::string());
    if (helper_id != kHelperId || !r.contains("data") || !r["data"].is_object() ||
        r["data"].value("uid", -1LL) != 0) {
        // 不能让低权限进程通过 __quit 触发 root 服务加载任何可写路径。
        err = "root 辅助程序不兼容，请通过部署页以 root 重装";
        ok_ms = 0;
        return false;
    }
    ok_ms = monoMs();
    return true;
}

bool rootHelperReady(std::string& err) { return rootHelperCheck(err, false); }
bool rootHelperProbe(std::string& err) { return rootHelperCheck(err, true); }

static json callRootHelper(const std::string& op, const json& params, std::string& err) {
    if (!rootHelperReady(err)) return json();
    json req;
    req["op"] = op;
    req["params"] = params;
    int timeout_ms = 20000;
    // nmcli con up / networkctl reconfigure 可能等 DHCP 超时，给足 60 秒
    if (op == "net_static" || op == "net_dhcp" || op == "net_rollback") timeout_ms = 60000;
    else if (op == "diag") timeout_ms = 30000;
    json r = helperRequest(defaultRootSocket(), req, timeout_ms, err);
    if (!r.is_object()) return json();
    return r;
}

int runRootHelper(const std::string& socket_path) {
    if (geteuid() != 0) {
        fprintf(stderr, "[sysop-root] 必须以 root 运行（当前 uid=%d）\n", (int)geteuid());
        return 2;
    }
    g_rootHelper = true;
    size_t slash = socket_path.find_last_of('/');
    if (slash != std::string::npos && slash > 0)
        mkdir(socket_path.substr(0, slash).c_str(), 0750);

    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) {
        perror("[sysop-root] socket");
        return 1;
    }
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (socket_path.size() >= sizeof(a.sun_path)) {
        fprintf(stderr, "[sysop-root] socket 路径过长\n");
        close(s);
        return 1;
    }
    strncpy(a.sun_path, socket_path.c_str(), sizeof(a.sun_path) - 1);
    unlink(socket_path.c_str());
    if (bind(s, (struct sockaddr*)&a, sizeof a) != 0) {
        fprintf(stderr, "[sysop-root] bind %s: %s\n", socket_path.c_str(), strerror(errno));
        close(s);
        return 1;
    }
    chmod(socket_path.c_str(), 0660);
    if (listen(s, 8) != 0) {
        fprintf(stderr, "[sysop-root] listen: %s\n", strerror(errno));
        close(s);
        return 1;
    }
    fprintf(stderr, "[sysop-root] listening on %s (uid=%d)\n", socket_path.c_str(), (int)geteuid());

    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR) continue;
            break;
        }
        fcntl(c, F_SETFD, FD_CLOEXEC);
        std::string line;
        while (fdReadLine(c, line, 120000)) {
            json req = json::parse(line, nullptr, false);
            if (req.is_discarded() || !req.is_object()) {
                fdWriteAll(c, "{\"ok\":false,\"error\":\"bad request\"}\n");
                continue;
            }
            std::string op = req.value("op", std::string());
            if (op == "__ping") {
                json d;
                d["pid"] = (long long)getpid();
                d["uid"] = (long long)geteuid();
                d["helper_id"] = std::string(kHelperId);
                json r;
                r["ok"] = true;
                r["op"] = "__ping";
                r["data"] = d;
                fdWriteAll(c, r.dump() + "\n");
                continue;
            }
            json params = (req.contains("params") && req["params"].is_object()) ? req["params"] : json::object();
            fdWriteAll(c, run(op, params).dump() + "\n");
        }
        close(c);
    }
    close(s);
    unlink(socket_path.c_str());
    return 0;
}

// ---------------------------------------------------------------- 特权动作
// 服务管理、进程信号、电源、口令校验原来都在 agent 里以 rtunnel 身份直接执行，
// 在真机上必然失败：systemctl 需要 polkit 授权、journalctl 读不到 /var/log/journal、
// kill 别人的进程 EPERM、读 /etc/shadow 也 EPERM。这里把动作收进 helper：
// 参数、执行、超时、错误全部在 root 侧完成，agent 只整形参数、判 ACL、回传结果。
//
// 校验在这里再做一遍，不信任调用方：helper 的 socket 只有 rtunnel 组可连，
// 但它仍然是「root 执行」的最后一道闸。

static bool validSvcUnit(const std::string& unit) {
    if (unit.size() < 9 || unit.size() > 255) return false;
    if (unit.compare(unit.size() - 8, 8, ".service") != 0) return false;
    if (unit[0] == '-' || unit[0] == '.') return false;
    for (char c : unit) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) continue;
        if (c == '_' || c == '.' || c == '-' || c == ':' || c == '@' || c == '\\') continue;
        return false;
    }
    return true;
}

static bool validSvcVerbName(const std::string& v) {
    static const std::set<std::string> ok = {
        "start", "stop", "restart", "enable", "disable", "mask", "unmask",
    };
    return ok.count(v) > 0;
}

static std::string firstLine(const std::string& s) {
    std::string t = trim(s);
    size_t nl = t.find('\n');
    if (nl != std::string::npos) t = trim(t.substr(0, nl));
    return t;
}

json opSvcAction(const json& p) {
    std::string unit = getStr(p, "unit", 255);
    std::string verb = getStr(p, "verb", 16);
    if (!validSvcUnit(unit)) return fail("svc_action", "服务名不合法");
    if (!validSvcVerbName(verb)) return fail("svc_action", "动作不合法");

    // 与 agent 侧一致：所有动作都只排队，不等 systemd 跑完。
    // enable/disable/mask/unmask 的耗时主要在 daemon-reload，用 --no-reload
    // 先返回 ACK，reload 交给一个 detached 子进程补，避免把 helper 的单线程堵住。
    bool file_verb = verb == "enable" || verb == "disable" || verb == "mask" || verb == "unmask";
    std::vector<std::string> argv = {"systemctl", "--no-pager", "--no-ask-password", "--no-block"};
    if (file_verb) argv.push_back("--no-reload");
    argv.push_back(verb);
    argv.push_back(unit);
    CmdOut r = runCmd(argv, 15000, 16 * 1024);
    if (!r.ran) return fail("svc_action", r.error.empty() ? "systemctl 无法启动" : r.error);
    if (r.timed_out) return fail("svc_action", "systemctl 执行超时");
    if (r.exit_code != 0) {
        std::string why = firstLine(r.err);
        if (why.empty()) why = firstLine(r.out);
        return fail("svc_action", why.empty() ? ("systemctl " + verb + " 失败") : why);
    }
    if (file_verb) {
        pid_t child = fork();
        if (child == 0) {
            setsid();
            for (int fd = 3; fd < 256; ++fd) close(fd);
            execlp("systemctl", "systemctl", "daemon-reload", (char*)NULL);
            _exit(127);
        }
    }
    json d;
    d["unit"] = unit;
    d["verb"] = verb;
    return okData("svc_action", d);
}

json opSvcLogs(const json& p) {
    std::string unit = getStr(p, "unit", 255);
    if (!validSvcUnit(unit)) return fail("svc_logs", "服务名不合法");
    long long lines = 200;
    if (p.is_object() && p.contains("lines") && !getInt(p, "lines", lines))
        return fail("svc_logs", "行数需要是数字");
    if (lines < 20) lines = 20;
    if (lines > 500) lines = 500;

    CmdOut r = runCmd({"journalctl", "-u", unit, "-n", std::to_string(lines), "--no-pager",
                       "--no-hostname", "-o", "short-iso"},
                      15000, 256 * 1024);
    if (!r.ran) return fail("svc_logs", r.error.empty() ? "journalctl 无法启动" : r.error);
    if (r.timed_out) return fail("svc_logs", "读取日志超时");
    if (r.exit_code != 0) {
        std::string why = firstLine(r.err);
        if (why.empty()) why = firstLine(r.out);
        return fail("svc_logs", why.empty() ? "读取日志失败" : why);
    }
    json d;
    d["unit"] = unit;
    if (r.out.find("No journal files were found.") != std::string::npos ||
        r.out.find("-- No entries --") != std::string::npos) {
        d["text"] = "";
        d["note"] = "该设备未保留 journal 日志";
    }
    else {
        d["text"] = r.out;
    }
    return okData("svc_logs", d);
}

json opProcSignal(const json& p) {
    long long pid = 0;
    long long sig = 15;
    if (!getInt(p, "pid", pid)) return fail("proc_signal", "缺少 pid");
    if (p.is_object() && p.contains("signal") && !getInt(p, "signal", sig))
        return fail("proc_signal", "信号需要是数字");
    if (pid <= 1) return fail("proc_signal", "不能对 pid<=1 发信号");
    if (pid == (long long)getpid()) return fail("proc_signal", "不能对辅助进程自己发信号");
    // helper 是 agent 的提权通道：把 agent 杀掉会让 tunnel 断掉，等于自己断自己
    if (trim(readFile("/proc/" + std::to_string(pid) + "/comm", 64)) == "rtunnel-agent")
        return fail("proc_signal", "不能对 rtunnel-agent 自己发信号");
    if (sig < 1 || sig > 64) return fail("proc_signal", "信号值不合法");
    if (kill((pid_t)pid, (int)sig) != 0) return fail("proc_signal", strerror(errno));
    json d;
    d["pid"] = pid;
    d["signal"] = sig;
    return okData("proc_signal", d);
}

// 延迟执行 reboot/poweroff：先 fork 一个子进程等 delay_ms 再动作，helper 立刻回 ACK，
// 调用方不会看到「请求超时」而误以为失败。action 是枚举，固定字符串不含用户输入。
json opPower(const json& p) {
    std::string action = getStr(p, "action", 16);
    long long delay = 1000;
    if (action != "reboot" && action != "poweroff")
        return fail("power", "action 只能是 reboot 或 poweroff");
    if (p.is_object() && p.contains("delay_ms") && !getInt(p, "delay_ms", delay))
        return fail("power", "delay_ms 需要是数字");
    if (delay < 0) delay = 0;
    if (delay > 600000) delay = 600000;

    pid_t child = fork();
    if (child < 0) return fail("power", std::string("fork 失败：") + strerror(errno));
    if (child == 0) {
        setsid();
        for (int fd = 3; fd < 256; ++fd) close(fd);
        long long left = delay;
        while (left > 0) {
            long long step = left > 1000 ? 1000 : left;
            usleep((useconds_t)(step * 1000));
            left -= step;
        }
        const char* cmd = action == "poweroff" ? "systemctl --no-block poweroff"
                                               : "systemctl --no-block reboot";
        if (system(cmd) != 0) {
            sync();
            reboot(action == "poweroff" ? RB_POWER_OFF : RB_AUTOBOOT);
        }
        _exit(0);
    }
    json d;
    d["action"] = action;
    d["delay_ms"] = delay;
    return okData("power", d);
}

// 校验 root 口令：helper 是 root，直接读 /etc/shadow 用 crypt 比对，
// 不依赖设备上有 sudo（很多裁剪镜像没有）。密码只在内存里，不写日志、不回显。
json opCheckPassword(const json& p) {
    std::string pw;
    if (p.is_object() && p.contains("password") && p["password"].is_string())
        pw = p["password"].get<std::string>();
    if (pw.empty()) return fail("check_password", "需要 root 口令");
    if (pw.size() > 256) return fail("check_password", "口令过长");

    struct spwd spbuf;
    struct spwd* sp = nullptr;
    char buf[4096];
    if (getspnam_r("root", &spbuf, buf, sizeof buf, &sp) != 0 || !sp)
        return fail("check_password", "无法读取 root 账户");
    std::string hash = sp->sp_pwdp ? sp->sp_pwdp : "";
    if (hash.empty()) return fail("check_password", "设备未设置 root 密码，无法远程重启/关机");
    if (hash[0] == '!' || hash[0] == '*') return fail("check_password", "root 账户已锁定");

    struct crypt_data data;
    memset(&data, 0, sizeof data);
    char* enc = crypt_r(pw.c_str(), hash.c_str(), &data);
    if (!enc) return fail("check_password", "密码校验失败");
    if (hash != std::string(enc)) return fail("check_password", "root 密码错误");
    return okData("check_password", json::object());
}

static bool isRootWriteOp(const std::string& op) {
    static const std::set<std::string> s = {
        "net_link", "net_rename", "net_addr_add", "net_addr_del",
        "net_static", "net_dhcp", "net_confirm", "net_rollback", "route_add", "route_del",
        "gpio_apply", "gpio_release", "rtc_sync",
        "rlimit_set", "core_set", "user_lock", "fw_add", "fw_del",
        "host_set", "time_set", "wifi_set", "modem_set", "ble_set",
        // 服务启停 / 进程信号 / 电源：原先在 agent 里以 rtunnel 身份直跑，必失败
        "svc_action", "proc_signal", "power",
    };
    return s.count(op) > 0;
}

// 以非 root 运行时值得转给辅助进程的只读 op：要么内核接口需要特权，
// 要么读到的内容（/etc/shadow、别人的 /proc）按 uid 会被裁掉。
static bool isRootReadOp(const std::string& op) {
    static const std::set<std::string> s = {
        "firewall", "fw", "gpio", "gpio_read", "users", "limits", "coredump", "rtc", "wpa", "diag",
        "i2c", "wifi", "modem", "ble",
        // 服务日志读 /var/log/journal、strace 需要 ptrace 他人进程、
        // check_password 读 /etc/shadow —— 按 uid 都会被裁掉
        "svc_logs", "strace", "check_password",
    };
    return s.count(op) > 0;
}

// helper 不可用时不能「本地降级」的 op：降级后会得到看起来像业务结果的东西
// （journal 空文本、密码校验失败），比直接报错更难排查。
static bool needsHelperStrictly(const std::string& op) {
    return isRootWriteOp(op) || op == "firewall" || op == "fw" || op == "gpio" ||
           op == "gpio_read" || op == "svc_logs" || op == "check_password";
}

json run(const std::string& op, const json& params) {
    if (geteuid() != 0 && !g_rootHelper && (isRootWriteOp(op) || isRootReadOp(op))) {
        std::string err;
        json r = callRootHelper(op, params, err);
        if (!r.is_null()) return r;
        // 写操作与只有 root 才读得到的接口直接返回原因；其余只读 op 本地降级
        if (needsHelperStrictly(op)) return fail(op, "需要 root 权限：" + err);
    }
    try {
        if (op == "svc_action") return opSvcAction(params);
        if (op == "svc_logs") return opSvcLogs(params);
        if (op == "proc_signal") return opProcSignal(params);
        if (op == "power") return opPower(params);
        if (op == "check_password") return opCheckPassword(params);
        if (op == "info") return opInfo();
        if (op == "host") return opHost();
        if (op == "host_set") return opHostSet(params);
        if (op == "time_set") return opTimeSet(params);
        if (op == "i2c") return opI2c(params);
        if (op == "spi") return opSpi();
        if (op == "limits") return opLimits(params);
        if (op == "coredump") return opCoredump(params);
        if (op == "strace") return opStrace(params);
        if (op == "firewall" || op == "fw") return opFirewall(params);
        if (op == "ip") return opIp(params);
        if (op == "ping") return opPing(params);
        if (op == "users") return opUsers(params);
        if (op == "usb") return opUsb(params);
        if (op == "gpio") return opGpio(params);
        if (op == "wpa") return opWpa(params);
        if (op == "wifi") return opWifi(params);
        if (op == "wifi_set") return opWifiSet(params);
        if (op == "modem") return opModem(params);
        if (op == "modem_set") return opModemSet(params);
        if (op == "ble") return opBle(params);
        if (op == "ble_set") return opBleSet(params);
        if (op == "rtc") return opRtc(params);
        if (op == "net_link") return opNetLink(params);
        if (op == "net_rename") return opNetRename(params);
        if (op == "net_addr_add") return opNetAddr(params, true);
        if (op == "net_addr_del") return opNetAddr(params, false);
        if (op == "diag") return opDiag(params);
        if (op == "net_config") return opNetConfig(params);
        if (op == "net_static") return opNetStatic(params);
        if (op == "net_dhcp") return opNetDhcp(params);
        if (op == "net_confirm") return opNetConfirm(params);
        if (op == "net_rollback") return opNetRollback(params);
        if (op == "route_add") return opRouteAdd(params);
        if (op == "route_del") return opRouteDel(params);
        if (op == "gpio_read") return opGpioRead(params);
        if (op == "gpio_apply") return opGpioApply(params);
        if (op == "gpio_release") return opGpioRelease(params);
        if (op == "rtc_sync") return opRtcSync(params);
        if (op == "rlimit_set") return opRlimitSet(params);
        if (op == "core_set") return opCoreSet(params);
        if (op == "user_lock") return opUserLock(params);
        if (op == "fw_add") return opFwAdd(params);
        if (op == "fw_del") return opFwDel(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    } catch (const std::exception& e) {
        return fail(op, std::string("执行失败：") + e.what());
    } catch (...) {
        return fail(op, "执行失败");
    }
}

} // namespace rtsysop
