#pragma once
// 只读采集类插件（sysinfo-*）的桥。
//
// 进程、网络、存储统计的实现已经搬到 lib<id>.so：agent 核心只保留「取一帧」的入口，
// 供 relay 的 PROC_REQ / NET_REQ / STORAGE_REQ 与本地页 /api/v1/{procs,net,storage} 共用。
#include "cpputil/json.hpp"

#include <string>

namespace rtinfo {

// 插件 id；改了插件目录名要同步这里和 ops 路由。
extern const char* const kProcPlugin;
extern const char* const kNetPlugin;
extern const char* const kStoragePlugin;

// 一页进程列表；与原来的 procsListJson 输出一致（op/entries/summary/...）。
std::string procsListJson(const nlohmann::json& req);
// 单进程详情；失败时返回 {"op":"detail","error":...}。
std::string procDetailJson(int pid);
// 网络快照；失败时返回带 summary 占位的对象，前端据此显示「不可用」。
std::string netSnapshotJson(const nlohmann::json& req);
// 预热采样：只更新插件内缓存，失败静默（下一个请求会重新采样）。
void warmProcs();

// 分区目录统计：返回当前快照（没扫完也会立即返回，state=running），
// 字段与原来的 storageTreeJson 一致；插件缺失时返回 ok=false + error。
std::string storageTreeJson(const nlohmann::json& req);
// 取一份待推送的快照；没有新内容返回 false。body 是明文 JSON，
// gzip 与分片由调用方做（插件 ABI 不传二进制）。
bool storageTakePush(std::string& key, uint32_t& gen, bool& done, std::string& body);

} // namespace rtinfo
