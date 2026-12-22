#include "relay/plugin_host.hpp"

#include "plugin/plugin_host.hpp"
#include "common/logging.hpp"
#include "hversion.h"

#include <cstdlib>
#include <mutex>
#include <string>

#include <sys/utsname.h>

namespace relayplug {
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

} // namespace

void init(const std::string& state_dir) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_inited) return;
    std::string dir = state_dir.empty() ? std::string(".") : state_dir;
    const char* env_dir = getenv("RTUNNEL_RELAY_PLUGIN_DIR");
    if (env_dir && *env_dir) dir = env_dir;
    rtplug::Config cfg;
    cfg.kind = "relay";
    cfg.primary_dir = dir + "/plugins";
    cfg.state_file = dir + "/plugins.json";
    cfg.host_version = hv_version();
    cfg.arch = hostArch();
    cfg.on_demand = true;
    cfg.idle_ttl_ms = envLongLong("RTUNNEL_RELAY_PLUGIN_IDLE_TTL_MS", 300000);
    cfg.allow_stream = false;
    rtplug::init(cfg);
    g_inited = true;
    logf_("[relay-plugin] host ready: dir=%s version=%s arch=%s idle_ttl_ms=%lld",
          dir.c_str(), cfg.host_version.c_str(), cfg.arch.c_str(), cfg.idle_ttl_ms);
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

} // namespace relayplug
