// 统一插件宿主运行时：agent / relay / client 共用。实现说明见 docs/design/plugin-center.md
// 与 docs/design/agent-plugins.md。
//
// 版本化布局：
//   <primary>/<id>/versions/<ver>/{lib<id>.so,plugin.json,README.md}
//   <primary>/<id>/current -> versions/<ver>
// 随包插件布局是 <bundled>/<id>/{lib<id>.so,plugin.json,README.md}（单版本，builtin），可被现场版本覆盖。
// 回滚 = 把 current 指回上一个可用版本并重载，文件都保留。
#include "plugin_host.hpp"

#include "common/gzip_util.hpp"
#include "common/fs_util.hpp"
#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "rt_plugin.h"

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <set>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

using nlohmann::json;

namespace rtplug {
namespace {

const size_t kMaxPluginBytes = 32u * 1024u * 1024u;
const size_t kMaxResultBytes = 8u * 1024u * 1024u;
const size_t kMaxDocBytes = 512u * 1024u;
const size_t kMaxPackageBytes = 64u * 1024u * 1024u;
const int kUnloadWaitMs = 5000;
// 每个插件只保留最新 3 个现场版本（当前/上一个始终保留），避免设备版本目录无限增长。
const int kKeepVersions = 3;

struct Entry {
    PluginInfo info;
    std::map<std::string, PluginVersion> versions;  // version -> 元数据
    std::string doc_md;                             // 当前版本 README
    void* handle = nullptr;
    rt_plugin_invoke_fn invoke = nullptr;
    rt_plugin_stream_fn streamfn = nullptr;
    rt_plugin_free_fn freefn = nullptr;
    rt_plugin_shutdown_fn shutdown = nullptr;
    rt_plugin_busy_fn busyfn = nullptr;
    std::mutex mu;
    std::condition_variable cv;
    int inflight = 0;
    int pins = 0;               // 插件流打开期间的常驻引用
    long long lease_until_ms = 0;  // 页面/relay 租约到期时间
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

// 版本比较：按 . 与 - 分段，数字段按数值比，其余按字典序；无法比较时按字符串。
int cmpVersion(const std::string& a, const std::string& b) {
    auto split = [](const std::string& s) {
        std::vector<std::string> out;
        std::string cur;
        for (char c : s) {
            if (c == '.' || c == '-' || c == '+') {
                out.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        out.push_back(cur);
        return out;
    };
    std::vector<std::string> va = split(a), vb = split(b);
    size_t n = std::max(va.size(), vb.size());
    for (size_t i = 0; i < n; ++i) {
        std::string x = i < va.size() ? va[i] : "0";
        std::string y = i < vb.size() ? vb[i] : "0";
        bool xn = !x.empty() && std::all_of(x.begin(), x.end(), [](char c) { return c >= '0' && c <= '9'; });
        bool yn = !y.empty() && std::all_of(y.begin(), y.end(), [](char c) { return c >= '0' && c <= '9'; });
        if (xn && yn) {
            long long nx = atoll(x.c_str()), ny = atoll(y.c_str());
            if (nx != ny) return nx < ny ? -1 : 1;
        } else if (x != y) {
            return x < y ? -1 : 1;
        }
    }
    return 0;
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
        o.perm = it.value("perm", std::string());
        if (o.perm.size() > 64) {
            err = "ops_json 的 perm 过长";
            return false;
        }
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

// 读取描述符（不调用 init）。统一 ABI 3：必须声明 kind，宿主类型必须匹配。
bool probeFile(const std::string& path, PluginInfo& info, std::string& err, bool& is_abi1) {
    is_abi1 = false;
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
        err = "插件 ABI 不兼容（需要 " + std::to_string(RT_PLUGIN_ABI) + "）";
        dlclose(h);
        return false;
    }
    info.id = d->id ? d->id : "";
    info.kind = d->kind ? d->kind : "";
    if (info.kind != g_cfg.kind) {
        err = "插件类型 " + (info.kind.empty() ? std::string("未声明") : info.kind) +
              " 与当前宿主 " + g_cfg.kind + " 不符";
        dlclose(h);
        return false;
    }
    const char* hmin = d->host_min ? d->host_min : "";
    if (hmin[0] && !g_cfg.host_version.empty() && cmpVersion(hmin, g_cfg.host_version) > 0) {
        err = "插件要求宿主版本 >= " + std::string(hmin) + "，当前 " + g_cfg.host_version;
        dlclose(h);
        return false;
    }
    info.name = d->name ? d->name : info.id;
    info.version = d->version ? d->version : "";
    info.description = d->description ? d->description : "";
    info.ui_json = d->ui_json ? d->ui_json : "";
    info.arch = d->arch ? d->arch : "";
    info.doc_md.clear();
    if (d->doc_md && d->doc_md[0]) {
        info.has_doc = true;
        info.doc_md = d->doc_md;
        if (info.doc_md.size() > kMaxDocBytes) info.doc_md.resize(kMaxDocBytes);
    }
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
    // 界面 schema 版本：缺省按 1（引入版本号之前发布的插件）。写错或比宿主新都是
    // 插件侧的问题，直接在加载时报出来，别让页面渲染出一半再猜。
    info.ui_schema = 0;
    if (!parseUiSchema(info.ui_json, info.ui_schema, err, &info.ui_order, &info.ui_category)) {
        dlclose(h);
        return false;
    }
    dlclose(h);
    return true;
}

json loadState() {
    if (g_cfg.state_file.empty()) return json::object();
    std::string text = readFileText(g_cfg.state_file, 2 << 20);
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return json::object();
    return j;
}

json versionJson(const PluginVersion& v) {
    json x;
    x["version"] = v.version;
    x["sha256"] = v.sha256;
    x["installed_at"] = v.installed_at;
    x["builtin"] = v.builtin;
    if (!v.changelog.empty()) x["changelog"] = v.changelog;
    return x;
}

void saveStateLocked() {
    if (g_cfg.state_file.empty()) return;
    json out = json::object();
    for (auto& kv : g_entries) {
        // 逐条持锁读：加载线程会改 info/versions，直接读 std::string 是数据竞争
        // （表现为偶发段错误，尤其在 reload 与页面同时取插件信息时）。
        std::lock_guard<std::mutex> elk(kv.second->mu);
        const PluginInfo& i = kv.second->info;
        json e;
        e["enabled"] = i.enabled;
        e["name"] = i.name;
        e["active_version"] = i.active_version;
        e["previous_version"] = i.previous_version;
        e["installed_at"] = i.installed_at;
        if (!i.error.empty()) e["error"] = i.error;
        json vs = json::array();
        for (auto& v : kv.second->versions) vs.push_back(versionJson(v.second));
        e["versions"] = vs;
        out[i.id] = e;
    }
    rtfs::mkdirs(dirOf(g_cfg.state_file));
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
    if (!g_cfg.root_call) return "{\"ok\":false,\"error\":\"当前宿主不支持 root_call\"}";
    return g_cfg.root_call(op, params, timeout_ms);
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
    return g_cfg.host_version.c_str();
}

const char* hostHelperId() {
    return g_cfg.helper_id ? g_cfg.helper_id() : "";
}

const char* hostKind() { return g_cfg.kind.c_str(); }

// 宿主 API 必须是**进程级**对象：插件在 init 里存下这个指针，之后在后台线程、
// 定时器里继续用（storage 的扫描线程就会用 log/data_dir）。曾经返回栈上的局部
// 变量，doLoad 返回后指针悬空，插件一打日志就跳到栈上（ASan 报 PC in stack）。
const rt_host_api* hostApi() {
    static rt_host_api api = [] {
        rt_host_api a;
        memset(&a, 0, sizeof a);
        a.size = (int)sizeof(a);
        a.root_call = hostRootCallCb;
        a.log = hostLog;
        a.data_dir = hostDataDir;
        a.agent_version = hostAgentVersion;
        a.helper_id = hostHelperId;
        a.host_kind = hostKind;
        a.host_version = hostAgentVersion;
        return a;
    }();
    return &api;
}

std::string pluginDataDir(const std::string& id) {
    return dirOf(g_cfg.state_file) + "/plugins/" + id;
}

std::string primaryPluginDir(const std::string& id) {
    return g_cfg.primary_dir + "/" + id;
}

std::string versionsDir(const std::string& id) {
    return primaryPluginDir(id) + "/versions";
}

std::string versionDir(const std::string& id, const std::string& ver) {
    return versionsDir(id) + "/" + ver;
}

std::string soNameOf(const std::string& id) {
    return std::string("lib") + id + ".so";
}

// current 是相对软链，避免依赖安装前缀。
std::string currentLink(const std::string& id) {
    return primaryPluginDir(id) + "/current";
}

std::string readLink(const std::string& path) {
    char buf[512];
    ssize_t n = readlink(path.c_str(), buf, sizeof buf - 1);
    if (n <= 0) return std::string();
    buf[n] = '\0';
    std::string s = buf;
    if (endsWith(s, "/")) s.pop_back();
    size_t p = s.find_last_of('/');
    return p == std::string::npos ? s : s.substr(p + 1);
}

bool setCurrent(const std::string& id, const std::string& ver, std::string& err) {
    std::string link = currentLink(id);
    std::string tmp = link + ".tmp";
    unlink(tmp.c_str());
    std::string target = "versions/" + ver;
    if (symlink(target.c_str(), tmp.c_str()) != 0) {
        err = std::string("创建版本链接失败: ") + strerror(errno);
        return false;
    }
    if (rename(tmp.c_str(), link.c_str()) != 0) {
        unlink(tmp.c_str());
        err = std::string("切换版本失败: ") + strerror(errno);
        return false;
    }
    return true;
}


bool doLoad(const std::string& id, std::shared_ptr<Entry> e, std::string& err) {
    std::lock_guard<std::mutex> lk(e->mu);
    // 正在卸载时不能加载（也不允许「已加载」直接返回 true：那一半正在被 dlclose）
    if (e->dropping) {
        err = "插件正在卸载";
        return false;
    }
    if (e->info.loaded) return true;
    if (e->info.path.empty() || !isFile(e->info.path)) {
        err = "插件文件不存在";
        e->info.error = err;
        return false;
    }
    // 加载前复验 .so 的 sha256：防止扫描后文件被替换（设备文件目录对运行用户可写）。
    if (!e->info.sha256.empty()) {
        std::string got = rtutil::sha256File(e->info.path);
        if (got.empty() || got != e->info.sha256) {
            err = "插件文件校验失败（sha256 不一致）";
            e->info.error = err;
            return false;
        }
    }
    void* h = dlopen(e->info.path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        err = std::string("dlopen 失败: ") + dlerror();
        e->info.error = err;
        return false;
    }
    auto entry = (rt_plugin_entry_fn)dlsym(h, "rt_plugin_entry");
    auto invoke = (rt_plugin_invoke_fn)dlsym(h, "rt_plugin_invoke");
    auto streamfn = (rt_plugin_stream_fn)dlsym(h, "rt_plugin_stream");
    auto freefn = (rt_plugin_free_fn)dlsym(h, "rt_plugin_free");
    auto initfn = (rt_plugin_init_fn)dlsym(h, "rt_plugin_init");
    auto shutdown = (rt_plugin_shutdown_fn)dlsym(h, "rt_plugin_shutdown");
    auto busyfn = (rt_plugin_busy_fn)dlsym(h, "rt_plugin_busy");
    if (!entry || !invoke || !freefn) {
        err = "缺少 rt_plugin_entry / rt_plugin_invoke / rt_plugin_free";
        dlclose(h);
        e->info.error = err;
        return false;
    }
    const rt_plugin_desc* d = entry();
    if (!d || d->abi < 1 || d->abi > RT_PLUGIN_ABI) {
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
    std::string perr;
    PluginInfo probed = ni;
    bool abi1 = false;
    if (!probeFile(e->info.path, probed, perr, abi1)) {
        err = perr;
        dlclose(h);
        e->info.error = err;
        return false;
    }
    ni.name = probed.name;
    ni.description = probed.description;
    ni.ui_json = probed.ui_json;
    ni.ui_schema = probed.ui_schema;
    ni.ui_order = probed.ui_order;
    ni.ui_category = probed.ui_category;
    ni.ops = probed.ops;
    ni.arch = probed.arch;
    // 版本以目录/manifest 为准，描述符里的 version 只是兜底
    if (ni.version.empty()) ni.version = probed.version;
    if (initfn) {
        tlsDataDir = pluginDataDir(id);
        rtfs::mkdirs(tlsDataDir);
        int rc = initfn(hostApi());
        if (rc != 0) {
            err = "rt_plugin_init 返回 " + std::to_string(rc);
            dlclose(h);
            e->info.error = err;
            return false;
        }
    }
    e->handle = h;
    e->invoke = invoke;
    e->streamfn = streamfn;
    e->freefn = freefn;
    e->shutdown = shutdown;
    e->busyfn = busyfn;
    e->info = ni;
    e->info.loaded = true;
    e->info.error.clear();
    e->info.last_used_ms = nowMs();
    logf_("[plugin] 已加载 %s %s", id.c_str(), e->info.version.c_str());
    return true;
}

void doUnload(std::shared_ptr<Entry> e) {
    bool unloaded = false;
    {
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
            e->streamfn = nullptr;
            e->freefn = nullptr;
            e->shutdown = nullptr;
            e->busyfn = nullptr;
            e->info.loaded = false;
            unloaded = true;
            logf_("[plugin] 已卸载 %s", e->info.id.c_str());
        }
        e->dropping = false;
        e->cv.notify_all();
    }
#if defined(__GLIBC__)
    // dlclose 只把插件的代码与数据摘掉，glibc 的堆不会把空闲页还给系统，
    // 表现为卸载后 RSS 不降。空闲回收的目的就是让出内存，所以卸载后主动 trim 一次
    // （毫秒级，每个插件最多每 5 分钟一次）。必须在放掉 e->mu 之后做。
    if (unloaded) malloc_trim(0);
#endif
}

std::shared_ptr<Entry> findEntry(const std::string& id) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_entries.find(id);
    return it == g_entries.end() ? nullptr : it->second;
}

// 按需加载：调用前确保插件已 dlopen。enabled 且未加载时先加载；
// 未 enabled（用户手动卸载过）不自动拉起。加载与 ++inflight 之间不能有窗口，
// 否则并发调用会重复 dlopen，或加载后立刻被空闲回收摘掉。
bool ensureLoaded(const std::string& id, const std::shared_ptr<Entry>& e, std::string& err) {
    {
        std::lock_guard<std::mutex> lk(e->mu);
        if (e->info.loaded && !e->dropping) {
            e->info.last_used_ms = nowMs();
            return true;
        }
        if (!e->info.enabled) {
            err = e->info.error.empty() ? "插件未加载（" + id + "）" : e->info.error;
            return false;
        }
    }
    if (!doLoad(id, e, err)) return false;
    std::lock_guard<std::mutex> lk(e->mu);
    if (!e->info.loaded || e->dropping) {
        err = "插件未加载（" + id + "）";
        return false;
    }
    e->info.last_used_ms = nowMs();
    return true;
}

// 目录里的一个版本（尚未 probe）
struct DiskVersion {
    std::string version;
    std::string dir;
    std::string so;
    bool builtin;
};

std::vector<DiskVersion> scanVersions(const std::string& id, const std::string& plugin_dir, bool builtin) {
    std::vector<DiskVersion> out;
    std::string vdir = plugin_dir + "/versions";
    if (isDir(vdir)) {
        DIR* d = opendir(vdir.c_str());
        if (d) {
            struct dirent* de;
            while ((de = readdir(d)) != nullptr) {
                std::string v = de->d_name;
                if (v == "." || v == ".." || !validVersion(v)) continue;
                std::string so = vdir + "/" + v + "/" + soNameOf(id);
                if (isFile(so)) out.push_back(DiskVersion{v, vdir + "/" + v, so, builtin});
            }
            closedir(d);
        }
    }
    std::string bundled_so = plugin_dir + "/" + soNameOf(id);
    if (isFile(bundled_so)) {
        // 随包单文件布局：版本号从 manifest 或描述符取，scan 时再补
        out.push_back(DiskVersion{"", "", bundled_so, builtin});
    }
    return out;
}

// 读版本目录里的 manifest；没有则空对象。
json readManifest(const std::string& dir) {
    if (dir.empty()) return json::object();
    std::string text = readFileText(dir + "/plugin.json", 256 * 1024);
    if (text.empty()) return json::object();
    json j = json::parse(text, nullptr, false);
    return (j.is_discarded() || !j.is_object()) ? json::object() : j;
}

// 清理旧版本目录：版本号最大的 kKeepVersions 个 + 当前/上一个始终保留。
// 必须在 e->mu 持锁下调用；只删现场安装版本（随包版本只读，不碰）。
void pruneVersionsLocked(const std::shared_ptr<Entry>& e) {
    std::vector<std::string> vs;
    for (auto& kv : e->versions) {
        if (kv.second.builtin || kv.second.dir.empty()) continue;
        vs.push_back(kv.first);
    }
    std::sort(vs.begin(), vs.end(), [](const std::string& a, const std::string& b) {
        return cmpVersion(a, b) > 0;
    });
    std::set<std::string> keep;
    for (size_t i = 0; i < vs.size() && (int)keep.size() < kKeepVersions; ++i) keep.insert(vs[i]);
    if (!e->info.active_version.empty()) keep.insert(e->info.active_version);
    if (!e->info.previous_version.empty()) keep.insert(e->info.previous_version);
    for (auto& v : vs) {
        if (keep.count(v)) continue;
        auto it = e->versions.find(v);
        if (it == e->versions.end()) continue;
        std::string dir = it->second.dir;
        e->versions.erase(it);
        if (e->info.previous_version == v) e->info.previous_version.clear();
        if (!dir.empty()) rmrf(dir);
    }
}

void scanLocked() {
    json state = loadState();
    std::map<std::string, std::vector<DiskVersion>> by_id;
    std::map<std::string, bool> primary_id;

    // primary：现场安装（可写）
    DIR* d = opendir(g_cfg.primary_dir.c_str());
    if (d) {
        struct dirent* de;
        while ((de = readdir(d)) != nullptr) {
            std::string id = de->d_name;
            if (id == "." || id == ".." || !validId(id)) continue;
            std::string pdir = primaryPluginDir(id);
            if (!isDir(pdir)) continue;
            auto vs = scanVersions(id, pdir, false);
            if (vs.empty()) continue;
            by_id[id] = vs;
            primary_id[id] = true;
        }
        closedir(d);
    }
    // bundled：随包（只读）
    for (auto& bdir : g_cfg.bundled_dirs) {
        DIR* bd = opendir(bdir.c_str());
        if (!bd) continue;
        struct dirent* de;
        while ((de = readdir(bd)) != nullptr) {
            std::string id = de->d_name;
            if (id == "." || id == ".." || !validId(id)) continue;
            std::string pdir = bdir + "/" + id;
            if (!isDir(pdir)) continue;
            auto vs = scanVersions(id, pdir, true);
            for (auto& v : vs) {
                if (primary_id[id]) {
                    // primary 有版本时，随包版本仍作为回滚目标保留
                    by_id[id].push_back(v);
                } else {
                    by_id[id].push_back(v);
                }
            }
            if (!primary_id.count(id)) primary_id[id] = false;
        }
        closedir(bd);
    }

    std::vector<std::string> load_now;
    for (auto& kv : by_id) {
        const std::string& id = kv.first;
        auto e = g_entries.count(id) ? g_entries[id] : nullptr;
        if (!e) {
            e = std::make_shared<Entry>();
            e->info.id = id;
            g_entries[id] = e;
        }
        std::unique_lock<std::mutex> elk(e->mu);
        if (e->info.loaded) continue;

        json& s = state[id];
        bool has_state = s.is_object();
        e->versions.clear();

        for (auto& dv : kv.second) {
            json m = readManifest(dv.dir);
            std::string ver = dv.version;
            std::string name = m.value("name", std::string());
            std::string changelog = m.value("changelog", std::string());
            std::string arch = m.value("arch", std::string());
            if (ver.empty()) ver = m.value("version", std::string());
            PluginInfo probed;
            std::string perr;
            bool abi1 = false;
            if (ver.empty() || name.empty()) {
                if (!probeFile(dv.so, probed, perr, abi1)) {
                    e->info.error = perr;
                    continue;
                }
                if (ver.empty()) ver = probed.version.empty() ? "0" : probed.version;
                if (name.empty()) name = probed.name;
                if (arch.empty()) arch = probed.arch;
            }
            if (!validVersion(ver)) continue;
            PluginVersion v;
            v.version = ver;
            v.dir = dv.dir;
            v.path = dv.so;
            v.sha256 = rtutil::sha256File(dv.so);
            v.changelog = changelog;
            v.builtin = dv.builtin;
            // 安装包写入的 manifest 带 .so 的 sha256：扫描时复验，文件被替换/损坏就跳过该版本。
            std::string want_sha = m.value("sha256", std::string());
            if (!want_sha.empty() && want_sha != v.sha256) {
                logf_w_("[plugin] %s %s sha256 校验失败，跳过该版本", id.c_str(), ver.c_str());
                if (e->info.error.empty())
                    e->info.error = "插件文件校验失败（" + ver + " sha256 不一致）";
                continue;
            }
            if (m.contains("installed_at") && m["installed_at"].is_number())
                v.installed_at = m["installed_at"].get<long long>();
            else if (isFile(dv.so)) {
                struct stat st;
                v.installed_at = stat(dv.so.c_str(), &st) == 0 ? (long long)st.st_mtime * 1000 : 0;
            }
            bool exists = e->versions.count(ver) > 0;
            if (!exists || !dv.builtin) e->versions[ver] = v;
            if (e->info.name.empty() && !name.empty()) e->info.name = name;
            if (e->info.arch.empty() && !arch.empty()) e->info.arch = arch;
        }
        if (e->versions.empty()) {
            elk.unlock();
            continue;
        }

        // 当前版本：current 软链 > 状态文件 > 版本号最高的
        std::string active;
        std::string linkTarget = readLink(currentLink(id));
        if (!linkTarget.empty() && e->versions.count(linkTarget)) active = linkTarget;
        if (active.empty() && has_state) {
            std::string av = s.value("active_version", std::string());
            if (e->versions.count(av)) active = av;
        }
        if (active.empty()) {
            for (auto& vk : e->versions)
                if (active.empty() || cmpVersion(vk.first, active) > 0) active = vk.first;
        }

        PluginVersion& av = e->versions[active];
        e->info.version = active;
        e->info.active_version = active;
        e->info.path = av.path;
        e->info.sha256 = av.sha256;
        e->info.builtin = av.builtin;
        e->info.installed_at = av.installed_at;
        e->info.previous_version.clear();
        if (has_state) {
            e->info.enabled = s.value("enabled", true);
            std::string pv = s.value("previous_version", std::string());
            if (e->versions.count(pv) && pv != active) e->info.previous_version = pv;
        } else {
            // 第一次见到：随包插件按描述符的 default_enabled，现场安装默认加载
            e->info.enabled = true;
            if (av.builtin) {
                PluginInfo probed;
                std::string perr;
                bool abi1 = false;
                if (probeFile(av.path, probed, perr, abi1)) {
                    // ABI2 才有 default_enabled；旧插件默认加载
                    void* h = dlopen(av.path.c_str(), RTLD_NOW | RTLD_LOCAL);
                    if (h) {
                        auto entry = (rt_plugin_entry_fn)dlsym(h, "rt_plugin_entry");
                        const rt_plugin_desc* dd = entry ? entry() : nullptr;
                        if (dd && dd->abi >= 2) e->info.enabled = dd->default_enabled != 0;
                        dlclose(h);
                    }
                }
            }
        }
        pruneVersionsLocked(e);
        if (e->info.name.empty()) e->info.name = id;

        // 描述符用于把界面上该显示的版本信息补齐（即使 disabled 也读）
        PluginInfo probed;
        std::string perr;
        bool abi1 = false;
        if (probeFile(e->info.path, probed, perr, abi1)) {
            e->info.name = probed.name.empty() ? e->info.name : probed.name;
            e->info.description = probed.description;
            e->info.ui_json = probed.ui_json;
            e->info.ui_schema = probed.ui_schema;
            e->info.ui_order = probed.ui_order;
            e->info.ui_category = probed.ui_category;
            e->info.ops = probed.ops;
            if (!probed.arch.empty()) e->info.arch = probed.arch;
            e->info.has_doc = probed.has_doc;
        } else if (!perr.empty()) {
            e->info.error = perr;
        }
        // README.md 优先于描述符里的 doc_md
        std::string doc;
        if (!av.dir.empty()) doc = readFileText(av.dir + "/README.md", kMaxDocBytes);
        else doc = readFileText(dirOf(av.path) + "/README.md", kMaxDocBytes);
        if (doc.empty()) doc = probed.doc_md;
        e->doc_md = doc;
        e->info.has_doc = !doc.empty();
        if (e->info.enabled && !g_cfg.on_demand) load_now.push_back(id);
        elk.unlock();
    }

    // 目录里已经没有的 id 直接移除（旧状态不保留幽灵条目）
    for (auto it = g_entries.begin(); it != g_entries.end();) {
        if (!by_id.count(it->first) && !it->second->info.loaded) it = g_entries.erase(it);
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
    out.doc_md.clear();
    out.versions.clear();
    long long now = nowMs();
    out.idle_ms = out.last_used_ms > 0 ? now - out.last_used_ms : 0;
    for (auto& kv : e->versions) out.versions.push_back(kv.second);
    std::sort(out.versions.begin(), out.versions.end(),
              [](const PluginVersion& a, const PluginVersion& b) { return cmpVersion(a.version, b.version) > 0; });
    return true;
}

// ---- 安装包解析 -----------------------------------------------------------

struct Package {
    json manifest = json::object();
    std::string so;        // lib<id>.so
    std::string so_name;   // 文件名
    std::string doc;       // README.md
};

// ustar：只认普通文件，忽略目录；所有路径都取 basename，防止 ../../ 逃逸。
bool parseTar(const std::string& tar, Package& pkg, std::string& err) {
    size_t off = 0;
    bool got_so = false;
    while (off + 512 <= tar.size()) {
        const char* h = tar.data() + off;
        if (h[0] == '\0') break;
        auto field = [&](size_t at, size_t len) {
            std::string s(h + at, strnlen(h + at, len));
            return s;
        };
        std::string name = field(0, 100);
        std::string prefix = field(345, 155);
        std::string size_s = field(124, 12);
        char type = h[156];
        long long size = size_s.empty() ? 0 : strtoll(size_s.c_str(), nullptr, 8);
        if (size < 0 || size > (long long)kMaxPackageBytes) {
            err = "包内文件大小不合法";
            return false;
        }
        if (!prefix.empty()) name = prefix + "/" + name;
        size_t slash = name.find_last_of('/');
        std::string base = slash == std::string::npos ? name : name.substr(slash + 1);
        size_t content = off + 512;
        if (content + (size_t)size > tar.size()) {
            err = "包被截断";
            return false;
        }
        if (type == '0' || type == '\0') {
            std::string data = tar.substr(content, (size_t)size);
            if (base == "plugin.json") {
                json j = json::parse(data, nullptr, false);
                if (j.is_discarded() || !j.is_object()) {
                    err = "plugin.json 不是合法 JSON";
                    return false;
                }
                pkg.manifest = j;
            } else if (base == "README.md" || base == "readme.md") {
                pkg.doc = data;
            } else if (endsWith(base, ".so")) {
                if (got_so) {
                    err = "包内只能有一个 .so";
                    return false;
                }
                pkg.so = data;
                pkg.so_name = base;
                got_so = true;
            }
        }
        off = content + ((size + 511) / 512) * 512;
    }
    if (pkg.so.empty()) {
        err = "包内缺少 lib<id>.so";
        return false;
    }
    return true;
}

bool preparePackage(const std::string& filename, const std::string& data, Package& pkg, std::string& err) {
    if (data.size() >= 2 && (unsigned char)data[0] == 0x1f && (unsigned char)data[1] == 0x8b) {
        std::string tar;
        if (!gzipDecompress(data.data(), data.size(), tar, kMaxPackageBytes)) {
            err = "gzip 解压失败或超过 64MB";
            return false;
        }
        return parseTar(tar, pkg, err);
    }
    if (data.size() >= 4 && data.compare(0, 4, "\x7f" "ELF") == 0) {
        std::string base = baseOf(filename);
        // 只按扩展名判断：批量部署时 staging 名是 <id>-<ver>-<arch>.so，
        // 真正确认身份的是插件描述符里的 id（下面会校验）。
        if (base.size() < 4 || !endsWith(base, ".so")) {
            err = "只接受 .so 文件";
            return false;
        }
        pkg.so = data;
        pkg.so_name = base;
        return true;
    }
    err = "只接受 .so 或 .tar.gz 插件包";
    return false;
}

// 用临时文件 probe（dlopen 需要真实路径）
bool probeBytes(const std::string& data, const std::string& tmpdir, PluginInfo& info, std::string& err) {
    std::string path = tmpdir + "/probe.so";
    if (!writeAll(path, data)) {
        err = "写入临时文件失败";
        return false;
    }
    chmod(path.c_str(), 0755);
    bool abi1 = false;
    bool ok = probeFile(path, info, err, abi1);
    unlink(path.c_str());
    return ok;
}

bool archAllowed(const std::string& arch) {
    if (arch.empty() || arch == "all" || arch == "any") return true;
    if (g_cfg.arch.empty()) return true;
    return arch == g_cfg.arch;
}

std::string pickOtherVersion(const std::map<std::string, PluginVersion>& versions, const std::string& active) {
    std::string best;
    for (auto& kv : versions) {
        if (kv.first == active) continue;
        if (best.empty() || cmpVersion(kv.first, best) > 0) best = kv.first;
    }
    return best;
}

} // namespace

bool validId(const std::string& id) {
    if (id.size() < 2 || id.size() > 40) return false;
    if (!((id[0] >= 'a' && id[0] <= 'z'))) return false;
    for (char c : id) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') continue;
        return false;
    }
    return true;
}

bool validVersion(const std::string& v) {
    if (v.empty() || v.size() > 40) return false;
    for (char c : v) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' ||
              c == '-' || c == '+'))
            return false;
    }
    return true;
}

bool parseUiSchema(const std::string& ui_json, int& schema_version, std::string& err,
                   int* order, std::string* category) {
    schema_version = 1;
    if (order) *order = 100;
    if (category) category->clear();
    if (ui_json.empty()) return true;
    json ui = json::parse(ui_json, nullptr, false);
    if (ui.is_discarded() || !ui.is_object()) {
        err = "ui_json 不是合法的 JSON 对象";
        return false;
    }
    // 页签顺序与分类也来自 schema：新增插件不用再改前端那张排列表
    if (order) {
        auto oi = ui.find("order");
        if (oi != ui.end() && oi->is_number_integer()) {
            long long n = oi->get<long long>();
            if (n >= 0 && n <= 9999) *order = (int)n;
        }
    }
    if (category) {
        auto ci = ui.find("category");
        if (ci != ui.end() && ci->is_string()) {
            std::string c = ci->get<std::string>();
            if (c.size() <= 24) *category = c;
        }
    }
    auto it = ui.find("schema_version");
    if (it == ui.end()) return true;
    if (!it->is_number_integer() || it->get<long long>() < 1) {
        err = "ui_json.schema_version 必须是 >= 1 的整数";
        return false;
    }
    if (it->get<long long>() > RT_UI_SCHEMA_VERSION) {
        err = "界面 schema 版本 " + std::to_string(it->get<long long>()) + " 高于本宿主支持的 " +
              std::to_string(RT_UI_SCHEMA_VERSION) + "，请升级 agent 或回滚插件";
        return false;
    }
    schema_version = (int)it->get<long long>();
    return true;
}

void init(const Config& cfg) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_cfg = cfg;
    if (g_cfg.kind.empty()) g_cfg.kind = "agent";
    if (g_cfg.primary_dir.empty()) g_cfg.primary_dir = "/opt/data/plugins";
    rtfs::mkdirs(g_cfg.primary_dir);
    if (g_cfg.state_file.empty()) g_cfg.state_file = "/opt/data/etc/plugins.json";
    rtfs::mkdirs(dirOf(g_cfg.state_file));
    g_inited = true;
    // 进程启动时没有在途安装：清掉上次崩溃/断电留下的暂存目录。
    {
        DIR* d = opendir(g_cfg.primary_dir.c_str());
        if (d) {
            struct dirent* de;
            while ((de = readdir(d)) != nullptr) {
                std::string n = de->d_name;
                if (n.rfind(".staging.", 0) == 0) rmrf(g_cfg.primary_dir + "/" + n);
            }
            closedir(d);
        }
    }
    scanLocked();
}

void rescan() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_inited) return;
    scanLocked();
}

void touch(const std::string& id) {
    auto e = findEntry(id);
    if (!e) return;
    std::lock_guard<std::mutex> lk(e->mu);
    e->info.last_used_ms = nowMs();
}

void pin(const std::string& id) {
    auto e = findEntry(id);
    if (!e) return;
    std::lock_guard<std::mutex> lk(e->mu);
    ++e->pins;
    e->info.last_used_ms = nowMs();
}

void unpin(const std::string& id) {
    auto e = findEntry(id);
    if (!e) return;
    std::lock_guard<std::mutex> lk(e->mu);
    if (e->pins > 0) --e->pins;
    e->info.last_used_ms = nowMs();
}

bool isLoaded(const std::string& id) {
    auto e = findEntry(id);
    if (!e) return false;
    std::lock_guard<std::mutex> lk(e->mu);
    return e->info.loaded;
}

std::string dataDir(const std::string& id) { return pluginDataDir(id); }

void lease(const std::vector<std::string>& ids, long long ttl_ms) {
    long long now = nowMs();
    long long until = ttl_ms > 0 ? now + ttl_ms : 0;
    std::lock_guard<std::mutex> lk(g_mu);
    for (auto& kv : g_entries) {
        if (!ids.empty() && std::find(ids.begin(), ids.end(), kv.first) == ids.end()) continue;
        std::lock_guard<std::mutex> elk(kv.second->mu);
        kv.second->lease_until_ms = until;
        if (ttl_ms > 0) kv.second->info.last_used_ms = now;
    }
}

int reapIdle() {
    if (g_cfg.idle_ttl_ms <= 0) return 0;
    std::vector<std::shared_ptr<Entry>> cands;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (auto& kv : g_entries) cands.push_back(kv.second);
    }
    int reaped = 0;
    for (auto& e : cands) {
        auto idle = [&e]() {
            // 必须在 e->mu 下调用
            if (!e->info.loaded || e->dropping) return false;
            if (e->inflight > 0 || e->pins > 0) return false;
            long long now = nowMs();
            if (now < e->lease_until_ms) return false;
            if (e->info.last_used_ms > 0 && now - e->info.last_used_ms < g_cfg.idle_ttl_ms) return false;
            return true;
        };
        rt_plugin_busy_fn busyfn = nullptr;
        {
            std::lock_guard<std::mutex> lk(e->mu);
            if (!idle()) continue;
            busyfn = e->busyfn;
        }
        // 插件自己声明有长任务（扫描、导出…）：续一次，别把作业打断。
        // busy 在锁外调：插件的 busy 实现可能等自己的作业锁，宿主不能拿着 e->mu 陪等。
        if (busyfn && busyfn()) {
            std::lock_guard<std::mutex> lk(e->mu);
            e->info.last_used_ms = nowMs();
            continue;
        }
        {
            // 上面判过之后可能又有调用/租约进来，卸载前再确认一次
            std::lock_guard<std::mutex> lk(e->mu);
            if (!idle()) continue;
        }
        // 只卸载，不动 enabled / 状态文件：下次调用会按需重新加载
        doUnload(e);
        std::lock_guard<std::mutex> lk(e->mu);
        if (!e->info.loaded) ++reaped;
    }
    return reaped;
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

std::string doc(const std::string& id) {
    auto e = findEntry(id);
    if (!e) return "";
    std::lock_guard<std::mutex> lk(e->mu);
    return e->doc_md;
}

CallResult call(const std::string& id, const std::string& op, const std::string& params_json,
                int timeout_ms, bool* timed_out) {
    if (timed_out) *timed_out = false;
    CallResult r;
    auto e = findEntry(id);
    if (!e) {
        r.body = json{{"ok", false}, {"error", "插件不存在（" + id + "）"}}.dump();
        return r;
    }
    bool declared = false;
    {
        std::lock_guard<std::mutex> lk(e->mu);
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
    // 按需加载：没加载就现加载（未 enabled 的插件不会被拉起来）。
    // 加载完成到 ++inflight 之间不能有窗口，否则空闲回收会在这中间把插件 dlclose 掉；
    // 因此取函数指针与计数在同一把锁里做，撞上卸载就再来一次。
    rt_plugin_invoke_fn invoke = nullptr;
    rt_plugin_free_fn freefn = nullptr;
    std::string lerr;
    for (int attempt = 0; attempt < 3 && !invoke; ++attempt) {
        if (!ensureLoaded(id, e, lerr)) break;
        std::unique_lock<std::mutex> lk(e->mu);
        if (e->info.loaded && !e->dropping) {
            invoke = e->invoke;
            freefn = e->freefn;
            e->info.last_used_ms = nowMs();
            ++e->inflight;
            break;
        }
        lerr = "插件未加载（" + id + "）";
    }
    if (!invoke || !freefn) {
        r.body = json{{"ok", false}, {"error", lerr.empty() ? ("插件未加载（" + id + "）") : lerr}}.dump();
        return r;
    }
    const std::string data_dir = pluginDataDir(id);
    tlsDataDir = data_dir;

    struct CallState {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        std::string out;
        bool got = false;
    };
    std::shared_ptr<CallState> st = std::make_shared<CallState>();
    std::string params_copy = params_json;
    std::string op_copy = op;
    std::thread th([st, e, invoke, freefn, op_copy, params_copy, data_dir]() {
        tlsDataDir = data_dir;
        char* out = invoke(op_copy.c_str(), params_copy.c_str());
        std::string body;
        bool got = out != nullptr;
        if (out) {
            body.assign(out);
            freefn(out);
        }
        {
            std::lock_guard<std::mutex> lk(st->mu);
            st->out = std::move(body);
            st->got = got;
            st->done = true;
        }
        st->cv.notify_all();
        {
            std::lock_guard<std::mutex> lk(e->mu);
            // 调用结束再记一次：长调用返回后不应立刻被空闲回收摘掉
            e->info.last_used_ms = nowMs();
            --e->inflight;
            e->cv.notify_all();
        }
    });

    if (timeout_ms > 0) {
        std::unique_lock<std::mutex> lk(st->mu);
        if (!st->cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] { return st->done; })) {
            lk.unlock();
            // 插件函数仍在后台执行，线程 detach；inflight 会一直保持到它返回
            th.detach();
            if (timed_out) *timed_out = true;
            r.ok = false;
            r.body = json{{"ok", false}, {"error", "插件调用超时（" + std::to_string(timeout_ms) + "ms）"}}.dump();
            return r;
        }
    } else {
        std::unique_lock<std::mutex> lk(st->mu);
        st->cv.wait(lk, [&] { return st->done; });
    }
    th.join();
    std::string body = st->out;
    bool got = st->got;
    if (!got) {
        r.body = json{{"ok", false}, {"error", "插件没有返回结果"}}.dump();
        return r;
    }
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

CallResult call(const std::string& id, const std::string& op, const std::string& params_json) {
    bool timed_out = false;
    return call(id, op, params_json, 0, &timed_out);
}

bool streamSpec(const std::string& id, const std::string& op, const std::string& params_json,
                std::string& spec, std::string& err) {
    if (!g_cfg.allow_stream) {
        err = "当前宿主不支持流式操作";
        return false;
    }
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在（" + id + "）";
        return false;
    }
    bool declared = false;
    {
        std::lock_guard<std::mutex> lk(e->mu);
        for (auto& o : e->info.ops) {
            if (o.name == op) {
                declared = true;
                break;
            }
        }
    }
    if (!declared) {
        err = "插件未声明该操作: " + op;
        return false;
    }
    // 按需加载 + 同锁取函数指针与计数（与 call() 同一套，见那里的说明）
    rt_plugin_stream_fn streamfn = nullptr;
    rt_plugin_free_fn freefn = nullptr;
    for (int attempt = 0; attempt < 3 && !streamfn; ++attempt) {
        if (!ensureLoaded(id, e, err)) return false;
        std::lock_guard<std::mutex> lk(e->mu);
        if (e->info.loaded && !e->dropping) {
            if (!e->streamfn) {
                err = "插件不支持流式操作";
                return false;
            }
            streamfn = e->streamfn;
            freefn = e->freefn;
            e->info.last_used_ms = nowMs();
            ++e->inflight;
            break;
        }
        err = "插件未加载（" + id + "）";
    }
    if (!streamfn || !freefn) {
        if (err.empty()) err = "插件未加载（" + id + "）";
        return false;
    }
    tlsDataDir = pluginDataDir(id);
    char* out = streamfn(op.c_str(), params_json.c_str());
    std::string body;
    if (out) {
        body.assign(out);
        freefn(out);
    }
    {
        std::lock_guard<std::mutex> lk(e->mu);
        e->info.last_used_ms = nowMs();
        --e->inflight;
        e->cv.notify_all();
    }
    if (!out || body.size() > 16384) {
        err = "插件没有返回有效的流描述";
        return false;
    }
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        err = "插件返回了非法 JSON";
        return false;
    }
    if (!j.value("ok", false)) {
        err = j.value("error", std::string("插件拒绝打开流"));
        return false;
    }
    spec = std::move(body);
    return true;
}

bool install(const std::string& filename, const std::string& data, std::string& err,
             std::string* out_id, std::string* out_version) {
    if (data.size() > kMaxPluginBytes) {
        err = "插件超过 32MB";
        return false;
    }
    // 安装串行：版本目录、current 软链与状态文件都不允许两个安装并发改写。
    static std::mutex install_mu;
    std::lock_guard<std::mutex> install_lk(install_mu);

    Package pkg;
    if (!preparePackage(filename, data, pkg, err)) return false;

    // 暂存目录必须每次安装唯一：批量部署会把多个插件的安装并发丢进同一进程，
    // 共用 .staging.<pid> 时后开始的安装会把先开始的 probe.so 删掉/覆盖，
    // 表现为「dlopen 失败: probe.so 不存在」或「plugin.json 的 id 与 .so 不一致」。
    static std::atomic<unsigned> staging_seq{0};
    std::string staging = g_cfg.primary_dir + "/.staging." + std::to_string(getpid()) + "." +
                          std::to_string(staging_seq.fetch_add(1));
    rmrf(staging);
    if (!rtfs::mkdirs(staging)) {
        err = "无法创建插件暂存目录 " + staging + "（检查 " + g_cfg.primary_dir + " 的权限/属主）";
        return false;
    }

    PluginInfo probed;
    std::string perr;
    if (!probeBytes(pkg.so, staging, probed, perr)) {
        rmrf(staging);
        err = perr;
        return false;
    }
    std::string id = probed.id;
    if (!validId(id)) {
        rmrf(staging);
        err = "插件 id 不合法";
        return false;
    }
    json& m = pkg.manifest;
    std::string mf_id = m.value("id", id);
    if (!mf_id.empty() && mf_id != id) {
        rmrf(staging);
        err = "plugin.json 的 id 与 .so 不一致";
        return false;
    }
    std::string version = m.value("version", probed.version);
    if (!validVersion(version)) {
        rmrf(staging);
        err = "版本号缺失或不合法（1-40 位 [0-9A-Za-z._+-]）";
        return false;
    }
    std::string arch = m.value("arch", probed.arch);
    if (!archAllowed(arch)) {
        rmrf(staging);
        err = "插件架构不匹配：包内 " + arch + "，本机 " + g_cfg.arch;
        return false;
    }
    int abi = m.value("abi", RT_PLUGIN_ABI);
    if (abi != RT_PLUGIN_ABI) {
        rmrf(staging);
        err = "plugin.json 的 abi 不受支持";
        return false;
    }
    std::string kind = m.value("kind", probed.kind);
    if (kind != g_cfg.kind) {
        rmrf(staging);
        err = "plugin.json 的 kind 与宿主不一致";
        return false;
    }

    auto e = findEntry(id);
    // 先卸旧版本，失败就不动文件（避免「文件已换、旧映射还在」）
    if (e && e->info.loaded) {
        doUnload(e);
        std::lock_guard<std::mutex> lk(e->mu);
        if (e->info.loaded) {
            rmrf(staging);
            err = "旧版本仍有调用未返回，稍后重试";
            return false;
        }
    }

    std::string vdir = versionDir(id, version);
    rmrf(vdir);
    if (!rtfs::mkdirs(vdir)) {
        rmrf(staging);
        err = "创建版本目录失败";
        return false;
    }
    std::string so_path = vdir + "/" + soNameOf(id);
    if (!writeAll(so_path, pkg.so)) {
        rmrf(staging);
        rmrf(vdir);
        err = "写入插件文件失败";
        return false;
    }
    chmod(so_path.c_str(), 0755);
    const std::string so_sha = rtutil::sha256File(so_path);
    std::string doc = pkg.doc;
    if (doc.empty() && probed.has_doc) doc = "";  // 描述符里的 doc 由插件在运行时提供
    if (!doc.empty()) writeAll(vdir + "/README.md", doc);

    PluginInfo meta = probed;
    meta.arch = arch;
    meta.version = version;
    json mf;
    mf["id"] = id;
    mf["kind"] = kind;
    mf["name"] = meta.name;
    mf["version"] = version;
    mf["arch"] = arch.empty() ? "all" : arch;
    mf["abi"] = abi;
    mf["description"] = meta.description;
    mf["changelog"] = m.value("changelog", std::string());
    mf["default_enabled"] = m.value("default_enabled", 1);
    mf["built"] = m.value("built", std::string());
    mf["sha256"] = so_sha;
    mf["installed_at"] = nowMs();
    writeAll(vdir + "/plugin.json", mf.dump(2));

    if (!setCurrent(id, version, err)) {
        rmrf(vdir);
        rmrf(staging);
        return false;
    }
    rmrf(staging);
    if (out_id) *out_id = id;
    if (out_version) *out_version = version;

    std::lock_guard<std::mutex> lk(g_mu);
    if (!e) {
        e = std::make_shared<Entry>();
        e->info.id = id;
        g_entries[id] = e;
    }
    {
        std::lock_guard<std::mutex> elk(e->mu);
        std::string old_active = e->info.active_version;
        PluginVersion v;
        v.version = version;
        v.dir = vdir;
        v.path = so_path;
        v.sha256 = so_sha;
        v.changelog = mf.value("changelog", std::string());
        v.installed_at = nowMs();
        v.builtin = false;
        // 重新扫描保证 versions 完整（保留 bundled 版本作为回滚目标）
        e->versions[version] = v;
        if (!old_active.empty() && old_active != version) e->info.previous_version = old_active;
        if (e->info.active_version.empty()) e->info.enabled = m.value("default_enabled", 1) != 0;
        e->info.active_version = version;
        e->info.version = version;
        e->info.path = so_path;
        e->info.sha256 = v.sha256;
        e->info.builtin = false;
        e->info.installed_at = v.installed_at;
        e->info.kind = kind;
        e->info.name = meta.name;
        e->info.description = meta.description;
        e->info.ui_json = meta.ui_json;
        e->info.ui_schema = meta.ui_schema;
        e->info.ui_order = meta.ui_order;
        e->info.ui_category = meta.ui_category;
        e->info.ops = meta.ops;
        if (!arch.empty()) e->info.arch = arch;
        e->info.has_doc = !doc.empty() || meta.has_doc;
        e->doc_md = doc;
        e->info.error.clear();
        pruneVersionsLocked(e);
    }
    saveStateLocked();
    bool want_load = false;
    {
        std::lock_guard<std::mutex> elk(e->mu);
        want_load = e->info.enabled;
    }
    if (!want_load) return true;
    std::string lerr;
    if (!doLoad(id, e, lerr)) {
        std::lock_guard<std::mutex> elk(e->mu);
        e->info.error = lerr;
        err = "已安装 " + version + "，但加载失败：" + lerr;
        return false;
    }
    return true;
}

bool load(const std::string& id, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在（" + id + "）";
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
        err = "插件不存在（" + id + "）";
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
        err = "插件不存在（" + id + "）";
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

bool enable(const std::string& id, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在（" + id + "）";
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

bool remove(const std::string& id, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在（" + id + "）";
        return false;
    }
    bool only_builtin = true;
    {
        std::lock_guard<std::mutex> lk(e->mu);
        for (auto& kv : e->versions)
            if (!kv.second.builtin) only_builtin = false;
    }
    if (only_builtin) {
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
    rmrf(primaryPluginDir(id));
    g_entries.erase(id);
    // 删掉现场版本后回落到随包版本（如果有）
    scanLocked();
    return true;
}

bool activate(const std::string& id, const std::string& version, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在（" + id + "）";
        return false;
    }
    std::string target = version;
    std::string old_active;
    {
        std::lock_guard<std::mutex> lk(e->mu);
        if (target.empty()) target = e->info.previous_version;
        if (target.empty() || !e->versions.count(target)) {
            err = "版本不存在";
            return false;
        }
        old_active = e->info.active_version;
        // 版本相同但已经 unload 时必须继续往下走，否则「切换」变成什么都不做
        if (target == old_active && e->info.loaded) return true;
    }
    doUnload(e);
    {
        std::lock_guard<std::mutex> lk(e->mu);
        if (e->info.loaded) {
            err = "仍有调用未返回，稍后重试";
            return false;
        }
    }
    bool builtin = false;
    {
        std::lock_guard<std::mutex> lk(e->mu);
        builtin = e->versions[target].builtin;
    }
    if (builtin) {
        // 随包版本不在 primary 下，不能建指向它的软链；删掉链接让扫描按状态文件走
        unlink(currentLink(id).c_str());
    } else if (!setCurrent(id, target, err)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(e->mu);
        PluginVersion& v = e->versions[target];
        e->info.active_version = target;
        e->info.version = target;
        e->info.path = v.path;
        e->info.sha256 = v.sha256;
        e->info.builtin = v.builtin;
        e->info.installed_at = v.installed_at;
        e->info.previous_version = old_active;
        std::string doc;
        if (!v.dir.empty()) doc = readFileText(v.dir + "/README.md", kMaxDocBytes);
        else doc = readFileText(dirOf(v.path) + "/README.md", kMaxDocBytes);
        e->doc_md = doc;
        e->info.has_doc = !doc.empty();
        e->info.error.clear();
    }
    // 显式切换/回滚 = 现在就用这个版本，并让它成为重启后的默认版本；
    // 不能因为之前 unload 过（enabled=false）就静默什么都不做。
    {
        std::lock_guard<std::mutex> lk(e->mu);
        e->info.enabled = true;
    }
    bool ok = true;
    {
        std::string lerr;
        ok = doLoad(id, e, lerr);
        if (!ok) {
            std::lock_guard<std::mutex> lk(e->mu);
            e->info.error = lerr;
            err = lerr.empty() ? std::string("加载失败") : lerr;
        }
    }
    std::lock_guard<std::mutex> lk(g_mu);
    saveStateLocked();
    return ok;
}

bool rollback(const std::string& id, const std::string& version, std::string& err) {
    return activate(id, version, err);
}

bool removeVersion(const std::string& id, const std::string& version, std::string& err) {
    auto e = findEntry(id);
    if (!e) {
        err = "插件不存在（" + id + "）";
        return false;
    }
    if (!validVersion(version)) {
        err = "版本号不合法";
        return false;
    }
    std::string dir;
    bool builtin = false;
    {
        std::lock_guard<std::mutex> lk(e->mu);
        auto it = e->versions.find(version);
        if (it == e->versions.end()) {
            err = "版本不存在";
            return false;
        }
        dir = it->second.dir;
        builtin = it->second.builtin;
    }
    if (builtin) {
        err = "随包版本不能删除";
        return false;
    }
    if (dir.empty()) {
        err = "该版本没有独立版本目录（随包单文件），请删除整个插件";
        return false;
    }
    // 删的是当前版本：先切到另一个版本，找不到就拒绝
    bool active = false;
    {
        std::lock_guard<std::mutex> lk(e->mu);
        active = e->info.active_version == version;
    }
    if (active) {
        std::string other;
        {
            std::lock_guard<std::mutex> lk(e->mu);
            other = pickOtherVersion(e->versions, version);
        }
        if (other.empty()) {
            err = "这是唯一版本，请直接删除插件";
            return false;
        }
        if (!activate(id, other, err)) return false;
    }
    rmrf(dir);
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_entries.find(id);
    if (it != g_entries.end()) {
        std::lock_guard<std::mutex> elk(it->second->mu);
        it->second->versions.erase(version);
        if (it->second->info.previous_version == version) it->second->info.previous_version.clear();
    }
    saveStateLocked();
    return true;
}

} // namespace rtplug
