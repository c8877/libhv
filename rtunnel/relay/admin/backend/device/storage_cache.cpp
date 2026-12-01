// 目录树快照缓存实现：单锁 + LRU 淘汰。
#include "device/storage_cache.hpp"

#include <algorithm>
#include <vector>

namespace storage_cache {

namespace {

struct Slot {
    std::string devid;
    std::string key;
    std::string body;
    bool        done = false;
    uint32_t    gen = 0;
    long long   ts_ms = 0;
    long long   used_ms = 0;
};

std::mutex g_mu;
std::unordered_map<std::string, Slot> g_map;   // devid + "\n" + key -> Slot
size_t g_bytes = 0;

const size_t kMaxGlobalBytes = 64 * 1024 * 1024;
const size_t kMaxPerDevice = 8;

std::string slotKey(const std::string& devid, const std::string& key) {
    return devid + '\n' + key;
}

void eraseSlot(std::unordered_map<std::string, Slot>::iterator it) {
    g_bytes -= it->second.body.size();
    g_map.erase(it);
}

} // namespace

std::string makeKey(const std::string& mount, const std::string& path, int depth) {
    return mount + '\n' + path + '\n' + std::to_string(depth);
}

void put(const StorageSnap& s, long long now_ms) {
    if (s.devid.empty() || s.key.empty() || s.body.empty()) return;
    std::lock_guard<std::mutex> lk(g_mu);
    std::string sk = slotKey(s.devid, s.key);
    auto it = g_map.find(sk);
    if (it != g_map.end()) {
        // 同一轮（gen 相同）里，扫描中的快照不能盖掉已经 done 的结果；
        // gen 变大说明设备重新扫过，必须整份替换（进度也要能覆盖旧的最终结果）。
        if (s.gen < it->second.gen) return;
        if (s.gen == it->second.gen && it->second.done && !s.done) return;
        g_bytes -= it->second.body.size();
        it->second.body = s.body;
        it->second.done = s.done;
        it->second.gen = s.gen;
        it->second.ts_ms = (long long)s.ts_ms;
        it->second.used_ms = now_ms;
        g_bytes += it->second.body.size();
        return;
    }
    Slot slot;
    slot.devid = s.devid;
    slot.key = s.key;
    slot.body = s.body;
    slot.done = s.done;
    slot.gen = s.gen;
    slot.ts_ms = (long long)s.ts_ms;
    slot.used_ms = now_ms;
    g_bytes += slot.body.size();
    g_map.emplace(std::move(sk), std::move(slot));
}

bool get(const std::string& devid, const std::string& key, Entry& out) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_map.find(slotKey(devid, key));
    if (it == g_map.end()) return false;
    const Slot& s = it->second;
    out.body = s.body;
    out.done = s.done;
    out.gen = s.gen;
    out.ts_ms = s.ts_ms;
    out.has = !s.body.empty();
    return out.has;
}

void dropKey(const std::string& devid, const std::string& key) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_map.find(slotKey(devid, key));
    if (it != g_map.end()) eraseSlot(it);
}

void dropDevice(const std::string& devid) {
    std::lock_guard<std::mutex> lk(g_mu);
    for (auto it = g_map.begin(); it != g_map.end();) {
        if (it->second.devid == devid) {
            g_bytes -= it->second.body.size();
            it = g_map.erase(it);
        }
        else {
            ++it;
        }
    }
}

void prune(long long now_ms) {
    (void)now_ms;
    typedef std::unordered_map<std::string, Slot> Map;
    typedef Map::iterator It;
    std::lock_guard<std::mutex> lk(g_mu);
    // 每台设备最多 kMaxPerDevice 个 key：按最久未读淘汰，正在扫的留着
    std::unordered_map<std::string, std::vector<It>> by_dev;
    for (It it = g_map.begin(); it != g_map.end(); ++it) by_dev[it->second.devid].push_back(it);
    for (auto& kv : by_dev) {
        std::vector<It>& list = kv.second;
        if (list.size() <= kMaxPerDevice) continue;
        std::sort(list.begin(), list.end(), [](const It& a, const It& b) {
            if (a->second.done != b->second.done) return a->second.done;  // done 的先淘汰
            return a->second.used_ms < b->second.used_ms;
        });
        size_t over = list.size() - kMaxPerDevice;
        for (size_t i = 0; i < list.size() && over > 0; ++i) {
            if (!list[i]->second.done) break;   // 正在扫的留着，等它扫完
            eraseSlot(list[i]);
            --over;
        }
    }
    // 全局字节上限
    if (g_bytes <= kMaxGlobalBytes) return;
    std::vector<It> all;
    all.reserve(g_map.size());
    for (It it = g_map.begin(); it != g_map.end(); ++it) all.push_back(it);
    std::sort(all.begin(), all.end(), [](const It& a, const It& b) {
        if (a->second.done != b->second.done) return a->second.done;
        return a->second.used_ms < b->second.used_ms;
    });
    for (size_t i = 0; i < all.size() && g_bytes > kMaxGlobalBytes; ++i) eraseSlot(all[i]);
}

void clear() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_map.clear();
    g_bytes = 0;
}

} // namespace storage_cache
