#pragma once
// agent 插件运行时：安装、加载、卸载、重载、删除。
//
// 一个插件是一个 lib<id>.so，导出 rt_plugin.h 里的 C 接口。运行时只依赖
// dlopen/dlsym/dlclose，不把插件链接进 agent；插件之间互相隔离（RTLD_LOCAL）。
#include "cpputil/json.hpp"

#include <string>
#include <vector>

namespace rtplug {

struct OpInfo {
    std::string name;
    std::string title;
    bool write = false;
    int timeout_ms = 9000;
};

struct PluginInfo {
    std::string id;
    std::string name;
    std::string version;
    std::string description;
    std::string path;
    std::string sha256;
    std::string error;      // 最近一次加载/安装失败原因
    bool enabled = false;
    bool loaded = false;
    bool builtin = false;   // 随 agent 包分发（只读目录）
    long long installed_at = 0;
    std::vector<OpInfo> ops;
    std::string ui_json;
};

struct Config {
    std::string primary_dir;              // /opt/data/plugins，可写
    std::vector<std::string> bundled_dirs; // 随包目录，只读
    std::string state_file;               // /opt/data/etc/plugins.json
    std::string agent_version;
};

// 幂等；进程启动时调用一次。目录不存在会创建。
void init(const Config& cfg);

// 重新扫描目录与状态文件；不会重复加载已加载的插件。
void rescan();

std::vector<PluginInfo> list();
bool get(const std::string& id, PluginInfo& out);
bool opInfo(const std::string& id, const std::string& op, OpInfo& out);
std::string schema(const std::string& id);

// op 必须在插件的 ops_json 里声明。返回的 body 一定是 JSON 对象。
struct CallResult {
    bool ok = false;
    std::string body;
};
CallResult call(const std::string& id, const std::string& op, const std::string& params_json);

// 安装：filename 必须是 lib<id>.so，data 是 .so 原始字节。
bool install(const std::string& filename, const std::string& data, std::string& err);
bool load(const std::string& id, std::string& err);
bool unload(const std::string& id, std::string& err);
bool reload(const std::string& id, std::string& err);
bool remove(const std::string& id, std::string& err);

// 给插件用的宿主回调（内部使用）
std::string hostRootCall(const std::string& op, const std::string& params_json, int timeout_ms);

bool validId(const std::string& id);

} // namespace rtplug
