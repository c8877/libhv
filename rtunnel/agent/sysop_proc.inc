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

// 进程列表：信号要通过 pid 定位目标，不能只给一个空表单。
// 只读 /proc，不依赖 ps 的参数差异（busybox 与 procps 的 -eo 不一样）。
// 这里不承担监控职责（cpu/采样曲线在 sysinfo-proc），只提供控制所需的身份信息。
static std::string procUserName(long long uid) {
    static std::mutex mu;
    static std::map<long long, std::string> cache;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(uid);
    if (it != cache.end()) return it->second;
    std::string name = std::to_string(uid);
    struct passwd* pw = getpwuid((uid_t)uid);
    if (pw && pw->pw_name) name = pw->pw_name;
    cache[uid] = name;
    return name;
}

json opProcList(const json&) {
    DIR* d = opendir("/proc");
    if (!d) return fail("proc_list", std::string("打开 /proc 失败：") + strerror(errno));
    json rows = json::array();
    long long total = 0;
    const size_t kMaxRows = 300;   // sysop 帧上限 30KB，列表只留控制需要的字段
    struct dirent* e = nullptr;
    while ((e = readdir(d)) != nullptr) {
        const char* n = e->d_name;
        if (!n || !isdigit((unsigned char)n[0])) continue;
        bool numeric = true;
        for (const char* p = n; *p; ++p)
            if (!isdigit((unsigned char)*p)) { numeric = false; break; }
        if (!numeric) continue;

        std::string base = std::string("/proc/") + n;
        std::string stat = readFile(base + "/stat", 2048);
        if (stat.empty()) continue;   // 进程已经退出
        size_t lp = stat.find('(');
        size_t rp = stat.rfind(')');
        if (lp == std::string::npos || rp == std::string::npos || rp <= lp) continue;
        std::string comm = stat.substr(lp + 1, rp - lp - 1);
        char state = '?';
        size_t sp = stat.find(' ', rp + 2);
        if (rp + 2 < stat.size()) state = stat[rp + 2];

        long long uid = -1, rss_kb = 0;
        std::string status = readFile(base + "/status", 8192);
        for (const auto& line : splitLines(status)) {
            if (line.compare(0, 5, "Uid:\t") == 0) {
                uid = atoll(line.c_str() + 5);
            }
            else if (line.compare(0, 6, "VmRSS:") == 0) {
                rss_kb = atoll(line.c_str() + 6);
            }
        }
        (void)sp;

        ++total;
        if (rows.size() >= kMaxRows) continue;
        json x;
        x["pid"] = atoll(n);
        x["comm"] = comm;
        x["user"] = uid >= 0 ? procUserName(uid) : std::string("-");
        x["state"] = std::string(1, state);
        x["rss_kb"] = rss_kb;
        rows.push_back(x);
    }
    closedir(d);
    std::sort(rows.begin(), rows.end(), [](const json& a, const json& b) {
        return a.value("pid", 0LL) < b.value("pid", 0LL);
    });
    json out;
    out["rows"] = rows;
    out["count"] = (long long)rows.size();
    out["total"] = total;
    if (total > (long long)rows.size()) out["truncated"] = true;
    return okData("proc_list", out);
}
