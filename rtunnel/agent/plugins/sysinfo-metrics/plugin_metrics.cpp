// 系统监控插件：采样配置、后台采样、历史点位与进程候选。
//
// 原来监控采样在 agent 核心的 AgentApp 里（每秒 timer + 成员环形缓冲）。
// 迁移到插件后由插件自己起一个采样线程，配置落在插件数据目录 series.json，
// 核心只通过 plugin_call 访问；relay 不再保留 METRICS_* 专用帧与配置同步表。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"

#include "cpputil/json.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fstream>
#include <map>
#include <mutex>
#include <pwd.h>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>

using nlohmann::json;

namespace {

using Clock = std::chrono::steady_clock;

const int kMaxSeries = 128;
const int kDefaultMaxPoints = 720;
const long long kProcDefaultInterval = 1;
const long long kProcDefaultPoints = 1800;

struct SeriesCfg {
    bool enabled = true;
    int interval_sec = 5;
    int points = 720;
};

struct ProcSampleState {
    unsigned long long ticks = 0;
    long long ts_ms = 0;
    unsigned long long starttime = 0;
    std::string comm;
    bool valid = false;
};

struct ProcListPrev {
    unsigned long long ticks = 0;
    unsigned long long starttime = 0;
    long long ts_ms = 0;
};

const rt_host_api* g_host = nullptr;
std::string g_data_dir;
std::string g_state_file;

std::mutex g_mu;
std::map<std::string, SeriesCfg> g_cfgs;
std::map<std::string, std::deque<json>> g_rings;
std::map<std::string, long long> g_last_ms;
std::map<std::string, ProcSampleState> g_proc_state;
std::map<int, ProcListPrev> g_proc_list_prev;
int g_revision = 0;
bool g_from_file = false;
double g_cpu_usage = 0;
std::vector<unsigned long long> g_cpu_last_tot, g_cpu_last_idle;

std::condition_variable g_cv;
std::thread g_thread;
bool g_stop = false;

void hostLog(int level, const std::string& msg) {
    if (g_host && g_host->log) g_host->log(level, msg.c_str());
}

json fail(const std::string& err) {
    return json{{"ok", false}, {"error", err}};
}

long long nowWallMs() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

long long nowSteadyMs() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
               Clock::now().time_since_epoch())
        .count();
}

long long nowSecMs() {
    return (long long)time(nullptr) * 1000;
}

// ------------------------------------------------------------------ 采样辅助

bool readTtyCounters(const std::string& want, unsigned long long& rx, unsigned long long& tx) {
    rx = 0;
    tx = 0;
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

struct ProcStatInfo {
    std::string comm;
    unsigned long long ticks = 0;
    unsigned long long starttime = 0;
    long long rss_pages = 0;
};

bool readProcStatInfo(int pid, ProcStatInfo& out) {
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

long long readMemTotalKb() {
    std::ifstream mf("/proc/meminfo");
    std::string line;
    while (std::getline(mf, line)) {
        long long v = 0;
        if (sscanf(line.c_str(), "MemTotal: %lld", &v) == 1) return v;
    }
    return 0;
}

void sampleCpuLocked() {
    std::ifstream f("/proc/stat");
    std::string line;
    if (!std::getline(f, line)) return;
    std::istringstream is(line);
    std::string label;
    if (!(is >> label) || label != "cpu") return;
    std::vector<unsigned long long> vals;
    unsigned long long v = 0;
    while (is >> v) vals.push_back(v);
    if (vals.size() < 4) return;
    unsigned long long total = 0, idle = 0;
    for (size_t i = 0; i < vals.size() && i < 8; ++i) total += vals[i];
    idle = vals[3] + (vals.size() > 4 ? vals[4] : 0);
    if (!g_cpu_last_tot.empty() && !g_cpu_last_idle.empty()) {
        unsigned long long dt = total - g_cpu_last_tot[0];
        unsigned long long di = idle - g_cpu_last_idle[0];
        if (dt > 0 && di <= dt) {
            double pct = (double)(dt - di) * 100.0 / (double)dt;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            g_cpu_usage = pct;
        }
    }
    g_cpu_last_tot.assign(1, total);
    g_cpu_last_idle.assign(1, idle);
}

std::string procComm(int pid, const std::map<std::string, ProcSampleState>& states,
                     const std::string& series) {
    auto it = states.find(series);
    if (it != states.end() && !it->second.comm.empty()) return it->second.comm;
    if (pid > 0) {
        std::ifstream f("/proc/" + std::to_string(pid) + "/comm");
        std::string s;
        if (std::getline(f, s) && !s.empty()) return s;
    }
    return "";
}

void sampleSeriesLocked(const std::string& name, const SeriesCfg& cfg) {
    json j;
    j["ts"] = nowSecMs();
    if (name == "cpu") {
        j["v"] = g_cpu_usage;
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
        std::string spec = name.substr(5);
        size_t colon = spec.find(':');
        std::string pidText = colon == std::string::npos ? spec : spec.substr(0, colon);
        std::string kind = colon == std::string::npos ? "cpu" : spec.substr(colon + 1);
        int pid = atoi(pidText.c_str());
        if (pid <= 0) return;
        auto& st = g_proc_state[name];
        ProcStatInfo ps;
        long long now = nowSteadyMs();
        if (!readProcStatInfo(pid, ps)) {
            j["v"] = 0.0;
            j["gone"] = true;
            if (!st.comm.empty()) j["name"] = st.comm;
            st.valid = false;
        }
        else {
            j["name"] = ps.comm;
            if (kind == "mem") {
                long page = sysconf(_SC_PAGESIZE);
                if (page <= 0) page = 4096;
                long long rss_kb = ps.rss_pages * (long long)page / 1024;
                long long total = readMemTotalKb();
                j["rss_kb"] = rss_kb;
                j["v"] = total > 0 ? (double)rss_kb * 100.0 / (double)total : 0.0;
            }
            else {
                double pct = 0;
                long long maxGap = (long long)cfg.interval_sec * 3000 + 2000;
                if (st.valid && st.starttime == ps.starttime && now > st.ts_ms &&
                    now - st.ts_ms <= maxGap) {
                    long hz = sysconf(_SC_CLK_TCK);
                    if (hz <= 0) hz = 100;
                    long cores = sysconf(_SC_NPROCESSORS_ONLN);
                    if (cores < 1) cores = 1;
                    double used = (double)(ps.ticks - st.ticks) / (double)hz;
                    double elapsed = (double)(now - st.ts_ms) / 1000.0;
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
    auto& ring = g_rings[name];
    ring.push_back(j);
    while ((int)ring.size() > cfg.points) ring.pop_front();
}

void samplingLoop() {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        sampleCpuLocked();
    }
    while (true) {
        {
            std::unique_lock<std::mutex> lk(g_mu);
            if (g_cv.wait_for(lk, std::chrono::seconds(1), [] { return g_stop; })) break;
            sampleCpuLocked();
            long long now = nowWallMs();
            for (auto& kv : g_cfgs) {
                if (!kv.second.enabled) continue;
                auto& last = g_last_ms[kv.first];
                if (last != 0 && now - last < (long long)kv.second.interval_sec * 1000) continue;
                last = now;
                sampleSeriesLocked(kv.first, kv.second);
            }
        }
    }
}

// ------------------------------------------------------------------ 指标元数据

bool validSeriesName(const std::string& name) {
    if (name.empty() || name.size() > 128) return false;
    if (name == "cpu" || name == "mem" || name == "load" || name == "temp") return true;
    auto safePart = [](const std::string& s) {
        if (s.empty() || s.size() > 64) return false;
        for (unsigned char c : s) {
            if (!(isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':')) return false;
        }
        return true;
    };
    if (name.rfind("net:", 0) == 0) return safePart(name.substr(4));
    if (name.rfind("serial:", 0) == 0) return safePart(name.substr(7));
    if (name.rfind("proc:", 0) == 0) {
        std::string spec = name.substr(5);
        size_t colon = spec.find(':');
        if (colon == std::string::npos) return false;
        std::string pid = spec.substr(0, colon);
        std::string kind = spec.substr(colon + 1);
        if (pid.empty() || pid.size() > 10) return false;
        for (unsigned char c : pid) {
            if (!isdigit(c)) return false;
        }
        return atoi(pid.c_str()) > 0 && (kind == "cpu" || kind == "mem");
    }
    return false;
}

std::string groupOf(const std::string& name) {
    if (name.rfind("proc:", 0) == 0) {
        return name.size() >= 4 && name.substr(name.size() - 4) == ":mem" ? "proc-mem" : "proc-cpu";
    }
    if (name == "cpu" || name == "mem") return "percent";
    if (name == "load") return "load";
    if (name == "temp") return "temp";
    return "rate";
}

std::string labelOf(const std::string& name) {
    if (name == "cpu") return "CPU";
    if (name == "mem") return "内存";
    if (name == "load") return "负载";
    if (name == "temp") return "温度";
    if (name.rfind("net:", 0) == 0) return "网卡 " + name.substr(4);
    if (name.rfind("serial:", 0) == 0) return "串口 " + name.substr(7);
    if (name.rfind("proc:", 0) == 0) {
        std::string spec = name.substr(5);
        size_t colon = spec.find(':');
        int pid = atoi(spec.substr(0, colon == std::string::npos ? spec.size() : colon).c_str());
        std::string kind = colon == std::string::npos ? "cpu" : spec.substr(colon + 1);
        std::string comm = procComm(pid, g_proc_state, name);
        std::string base = comm.empty() ? ("PID " + std::to_string(pid)) : (comm + "[" + std::to_string(pid) + "]");
        return base + (kind == "mem" ? " 内存" : " CPU");
    }
    return name;
}

const json& groupsDef() {
    static const json g = json::array({
        json{{"key", "percent"}, {"title", "百分比"}, {"unit", "%"}},
        json{{"key", "proc-cpu"}, {"title", "进程 CPU (%)"}, {"unit", "%"}},
        json{{"key", "proc-mem"}, {"title", "进程内存 (%)"}, {"unit", "%"}},
        json{{"key", "load"}, {"title", "负载"}, {"unit", ""}},
        json{{"key", "rate"}, {"title", "速率"}, {"unit", "B/s"}},
        json{{"key", "temp"}, {"title", "温度 (°C)"}, {"unit", "°C"}},
    });
    return g;
}

std::string groupTitle(const std::string& group) {
    for (auto& g : groupsDef()) {
        if (g.value("key", std::string()) == group) return g.value("title", std::string());
    }
    return group;
}

std::string kindOf(const std::string& name) {
    if (name.rfind("net:", 0) == 0) return "net";
    if (name.rfind("serial:", 0) == 0) return "serial";
    if (name.rfind("proc:", 0) == 0) return "proc";
    return "system";
}

std::string keepText(const SeriesCfg& c) {
    long long sec = (long long)c.interval_sec * c.points;
    if (sec >= 3600) {
        double h = (double)sec / 3600.0;
        char b[32];
        if (sec % 3600) snprintf(b, sizeof b, "%.1f h", h);
        else snprintf(b, sizeof b, "%lld h", sec / 3600);
        return b;
    }
    if (sec >= 60) return std::to_string(sec / 60) + " m";
    return std::to_string(sec) + " s";
}

json itemJsonLocked(const std::string& name, const SeriesCfg& c) {
    json r;
    r["series"] = name;
    r["label"] = labelOf(name);
    r["kind"] = kindOf(name);
    r["group"] = groupOf(name);
    r["unit_label"] = groupTitle(groupOf(name));
    r["enabled"] = c.enabled;
    r["interval_sec"] = c.interval_sec;
    r["points"] = c.points;
    r["interval_text"] = std::to_string(c.interval_sec) + " s";
    r["keep_text"] = std::to_string(c.points) + " 点 · " + keepText(c);
    return r;
}

json configDataLocked() {
    json items = json::array();
    for (auto& kv : g_cfgs) items.push_back(itemJsonLocked(kv.first, kv.second));
    json d;
    d["revision"] = g_revision;
    d["source"] = g_from_file ? "file" : "default";
    d["items"] = items;
    d["total"] = (int)items.size();
    d["groups"] = groupsDef();
    return d;
}

json candidatesLocked() {
    json items = json::array();
    auto add = [&](const std::string& name) {
        if (g_cfgs.count(name) || !validSeriesName(name)) return;
        items.push_back(json{{"series", name},
                             {"label", labelOf(name)},
                             {"kind", kindOf(name)},
                             {"group", groupOf(name)}});
    };
    for (const char* n : {"cpu", "mem", "load", "temp"}) add(n);
    std::set<std::string> nics;
    DIR* nd = opendir("/sys/class/net");
    if (nd) {
        struct dirent* e;
        while ((e = readdir(nd)) != NULL) {
            if (e->d_name[0] == '.') continue;
            nics.insert(e->d_name);
        }
        closedir(nd);
    }
    for (auto& n : nics) add("net:" + n);
    std::set<std::string> ttys;
    DIR* dd = opendir("/dev");
    if (dd) {
        struct dirent* e;
        while ((e = readdir(dd)) != NULL) {
            std::string n = e->d_name;
            if (n.rfind("ttyS", 0) != 0 && n.rfind("ttyUSB", 0) != 0 &&
                n.rfind("ttyACM", 0) != 0 && n.rfind("ttySTM", 0) != 0)
                continue;
            unsigned long long rx = 0, tx = 0;
            if (readTtyCounters(n, rx, tx)) ttys.insert(n);
        }
        closedir(dd);
    }
    for (auto& n : ttys) add("serial:" + n);
    return items;
}

std::string userNameOfUid(uid_t uid) {
    struct passwd pwd;
    struct passwd* res = nullptr;
    char buf[2048];
    if (getpwuid_r(uid, &pwd, buf, sizeof buf, &res) == 0 && res) return res->pw_name;
    return std::to_string((long long)uid);
}

json procCandidatesLocked(const json& p) {
    std::string q = p.value("q", std::string());
    std::transform(q.begin(), q.end(), q.begin(), [](unsigned char c) { return (char)tolower(c); });
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    if (cores < 1) cores = 1;
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) page = 4096;
    long long now = nowSteadyMs();
    long long mem_total = readMemTotalKb();

    struct Row {
        int pid = 0;
        std::string comm;
        std::string user;
        double cpu_pct = 0;
        long long rss_kb = 0;
        bool added_cpu = false;
        bool added_mem = false;
    };
    std::vector<Row> rows;
    std::map<int, ProcListPrev> next_prev;
    DIR* d = opendir("/proc");
    if (d) {
        struct dirent* e;
        while ((e = readdir(d)) != NULL) {
            if (!isdigit((unsigned char)e->d_name[0])) continue;
            int pid = atoi(e->d_name);
            if (pid <= 0) continue;
            ProcStatInfo ps;
            if (!readProcStatInfo(pid, ps)) continue;
            Row r;
            r.pid = pid;
            r.comm = ps.comm;
            r.rss_kb = ps.rss_pages * (long long)page / 1024;
            int uid = -1;
            {
                std::ifstream sf("/proc/" + std::to_string(pid) + "/status");
                std::string line;
                while (std::getline(sf, line)) {
                    if (line.rfind("Uid:", 0) == 0) {
                        unsigned u = 0;
                        if (sscanf(line.c_str() + 4, "%u", &u) == 1) uid = (int)u;
                        break;
                    }
                }
            }
            if (uid >= 0) r.user = userNameOfUid((uid_t)uid);
            auto prev = g_proc_list_prev.find(pid);
            if (prev != g_proc_list_prev.end() && prev->second.starttime == ps.starttime &&
                now > prev->second.ts_ms) {
                double elapsed = (double)(now - prev->second.ts_ms) / 1000.0;
                long long dtick = (long long)ps.ticks - (long long)prev->second.ticks;
                if (dtick < 0) dtick = 0;
                if (elapsed > 0) {
                    r.cpu_pct = (double)dtick / (double)hz * 100.0 / elapsed / (double)cores;
                    if (r.cpu_pct < 0) r.cpu_pct = 0;
                    if (r.cpu_pct > 100) r.cpu_pct = 100;
                }
            }
            ProcListPrev& np = next_prev[pid];
            np.ticks = ps.ticks;
            np.starttime = ps.starttime;
            np.ts_ms = now;
            std::string cpuName = "proc:" + std::to_string(pid) + ":cpu";
            std::string memName = "proc:" + std::to_string(pid) + ":mem";
            r.added_cpu = g_cfgs.count(cpuName) > 0;
            r.added_mem = g_cfgs.count(memName) > 0;
            std::string hay = r.comm + " " + std::to_string(pid);
            std::transform(hay.begin(), hay.end(), hay.begin(),
                           [](unsigned char c) { return (char)tolower(c); });
            if (!q.empty() && hay.find(q) == std::string::npos) continue;
            rows.push_back(r);
        }
        closedir(d);
    }
    g_proc_list_prev.swap(next_prev);
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.cpu_pct != b.cpu_pct) return a.cpu_pct > b.cpu_pct;
        return a.pid < b.pid;
    });
    json items = json::array();
    int limit = p.value("limit", 50);
    if (limit <= 0) limit = 50;
    if (limit > 100) limit = 100;
    int total = (int)rows.size();
    for (int i = 0; i < total && i < limit; ++i) {
        const auto& r = rows[i];
        json j;
        j["pid"] = r.pid;
        j["comm"] = r.comm;
        j["user"] = r.user;
        j["cpu_pct"] = (double)((long long)(r.cpu_pct * 10 + 0.5)) / 10.0;
        j["rss_kb"] = r.rss_kb;
        j["mem_pct"] = mem_total > 0 ? (double)((long long)((double)r.rss_kb * 1000.0 / (double)mem_total)) / 10.0 : 0.0;
        j["added_cpu"] = r.added_cpu;
        j["added_mem"] = r.added_mem;
        items.push_back(j);
    }
    return json{{"items", items}, {"total", total}};
}

// ------------------------------------------------------------------ 配置读写

void applyConfigLocked(const std::map<std::string, SeriesCfg>& next) {
    g_cfgs = next;
    for (auto it = g_rings.begin(); it != g_rings.end();) {
        auto cfg = g_cfgs.find(it->first);
        if (cfg == g_cfgs.end() || !cfg->second.enabled) {
            it = g_rings.erase(it);
        }
        else {
            while ((int)it->second.size() > cfg->second.points) it->second.pop_front();
            ++it;
        }
    }
    for (auto it = g_last_ms.begin(); it != g_last_ms.end();) {
        auto cfg = g_cfgs.find(it->first);
        if (cfg == g_cfgs.end() || !cfg->second.enabled) it = g_last_ms.erase(it);
        else ++it;
    }
    for (auto it = g_proc_state.begin(); it != g_proc_state.end();) {
        auto cfg = g_cfgs.find(it->first);
        if (cfg == g_cfgs.end() || !cfg->second.enabled) it = g_proc_state.erase(it);
        else ++it;
    }
    // 停用的指标不再保留采样时刻，重新启用后下一轮立即出点
    for (auto& kv : g_cfgs) {
        if (!kv.second.enabled) g_last_ms.erase(kv.first);
    }
}

bool saveLocked() {
    if (g_data_dir.empty()) return false;
    json j;
    j["revision"] = g_revision;
    json arr = json::array();
    for (auto& kv : g_cfgs) {
        json r;
        r["series"] = kv.first;
        r["enabled"] = kv.second.enabled;
        r["interval_sec"] = kv.second.interval_sec;
        r["points"] = kv.second.points;
        arr.push_back(r);
    }
    j["series"] = arr;
    std::string tmp = g_state_file + ".tmp";
    FILE* fp = fopen(tmp.c_str(), "w");
    if (!fp) return false;
    std::string body = j.dump(2) + "\n";
    bool ok = fwrite(body.data(), 1, body.size(), fp) == body.size();
    if (ok) ok = fflush(fp) == 0;
    if (ok) ok = fsync(fileno(fp)) == 0;
    if (fclose(fp) != 0) ok = false;
    if (!ok) {
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), g_state_file.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

SeriesCfg parseCfgLocked(const json& r, bool& ok) {
    SeriesCfg c;
    ok = false;
    if (!r.is_object()) return c;
    std::string name = r.value("series", std::string());
    if (!validSeriesName(name)) return c;
    c.enabled = r.value("enabled", true) ? true : false;
    c.interval_sec = r.value("interval_sec", 5);
    c.points = r.value("points", 720);
    if (c.interval_sec < 1) c.interval_sec = 1;
    if (c.interval_sec > 300) c.interval_sec = 300;
    if (c.points < 60) c.points = 60;
    if (c.points > 86400) c.points = 86400;
    ok = true;
    return c;
}

void loadStateLocked() {
    g_cfgs.clear();
    g_rings.clear();
    g_last_ms.clear();
    g_proc_state.clear();
    g_proc_list_prev.clear();
    g_revision = 0;
    g_from_file = false;
    g_cpu_last_tot.clear();
    g_cpu_last_idle.clear();
    g_cpu_usage = 0;
    bool loaded = false;
    if (!g_state_file.empty()) {
        FILE* fp = fopen(g_state_file.c_str(), "r");
        if (fp) {
            std::string js;
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, fp)) > 0) js.append(buf, n);
            fclose(fp);
            auto j = json::parse(js, nullptr, false);
            if (!j.is_discarded() && j.is_object() && j.contains("series") && j["series"].is_array()) {
                loaded = true;
                g_from_file = true;
                g_revision = j.value("revision", 0);
                for (auto& r : j["series"]) {
                    bool ok = false;
                    SeriesCfg c = parseCfgLocked(r, ok);
                    if (ok) g_cfgs[r.value("series", std::string())] = c;
                }
            }
            else {
                hostLog(2, "series.json 无效，使用默认采样配置");
            }
        }
    }
    if (!loaded) {
        SeriesCfg def;
        def.enabled = true;
        def.interval_sec = 5;
        def.points = 720;
        g_cfgs["cpu"] = def;
        g_cfgs["mem"] = def;
        g_cfgs["load"] = def;
    }
}

// ------------------------------------------------------------------ 点位查询

std::vector<json> ringPointsLocked(const std::string& name, long long& oldest, long long& newest) {
    oldest = 0;
    newest = 0;
    auto it = g_rings.find(name);
    if (it == g_rings.end()) return {};
    std::vector<json> out;
    out.reserve(it->second.size());
    for (auto& p : it->second) {
        if (!p.is_object()) continue;
        long long ts = p.value("ts", 0LL);
        if (!oldest) oldest = ts;
        newest = ts;
        out.push_back(p);
    }
    return out;
}

std::vector<json> downsample(const std::vector<json>& in, int max_points) {
    if (max_points <= 0 || (int)in.size() <= max_points) return in;
    std::vector<json> out;
    out.reserve(max_points);
    double step = (double)in.size() / (double)max_points;
    size_t lastIdx = (size_t)-1;
    for (int i = 0; i < max_points; ++i) {
        size_t idx = (size_t)std::floor((double)i * step);
        if (idx >= in.size()) idx = in.size() - 1;
        if (idx == lastIdx) continue;
        out.push_back(in[idx]);
        lastIdx = idx;
    }
    if (!in.empty() && out.back().value("ts", 0LL) != in.back().value("ts", 0LL)) out.push_back(in.back());
    if ((int)out.size() > max_points) out.erase(out.begin(), out.begin() + (out.size() - max_points));
    return out;
}

json queryPointsLocked(const json& p) {
    std::vector<std::string> names;
    if (p.contains("series") && p["series"].is_string()) {
        names.push_back(p["series"].get<std::string>());
    }
    else if (p.contains("series") && p["series"].is_array()) {
        for (auto& x : p["series"]) {
            if (x.is_string()) names.push_back(x.get<std::string>());
        }
    }
    int max_points = p.value("max_points", kDefaultMaxPoints);
    if (max_points < 1) max_points = 1;
    if (max_points > 86400) max_points = 86400;
    json sinceObj = json::object();
    long long sinceAll = 0;
    if (p.contains("since_ts")) {
        if (p["since_ts"].is_object()) sinceObj = p["since_ts"];
        else if (p["since_ts"].is_number()) sinceAll = p["since_ts"].get<long long>();
    }
    json out = json::object();
    for (auto& name : names) {
        long long since = sinceAll;
        if (sinceObj.contains(name) && sinceObj[name].is_number())
            since = sinceObj[name].get<long long>();
        long long oldest = 0, newest = 0;
        std::vector<json> pts = ringPointsLocked(name, oldest, newest);
        bool truncated = since > 0 && oldest > 0 && oldest > since;
        if (since > 0) {
            std::vector<json> filtered;
            filtered.reserve(pts.size());
            for (auto& pt : pts) {
                if (pt.value("ts", 0LL) > since) filtered.push_back(pt);
            }
            pts.swap(filtered);
        }
        pts = downsample(pts, max_points);
        json item;
        item["series"] = name;
        item["oldest_ts"] = oldest;
        item["newest_ts"] = newest;
        item["truncated"] = truncated;
        item["points"] = pts;
        out[name] = std::move(item);
    }
    return json{{"items", out}};
}

json latestLocked(const json& p) {
    std::vector<std::string> names;
    if (p.contains("series") && p["series"].is_string()) {
        names.push_back(p["series"].get<std::string>());
    }
    else if (p.contains("series") && p["series"].is_array()) {
        for (auto& x : p["series"]) {
            if (x.is_string()) names.push_back(x.get<std::string>());
        }
    }
    json items = json::array();
    for (auto& name : names) {
        json it;
        it["series"] = name;
        it["label"] = labelOf(name);
        it["group"] = groupOf(name);
        it["unit_label"] = groupTitle(groupOf(name));
        long long oldest = 0, newest = 0;
        auto pts = ringPointsLocked(name, oldest, newest);
        it["oldest_ts"] = oldest;
        it["newest_ts"] = newest;
        it["has"] = !pts.empty();
        if (!pts.empty()) {
            it["point"] = pts.back();
            // 进程名可能到采样点里才出现，带上以更新图例
            if (pts.back().contains("name") && pts.back()["name"].is_string())
                it["label"] = labelOf(name);
        }
        else {
            it["point"] = nullptr;
        }
        items.push_back(std::move(it));
    }
    return json{{"items", items}};
}

// ------------------------------------------------------------------ 配置写操作

json parseSeriesArray(const json& p, std::map<std::string, SeriesCfg>& out, std::string& err) {
    if (!p.contains("series") || !p["series"].is_array()) {
        err = "缺少 series 配置数组";
        return fail(err);
    }
    out.clear();
    for (auto& r : p["series"]) {
        if (!r.is_object()) continue;
        std::string name = r.value("series", std::string());
        if (!validSeriesName(name)) {
            err = "不支持的指标: " + name;
            return fail(err);
        }
        SeriesCfg c;
        c.enabled = r.value("enabled", true) ? true : false;
        c.interval_sec = r.value("interval_sec", 5);
        c.points = r.value("points", 720);
        if (c.interval_sec < 1) c.interval_sec = 1;
        if (c.interval_sec > 300) c.interval_sec = 300;
        if (c.points < 60) c.points = 60;
        if (c.points > 86400) c.points = 86400;
        out[name] = c;
    }
    if ((int)out.size() > kMaxSeries) {
        err = "指标数量超过上限 " + std::to_string(kMaxSeries);
        return fail(err);
    }
    return json{{"ok", true}};
}

json doSetLocked(const json& p) {
    std::map<std::string, SeriesCfg> next;
    std::string err;
    json r = parseSeriesArray(p, next, err);
    if (!r.value("ok", false)) return r;
    applyConfigLocked(next);
    ++g_revision;
    if (!saveLocked()) return fail("保存采样配置失败");
    g_from_file = true;
    json d = configDataLocked();
    return json{{"ok", true}, {"data", d}};
}

json doUpdateLocked(const json& p) {
    std::string name = p.value("series", std::string());
    auto it = g_cfgs.find(name);
    if (it == g_cfgs.end()) return fail("指标不存在: " + name);
    std::map<std::string, SeriesCfg> next = g_cfgs;
    SeriesCfg& c = next[name];
    if (p.contains("enabled") && p["enabled"].is_boolean()) c.enabled = p["enabled"].get<bool>();
    if (p.contains("interval_sec") && p["interval_sec"].is_number()) {
        c.interval_sec = p["interval_sec"].get<int>();
        if (c.interval_sec < 1) c.interval_sec = 1;
        if (c.interval_sec > 300) c.interval_sec = 300;
    }
    if (p.contains("points") && p["points"].is_number()) {
        c.points = p["points"].get<int>();
        if (c.points < 60) c.points = 60;
        if (c.points > 86400) c.points = 86400;
    }
    applyConfigLocked(next);
    ++g_revision;
    if (!saveLocked()) return fail("保存采样配置失败");
    g_from_file = true;
    json d = configDataLocked();
    return json{{"ok", true}, {"data", d}};
}

json doAddLocked(const json& p) {
    std::vector<json> entries;
    if (p.contains("series") && p["series"].is_string()) {
        entries.push_back(json{{"series", p["series"]}});
    }
    else if (p.contains("items") && p["items"].is_array()) {
        for (auto& x : p["items"]) entries.push_back(x);
    }
    else {
        return fail("缺少要添加的指标");
    }
    std::map<std::string, SeriesCfg> next = g_cfgs;
    json added = json::array();
    for (auto& e : entries) {
        if (!e.is_object()) continue;
        std::string name = e.value("series", std::string());
        if (!validSeriesName(name)) return fail("不支持的指标: " + name);
        if (next.count(name)) continue;
        if ((int)next.size() >= kMaxSeries) return fail("指标数量超过上限 " + std::to_string(kMaxSeries));
        SeriesCfg c;
        c.enabled = e.value("enabled", true) ? true : false;
        c.interval_sec = e.value("interval_sec", 5);
        c.points = e.value("points", 720);
        if (c.interval_sec < 1) c.interval_sec = 1;
        if (c.interval_sec > 300) c.interval_sec = 300;
        if (c.points < 60) c.points = 60;
        if (c.points > 86400) c.points = 86400;
        next[name] = c;
        added.push_back(name);
    }
    if (!added.empty()) {
        applyConfigLocked(next);
        ++g_revision;
        if (!saveLocked()) return fail("保存采样配置失败");
        g_from_file = true;
    }
    json d = configDataLocked();
    d["added"] = added;
    return json{{"ok", true}, {"data", d}};
}

json doAddProcLocked(const json& p) {
    std::vector<std::pair<int, std::string>> req;
    if (p.contains("pid") && p["pid"].is_number()) {
        int pid = p["pid"].get<int>();
        if (p.contains("kinds") && p["kinds"].is_array()) {
            for (auto& k : p["kinds"]) {
                if (k.is_string()) req.push_back({pid, k.get<std::string>()});
            }
        }
        else if (p.contains("kind") && p["kind"].is_string()) {
            req.push_back({pid, p["kind"].get<std::string>()});
        }
    }
    else if (p.contains("items") && p["items"].is_array()) {
        for (auto& it : p["items"]) {
            if (!it.is_object()) continue;
            int pid = it.value("pid", 0);
            std::string kind = it.value("kind", std::string("cpu"));
            if (pid > 0) req.push_back({pid, kind});
        }
    }
    if (req.empty()) return fail("缺少 pid 或 kind");
    std::map<std::string, SeriesCfg> next = g_cfgs;
    json added = json::array();
    std::vector<std::string> labels;
    for (auto& rk : req) {
        if (rk.first <= 0) continue;
        if (rk.second != "cpu" && rk.second != "mem") return fail("不支持的进程指标类型: " + rk.second);
        std::string name = "proc:" + std::to_string(rk.first) + ":" + rk.second;
        if (next.count(name)) continue;
        if ((int)next.size() >= kMaxSeries) return fail("指标数量超过上限 " + std::to_string(kMaxSeries));
        SeriesCfg c;
        c.enabled = true;
        c.interval_sec = (int)kProcDefaultInterval;
        c.points = (int)kProcDefaultPoints;
        next[name] = c;
        added.push_back(name);
        labels.push_back(labelOf(name));
    }
    if (!added.empty()) {
        applyConfigLocked(next);
        ++g_revision;
        if (!saveLocked()) return fail("保存采样配置失败");
        g_from_file = true;
    }
    json d = configDataLocked();
    d["added"] = added;
    d["labels"] = labels;
    return json{{"ok", true}, {"data", d}};
}

json doRemoveLocked(const json& p) {
    std::string name = p.value("series", std::string());
    if (name.empty()) return fail("缺少 series");
    if (!g_cfgs.count(name)) return fail("指标不存在: " + name);
    std::map<std::string, SeriesCfg> next = g_cfgs;
    next.erase(name);
    applyConfigLocked(next);
    ++g_revision;
    if (!saveLocked()) return fail("保存采样配置失败");
    g_from_file = true;
    json d = configDataLocked();
    return json{{"ok", true}, {"data", d}};
}

const char* kOps = R"JSON([
 {"name":"about","title":"插件说明","write":false},
 {"name":"series_config","title":"采样配置","write":false},
 {"name":"series_points","title":"历史点位","write":false,"timeout_ms":9000},
 {"name":"series_latest","title":"最新点位","write":false},
 {"name":"candidates","title":"可添加指标","write":false},
 {"name":"proc_candidates","title":"进程候选","write":false,"timeout_ms":9000},
 {"name":"series_set","title":"保存采样配置","write":true,"timeout_ms":9000,"perm":"device.metrics.write"},
 {"name":"series_update","title":"修改采样项","write":true,"timeout_ms":9000,"perm":"device.metrics.write"},
 {"name":"series_add","title":"添加指标","write":true,"timeout_ms":9000,"perm":"device.metrics.write"},
 {"name":"series_add_proc","title":"添加进程指标","write":true,"timeout_ms":9000,"perm":"device.metrics.write"},
 {"name":"series_remove","title":"删除指标","write":true,"timeout_ms":9000,"perm":"device.metrics.write"}
])JSON";

const char* kUi = R"JSON({
 "schema_version": 3,
 "order": 80,
 "category": "快照",
 "title": "监控",
 "nav": [
  {
   "id": "curves",
   "label": "采样曲线",
   "cards": [
    {
     "id": "metrics-curves",
     "type": "chart",
     "title": "采样曲线",
     "sub": "选择指标查看采样点；曲线选择只保存在本机；采样启停/参数在「采样配置」",
     "config_op": "series_config",
     "points_op": "series_points",
     "latest_op": "series_latest",
     "refresh_ms": 2000,
     "selectable": true,
     "multi_select": true,
     "storage_key": "rtunnel.device.series",
     "readonly_local": true
    }
   ]
  },
  {
   "id": "config",
   "label": "采样配置",
   "cards": [
    {
     "id": "metrics-series",
     "type": "table",
     "title": "采样配置",
     "sub": "修改采样间隔、保留点数或启停指标；写入后立即生效",
     "load": "series_config",
     "data_path": "items",
     "page_size": 10,
     "readonly_local": true,
     "columns": [
      {
       "key": "label",
       "label": "指标",
       "min_width": 160
      },
      {
       "key": "series",
       "label": "标识",
       "min_width": 140,
       "format": "mono",
       "phone_hide": true
      },
      {
       "key": "interval_text",
       "label": "间隔",
       "width": 80
      },
      {
       "key": "keep_text",
       "label": "保留",
       "min_width": 150
      },
      {
       "key": "enabled",
       "label": "启用",
       "width": 76,
       "format": "tag"
      }
     ],
     "empty": "暂无采样配置",
     "actions": [
      {
       "label": "停用",
       "op": "series_update",
       "params": {
        "series": "$row.series",
        "enabled": false
       },
       "when": {
        "field": "enabled",
        "equals": true
       }
      },
      {
       "label": "启用",
       "op": "series_update",
       "params": {
        "series": "$row.series",
        "enabled": true
       },
       "when": {
        "field": "enabled",
        "equals": false
       }
      },
      {
       "label": "删除",
       "op": "series_remove",
       "params": {
        "series": "$row.series"
       },
       "danger": true,
       "confirm": "确定删除指标 $row.label？该指标的采样缓存会立即释放。"
      }
     ],
     "row_edit": {
      "op": "series_update",
      "title": "修改采样参数",
      "params": {
       "series": "$row.series"
      },
      "fields": [
       {
        "key": "interval_sec",
        "label": "采样间隔",
        "type": "number",
        "min": 1,
        "max": 300,
        "required": true
       },
       {
        "key": "points",
        "label": "保留点数",
        "type": "number",
        "min": 60,
        "max": 86400,
        "required": true
       }
      ]
     }
    },
    {
     "id": "metrics-add",
     "type": "table",
     "title": "可添加指标",
     "sub": "系统指标、网卡流量与串口流量；默认收起，展开后点行内「添加」",
     "load": "candidates",
     "data_path": "items",
     "page_size": 10,
     "readonly_local": true,
     "columns": [
      {
       "key": "label",
       "label": "指标",
       "min_width": 160
      },
      {
       "key": "series",
       "label": "标识",
       "min_width": 150,
       "format": "mono",
       "phone_hide": true
      },
      {
       "key": "kind",
       "label": "类型",
       "width": 86
      }
     ],
     "empty": "没有可添加的指标",
     "actions": [
      {
       "label": "添加",
       "op": "series_add",
       "params": {
        "series": "$row.series"
       },
       "success": "已添加指标"
      }
     ],
     "collapsible": true,
     "default_collapsed": true,
     "expand_text": "展开添加",
     "collapse_text": "收起"
    },
    {
     "id": "metrics-procs",
     "type": "table",
     "title": "添加进程指标",
     "sub": "采样间隔 1 秒、保留 30 分钟，CPU 为整机占比；默认收起，展开后搜索并加入",
     "load": "proc_candidates",
     "data_path": "items",
     "page_size": 10,
     "refresh_ms": 5000,
     "readonly_local": true,
     "search": {
      "key": "q",
      "server": true,
      "placeholder": "搜索进程名或 PID"
     },
     "columns": [
      {
       "key": "pid",
       "label": "PID",
       "width": 80,
       "align": "right"
      },
      {
       "key": "comm",
       "label": "进程",
       "min_width": 150
      },
      {
       "key": "user",
       "label": "用户",
       "width": 96,
       "phone_hide": true
      },
      {
       "key": "cpu_pct",
       "label": "CPU（整机）",
       "width": 100,
       "align": "right",
       "format": "percent"
      },
      {
       "key": "rss_kb",
       "label": "内存",
       "width": 100,
       "align": "right",
       "format": "kbytes"
      }
     ],
     "empty": "没有匹配的进程",
     "actions": [
      {
       "label": "加入 CPU",
       "op": "series_add_proc",
       "params": {
        "pid": "$row.pid",
        "kinds": [
         "cpu"
        ]
       },
       "when": {
        "field": "added_cpu",
        "equals": false
       }
      },
      {
       "label": "加入内存",
       "op": "series_add_proc",
       "params": {
        "pid": "$row.pid",
        "kinds": [
         "mem"
        ]
       },
       "when": {
        "field": "added_mem",
        "equals": false
       }
      }
     ],
     "collapsible": true,
     "default_collapsed": true,
     "expand_text": "展开添加",
     "collapse_text": "收起"
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysinfo_metrics::id,
        rt_plugin_meta_sysinfo_metrics::name,
        rt_plugin_meta_sysinfo_metrics::version,
        rt_plugin_meta_sysinfo_metrics::description,
    kUi,
    kOps,
    rt_plugin_meta_sysinfo_metrics::arch,
    nullptr,
    rt_plugin_meta_sysinfo_metrics::default_enabled,
    __DATE__,
};

json runPlugin(const std::string& op, const json& p) {
    if (op == "about") {
        return json{{"ok", true},
                    {"data", json{{"text",
                                   "监控采样配置与历史点位由插件保存：配置写入插件数据目录 series.json，"
                                   "重启与插件升级后保留；支持系统、进程、网卡和串口指标。"}}}};
    }
    if (op == "series_config") {
        std::lock_guard<std::mutex> lk(g_mu);
        return json{{"ok", true}, {"data", configDataLocked()}};
    }
    if (op == "series_points") {
        std::lock_guard<std::mutex> lk(g_mu);
        return json{{"ok", true}, {"data", queryPointsLocked(p)}};
    }
    if (op == "series_latest") {
        std::lock_guard<std::mutex> lk(g_mu);
        return json{{"ok", true}, {"data", latestLocked(p)}};
    }
    if (op == "candidates") {
        std::lock_guard<std::mutex> lk(g_mu);
        return json{{"ok", true}, {"data", json{{"items", candidatesLocked()}}}};
    }
    if (op == "proc_candidates") {
        std::lock_guard<std::mutex> lk(g_mu);
        return json{{"ok", true}, {"data", procCandidatesLocked(p)}};
    }
    if (op == "series_set") {
        std::lock_guard<std::mutex> lk(g_mu);
        return doSetLocked(p);
    }
    if (op == "series_update") {
        std::lock_guard<std::mutex> lk(g_mu);
        return doUpdateLocked(p);
    }
    if (op == "series_add") {
        std::lock_guard<std::mutex> lk(g_mu);
        return doAddLocked(p);
    }
    if (op == "series_add_proc") {
        std::lock_guard<std::mutex> lk(g_mu);
        return doAddProcLocked(p);
    }
    if (op == "series_remove") {
        std::lock_guard<std::mutex> lk(g_mu);
        return doRemoveLocked(p);
    }
    return fail("不支持的操作: " + op);
}

} // namespace

RT_PLUGIN_INVOKE(runPlugin, "监控插件返回异常")

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_host = host;
    g_data_dir = (host && host->data_dir) ? host->data_dir() : "";
    g_state_file = g_data_dir.empty() ? std::string() : g_data_dir + "/series.json";
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_stop = false;
        loadStateLocked();
    }
    if (g_thread.joinable()) g_thread.join();
    g_thread = std::thread(samplingLoop);
    hostLog(1, "sysinfo-metrics 已加载");
    return 0;
}

__attribute__((visibility("default"))) void rt_plugin_shutdown(void) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_stop = true;
    }
    g_cv.notify_all();
    if (g_thread.joinable()) g_thread.join();
}

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"
