// 大分区目录统计的后台任务实现：单扫描线程 + 快照缓存 + 落盘。
#include "storage_jobs.hpp"

#include "storage_service.hpp"

#include <dirent.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <stdarg.h>
#include <stdio.h>
#include <cstdio>
#include <vector>
#include <algorithm>

namespace rtstorage {

// 插件宿主注入的日志出口：插件不链接 libhv，不能用 common/logging.hpp。
static void (*g_log_sink)(int, const char*) = nullptr;
void setLogSink(void (*fn)(int level, const char* msg)) { g_log_sink = fn; }

namespace {

// 单次扫描上限：10 分钟，整盘 du 也够用
const int kScanMaxSeconds = 600;

void logLine(int level, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (rtstorage::g_log_sink) rtstorage::g_log_sink(level, buf);
}

long long monoNow() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

long long wallNow() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string makeKey(const std::string& mount, const std::string& path, int depth) {
    return mount + '\n' + path + '\n' + std::to_string(depth);
}

uint64_t fnv1a(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

bool readFile(const std::string& path, std::string& out) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    char buf[8192];
    size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) out.append(buf, n);
    fclose(fp);
    return true;
}

bool writeFileAtomic(const std::string& path, const std::string& data) {
    std::string tmp = path + ".tmp";
    FILE* fp = fopen(tmp.c_str(), "wb");
    if (!fp) return false;
    bool ok = fwrite(data.data(), 1, data.size(), fp) == data.size();
    if (fclose(fp) != 0) ok = false;
    if (!ok) {
        unlink(tmp.c_str());
        return false;
    }
    return rename(tmp.c_str(), path.c_str()) == 0;
}

void mkdirs(const std::string& dir) {
    std::string cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur += dir[i];
        if (dir[i] == '/' && cur.size() > 1) mkdir(cur.c_str(), 0755);
    }
    if (!dir.empty()) mkdir(dir.c_str(), 0755);
}

// 落盘目录最多留这么多份快照，多了按 mtime 淘汰最旧的
const size_t kDiskKeep = 16;

} // namespace

struct Jobs::Entry {
    std::string key, mount, path;
    int depth = 1;
    std::string body;      // 最新快照（明文 JSON）
    std::string state;     // starting / queued / running / done / error
    uint32_t gen = 0;      // 每次重扫 +1，relay 用它丢弃上一轮的半截分片
    long long ts_ms = 0;
    long long last_req_ms = 0;   // 最近一次被请求（没人看就取消）
    long long last_push_ms = 0;
    bool dirty = false;          // 有新快照待推送
    std::atomic<bool> cancel{false};
};

Jobs::~Jobs() { stop(); }

void Jobs::configure(const std::string& state_dir) {
    std::lock_guard<std::mutex> lk(mu_);
    state_dir_ = state_dir;
    if (!state_dir.empty()) mkdirs(state_dir + "/storage");
    // 线程按需启动：没人看存储页的 agent 不该多一条常驻线程
}

void Jobs::ensureThread() {
    std::lock_guard<std::mutex> lk(start_mu_);
    if (th_.joinable()) return;
    stop_ = false;
    th_ = std::thread([this]() { workerLoop(); });
}

void Jobs::stop() {
    std::thread th;
    {
        std::lock_guard<std::mutex> lk(start_mu_);
        if (!th_.joinable()) return;
        {
            std::lock_guard<std::mutex> lk2(mu_);
            stop_ = true;
            for (auto& kv : entries_) kv.second->cancel = true;
        }
        cv_.notify_all();
        th = std::move(th_);
    }
    if (th.joinable()) th.join();
}

void Jobs::pruneLocked() {
    while (entries_.size() > kMaxEntries) {
        auto victim = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->second->state == "running" || it->second->state == "queued") continue;
            if (victim == entries_.end() || it->second->last_req_ms < victim->second->last_req_ms)
                victim = it;
        }
        if (victim == entries_.end()) return; // 都在跑，先不淘汰
        entries_.erase(victim);
    }
}

std::string Jobs::diskPath(const std::shared_ptr<Entry>& e, const char* ext) {
    char name[64];
    snprintf(name, sizeof name, "/%016llx%s", (unsigned long long)fnv1a(e->key), ext);
    return state_dir_ + "/storage" + name;
}

bool Jobs::loadDisk(const std::shared_ptr<Entry>& e) {
    if (state_dir_.empty()) return false;
    std::string keyfile, body;
    if (!readFile(diskPath(e, ".key"), keyfile) || keyfile != e->key) return false;
    if (!readFile(diskPath(e, ".json"), body) || body.empty()) return false;
    nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.value("ok", false)) return false;
    e->body = std::move(body);
    e->state = "done";
    e->ts_ms = j.value("ts_ms", 0LL);
    return true;
}

void Jobs::saveDisk(const std::shared_ptr<Entry>& e) {
    if (state_dir_.empty()) return;
    std::string body;
    {
        std::lock_guard<std::mutex> lk(mu_);
        body = e->body;
    }
    if (body.empty()) return;
    writeFileAtomic(diskPath(e, ".key"), e->key);
    if (!writeFileAtomic(diskPath(e, ".json"), body)) {
        logLine(1, "[storage] cache write failed: %s", diskPath(e, ".json").c_str());
        return;
    }
    // 只保留最近 kDiskKeep 份：设备上空间有限，扫过的分区会越来越多
    std::string dir = state_dir_ + "/storage";
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    struct Item {
        std::string path;
        long long mtime;
    };
    std::vector<Item> items;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        std::string n = de->d_name;
        if (n.size() < 6 || n.compare(n.size() - 5, 5, ".json") != 0) continue;
        struct stat st;
        std::string p = dir + "/" + n;
        if (stat(p.c_str(), &st) != 0) continue;
        items.push_back({std::move(p), (long long)st.st_mtime});
    }
    closedir(d);
    if (items.size() <= kDiskKeep) return;
    std::sort(items.begin(), items.end(),
              [](const Item& a, const Item& b) { return a.mtime > b.mtime; });
    for (size_t i = kDiskKeep; i < items.size(); ++i) {
        unlink(items[i].path.c_str());
        std::string k = items[i].path;
        k.replace(k.size() - 5, 5, ".key");
        unlink(k.c_str());
    }
}

bool Jobs::acquire(const std::string& mount, const std::string& path, int depth, bool force,
                   bool push_now, Snapshot& out, std::string& err) {
    if (mount.empty() || mount[0] != '/') {
        err = "bad mount";
        return false;
    }
    const std::string key = makeKey(mount, path, depth);
    // 只有 relay 用 ensure 请求过才推送：老 relay 不认识 STORAGE_SNAP，
    // 别让它在扫描期间每 3s 回一个 PROTOCOL_ERROR。
    if (push_now) push_on_ = true;

    std::shared_ptr<Entry> e;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = entries_.find(key);
        if (it != entries_.end()) e = it->second;
    }
    if (!e) {
        // 落盘读取放在锁外：大目录的 JSON 可能有几百 KB
        e = std::make_shared<Entry>();
        e->key = key;
        e->mount = mount;
        e->path = path;
        e->depth = depth;
        e->state = "starting";
        // gen 用墙钟秒做种子：relay 侧靠它区分「新一轮扫描」，进程重启后
        // 不能退回到 0，否则和上一进程的同号轮次撞在一起。
        e->gen = (uint32_t)(wallNow() / 1000);
        bool loaded = !force && loadDisk(e);
        std::lock_guard<std::mutex> lk(mu_);
        auto it = entries_.find(key);
        if (it != entries_.end()) {
            e = it->second;
        }
        else {
            if (loaded) logLine(2, "[storage] cache hit: %s%s", mount.c_str(), path.c_str());
            entries_[key] = e;
            pruneLocked();
        }
    }

    ensureThread();

    bool start = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        e->last_req_ms = monoNow();
        const bool finished = (e->state == "done" || e->state == "error");
        // 结果放太久就悄悄重扫：设备一直在线时页面每天打开都应看到新数字。
        // 重扫期间先不回旧数字（清空 body），避免前端把上一轮的 done 当成最新结果。
        const long long kStaleMs = 5 * 60 * 1000;
        const long long wall = wallNow();
        const bool stale = finished && e->ts_ms > 0 && wall - e->ts_ms > kStaleMs;
        if ((force && finished) || stale) {
            e->body.clear();
            e->ts_ms = 0;
            e->state = "starting";
        }
        if (e->state == "starting") {
            e->state = "queued";
            ++e->gen;
            e->cancel = false;
            e->dirty = false;
            start = true;
        }
        else if (push_now && finished && !e->body.empty()) {
            // relay 侧缓存可能是空的（重启/刚升级）：把已有结果立刻补推一次
            e->dirty = true;
            e->last_push_ms = 0;
        }
        out.body = e->body;
        out.state = e->state;
        out.ts_ms = e->ts_ms;
        out.has = !e->body.empty();
    }
    if (start) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            queue_.push_back(e);
        }
        cv_.notify_one();
    }
    return true;
}

bool Jobs::cancel(const std::string& mount, const std::string& path, int depth, std::string& err) {
    const std::string key = makeKey(mount, path, depth);
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        err = "没有正在进行的扫描";
        return false;
    }
    Entry& e = *it->second;
    // 只有排队中/扫描中的任务可以取消；已完成的任务再点取消会让人以为白扫了
    if (e.state != "queued" && e.state != "running" && e.state != "starting") {
        err = "扫描已结束，无需取消";
        return false;
    }
    e.cancel = true;
    e.dirty = false;
    // 还在队列里没开跑：直接摘掉并回到未扫描，别等 worker 起来再空扫一遍
    if (e.state == "queued" || e.state == "starting") {
        for (auto q = queue_.begin(); q != queue_.end(); ++q) {
            if (*q == it->second) {
                queue_.erase(q);
                break;
            }
        }
        e.body.clear();
        e.ts_ms = 0;
        e.state = "starting";
        e.cancel = false;
    }
    cv_.notify_all();
    return true;
}

bool Jobs::takePush(std::string& key, uint32_t& gen, bool& done, std::string& body) {
    if (!push_on_.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> lk(mu_);
    const long long now = monoNow();
    for (auto& kv : entries_) {
        Entry& e = *kv.second;
        if (!e.dirty || e.body.empty()) continue;
        if (e.state == "queued" || e.state == "starting") continue;
        // 扫描中 1.2s 一推：页面 2s 轮询一次，每次都能看到新数字；
        // 整份快照只有几十 KB（gzip 后更小），不值得为了省流量让人等 3 秒。
        if (e.last_push_ms && now - e.last_push_ms < 1200) continue;
        e.dirty = false;
        e.last_push_ms = now;
        key = e.key;
        gen = e.gen;
        // 出错也是终态：relay 要把它当「已完成」缓存住，否则页面永远等一份新快照
        done = (e.state == "done" || e.state == "error");
        body = e.body;
        return true;
    }
    return false;
}

void Jobs::workerLoop() {
    // 整盘遍历是背景任务：让出 CPU，别和业务帧抢
#ifdef __linux__
    setpriority(PRIO_PROCESS, 0, 10);
#endif
    while (true) {
        std::shared_ptr<Entry> e;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this]() { return stop_ || !queue_.empty(); });
            if (stop_) return;
            e = queue_.front();
            queue_.pop_front();
        }
        runJob(e);
    }
}

void Jobs::runJob(const std::shared_ptr<Entry>& e) {
    Options opt;
    opt.mount = e->mount;
    opt.path = e->path;
    opt.emit_depth = e->depth;
    {
        std::lock_guard<std::mutex> lk(mu_);
        opt.max_seconds = kScanMaxSeconds;
        e->state = "running";
    }
    // 扫描中每秒刷新一次快照：请求和 relay 推送都读它，不用等整盘遍历结束。
    // 超过 2 分钟没人再问就取消，避免关掉页面后还在空转。
    opt.on_progress = [this, e](Result& r) {
        std::lock_guard<std::mutex> lk(mu_);
        if (e->last_req_ms > 0 && monoNow() - e->last_req_ms > 120000) e->cancel = true;
        if (e->cancel.load()) return;
        r.done = false;
        r.ts_ms = wallNow();
        e->body = toJson(r);
        e->ts_ms = r.ts_ms;
        e->state = "running";
        e->dirty = true;
    };

    Result r;
    bool ok = scan(opt, e->cancel, r);
    long long now = wallNow();
    std::string body;
    if (ok) {
        r.ts_ms = now;
        body = toJson(r);
    }
    else {
        nlohmann::json j;
        j["ok"] = false;
        j["state"] = "error";
        j["mount"] = e->mount;
        j["path"] = e->path;
        j["error"] = r.error.empty() ? std::string("scan failed") : r.error;
        j["ts_ms"] = now;
        j["nodes"] = nlohmann::json::array();
        body = j.dump();
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!ok && r.error == "cancelled") {
            // 没人看被取消：回到「没扫过」，下次请求重新开始
            e->body.clear();
            e->ts_ms = 0;
            e->state = "starting";
            e->dirty = false;
        }
        else {
            e->body = std::move(body);
            e->ts_ms = now;
            e->state = ok ? "done" : "error";
            e->dirty = true;
        }
    }
    if (ok) {
        logLine(2, "[storage] scan done: %s%s (%llu ms, %llu entries)", e->mount.c_str(),
              e->path.c_str(), (unsigned long long)r.scan_ms, (unsigned long long)r.entries);
        saveDisk(e);
    }
    else if (r.error != "cancelled") {
        logLine(1, "[storage] scan failed: %s%s: %s", e->mount.c_str(), e->path.c_str(),
                r.error.c_str());
    }
}

} // namespace rtstorage
