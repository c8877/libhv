#pragma once
// rtunnel agent 插件 ABI。
//
// 插件是一个独立的 lib<id>.so，只依赖 libc 和本头文件；不链接 libhv、不共享
// agent 的 C++ 类型。所有跨边界的数据都是 JSON 字符串，避免编译器/STL 版本差异。
//
// 必须导出：
//   const rt_plugin_desc* rt_plugin_entry(void);
//   char* rt_plugin_invoke(const char* op, const char* params_json);
//   void  rt_plugin_free(char* s);
// 可选：
//   int   rt_plugin_init(const rt_host_api* host);   // 0 成功
//   void  rt_plugin_shutdown(void);
//
// 线程模型：invoke 可能被多个线程并发调用，插件自己保证线程安全；宿主只保证
// unload 等待所有进行中的 invoke 返回后才 dlclose。shutdown 返回后插件不得再
// 使用宿主传入的指针，也不得留下线程或 fd。

#ifdef __cplusplus
extern "C" {
#endif

#define RT_PLUGIN_ABI 1

typedef struct rt_host_api {
    // 结构体大小：后续版本追加字段时，插件按 size 判断字段是否存在。
    int size;
    // 调用 rtunnel-agent-root 的白名单 op。返回 JSON 文本，指针只在本次调用
    // 期间有效，插件需要自己拷贝。失败时返回 {"ok":false,"error":...}。
    const char* (*root_call)(const char* op, const char* params_json, int timeout_ms);
    // level: 0=debug 1=info 2=warn 3=error
    void (*log)(int level, const char* msg);
    // 插件可写目录（/opt/data/etc/plugins/<id>），init 时已创建。
    const char* (*data_dir)(void);
    const char* (*agent_version)(void);
} rt_host_api;

typedef struct rt_plugin_desc {
    int abi;  // 必须等于 RT_PLUGIN_ABI
    const char* id;
    const char* name;
    const char* version;
    const char* description;
    // 界面 schema，见 docs/design/agent-plugins.md；可为空。
    const char* ui_json;
    // [{"name":"users","title":"用户","write":false,"timeout_ms":9000}]；
    // 未在这里声明的 op 会被宿主直接拒绝。
    const char* ops_json;
} rt_plugin_desc;

typedef const rt_plugin_desc* (*rt_plugin_entry_fn)(void);
typedef int (*rt_plugin_init_fn)(const rt_host_api* host);
typedef void (*rt_plugin_shutdown_fn)(void);
typedef char* (*rt_plugin_invoke_fn)(const char* op, const char* params_json);
typedef void (*rt_plugin_free_fn)(char* s);

#ifdef __cplusplus
}
#endif
