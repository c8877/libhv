// agent 插件运行时。实现说明见 docs/design/agent-plugins.md。
#include "plugin_manager.hpp"

#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "../root_helper.hpp"
#include "rt_plugin.h"

#include <dlfcn.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using nlohmann::json;

namespace rtplug {
namespace {

const size_t kMaxPluginBytes = 16u * 1024u * 1024u;
const size_t kMaxResultBytes = 8u * 1024u * 1024u;
const int kUnloadWaitMs = 5000;

struct Entry {
    PluginInfo info;
    void* handle = nullptr;
    rt_plugin_invoke_fn invoke = nullptr;
    rt_plugin_free_fn freefn = nullptr;
    rt_plugin_shutdown_fn shutdown = nullptr;
    std::mutex mu;
    std::condition_variable cv;
    int inflight = 0;
    bool dropping = false;
};

Config g_cfg;
bool g_inited = false;
std::mutex g_mu;
std::map<std::string, std::shared_ptr<Entry>> g_entries;

long long nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool mkdirs(const std::string& path) {
    if (path.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= path.size()) {
        size_t slash = path.find('/', i);
        std::string part = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (!part.empty()) {
            if (cur.size() > 1 && cur.back() == '/') cur.pop_back();
            cur += "/" + part;
            if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return true;
}

std::string dirOf(const std::string& path) {
    size_t p = path.find_last_of('/');
    return p == std::string::npos ? std::string(".") : path.substr(0, p);
}

std::string baseOf(const std::string& path) {
    size_t p = path.find_last_of('/');
    return p == std::string::npos ? path : path.substr(p + 1);
}

bool isFile(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool isDir(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool writeAll(const std::string& path, const std::string& data) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = write(fd, data.data() + off, data.size() - off);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        close(fd);
        return false;
    }
    if (fsync(fd) != 0) {
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

void rmrf(const std::string& path) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = opendir(path.c_str());
        if (!d) return;
        struct dirent* de;
        while ((de = readdir(d)) != nullptr) {
            std::string n = de->d_name;
            if (n == "." || n == "..") continue;
            rmrf(path + "/" + n);
        }
        closedir(d);
        rmdir(path.c_str());
        return;
    }
    unlink(path.c_str());
}

std::string readFileText(const std::string& path, size_t max) {
    std::string out;
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return out;
    char buf[4096];
    while (!feof(fp) && out.size() < max) {
        size_t n = fread(buf, 1, sizeof buf, fp);
        if (n == 0) break;
        out.append(buf, n);
    }
    fclose(fp);
    if (out.size() > max) out.resize(max);
    return out;
}

bool parseOps(const std::string& text, std::vector<OpInfo>& out, std::string& err) {
    out.clear();
    if (text.empty()) return true;
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_array()) {
        err = "ops_json 不是数组";
        return false;
    }
    for (auto& it : j) {
        if (!it.is_object()) {
            err = "ops_json 的条目不是对象";
            return false;
        }
        OpInfo o;
        o.name = it.value("name", std::string());
        o.title = it.value("title", o.name);
        o.write = it.value("write", false);
        o.timeout_ms = it.value("timeout_ms", 9000);
        if (o.name.empty() || o.name.size() > 64) {
            err = "ops_json 里有空的 op 名";
            return false;
        }
        for (char c : o.name) {
            if (!(c == '.' || c == '_' || c == '-' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z'))) {
                err = "op 名只能包含字母数字和 ._-";
                return false;
            }
        }
        if (o.timeout_ms < 500) o.timeout_ms = 500;
        if (o.timeout_ms > 120000) o.timeout_ms = 120000;
        out.push_back(o);
    }
    return true;
}

// 只读取描述符，不调用 init；用于安装校验与未加载插件的展示。
bool probe(const std::string& path, PluginInfo& info, std::string& err) {
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        err = std::string("dlopen 失败: ") + dlerror();
        return false;
    }
    auto entry = (rt_plugin_entry_fn)dlsym(h, "rt_plugin_entry");
    if (!entry) {
        err = "缺少 rt_plugin_entry";
        dlclose(h);
        return false;
    }
    const rt_plugin_desc* d = entry();
    if (!d || d->abi != RT_PLUGIN_ABI) {
        err = "插件 ABI 不兼容";
        dlclose(h);
        return false;
    }
    info.id = d->id ? d->id : "";
    info.name = d->name ? d->name : info.id;
    info.version = d->version ? d->version : "";
    info.description = d->description ? d->description : "";
    info.ui_json = d->ui_json ? d->ui_json : "";
    err.clear();
    if (!parseOps(d->ops_json ? d->ops_json : "", info.ops, err)) {
        dlclose(h);
        return false;
    }
    if (info.ui_json.size() > 256 * 1024) {
        err = "ui_json 超过 256KB";
        dlclose(h);
        return false;
    }
    dlclose(h);
    return true;
}

json loadState() {
    if (g_cfg.state_file.empty()) return json::object();
    std::string text = readFileText(g_cfg.state_file, 1 << 20);
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return json::object();
    return j;
}

void saveStateLocked() {
    if (g_cfg.state_file.empty()) return;
    json out = json::object();
    for (auto& kv : g_entries) {
        const PluginInfo& i = kv.second->info;
        json e;
        e["builtin"] = i.builtin;
        e["enabled"] = i.enabled;
        e["name"] = i.name;
        e["version"] = i.version;
        e["path"] = i.path;
        e["sha256"] = i.sha256;
        e["installed_at"] = i.installed_at;
        if (!i.error.empty()) e["error"] = i.error;
        out[i.id] = e;
    }
    mkdirs(dirOf(g_cfg.state_file));
    std::string tmp = g_cfg.state_file + ".tmp";
    if (!writeAll(tmp, out.dump(2))) {
        logf_w_("[plugin] 写入状态文件失败: %s", g_cfg.state_file.c_str());
        return;
    }
    if (rename(tmp.c_str(), g_cfg.state_file.c_str()) != 0)
        logf_w_("[plugin] 替换状态文件失败: %s", strerror(errno));
}

thread_local std::string threadRootResult;
thread_local std::string tlsDataDir;

const char* hostRootCallCb(const char* op, const char* params, int timeout_ms) {
    if (!op) return "{\"ok\":false,\"error\":\"bad op\"}";
    json p = params ? json::parse(params, nullptr, false) : json::object();
    if (p.is_discarded() || !p.is_object()) p = json::object();
    (void)timeout_ms;
    std::string err;
    json r = rtsysop::callRootHelper(op, p, err);
    if (r.is_null()) r = json{{"ok", false}, {"error", err}};
    threadRootResult = r.dump();
    return threadRootResult.c_str();
}

void hostLog(int level, const char* msg) {
    const char* m = msg ? msg : "";
    if (level <= 0)
        logf_d_("[plugin] %s", m);
    else if (level == 1)
        logf_("[plugin] %s", m);
    else if (level == 2)
        logf_w_("[plugin] %s", m);
    else
        logf_e_("[plugin] %s", m);
}

const char* hostDataDir() { return tlsDataDir.c_str(); }

const char* hostAgentVersion() {
    return g_cfg.agent_version.c_str();
}

rt_host_api makeHostApi() {
    rt_host_api api;
    memset(&api, 0, sizeof api);
    api.size = (int)sizeof(api);
    api.root_call = hostRootCallCb;
    api.log = hostLog;
    api.data_dir = hostDataDir;
    api.agent_version = hostAgentVersion;
    return api;
}

std::string pluginDataDir(const std::string& id) {
    std::string etc = dirOf(g_cfg.state_file);
    return etc + "/plugins/" + id;
}

bool doLoad(const std::string& id, std::shared_ptr<Entry> e, std::string& err) {
    std::lock_guard<std::mutex> lk(e->mu);
    if (e->info.loaded) return true;
    if (e->info.path.empty() || !isFile(e->info.path)) {
        err = "插件文件不存在";
        e->info.error = err;
        return false;
    }
    void* h = dlopen(e->info.path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        err = std::string("dlopen 失败: ") + dlerror();
        e->info.error = err;
        return false;
    }
    auto entry = (rt_plugin_entry_fn)dlsym(h, "rt_plugin_entry");
    auto invoke = (rt_plugin_invoke_fn)dlsym(h, "rt_plugin_invoke");
    auto freefn = (rt_plugin_free_fn)dlsym(h, "rt_plugin_free");
    auto initfn = (rt_plugin_init_fn)dlsym(h, "rt_plugin_init");
    auto shutdown = (rt_plugin_shutdown_fn)dlsym(h, "rt_plugin_shutdown");
    if (!entry || !invoke || !freefn) {
        err = "缺少 rt_plugin_entry / rt_plugin_invoke / rt_plugin_free";
        dlclose(h);
        e->info.error = err;
        return false;
    }
    const rt_plugin_desc* d = entry();
    if (!d || d->abi != RT_PLUGIN_ABI) {
        err = "插件 ABI 不兼容";
        dlclose(h);
        e->info.error = err;
        return false;
    }
    if (!d->id || id != d->id) {
        err = "插件声明 id 与安装目录不一致";
        dlclose(h);
        e->info.error = err;
        return false;
    }
    PluginInfo ni = e->info;
    ni.name = d->name ? d->name : ni.id;
    ni.version = d->version ? d->version : "";
    ni.description = d->description ? d->description : "";
    ni.ui_json = d->ui_json ? d->ui_json : "";
    if (!parseOps(d->ops_json ? d->ops_json : "", ni.ops, err)) {
        dlclose(h);
        e->info.error = err;
        return false;
    }
    if (initfn) {
        rt_host_api api = makeHostApi();
        tlsDataDir = pluginDataDir(id);
        mkdirs(tlsDataDir);
        int rc = initfn(&api);
        if (rc != 0) {
            err = "rt_plugin_init 返回 " + std::to_string(rc);
            dlclose(h);
            e->info.error = err;
            return false;
        }
    }
    e->handle = h;
    e->invoke = invoke;
    e->freefn = freefn;
    e->shutdown = shutdown;
    e->info = ni;
    e->info.loaded = true;
    e->info.error.clear();
    logf_("[plugin] 已加载 %s %s", id.c_str(), e->info.version.c_str());
    return true;
}

void doUnload(std::shared_ptr<Entry> e) {
    std::unique_lock<std::mutex> lk(e->mu);
    if (!e->info.loaded) {
        e->dropping = false;
        return;
    }
    e->dropping = true;
    if (e->cv.wait_for(lk, std::chrono::milliseconds(kUnloadWaitMs), [&] { return e->inflight == 0; })) {
        if (e->shutdown) e->shutdown();
        if (e->handle) dlclose(e->handle);
        e->handle = nullptr;
        e->invoke = nullptr;
        e->freefn = nullptr;
        e->shutdown = nullptr;
        e->info.loaded = false;
        logf_("[plugin] 已卸载 %s", e->info.id.c_str());
    }
    e->dropping = false;
    e->cv.notify_all();
}

std::shared_ptr<Entry> findEntry(const std::string& id) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_entries.find(id);
    return it == g_entries.end() ? nullptr : it->second;
}

// 扫描一个插件目录，返回 id -> 文件路径。
std::map<std::string, std::string> scanDir(const std::string& dir) {
    std::map<std::string, std::string> out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        std::string id = de->d_name;
        if (id == "." || id == ".." || !validId(id)) continue;
        std::string path = dir + "/" + id + "/lib" + id + ".so";
        if (isFile(path)) out[id] = path;
    }
    closedir(d);
    return out;
}

void scanLocked() {
    json state = loadState();
    std::map<std::string, std::string> files;
    std::map<std::string, bool> builtin;
    for (auto& kv : scanDir(g_cfg.primary_dir)) {
        files[kv.first] = kv.second;
        builtin[kv.first] = false;
    }
    for (auto& dir : g_cfg.bundled_dirs) {
        for (auto& kv : scanDir(dir)) {
            if (files.count(kv.first)) continue;
            files[kv.first] = kv.second;
            builtin[kv.first] = true;
        }
    }
    // 状态文件里有、但目录里已经删掉的条目：保留为错误条目，方便界面看到并删除。
    for (auto it = state.begin(); it != state.end(); ++it) {
        if (!files.count(it.key())) {
            std::string p = it.value().value("path", std::string());
            if (!p.empty()) files[it.key()] = p;
        }
    }

    std::vector<std::string> load_now;
    for (auto& kv : files) {
        const std::string& id = kv.first;
        auto e = g_entries.count(id) ? g_entries[id] : nullptr;
        if (!e) {
            e = std::make_shared<Entry>();
            e->info.id = id;
            g_entries[id] = e;
        }
        if (e->info.loaded) continue;
        std::unique_lock<std::mutex> elk(e->mu);
        e->info.path = kv.second;
        e->info.builtin = builtin[id];
        e->info.sha256 = isFile(kv.second) ? rtutil::sha256File(kv.second) : "";
        bool has_state = state.contains(id) && state[id].is_object();
        if (has_state) {
            json& s = state[id];
            e->info.enabled = s.value("enabled", true);
            e->info.name = s.value("name", e->info.name);
            e->info.version = s.value("version", e->info.version);
            e->info.installed_at = s.value("installed_at", 0LL);
            e->info.error = s.value("error", std::string());
        } else {
            e->info.enabled = true;
            e->info.installed_at = nowMs();
        }
        if (e->info.name.empty()) e->info.name = id;
        // 描述符用于界面展示与 op 白名单；即使 disabled 也读一次（不调用 init）。
        std::string perr;
        PluginInfo probed = e->info;
        if (isFile(e->info.path) && probe(e->info.path, probed, perr)) {
            probed.enabled = e->info.enabled;
            probed.builtin = e->info.builtin;
            probed.path = e->info.path;
            probed.sha256 = e->info.sha256;
            probed.installed_at = e->info.installed_at;
            e->info = probed;
        } else if (!perr.empty()) {
            e->info.error = perr;
        }
        if (e->info.enabled) load_now.push_back(id);
        elk.unlock();
    }

    // 不在目录里也不在状态里的历史条目清掉
    for (auto it = g_entries.begin(); it != g_entries.end();) {
        if (!files.count(it->first) && !it->second->info.loaded) it = g_entries.erase(it);
        else ++it;
    }
    saveStateLocked();
    for (auto& id : load_now) {
        auto e = g_entries[id];
        std::string err;
        if (!doLoad(id, e, err)) logf_w_("[plugin] 加载 %s 失败: %s", id.c_str(), err.c_str());
    }
    saveStateLocked();
}

bool copyInfo(const std::shared_ptr<Entry>& e, PluginInfo& out) {
    std::lock_guard<std::mutex> lk(e->mu);
    out = e->info;
    return true;
}

} // namespace

bool validId(const std::string& id) {
    if (id.size() < 2 || id.size() > 32) return false;
    if (!((id[0] >= 'a' && id[0] <= 'z'))) return false;
    for (char c : id) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') continue;
        return false;
    }
    return true;
}

void init(const Config& cfg) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_cfg = cfg;
    if (g_cfg.primary_dir.empty()) g_cfg.primary_dir = "/opt/data/plugins";
    mkdirs(g_cfg.primary_dir);
    if (g_cfg.state_file.empty()) g_cfg.state_file = "/opt/data/etc/plugins.json";
    mkdirs(dirOf(g_cfg.state_file));
    g_inited = true;
    scanLocked();
}

void rescan() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_inited) return;
    scanLocked();
}

std::vector<PluginInfo> list() {
    std::vector<PluginInfo> out;
    std::lock_guard<std::mutex> lk(g_mu);
    for (auto& kv : g_entries) {
        PluginInfo i;
        copyInfo(kv.second, i);
        out.push_back(i);
    }
    std::sort(out.begin(), out.end(), [](const PluginInfo& a, const PluginInfo& b) { return a.id < b.id; });
    return out;
}

bool get(const std::string& id, PluginInfo& out) {
    auto e = findEntry(id);
    if (!e) return false;
    copyInfo(e, out);
    return true;
}

bool opInfo(const std::string& id, const std::string& op, OpInfo& out) {
    auto e = findEntry(id);
    if (!e) return false;
    std::lock_guard<std::mutex> lk(e->mu);
    for (auto& o : e->info.ops) {
        if (o.name == op) {
            out = o;
            return true;
        }
    }
    return false;
}

std::string schema(const std::string& id) {
    auto e = findEntry(id);
    if (!e) return "";
    std::lock_guard<std::mutex> lk(e->mu);
    return e->info.ui_json;
}

CallResult call(const std::string& id, const std::string& op, const std::string& params_json) {
    CallResult r;
    auto e = findEntry(id);
    if (!e) {
        r.body = json{{"ok", false}, {"error", "插件不存在"}}.dump();
        return r;
    }
    bool declared = false;
    {
        std::lock_guard<std::mutex> lk(e->mu);
        if (!e->info.loaded || e->dropping) {
            r.body = json{{"ok", false}, {"error", e->info.error.empty() ? "插件未加载" : e->info.error}}.dump();
            return r;
        }
        for (auto& o : e->info.ops) {
            if (o.name == op) {
                declared = true;
                break;
            }
        }
    }
    if (!declared) {
        r.body = json{{"ok", false}, {"error", "插件未声明该操作: " + op}}.dump();
        return r;
    }

    rt_plugin_invoke_fn invoke = nullptr;
    rt_plugin_free_fn freefn = nullptr;
    {
        std::unique_lock<std::mutex> lk(e->mu);
        if (!e->info.loaded || e->dropping) {
            r.body = json{{"ok", false}, {"error", "插件未加载"}}.dump();
            return r;
        }
        invoke = e->invoke;
        freefn = e->freefn;
        ++e->inflight;
    }
    tlsDataDir = pluginDataDir(id);
    char* out = invoke(op.c_str(), params_json.c_str());
    {
        std::lock_guard<std::mutex> lk(e->mu);
        --e->inflight;
        e->cv.notify_all();
    }
    if (!out) {
        r.body = json{{"ok", false}, {"error", "插件没有返回结果"}}.dump();
        return r;
    }
    std::string body(out);
    freefn(out);
    if (body.size() > kMaxResultBytes) {
        r.body = json{{"ok", false}, {"error", "插件返回结果过大"}}.dump();
        return r;
    }
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        r.body = json{{"ok", false}, {"error", "插件返回了非法 JSON"}}.dump();
        return r;
    }
    r.ok = j.value("ok", false);
    r.body = std::move(body);
    return r;
}

bool install(const std::string& filename, const std::string& data, std::string& err) {
    if (data.size() < 4 || data.compare(0, 4, "\x7f" "ELF") != 0) {
        err = "不是 ELF 文件";
        return false;
    }
    if (data.size() > kMaxPluginBytes) {
        err = "插件超过 16MB";
        return false;
    }
    std::string base = baseOf(filename);
    if (base.size() < 8 || base.compare(0, 3, "lib") != 0 || !endsWith(base, ".so")) {
        err = "文件名必须是 lib<id>.so";
        return false;
    }
    std::string id = base.substr(3, base.size() - 3 - 3);
    if (!validId(id)) {
        err = "插件 id 不合法（小写字母开头，2-32 位，允许 a-z0-9_-）";
        return false;
    }
    std::string dir = g_cfg.primary_dir + "/" + id;
    if (!mkdirs(dir)) {
        err = "创建插件目录失败: " + dir;
        return false;
    }
    std::string tmp = dir + "/.tmp." + std::to_string(getpid()) + ".so";
    std::string final_path = dir + "/lib" + id + ".so";
    if (!writeAll(tmp, data)) {
        unlink(tmp.c_str());
        err = "写入插件文件失败";
        return false;
    }
    chmod(tmp.c_str(), 0755);
    PluginInfo probed;
    std::string perr;
    if (!probe(tmp, probed, perr) || probed.id != id) {
        unlink(tmp.c_str());
        err = perr.empty() ? "插件声明 id 与文件名不一致" : perr;
        return false;
    }
    // 已加载的旧版本先卸载，避免 rename 后旧映射继续指向被替换的 inode。
    auto old = findEntry(id);
    if (old && old->info.loaded) {
        doUnload(old);
        std::lock_guard<std::mutex> lk(old->mu);
        if (old->info.loaded) {
            unlink(tmp.c_str());
            err = "旧版本仍在使用，稍后重试";
            return false;
        }
    }
    if (rename(tmp.c_str(), final_path.c_str()) != 0) {
        unlink(tmp.c_str());
        err = std::string("替换插件失败: ") + strerror(errno);
        return false;
    }
    std::lock_guard<std::mutex> lk(g_mu);
    auto e = g_entries.count(id) ? g_entries[id] : nullptr;
    if (!e) {
        e = std::make_shared<Entry>();
        e->info.id = id;
        g_entries[id] = e;
    }
    e->info.path = final_path;
    e->info.name = probed.name;
    e->info.version = probed.version;
    e->info.description = probed.description;
    e->info.ui_json = probed.ui_json;
    e->info.ops = probed.ops;
    e->info.sha256 = rtutil::sha256File(final_path);
    e->info.installed_at = nowMs();
    e->info.enabled = true;
    e->info.builtin = false;
    e->info.error.clear();
    saveStateLocked();
    std::string lerr;
    if (!doLoad(id, e, lerr)) logf_w_("[plugin] 安装后加载 %s 失败: %s", id.c_str(), lerr.c_str());
    return true;
}

bool load(const std::string& id, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在";
        return false;
    }
    bool ok = doLoad(id, e, err);
    {
        std::lock_guard<std::mutex> lk(e->mu);
        e->info.enabled = ok;
    }
    std::lock_guard<std::mutex> lk(g_mu);
    saveStateLocked();
    return ok;
}

bool unload(const std::string& id, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在";
        return false;
    }
    doUnload(e);
    {
        std::lock_guard<std::mutex> lk(e->mu);
        if (e->info.loaded) {
            err = "仍有调用未返回，稍后重试";
            return false;
        }
        e->info.enabled = false;
    }
    std::lock_guard<std::mutex> lk(g_mu);
    saveStateLocked();
    return true;
}

bool reload(const std::string& id, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在";
        return false;
    }
    doUnload(e);
    {
        std::lock_guard<std::mutex> lk(e->mu);
        if (e->info.loaded) {
            err = "仍有调用未返回，稍后重试";
            return false;
        }
    }
    bool ok = doLoad(id, e, err);
    std::lock_guard<std::mutex> lk(g_mu);
    saveStateLocked();
    return ok;
}

bool remove(const std::string& id, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在";
        return false;
    }
    if (e->info.builtin) {
        err = "随包插件不能删除，可先卸载";
        return false;
    }
    doUnload(e);
    {
        std::lock_guard<std::mutex> lk(e->mu);
        if (e->info.loaded) {
            err = "仍有调用未返回，稍后重试";
            return false;
        }
    }
    std::lock_guard<std::mutex> lk(g_mu);
    rmrf(g_cfg.primary_dir + "/" + id);
    g_entries.erase(id);
    // 删掉现场安装的版本后，随包版本可能还在同一 id 下，立刻重新扫描回落，
    // 否则界面会显示「插件不存在」直到下次重启。
    scanLocked();
    return true;
}

std::string hostRootCall(const std::string& op, const std::string& params_json, int timeout_ms) {
    const char* r = hostRootCallCb(op.c_str(), params_json.c_str(), timeout_ms);
    return r ? std::string(r) : std::string("{\"ok\":false,\"error\":\"root helper unavailable\"}");
}

} // namespace rtplug
