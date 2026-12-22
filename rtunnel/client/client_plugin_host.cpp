#include "client_plugin_host.hpp"

#include "plugin/plugin_host.hpp"
#include "common/logging.hpp"
#include "hversion.h"

#include <cstdlib>
#include <mutex>
#include <string>

#include <sys/utsname.h>

namespace clientplug {
namespace {

bool g_inited = false;
std::mutex g_mu;

std::string hostArch() {
    struct utsname u {};
    if (uname(&u) != 0) return std::string();
    std::string m = u.machine;
    if (m == "x86_64" || m == "amd64") return "x86_64";
    if (m == "aarch64" || m == "arm64") return "aarch64";
    if (m.rfind("armv7", 0) == 0) return "armv7l";
    if (m == "i686" || m == "i386") return "i386";
    return m;
}

long long envLongLong(const char* name, long long def) {
    const char* v = getenv(name);
    if (!v || !*v) return def;
    char* end = nullptr;
    long long n = strtoll(v, &end, 10);
    if (!end || *end != '\0') return def;
    return n;
}

std::string parentDir(const std::string& path) {
    size_t pos = path.find_last_of('/');
    if (pos == std::string::npos) return std::string(".");
    if (pos == 0) return std::string("/");
    return path.substr(0, pos);
}

} // namespace

std::string defaultDir() {
    const char* env_dir = getenv("RTUNNEL_CLIENT_PLUGIN_DIR");
    if (env_dir && *env_dir) return env_dir;
    const char* home = getenv("HOME");
    std::string h = (home && *home) ? home : ".";
    return h + "/.rtunnel/plugins";
}

void init(const std::string& plugin_dir) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_inited) return;
    std::string dir = plugin_dir.empty() ? defaultDir() : plugin_dir;
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    rtplug::Config cfg;
    cfg.kind = "client";
    cfg.primary_dir = dir;
    cfg.state_file = parentDir(dir) + "/plugins.json";
    cfg.host_version = hv_version();
    cfg.arch = hostArch();
    cfg.on_demand = true;
    cfg.idle_ttl_ms = envLongLong("RTUNNEL_CLIENT_PLUGIN_IDLE_TTL_MS", 300000);
    cfg.allow_stream = false;
    rtplug::init(cfg);
    g_inited = true;
    logf_("[client-plugin] host ready: dir=%s state=%s version=%s arch=%s idle_ttl_ms=%lld",
          cfg.primary_dir.c_str(), cfg.state_file.c_str(), cfg.host_version.c_str(),
          cfg.arch.c_str(), cfg.idle_ttl_ms);
}

int reapIdle() {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_inited) return 0;
    }
    return rtplug::reapIdle();
}

void shutdown() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_inited = false;
}

} // namespace clientplug
