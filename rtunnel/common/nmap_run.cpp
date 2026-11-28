#include "nmap_run.hpp"

#include "net_scan.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <unordered_map>

namespace {

const char* kScriptGroups[] = {
    "default", "safe", "discovery", "version", "vuln", "auth", "brute",
    "broadcast", "exploit", "malware", "fuzzer", "intrusive", "dos", "external",
};

bool inList(const std::string& v, const char* const* list, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (v == list[i]) return true;
    }
    return false;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && isspace((unsigned char)s[b])) ++b;
    while (e > b && isspace((unsigned char)s[e - 1])) --e;
    return s.substr(b, e - b);
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t p = 0;
    while (p <= s.size()) {
        size_t q = s.find(sep, p);
        out.push_back(s.substr(p, q == std::string::npos ? s.size() - p : q - p));
        if (q == std::string::npos) break;
        p = q + 1;
    }
    return out;
}

bool parsePortNum(const std::string& s, int& v) {
    if (s.empty() || s.size() > 5) return false;
    long n = 0;
    for (char c : s) {
        if (!isdigit((unsigned char)c)) return false;
        n = n * 10 + (c - '0');
    }
    if (n < 1 || n > 65535) return false;
    v = (int)n;
    return true;
}

// 22,80,1-1024 —— 只允许数字、逗号、单段连字符
bool validPortSpec(const std::string& spec, std::string& err) {
    if (spec.empty()) {
        err = "端口列表不能为空";
        return false;
    }
    if (spec.size() > 200) {
        err = "端口列表太长（最多 200 个字符）";
        return false;
    }
    auto parts = split(spec, ',');
    if (parts.size() > 64) {
        err = "端口段太多（最多 64 段）";
        return false;
    }
    for (auto& raw : parts) {
        std::string p = trim(raw);
        if (p.empty()) {
            err = "端口列表里有空项";
            return false;
        }
        size_t dash = p.find('-');
        if (dash == std::string::npos) {
            int v = 0;
            if (!parsePortNum(p, v)) {
                err = "端口不合法：" + p + "（范围 1-65535）";
                return false;
            }
            continue;
        }
        if (p.find('-', dash + 1) != std::string::npos) {
            err = "端口范围只能写一段，例如 1-1024";
            return false;
        }
        int a = 0, b = 0;
        if (!parsePortNum(trim(p.substr(0, dash)), a) ||
            !parsePortNum(trim(p.substr(dash + 1)), b)) {
            err = "端口范围不合法：" + p;
            return false;
        }
        if (a > b) {
            err = "端口范围起点大于终点：" + p;
            return false;
        }
    }
    return true;
}

// 排除项可以是单个地址，也可以是 /8 ~ /32 的私有网段（不展开，避免 /16 被当成太大）
bool validPrivateCidr(const std::string& s) {
    std::string ip = s;
    int len = 32;
    size_t slash = s.find('/');
    if (slash != std::string::npos) {
        ip = s.substr(0, slash);
        std::string p = s.substr(slash + 1);
        if (p.empty() || p.find_first_not_of("0123456789") != std::string::npos) return false;
        len = atoi(p.c_str());
        if (len < 8 || len > 32) return false;
    }
    struct in_addr a{};
    if (inet_pton(AF_INET, ip.c_str(), &a) != 1) return false;
    uint32_t v = ntohl(a.s_addr);
    uint32_t mask = len == 0 ? 0 : (len >= 32 ? 0xFFFFFFFFu : (0xFFFFFFFFu << (32 - len)));
    struct in_addr net{};
    net.s_addr = htonl(v & mask);
    char buf[INET_ADDRSTRLEN] = {0};
    if (!inet_ntop(AF_INET, &net, buf, sizeof(buf))) return false;
    return netScanPrivateV4(buf);
}

bool validScriptName(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    for (char c : s) {
        if (!isalnum((unsigned char)c) && c != '_' && c != '.' && c != '-' && c != '*') return false;
    }
    return true;
}

int defaultTimeout(const std::string& profile) {
    if (profile == "discover") return 60;
    if (profile == "ports") return 180;
    if (profile == "service") return 240;
    if (profile == "os") return 180;
    if (profile == "scripts") return 300;
    return 300;   // intense / custom
}

std::string shellQuote(const std::string& s) {
    if (s.empty()) return "''";
    bool plain = true;
    for (char c : s) {
        if (!isalnum((unsigned char)c) && c != '-' && c != '_' && c != '.' && c != '/' &&
            c != ':' && c != ',' && c != '@' && c != '=' && c != '*') {
            plain = false;
            break;
        }
    }
    if (plain) return s;
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

std::string joinCommand(const std::vector<std::string>& argv) {
    std::string out;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) out += ' ';
        out += shellQuote(argv[i]);
    }
    return out;
}

// 跑 argv（不经 shell），stdout+stderr 合并；超时或 cancel 杀进程组
int runArgv(const std::vector<std::string>& argv, int timeout_s, std::atomic<bool>* cancel,
            std::string& out, int& exit_code) {
    out.clear();
    exit_code = -1;
    int p[2];
    if (pipe(p) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    if (pid == 0) {
        setpgid(0, 0);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) {
            dup2(nul, 0);
            close(nul);
        }
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(p[0]);
        close(p[1]);
        std::vector<char*> av;
        av.reserve(argv.size() + 1);
        for (auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        execv(av[0], av.data());
        _exit(127);
    }
    close(p[1]);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
    bool killed = false;
    int status = 0;
    for (;;) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) break;
        bool stop = std::chrono::steady_clock::now() > deadline ||
                    (cancel && cancel->load());
        if (stop) {
            killed = true;
            kill(-pid, SIGKILL);
            waitpid(pid, &status, 0);
            break;
        }
        struct pollfd pfd{};
        pfd.fd = p[0];
        pfd.events = POLLIN;
        if (poll(&pfd, 1, 100) > 0) {
            char buf[4096];
            for (;;) {
                ssize_t n = read(p[0], buf, sizeof(buf));
                if (n <= 0) break;
                if (out.size() < 64 * 1024) out.append(buf, (size_t)n);
            }
        }
    }
    char buf[4096];
    for (;;) {
        ssize_t n = read(p[0], buf, sizeof(buf));
        if (n <= 0) break;
        if (out.size() < 64 * 1024) out.append(buf, (size_t)n);
    }
    close(p[0]);
    exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return killed ? 1 : 0;
}

bool readFileCapped(const std::string& path, size_t cap, std::string& out, bool& truncated) {
    out.clear();
    truncated = false;
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    char buf[8192];
    while (out.size() < cap) {
        size_t want = std::min(sizeof(buf), cap - out.size());
        size_t n = fread(buf, 1, want, fp);
        if (n == 0) break;
        out.append(buf, n);
    }
    if (out.size() >= cap && fgetc(fp) != EOF) truncated = true;
    fclose(fp);
    return true;
}

// grepable 行：Host: 1.2.3.4 (name)\tStatus: Up
//               Host: 1.2.3.4 (name)\tPorts: 22/open/tcp//ssh//OpenSSH 8.9/
//               Host: 1.2.3.4 (name)\tOS: Linux 5.0 - 5.14
void parseGrepable(const std::string& text, std::vector<NmapHost>& hosts) {
    std::unordered_map<std::string, size_t> idx;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;
        if (line.compare(0, 6, "Host: ") != 0) continue;
        std::string rest = line.substr(6);
        size_t tab = rest.find('\t');
        std::string head = rest.substr(0, tab);
        std::string tail = tab == std::string::npos ? std::string() : rest.substr(tab + 1);
        std::string ip = head;
        std::string name;
        size_t sp = head.find(' ');
        if (sp != std::string::npos) {
            ip = head.substr(0, sp);
            size_t lp = head.find('(', sp);
            size_t rp = head.find(')', lp == std::string::npos ? sp : lp);
            if (lp != std::string::npos && rp != std::string::npos && rp > lp + 1) {
                name = head.substr(lp + 1, rp - lp - 1);
            }
        }
        ip = trim(ip);
        if (ip.empty()) continue;

        size_t hi;
        auto it = idx.find(ip);
        if (it == idx.end()) {
            hi = hosts.size();
            idx[ip] = hi;
            NmapHost h;
            h.host = ip;
            hosts.push_back(std::move(h));
        }
        else {
            hi = it->second;
        }
        NmapHost& h = hosts[hi];
        if (!name.empty() && h.name.empty()) h.name = name;

        if (tail.compare(0, 8, "Status: ") == 0) {
            h.state = trim(tail.substr(8));
            std::transform(h.state.begin(), h.state.end(), h.state.begin(),
                           [](unsigned char c) { return (char)tolower(c); });
            continue;
        }
        if (tail.compare(0, 7, "Ports: ") == 0) {
            std::string list = tail.substr(7);
            size_t itab = list.find('\t');
            if (itab != std::string::npos) list = list.substr(0, itab);
            for (auto& one : split(list, ',')) {
                std::string spec = trim(one);
                if (spec.empty()) continue;
                auto f = split(spec, '/');
                if (f.size() < 3) continue;
                int pnum = 0;
                if (!parsePortNum(f[0], pnum)) continue;
                NmapPort np;
                np.port = pnum;
                np.state = f[1];
                np.proto = f[2];
                if (f.size() > 4 && !f[4].empty()) np.service = f[4];
                if (f.size() > 5) {
                    // 末尾的 / 会被 split 成空段，先丢掉再拼，避免版本号多个尾斜杠
                    size_t last = f.size();
                    while (last > 5 && trim(f[last - 1]).empty()) --last;
                    std::string ver;
                    for (size_t i = 5; i < last; ++i) {
                        if (!ver.empty()) ver += '/';
                        ver += f[i];
                    }
                    np.version = trim(ver);
                }
                h.ports.push_back(std::move(np));
            }
            continue;
        }
        if (tail.compare(0, 4, "OS: ") == 0) {
            std::string os = tail.substr(4);
            size_t otab = os.find('\t');
            if (otab != std::string::npos) os = os.substr(0, otab);
            h.os = trim(os);
        }
    }
}

}  // namespace

std::string nmapPath() {
    static std::string cached;
    if (!cached.empty()) return cached;
    const char* paths[] = {"/usr/bin/nmap", "/usr/local/bin/nmap", "/bin/nmap", "/opt/bin/nmap",
                           "/opt/sbin/nmap", "/usr/sbin/nmap"};
    for (const char* p : paths) {
        if (access(p, X_OK) == 0) {
            cached = p;
            break;
        }
    }
    return cached;
}

bool nmapAvailable(std::string& version) {
    std::string path = nmapPath();
    if (path.empty()) return false;
    static std::string cached_version;
    static int cached = -1;
    if (cached < 0) {
        std::vector<std::string> argv = {path, "--version"};
        std::string out;
        int rc = -1;
        int killed = runArgv(argv, 3, nullptr, out, rc);
        cached = (!killed && rc == 0 && out.find("Nmap version") != std::string::npos) ? 1 : 0;
        if (cached == 1) {
            size_t nl = out.find('\n');
            cached_version = trim(out.substr(0, nl == std::string::npos ? out.size() : nl));
        }
    }
    version = cached_version;
    return cached == 1;
}

bool nmapValidate(const NmapOptions& opt, std::string& err) {
    static const char* profiles[] = {"discover", "ports", "service", "os", "scripts",
                                     "intense", "custom"};
    if (!inList(opt.profile, profiles, sizeof(profiles) / sizeof(profiles[0]))) {
        err = "未知的扫描场景";
        return false;
    }
    std::vector<std::string> ips;
    if (!netScanParseCidr(opt.target, ips, err, 1024)) return false;
    if (opt.timing < 0 || opt.timing > 5) {
        err = "时序只能是 0-5";
        return false;
    }
    if (opt.max_retries < 0 || opt.max_retries > 10) {
        err = "重试次数只能是 0-10";
        return false;
    }
    if (opt.host_timeout_s < 0 || opt.host_timeout_s > 600) {
        err = "单主机超时只能是 0-600 秒";
        return false;
    }
    if (opt.version_intensity < 0 || opt.version_intensity > 9) {
        err = "版本探测强度只能是 0-9";
        return false;
    }
    if (opt.scan_type != "connect" && opt.scan_type != "syn" && opt.scan_type != "udp") {
        err = "扫描方式只能是 connect/syn/udp";
        return false;
    }
    if (opt.discovery_method != "default" && opt.discovery_method != "icmp" &&
        opt.discovery_method != "tcp" && opt.discovery_method != "arp") {
        err = "主机发现方式只能是 default/icmp/tcp/arp";
        return false;
    }
    if (opt.port_mode != "top" && opt.port_mode != "list") {
        err = "端口模式只能是 top/list";
        return false;
    }
    if (opt.top_ports < 1 || opt.top_ports > 65535) {
        err = "top 端口数只能是 1-65535";
        return false;
    }
    if (opt.port_mode == "list" && !validPortSpec(opt.port_list, err)) return false;
    if (opt.min_rate < 0 || opt.min_rate > 1000000 || opt.max_rate < 0 || opt.max_rate > 1000000) {
        err = "速率只能是 0-1000000";
        return false;
    }
    if (opt.min_rate > 0 && opt.max_rate > 0 && opt.min_rate > opt.max_rate) {
        err = "最小速率不能大于最大速率";
        return false;
    }
    if (opt.timeout_s < 0 || opt.timeout_s > 600) {
        err = "总超时只能是 0-600 秒";
        return false;
    }
    if (opt.script_groups.size() > 16 || opt.script_names.size() > 16) {
        err = "脚本最多选 16 组 / 16 个";
        return false;
    }
    for (auto& g : opt.script_groups) {
        if (!inList(g, kScriptGroups, sizeof(kScriptGroups) / sizeof(kScriptGroups[0]))) {
            err = "未知的脚本分类：" + g;
            return false;
        }
    }
    for (auto& n : opt.script_names) {
        if (!validScriptName(n)) {
            err = "脚本名不合法：" + n + "（只允许字母、数字、_ . - *）";
            return false;
        }
    }
    if (!opt.script_args.empty()) {
        if (opt.script_args.size() > 300) {
            err = "脚本参数太长（最多 300 字符）";
            return false;
        }
        for (char c : opt.script_args) {
            if (isalnum((unsigned char)c) || c == '_' || c == '.' || c == '=' || c == ',' ||
                c == ':' || c == '-' || c == '/' || c == '@' || c == ' ') {
                continue;
            }
            err = "脚本参数里有不允许的字符";
            return false;
        }
    }
    if (!opt.exclude.empty()) {
        auto list = split(opt.exclude, ',');
        if (list.size() > 16) {
            err = "排除列表最多 16 项";
            return false;
        }
        for (auto& raw : list) {
            std::string one = trim(raw);
            if (one.empty()) {
                err = "排除列表里有空项";
                return false;
            }
            if (!validPrivateCidr(one)) {
                err = "排除地址必须是私有 IPv4 或 /8~ /32 网段：" + one;
                return false;
            }
        }
    }
    return true;
}

bool nmapBuildArgv(const NmapOptions& opt, std::vector<std::string>& argv, std::string& err) {
    if (!nmapValidate(opt, err)) return false;
    std::string path = nmapPath();
    argv.clear();
    argv.push_back(path.empty() ? "nmap" : path);

    const bool scans_ports = opt.profile != "discover";
    argv.push_back("-T" + std::to_string(opt.timing));
    if (opt.no_dns) argv.push_back("-n");
    if (opt.skip_ping && opt.profile != "discover") argv.push_back("-Pn");
    if (opt.reason) argv.push_back("--reason");
    if (scans_ports && opt.open_only) argv.push_back("--open");
    if (opt.max_retries > 0) {
        argv.push_back("--max-retries");
        argv.push_back(std::to_string(opt.max_retries));
    }
    if (opt.host_timeout_s > 0) {
        argv.push_back("--host-timeout");
        argv.push_back(std::to_string(opt.host_timeout_s) + "s");
    }
    if (!opt.exclude.empty()) {
        argv.push_back("--exclude");
        argv.push_back(opt.exclude);
    }
    if (opt.min_rate > 0) {
        argv.push_back("--min-rate");
        argv.push_back(std::to_string(opt.min_rate));
    }
    if (opt.max_rate > 0) {
        argv.push_back("--max-rate");
        argv.push_back(std::to_string(opt.max_rate));
    }

    if (opt.profile == "discover") {
        argv.push_back("-sn");
        if (opt.discovery_method == "icmp") argv.push_back("-PE");
        else if (opt.discovery_method == "tcp") argv.push_back("-PS22,80,443");
        else if (opt.discovery_method == "arp") argv.push_back("-PR");
    }
    else {
        if (opt.scan_type == "syn") argv.push_back("-sS");
        else if (opt.scan_type == "udp") argv.push_back("-sU");
        else argv.push_back("-sT");

        if (opt.port_mode == "list") {
            argv.push_back("-p");
            argv.push_back(opt.port_list);
        }
        else {
            argv.push_back("--top-ports");
            argv.push_back(std::to_string(opt.top_ports));
        }
    }

    bool version = opt.version;
    bool os = opt.os_scan;
    bool trace = opt.traceroute;
    std::vector<std::string> groups = opt.script_groups;
    if (opt.profile == "service") version = true;
    if (opt.profile == "os") os = true;
    if (opt.profile == "intense") {
        version = true;
        os = true;
        trace = true;
        if (groups.empty() && opt.script_names.empty()) groups.push_back("default");
    }
    if (version) {
        argv.push_back("-sV");
        argv.push_back("--version-intensity");
        argv.push_back(std::to_string(opt.version_intensity));
    }
    if (os) {
        argv.push_back("-O");
        if (opt.os_guess) argv.push_back("--osscan-guess");
    }
    if (trace) argv.push_back("--traceroute");
    if (!groups.empty() || !opt.script_names.empty()) {
        std::string spec;
        for (auto& g : groups) {
            if (!spec.empty()) spec += ',';
            spec += g;
        }
        for (auto& n : opt.script_names) {
            if (!spec.empty()) spec += ',';
            spec += n;
        }
        argv.push_back("--script");
        argv.push_back(spec);
        if (!opt.script_args.empty()) {
            argv.push_back("--script-args");
            argv.push_back(opt.script_args);
        }
    }
    return true;
}

std::string nmapCommandLine(const NmapOptions& opt, std::string& err) {
    std::vector<std::string> argv;
    if (!nmapBuildArgv(opt, argv, err)) return std::string();
    // 预览里补上结果文件，让用户知道输出去了哪里
    std::string cmd = joinCommand(argv);
    cmd += " -oN <tmp>/normal.txt -oG <tmp>/grep.txt " + shellQuote(opt.target);
    return cmd;
}

NmapRunResult nmapRun(const NmapOptions& opt, std::atomic<bool>* cancel) {
    NmapRunResult r;
    if (!nmapValidate(opt, r.error)) return r;
    std::string ver;
    if (!nmapAvailable(ver)) {
        r.error = "设备上没有可用的 nmap（/usr/bin/nmap），装一个再试，或改用「接入新主机」里的内置扫描";
        return r;
    }
    r.version = ver;

    char tmpl[] = "/tmp/rtunnel-nmap-XXXXXX";
    char* dir = mkdtemp(tmpl);
    if (!dir) {
        r.error = "无法创建临时目录";
        return r;
    }
    std::string base(dir);
    std::string normal = base + "/normal.txt";
    std::string grep = base + "/grep.txt";

    std::vector<std::string> argv;
    std::string err;
    if (!nmapBuildArgv(opt, argv, err)) {
        r.error = err;
        rmdir(base.c_str());
        return r;
    }
    argv.push_back("-oN");
    argv.push_back(normal);
    argv.push_back("-oG");
    argv.push_back(grep);
    argv.push_back(opt.target);
    r.command = joinCommand(argv);

    int timeout_s = opt.timeout_s > 0 ? opt.timeout_s : defaultTimeout(opt.profile);
    auto t0 = std::chrono::steady_clock::now();
    std::string console;
    int rc = -1;
    int killed = runArgv(argv, timeout_s, cancel, console, rc);
    r.duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();

    bool trunc1 = false, trunc2 = false;
    std::string normal_text, grep_text;
    readFileCapped(normal, 200 * 1024, normal_text, trunc1);
    readFileCapped(grep, 512 * 1024, grep_text, trunc2);
    r.text = normal_text.empty() ? console : normal_text;
    r.stderr_text = console;
    r.truncated = trunc1 || trunc2;

    unlink(normal.c_str());
    unlink(grep.c_str());
    rmdir(base.c_str());

    if (killed) {
        r.error = (cancel && cancel->load())
                      ? "扫描已取消"
                      : "nmap 扫描超时（" + std::to_string(timeout_s) +
                            " 秒），缩小网段、减少端口或降低时序再试";
        return r;
    }
    parseGrepable(grep_text, r.hosts);
    for (auto& h : r.hosts) {
        if (h.state == "up") ++r.hosts_up;
    }
    std::vector<std::string> ips;
    std::string e2;
    if (netScanParseCidr(opt.target, ips, e2, 1024)) r.scanned = (int)ips.size();

    if (rc != 0) {
        std::string detail = trim(console);
        if (detail.size() > 400) detail = detail.substr(0, 400) + "…";
        r.error = detail.empty() ? ("nmap 退出码 " + std::to_string(rc)) : detail;
        return r;
    }
    r.ok = true;
    return r;
}
