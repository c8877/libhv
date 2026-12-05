// 监控采样与设备状态：/proc 与 /sys 读取、指标点采集、sysinfo 组装。
#include "agent_app.hpp"
#include "agent_util.hpp"
#include "exec_service.hpp"
#include "ota_internal.hpp"
#include "sysop_service.hpp"

#include "common/logging.hpp"
#include "../common/nmap_run.hpp"
#include "hversion.h"
#include "cpputil/json.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <dirent.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <unistd.h>

#if defined(WITH_OPENSSL)
#include "openssl/evp.h"
#include "openssl/x509.h"
#include "openssl/pem.h"
#include "openssl/bio.h"
#endif

static bool readTtyCounters(const std::string& want, unsigned long long& rx, unsigned long long& tx) {
    // /dev/ttyS0 对应 /proc/tty/driver 中的 "0:" 端口行
    int port = -1;
    if (want.size() > 6 && want.compare(0, 6, "ttySTM") == 0) {
        port = atoi(want.c_str() + 6);
    }
    else if (want.size() > 4 && want.compare(0, 4, "ttyS") == 0) {
        port = atoi(want.c_str() + 4);
    }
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

// /proc/<pid>/stat 解析：comm 里可能有空格和括号，用最后一个 ')' 切分。
// 返回 utime+stime（jiffies）、starttime 和 RSS 页数。
struct ProcStatInfo {
    std::string comm;
    unsigned long long ticks = 0;
    unsigned long long starttime = 0;
    long long rss_pages = 0;
};

static bool readProcStatInfo(int pid, ProcStatInfo& out) {
    std::ifstream sf("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(sf, line)) return false;
    size_t lp = line.find('(');
    size_t rp = line.rfind(')');
    if (lp == std::string::npos || rp == std::string::npos || rp <= lp) return false;
    out.comm = line.substr(lp + 1, rp - lp - 1);
    std::istringstream is(line.substr(rp + 1));
    std::string tok;
    std::vector<std::string> t;
    while (is >> tok) t.push_back(tok);
    // ')' 之后从 state（字段 3）开始：utime=11, stime=12, starttime=19, rss=21
    if (t.size() < 22) return false;
    out.ticks = strtoull(t[11].c_str(), nullptr, 10) + strtoull(t[12].c_str(), nullptr, 10);
    out.starttime = strtoull(t[19].c_str(), nullptr, 10);
    out.rss_pages = atoll(t[21].c_str());
    return true;
}

static long long readMemTotalKb() {
    std::ifstream mf("/proc/meminfo");
    std::string line;
    while (std::getline(mf, line)) {
        long long v = 0;
        if (sscanf(line.c_str(), "MemTotal: %lld", &v) == 1) return v;
    }
    return 0;
}

void AgentApp::sampleSeries(const std::string& name, const SeriesCfg& cfg) {
    nlohmann::json j;
    j["ts"] = (long long)time(NULL) * 1000;
    if (name == "cpu") {
        j["v"] = cpu_usage;
    }
    else if (name == "mem") {
        std::ifstream mf("/proc/meminfo");
        std::string line;
        long long total = 0, avail = 0, free_kb = 0;
        while (std::getline(mf, line)) {
            long long v = 0;
            if (sscanf(line.c_str(), "MemTotal: %lld", &v) == 1)
                total = v;
            else if (sscanf(line.c_str(), "MemAvailable: %lld", &v) == 1)
                avail = v;
            else if (sscanf(line.c_str(), "MemFree: %lld", &v) == 1)
                free_kb = v;
        }
        if (avail <= 0) avail = free_kb;
        j["v"] = total > 0 ? (double)(total - avail) * 100.0 / total : 0.0;
    }
    else if (name == "load") {
        double la[3] = {0, 0, 0};
        getloadavg(la, 3);
        j["v"] = la[0];
        j["load5"] = la[1];
        j["load15"] = la[2];
    }
    else if (name == "temp") {
        // 取所有热区的最高温度，单个 zone 过热也能在曲线上看到
        double max_c = 0;
        DIR* d = opendir("/sys/class/thermal");
        if (d) {
            struct dirent* e;
            while ((e = readdir(d)) != NULL) {
                std::string n = e->d_name;
                if (n.rfind("thermal_zone", 0) != 0) continue;
                std::ifstream tf("/sys/class/thermal/" + n + "/temp");
                long long mc = 0;
                if (!(tf >> mc)) continue;
                double c = mc > 1000 ? (double)mc / 1000.0 : (double)mc;
                if (c > max_c) max_c = c;
            }
            closedir(d);
        }
        j["v"] = (double)((long long)(max_c * 10)) / 10.0;
    }
    else if (name.rfind("proc:", 0) == 0) {
        // proc:<pid>:cpu | proc:<pid>:mem，只有配置里存在时才走到这里
        std::string spec = name.substr(5);
        size_t colon = spec.find(':');
        std::string pidText = colon == std::string::npos ? spec : spec.substr(0, colon);
        std::string kind = colon == std::string::npos ? "cpu" : spec.substr(colon + 1);
        int pid = atoi(pidText.c_str());
        if (pid <= 0) return;
        auto& st = proc_sample_state_[name];
        ProcStatInfo ps;
        long long now = (long long)wallMs();
        if (!readProcStatInfo(pid, ps)) {
            // 进程退出后继续留点，曲线回落到 0，避免前端断线
            j["v"] = 0.0;
            j["gone"] = true;
            if (!st.comm.empty()) j["name"] = st.comm;
            st.valid = false;
        } else {
            j["name"] = ps.comm;
            if (kind == "mem") {
                long page = sysconf(_SC_PAGESIZE);
                if (page <= 0) page = 4096;
                long long rss_kb = ps.rss_pages * (long long)page / 1024;
                long long total = readMemTotalKb();
                j["rss_kb"] = rss_kb;
                j["v"] = total > 0 ? (double)rss_kb * 100.0 / (double)total : 0.0;
            } else {
                double pct = 0;
                long long maxGap = (long long)cfg.interval * 3000 + 2000;
                if (st.valid && st.starttime == ps.starttime && now > st.ts_ms && now - st.ts_ms <= maxGap) {
                    long hz = sysconf(_SC_CLK_TCK);
                    if (hz <= 0) hz = 100;
                    long cores = sysconf(_SC_NPROCESSORS_ONLN);
                    if (cores < 1) cores = 1;
                    double used = (double)(ps.ticks - st.ticks) / (double)hz;
                    double elapsed = (double)(now - st.ts_ms) / 1000.0;
                    // 折成全机占比，和系统 cpu 曲线同一 0-100 标尺
                    pct = elapsed > 0 ? used * 100.0 / elapsed / (double)cores : 0.0;
                    if (pct < 0) pct = 0;
                    if (pct > 100) pct = 100;
                }
                j["v"] = (double)((long long)(pct * 100 + 0.5)) / 100.0;
            }
            st.ticks = ps.ticks;
            st.ts_ms = now;
            st.starttime = ps.starttime;
            st.comm = ps.comm;
            st.valid = true;
        }
    }
    else if (name.rfind("net:", 0) == 0) {
        std::string ifn = name.substr(4);
        auto rd = [&](const char* f) -> unsigned long long {
            std::ifstream in(std::string("/sys/class/net/") + ifn + "/statistics/" + f);
            unsigned long long v = 0;
            in >> v;
            return v;
        };
        j["rx"] = rd("rx_bytes");
        j["tx"] = rd("tx_bytes");
        j["v"] = 0;
    }
    else if (name.rfind("serial:", 0) == 0) {
        unsigned long long rx = 0, tx = 0;
        readTtyCounters(name.substr(7), rx, tx);
        j["rx"] = rx;
        j["tx"] = tx;
        j["v"] = 0;
    }
    else {
        return;
    }
    std::string line = j.dump();
    std::lock_guard<std::mutex> lk(series_mu_);
    auto& ring = series_rings[name];
    ring.push_back(line);
    while ((int)ring.size() > cfg.points) ring.pop_front();
}

void AgentApp::seriesTick() {
    agentSampleCpu(this);
    long long now = (long long)time(NULL) * 1000;
    for (auto& kv : series_cfgs) {
        if (!kv.second.enabled) continue;
        auto& last = series_last_ms[kv.first];
        if (now - last < (long long)kv.second.interval * 1000) continue;
        last = now;
        sampleSeries(kv.first, kv.second);
    }
}

// 存储统计只采集本地文件系统：伪文件系统没有意义，
// 网络/FUSE 挂载上的 statvfs 可能长时间阻塞事件循环。
static bool mountIgnored(const std::string& fstype, const std::string& mnt) {
    static const char* kPseudo[] = {"proc", "sysfs", "devtmpfs", "devpts", "cgroup", "cgroup2", "pstore",
        "debugfs", "securityfs", "tracefs", "configfs", "mqueue", "hugetlbfs", "fusectl",
        "binfmt_misc", "autofs", "efivarfs", "bpf", "squashfs"};
    static const char* kRemote[] = {"nfs", "cifs", "smb", "fuse", "9p", "ceph",
        "glusterfs", "afs", "davfs", "sshfs", "ncpfs", "lustre"};
    for (const char* t : kPseudo) {
        if (fstype == t) return true;
    }
    for (const char* t : kRemote) {
        if (fstype.rfind(t, 0) == 0) return true;
    }
    if (fstype == "overlay" && mnt != "/") return true;
    if (mnt == "/run" || mnt.rfind("/run/", 0) == 0) return true;
    if (mnt == "/dev/shm" || mnt.rfind("/dev/shm/", 0) == 0) return true;
    if (mnt == "/sys" || mnt.rfind("/sys/", 0) == 0) return true;
    return false;
}

// 读 /sys 下的单行小文件（网卡 MAC/MTU/速率/统计）
static bool readSysLine(const std::string& path, std::string& out) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return false;
    char buf[256];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    out.assign(buf, n);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    return !out.empty();
}

static unsigned long long readSysULL(const std::string& path) {
    std::string s;
    if (!readSysLine(path, s)) return 0;
    return strtoull(s.c_str(), nullptr, 10);
}

// 网卡的静态属性与累计收发量，供详情页「网卡」tab 展示
static void fillNicDetail(const std::string& name, nlohmann::json& n) {
    std::string base = "/sys/class/net/" + name;
    std::string mac, mtu, speed, oper, carrier;
    if (readSysLine(base + "/address", mac)) n["mac"] = mac;
    if (readSysLine(base + "/mtu", mtu)) n["mtu"] = atoi(mtu.c_str());
    if (readSysLine(base + "/speed", speed)) n["speed_mbps"] = atoi(speed.c_str()) > 0 ? atoi(speed.c_str()) : 0;
    if (readSysLine(base + "/operstate", oper)) n["operstate"] = oper;
    if (readSysLine(base + "/carrier", carrier)) n["carrier"] = carrier == "1";
    n["rx_bytes"] = readSysULL(base + "/statistics/rx_bytes");
    n["tx_bytes"] = readSysULL(base + "/statistics/tx_bytes");
    n["rx_errors"] = readSysULL(base + "/statistics/rx_errors");
    n["tx_errors"] = readSysULL(base + "/statistics/tx_errors");
    n["rx_dropped"] = readSysULL(base + "/statistics/rx_dropped");
    n["tx_dropped"] = readSysULL(base + "/statistics/tx_dropped");
}

// 证书主体/签发者/序列号只解析一次；有效期每次快照按当前时间判断。
void AgentApp::parseCert() {
#if defined(WITH_OPENSSL)
    if (!tls_cert[0]) return;
    FILE* fp = fopen(tls_cert, "r");
    if (!fp) return;
    X509* x = PEM_read_X509(fp, NULL, NULL, NULL);
    fclose(fp);
    if (!x) return;
    char subj[256] = {0}, iss[256] = {0};
    X509_NAME_oneline(X509_get_subject_name(x), subj, sizeof(subj));
    X509_NAME_oneline(X509_get_issuer_name(x), iss, sizeof(iss));
    sys_static_.cert_subject = subj;
    sys_static_.cert_issuer = iss;
    sys_static_.cert_serial = std::to_string((long long)ASN1_INTEGER_get(X509_get_serialNumber(x)));
    {
        struct tm tm;
        memset(&tm, 0, sizeof tm);
        if (ASN1_TIME_to_tm(X509_get0_notAfter(x), &tm)) {
            sys_static_.cert_not_after = (long long)timegm(&tm);
        }
    }
    X509_free(x);
#endif
}

// 内核、板卡、CPU 型号、证书这些不会随运行变化，只读一次。
void AgentApp::fillSysinfoStatic() {
    if (sys_static_.ready) return;
    sys_static_.ready = true;
    struct utsname u;
    if (uname(&u) == 0) {
        sys_static_.kernel = u.release;
        sys_static_.machine = u.machine;
    }
    {
        std::ifstream f("/proc/device-tree/model");
        if (f) std::getline(f, sys_static_.board);
    }
    {
        std::ifstream f("/proc/cpuinfo");
        std::string line;
        while (std::getline(f, line)) {
            if (line.rfind("processor", 0) == 0) sys_static_.cpu_count++;
            if (sys_static_.cpu_model.empty() &&
                (line.rfind("model name", 0) == 0 || line.rfind("Processor", 0) == 0)) {
                size_t p = line.find(':');
                if (p != std::string::npos) sys_static_.cpu_model = line.substr(p + 1);
            }
        }
        while (!sys_static_.cpu_model.empty() &&
               (sys_static_.cpu_model[0] == ' ' || sys_static_.cpu_model[0] == '\t'))
            sys_static_.cpu_model.erase(0, 1);
    }
    parseCert();
}

namespace {

// 读 /sys/class/thermal 的所有热区，返回 [{zone,type,temp_c}]。
// 温度统一按摄氏度输出；内核给的是毫摄氏度时除以 1000。
nlohmann::json readTemps() {
    using nlohmann::json;
    json arr = json::array();
    DIR* d = opendir("/sys/class/thermal");
    if (!d) return arr;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        std::string name = e->d_name;
        if (name.rfind("thermal_zone", 0) != 0) continue;
        std::string base = "/sys/class/thermal/" + name;
        std::ifstream tf(base + "/temp");
        long long mc = 0;
        if (!(tf >> mc)) continue;
        std::string type;
        {
            std::ifstream yf(base + "/type");
            if (yf) std::getline(yf, type);
        }
        json o;
        o["zone"] = name;
        o["type"] = type;
        double c = mc > 1000 ? (double)mc / 1000.0 : (double)mc;
        o["temp_c"] = (double)((long long)(c * 10)) / 10.0;
        arr.push_back(o);
    }
    closedir(d);
    return arr;
}

// eMMC/SD 寿命：life_time 两个十六进制字节（SLC/MLC 已用寿命 10%~100%），
// pre_eol_info 0x01 正常 / 0x02 警告 / 0x03 紧急。
nlohmann::json readDiskHealth() {
    using nlohmann::json;
    json arr = json::array();
    DIR* d = opendir("/sys/block");
    if (!d) return arr;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        std::string name = e->d_name;
        if (name == "." || name == ".." || name.rfind("loop", 0) == 0 ||
            name.rfind("ram", 0) == 0 || name.rfind("zram", 0) == 0)
            continue;
        std::string base = "/sys/block/" + name + "/device";
        std::ifstream lf(base + "/life_time");
        std::ifstream pf(base + "/pre_eol_info");
        if (!lf && !pf) continue;
        json o;
        o["device"] = name;
        if (lf) {
            std::string a, b;
            if (lf >> a >> b) {
                auto pct = [](const std::string& h) -> int {
                    char* end = nullptr;
                    long v = strtol(h.c_str(), &end, 16);
                    return (int)((v & 0x0f) * 10);
                };
                o["life_slc"] = pct(a);
                o["life_mlc"] = pct(b);
            }
        }
        if (pf) {
            std::string v;
            if (pf >> v) {
                int n = (int)strtol(v.c_str(), nullptr, 16);
                o["pre_eol"] = n;
                o["pre_eol_text"] = n == 1 ? "正常" : n == 2 ? "警告" : n == 3 ? "紧急" : "未知";
            }
        }
        arr.push_back(o);
    }
    closedir(d);
    return arr;
}

} // namespace

nlohmann::json AgentApp::buildSysinfo() {
    using nlohmann::json;
    fillSysinfoStatic();
    json j;
    j["version"] = hv_version();
    j["helper_id"] = rtsysop::rootHelperId();
    // 只声明本进程观测到的健康状态；relay 的成功条件不能只看版本号。
    std::string helper_err;
    j["helper_ok"] = rtsysop::rootHelperProbe(helper_err);
    j["args"] = args_line;
    j["kernel"] = sys_static_.kernel;
    j["machine"] = sys_static_.machine;
    j["board"] = sys_static_.board;
    j["cpu_model"] = sys_static_.cpu_model;
    j["cpu_count"] = sys_static_.cpu_count;
    {
        std::ifstream f("/proc/meminfo");
        std::string line;
        unsigned long long total = 0, avail = 0, free_kb = 0, swap_total = 0, swap_free = 0;
        while (std::getline(f, line)) {
            unsigned long long v = 0;
            if (sscanf(line.c_str(), "MemTotal: %llu kB", &v) == 1)
                total = v;
            else if (sscanf(line.c_str(), "MemAvailable: %llu kB", &v) == 1)
                avail = v;
            else if (sscanf(line.c_str(), "MemFree: %llu kB", &v) == 1)
                free_kb = v;
            else if (sscanf(line.c_str(), "SwapTotal: %llu kB", &v) == 1)
                swap_total = v;
            else if (sscanf(line.c_str(), "SwapFree: %llu kB", &v) == 1)
                swap_free = v;
        }
        j["mem_total_kb"] = total;
        j["mem_free_kb"] = free_kb;
        j["mem_available_kb"] = avail ? avail : free_kb;
        j["swap_total_kb"] = swap_total;
        j["swap_free_kb"] = swap_free;
    }
    {
        nlohmann::json mounts = nlohmann::json::array();
        std::ifstream mf("/proc/mounts");
        std::string line;
        std::set<std::string> seen;
        std::map<std::string, size_t> by_source; // 同一设备的 bind mount 只保留最短路径
        while (std::getline(mf, line)) {
            std::istringstream is(line);
            std::string dev, mnt, fstype, opts;
            if (!(is >> dev >> mnt >> fstype)) continue;
            is >> opts;
            if (mountIgnored(fstype, mnt) || !seen.insert(mnt).second) continue;
            // bind mount 与源挂载是同一个文件系统（st_dev 相同），只保留最短路径；
            // btrfs 子卷共用 superblock，但属于不同挂载，按 subvol 区分
            struct stat mst;
            std::string key = stat(mnt.c_str(), &mst) == 0 ? "dev:" + std::to_string((unsigned long long)mst.st_dev)
                                                           : "src:" + dev;
            size_t sv = opts.find("subvol=");
            if (sv != std::string::npos) {
                size_t end = opts.find(',', sv);
                key += "|" + opts.substr(sv, end == std::string::npos ? std::string::npos : end - sv);
            }
            auto dup = by_source.find(key);
            if (dup != by_source.end()) {
                if (mnt.size() < mounts[dup->second]["mount"].get<std::string>().size()) {
                    mounts[dup->second]["mount"] = mnt;
                }
                continue;
            }
            struct statvfs vfs;
            if (statvfs(mnt.c_str(), &vfs) != 0) continue;
            unsigned long long total = (unsigned long long)vfs.f_blocks * vfs.f_frsize / 1024;
            if (total == 0) continue;
            nlohmann::json m;
            m["mount"] = mnt;
            m["fstype"] = fstype;
            m["total_kb"] = total;
            // used 用 f_bfree（真实已用），avail 用 f_bavail（非特权可用）；
            // 使用率按 used/(used+avail) 计算，与 df 的 Use% 一致。
            m["used_kb"] = (unsigned long long)(vfs.f_blocks - vfs.f_bfree) * vfs.f_frsize / 1024;
            m["avail_kb"] = (unsigned long long)vfs.f_bavail * vfs.f_frsize / 1024;
            by_source[key] = mounts.size();
            mounts.push_back(m);
        }
        j["mounts"] = mounts;
    }
    {
        json nics = json::array();
        struct ifaddrs* ifs = NULL;
        if (getifaddrs(&ifs) == 0) {
            for (struct ifaddrs* p = ifs; p; p = p->ifa_next) {
                if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
                if (strcmp(p->ifa_name, "lo") == 0) continue;
                char ip[64] = {0}, mask[64] = {0};
                struct sockaddr_in* sin = (struct sockaddr_in*)p->ifa_addr;
                inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
                if (p->ifa_netmask) {
                    struct sockaddr_in* m = (struct sockaddr_in*)p->ifa_netmask;
                    inet_ntop(AF_INET, &m->sin_addr, mask, sizeof(mask));
                }
                json n;
                n["name"] = p->ifa_name;
                n["ip"] = ip;
                n["netmask"] = mask;
                n["up"] = (p->ifa_flags & IFF_UP) ? true : false;
                fillNicDetail(p->ifa_name, n);
                nics.push_back(n);
            }
            freeifaddrs(ifs);
        }
        j["nics"] = nics;
    }
    j["temps"] = readTemps();
    j["disk_health"] = readDiskHealth();
    {
        // 通过 relay 的 /device/<devid>/10080/ 打开本页时，代理自身会占一条
        // 到本地 Web 端口的 TCP 流；它不是用户会话，不能出现在卡片里。
        int self_web_port = webPort();
        json arr = json::array();
        for (LocalStream* s = streams; s; s = s->next) {
            if (s->freed) continue;
            if (self_web_port && s->target_port == self_web_port) continue;
            const char* kind = s->is_fs ? "fs"
                             : s->is_svc ? "svc"
                             : s->is_shell ? "shell"
                             : (!s->tty_path.empty() ? "tty" : "tcp");
            json o;
            o["sid"] = s->sid;
            o["kind"] = kind;
            o["opened_ms"] = (long long)s->opened_ms;
            if (!s->tty_path.empty()) o["path"] = s->tty_path;
            arr.push_back(o);
        }
        j["streams"] = arr;
    }
    {
        // /dev 扫描用于发现新插入的串口，30s 一次即可；配置里的路径每次都并进来
        uint64_t now_ms = wallMs();
        if (tty_dev_paths_.empty() || now_ms - tty_dev_ms_ > 30000) {
            std::vector<std::string> devs;
            DIR* d = opendir("/dev");
            if (d) {
                struct dirent* e;
                while ((e = readdir(d)) != NULL) {
                    std::string n = e->d_name;
                    if (n.rfind("ttyS", 0) != 0 && n.rfind("ttyUSB", 0) != 0 &&
                        n.rfind("ttyACM", 0) != 0 && n.rfind("ttySTM", 0) != 0)
                        continue;
                    devs.push_back("/dev/" + n);
                }
                closedir(d);
            }
            tty_dev_paths_ = std::move(devs);
            tty_dev_ms_ = now_ms;
        }
        std::set<std::string> paths(tty_dev_paths_.begin(), tty_dev_paths_.end());
        for (auto& kv : tty_cfgs_) paths.insert(kv.first);
        nlohmann::json serial = nlohmann::json::array();
        for (auto& path : paths) {
            unsigned long long rx = 0, tx = 0;
            char rp[PATH_MAX];
            std::string base = path;
            if (realpath(path.c_str(), rp)) {
                std::string r = rp;
                size_t p = r.find_last_of('/');
                if (p != std::string::npos) base = r.substr(p + 1);
            }
            else {
                size_t p = base.find_last_of('/');
                if (p != std::string::npos) base = base.substr(p + 1);
            }
            bool found = readTtyCounters(base, rx, tx);
            auto cfg = tty_cfgs_.find(path);
            bool configured = cfg != tty_cfgs_.end();
            if (!found && !configured) continue;
            nlohmann::json sj;
            sj["path"] = path;
            sj["rx"] = rx;
            sj["tx"] = tx;
            sj["configured"] = configured;
            if (configured) {
                sj["enabled"] = cfg->second.enabled != 0;
                sj["baud"] = cfg->second.baud;
                sj["data_bits"] = cfg->second.data_bits;
                sj["parity"] = std::string(1, cfg->second.parity);
                sj["stop_bits"] = cfg->second.stop_bits;
            }
            serial.push_back(sj);
        }
        j["serial"] = serial;
    }
    j["mtls"] = (tls_cert[0] != '\0');
    {
        nlohmann::json caps;
        caps["ports"] = nlohmann::json::array();
        for (int i = 0; i < 32 && allow_ports[i] > 0; ++i) caps["ports"].push_back(allow_ports[i]);
        caps["shell"] = allow_shell != 0;
        caps["sysinfo"] = true;
        caps["mtls"] = (tls_cert[0] != '\0');
        caps["file_dir"] = file_dir;
        caps["fs"] = file_enabled && fs_.ready();
        caps["fs_rw"] = file_rw != 0;
        caps["fs_root"] = file_root.empty() ? file_dir : file_root;
        caps["fs_token"] = fs_.tokenRequired();
        caps["fs_max_mb"] = file_max_mb;
        caps["svc"] = svc_.ready();
        caps["svc_rw"] = svc_.ready() && svc_rw != 0;
        caps["svc_token"] = svc_.tokenRequired();
        caps["ota"] = allow_ota != 0;
        caps["ota_pkg"] = "tar.gz"; // 支持 install.sh 部署包
        caps["reboot"] = allow_reboot != 0;
        caps["poweroff"] = allow_poweroff != 0;
        caps["diag"] = true;        // 支持 DIAG_REQ 诊断包
        caps["net"] = true;         // 支持 NET_REQ 网络/IPC 快照
        caps["proc"] = true;        // 支持 PROC_REQ 进程列表与信号
        caps["sysop"] = true;       // 支持 SYSOP_REQ 系统运维只读查询
        caps["scan"] = true;        // 支持 SCAN_REQ 子网扫描（局域网接入）
        {
            std::string nver;
            caps["nmap"] = nmapAvailable(nver);
            if (!nver.empty()) caps["nmap_version"] = nver;
        }
        caps["exec"] = !allow_exec.empty();   // 支持 EXEC_REQ 受控命令执行
        caps["exec_allow"] = nlohmann::json::array();
        {
            std::vector<std::string> tmpls = rtexec::parseAllow(allow_exec);
            for (auto& t : tmpls) caps["exec_allow"].push_back(t);
        }
        caps["exec_timeout_ms"] = exec_timeout_ms;
        caps["exec_max_bytes"] = exec_max_bytes;
        caps["warm"] = true;        // 支持 WARM_REQ 详情页预采样
        // 大分区目录统计：后台扫描 + 本地缓存 + STORAGE_SNAP 定时上报。
        // relay 据此决定是「读缓存/轮询」还是退回旧的阻塞式取整棵树。
        caps["storage_snap"] = true;
        caps["fingerprint"] = !fingerprint_hash.empty();
        caps["device_token"] = !dtk.empty();
        caps["allow_tty"] = nlohmann::json::array();
        {
            std::string list = allow_tty;
            size_t pos = 0;
            while (pos <= list.size()) {
                size_t comma = list.find(',', pos);
                std::string one = list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                if (!one.empty()) caps["allow_tty"].push_back(one);
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        }
        caps["version"] = hv_version();
        caps["arch"] = otaHostArch();
#ifdef RTUNNEL_AGENT_WEB
        caps["variant"] = "web";
        caps["local_web"] = web_enabled ? web_listen : std::string();
#else
        caps["variant"] = "lite";
        caps["local_web"] = std::string();
#endif
        caps["config_file"] = config_file;
        caps["config_loaded"] = config_loaded;
        caps["relay_list"] = relay_servers_spec;
        caps["relay_list_rev"] = relay_servers_rev;
        caps["metrics"] = nlohmann::json::object();
        {
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& kv : series_cfgs) {
                nlohmann::json r;
                r["series"] = kv.first;
                r["enabled"] = kv.second.enabled != 0;
                r["interval_sec"] = kv.second.interval;
                r["points"] = kv.second.points;
                arr.push_back(r);
            }
            caps["metrics"]["series"] = arr;
        }
        j["caps"] = caps;
    }

    if (!sys_static_.cert_subject.empty()) {
        j["cert_subject"] = sys_static_.cert_subject;
        j["cert_issuer"] = sys_static_.cert_issuer;
        j["cert_serial"] = sys_static_.cert_serial;
        j["cert_valid"] = (sys_static_.cert_not_after > (long long)time(NULL)) ? 1 : 0;
    }

    j["devid"] = devid;
    j["fingerprint"] = fingerprint_hash;
    j["fingerprint_source"] = fingerprint_source;
    j["fingerprint_bound"] = !dtk.empty();
    j["online"] = ready();
    if (!endpoints.empty()) {
        const TunnelEndpoint& ep = currentEndpoint();
        j["relay"] = ep.host + ":" + std::to_string(ep.port);
        j["relay_index"] = (int)endpointIndex();
        j["relay_count"] = (int)endpoints.size();
    }
    j["cpu_usage"] = cpu_usage;
    j["cpu_cores"] = cpu_cores;
    {
        double la[3] = {0, 0, 0};
        if (getloadavg(la, 3) == 3) j["loadavg"] = json::array({la[0], la[1], la[2]});
    }
    {
        std::ifstream uf("/proc/uptime");
        double up = 0;
        if (uf >> up) j["uptime_sec"] = (long long)up;
    }
    j["agent_uptime_sec"] = (long long)((agentMonotonicMs() - started_ms_) / 1000);
    return j;
}
