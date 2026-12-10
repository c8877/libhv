#include "sysop_common.hpp"

namespace {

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

json runGroupHost(const std::string& op, const json& params) {
    return runGuarded(op, params, [&]() -> json {
        if (op == "info") return opInfo();
        if (op == "host") return opHost();
        if (op == "host_set") return opHostSet(params);
        if (op == "time_set") return opTimeSet(params);
        if (op == "limits") return opLimits(params);
        if (op == "rlimit_set") return opRlimitSet(params);
        if (op == "coredump") return opCoredump(params);
        if (op == "core_set") return opCoreSet(params);
        if (op == "rtc") return opRtc(params);
        if (op == "rtc_sync") return opRtcSync(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    });
}

} // namespace rtsysop
