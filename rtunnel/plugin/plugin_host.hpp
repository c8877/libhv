#pragma once
// 统一插件宿主运行时：agent / relay / client 共用同一套安装、加载、卸载、重载、
// 版本管理与调用逻辑。每个宿主进程只初始化一个实例（Config.kind 决定宿主类型）。
//
// 一个插件是一个 lib<id>.so，导出 rt_plugin.h 里的 C 接口。运行时只依赖
// dlopen/dlsym/dlclose，不把插件链接进 agent；插件之间互相隔离（RTLD_LOCAL）。
//
// 目录布局（primary 可写，bundled 随包只读）：
//   <primary>/<id>/versions/<ver>/lib<id>.so
//   <primary>/<id>/versions/<ver>/plugin.json
//   <primary>/<id>/versions/<ver>/README.md
//   <primary>/<id>/current -> versions/<ver>
//   <bundled>/<id>/lib<id>.so                      （旧布局，只有一个版本）
//
// 状态文件记录 enabled（默认是否加载）、active/previous 版本；版本目录里的
// manifest 记录版本、架构、说明。回滚只是把 current 指回上一个可用版本。
#include "cpputil/json.hpp"

#include <map>
#include <string>
#include <vector>

namespace rtplug {

struct OpInfo {
    std::string name;
    std::string title;
    bool write = false;
    int timeout_ms = 9000;
    std::string perm;   // 写 op 需要的权限（缺省 device.plugin.write）
};

struct PluginVersion {
    std::string version;
    std::string dir;      // 版本目录；随包老布局为空
    std::string path;     // .so 路径
    std::string sha256;
    std::string changelog;
    long long installed_at = 0;
    bool builtin = false;
};

struct PluginInfo {
    std::string id;
    std::string kind;          // agent / relay / client
    std::string name;
    std::string version;        // 当前激活版本
    std::string description;
    std::string path;
    std::string sha256;
    std::string error;          // 最近一次加载/安装失败原因
    std::string active_version;
    std::string previous_version;
    std::string arch;
    bool enabled = false;       // 允许加载（落盘，重启后仍然生效）；按需加载时是「允许被自动加载」
    bool loaded = false;        // 当前是否已 dlopen（空闲会被回收，enabled 且未 loaded 是正常状态）
    long long last_used_ms = 0; // 最近一次调用/租约时间，界面显示空闲时长用
    long long idle_ms = 0;      // 距上次使用的毫秒数（list 时计算）
    bool builtin = false;       // 当前版本随 agent 包分发（只读）
    bool has_doc = false;
    long long installed_at = 0;
    std::vector<OpInfo> ops;
    std::vector<PluginVersion> versions;
    std::string ui_json;
    int ui_schema = 0;           // ui_json.schema_version，缺省按 1 记
    int ui_order = 100;          // ui_json.order：页签排序，越小越靠前
    std::string ui_category;     // ui_json.category：功能分类（命令面板分组用）
    std::string doc_md;         // 描述符里内嵌的 Markdown（安装包 README.md 优先）
};

struct Config {
    std::string kind = "agent";           // agent / relay / client
    std::string primary_dir;              // 可写插件目录
    std::vector<std::string> bundled_dirs; // 随包目录，只读
    std::string state_file;               // 状态文件
    std::string host_version;             // 宿主版本号
    std::string arch;                     // x86_64 / armv7l / ...
    // 按需加载：启动只扫描元数据，不 dlopen；首次调用或收到租约时才加载。
    bool on_demand = true;
    // 空闲多久后卸载（毫秒）。0 表示不自动卸载（等价于常驻）。
    long long idle_ttl_ms = 300000;
    // 宿主能力：仅 agent 提供 root_call 与流式操作，relay/client 为 false/nullptr。
    bool allow_stream = false;
    const char* (*root_call)(const char* op, const char* params_json, int timeout_ms) = nullptr;
    const char* (*helper_id)(void) = nullptr;
};

// 幂等；进程启动时调用一次。目录不存在会创建。
void init(const Config& cfg);

// 重新扫描目录与状态文件；不会重复加载已加载的插件。
void rescan();

// 空闲回收：卸载「已加载、无在途调用、无租约、空闲超过 idle_ttl_ms」的插件。
// 由 agent 的定时器调用；返回本次卸载的数量。
int reapIdle();

// 租约：页面/relay 声明「这些插件我马上要用」，在 ttl_ms 内不许空闲回收。
// 传空 ids 表示给当前所有 enabled 插件续租。ttl_ms<=0 表示立即释放租约。
void lease(const std::vector<std::string>& ids, long long ttl_ms);

// 记一次使用（调用路径内部已自动记录，外部一般不用）。
void touch(const std::string& id);

// 长驻引用：插件流（cmd/tty）打开期间持有，空闲回收不会卸载它。
void pin(const std::string& id);
void unpin(const std::string& id);

// 插件当前是否已 dlopen（预热这类「不该把插件拉起来」的路径用它判断）。
bool isLoaded(const std::string& id);

// 插件可写数据目录（<状态文件目录>/plugins/<id>）。
std::string dataDir(const std::string& id);

std::vector<PluginInfo> list();
bool get(const std::string& id, PluginInfo& out);
bool opInfo(const std::string& id, const std::string& op, OpInfo& out);
std::string schema(const std::string& id);
// 当前版本的 Markdown 说明（README.md），没有返回空串。
std::string doc(const std::string& id);

// op 必须在插件的 ops_json 里声明。返回的 body 一定是 JSON 对象。
struct CallResult {
    bool ok = false;
    std::string body;
};
CallResult call(const std::string& id, const std::string& op, const std::string& params_json);
// 带宿主侧超时的调用：超过 timeout_ms 返回超时错误，不会无限阻塞调用线程。
// 插件函数无法强制中止，超时后仍在后台完成，inflight 保护直到它返回才允许卸载。
CallResult call(const std::string& id, const std::string& op, const std::string& params_json,
                int timeout_ms, bool* timed_out);

// 流式 op：插件需导出可选的 rt_plugin_stream，返回执行描述（cmd/tty），
// 由 agent 建立并持有流的生命周期。spec 是描述 JSON（已校验为对象）。
bool streamSpec(const std::string& id, const std::string& op, const std::string& params_json,
                std::string& spec, std::string& err);

// 安装/更新：data 可以是 ELF（单个 .so）或 tar.gz（含 plugin.json + lib<id>.so
// + README.md）。同版本重复安装会覆盖并重载。
// out_id/out_version 可选：调用方（设备页安装、批量部署）需要知道到底装的是哪个
// 插件/版本，包名不一定是 lib<id>.so（tar.gz 的包名可以是任意名字）。
bool install(const std::string& filename, const std::string& data, std::string& err,
             std::string* out_id = nullptr, std::string* out_version = nullptr);

bool load(const std::string& id, std::string& err);
bool unload(const std::string& id, std::string& err);     // 停止加载，保留文件与默认加载关
bool reload(const std::string& id, std::string& err);
bool enable(const std::string& id, std::string& err);     // 设为默认加载并立即加载
bool remove(const std::string& id, std::string& err);     // 删除全部版本（随包版本回落）
bool removeVersion(const std::string& id, const std::string& version, std::string& err);
bool rollback(const std::string& id, const std::string& version, std::string& err);
bool activate(const std::string& id, const std::string& version, std::string& err);

bool validId(const std::string& id);
bool validVersion(const std::string& v);

// 校验 ui_json 并取出界面 schema 版本（缺省 1）。宿主与单测共用同一份判断：
// 不是对象、版本非整数、或高于 RT_UI_SCHEMA_VERSION 都返回 false 并给出原因。
bool parseUiSchema(const std::string& ui_json, int& schema_version, std::string& err,
                   int* order = nullptr, std::string* category = nullptr);

} // namespace rtplug
