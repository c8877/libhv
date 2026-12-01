#pragma once
// 设备目录树快照缓存（管理面）。
//
// 为什么要缓存：800G / 百万文件的分区整盘遍历要几十秒到几分钟，一次 HTTP 请求
// 等不了。扫描在 agent 的后台线程里做，每 1.2 秒用 STORAGE_SNAP 把「截至目前」
// 推给 relay；管理面的 500ms worker 把拼好的分片收进这里，页面轮询时直接读内存，
// 不再让浏览器挂着等设备。关掉页面后扫描结果仍然留着，下次打开立即出数。
//
// 边界：单份 body 最大 4MB（relay 组装时已限制），全局 64MB；每台设备最多 8 个
// key（分区根 + 几个展开的目录），超了按最久未读淘汰；正在扫（!done）的最后才淘汰。

#include "relay/relay_types.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace storage_cache {

// 超过这个时长的快照当作不存在：agent 侧同一 TTL 会自动重扫，页面重新走「扫描中」。
static const long long kStaleMs = 5 * 60 * 1000;

struct Entry {
    std::string body;      // '\1'+gzip 或 '\0'+明文（与 STORAGE_DATA 一致）
    bool        done = false;
    uint32_t    gen = 0;
    long long   ts_ms = 0;   // 快照时间（agent 侧的钟，只用于展示）
    long long   recv_ms = 0; // relay 收到这份快照的时间（判断过期只看它）
    bool        has = false;
};

// key = mount + "\n" + path + "\n" + depth，与 agent/relay 的约定一致
std::string makeKey(const std::string& mount, const std::string& path, int depth);

// 写入一份快照（管理面 500ms worker 调用）
void put(const StorageSnap& s, long long now_ms);
// 读取；没有则 has=false。recv_ms 是 relay 收到这份快照的时间，过期判断只看它。
bool get(const std::string& devid, const std::string& key, Entry& out);
// 强制重扫前清掉旧结果，避免页面看到上一轮的 done
void dropKey(const std::string& devid, const std::string& key);
// 按容量/设备数限制淘汰
void prune(long long now_ms);
// 设备下线/删除时清掉它的所有快照
void clear();

} // namespace storage_cache
