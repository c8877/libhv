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
//   int   rt_plugin_busy(void);   // 非 0 表示有长任务在跑，宿主空闲回收时跳过它
//        // 插件按需加载、空闲卸载：宿主只在有调用/有租约时才保持它加载，
//        // 长时间没人用会 dlclose 回收内存。跑后台作业（扫描、导出…）的插件
//        // 必须导出它，否则作业会被空闲回收打断。
//   char* rt_plugin_stream(const char* op, const char* params_json);
//        // 流式 op：返回一次性执行描述（JSON），由宿主建立并管理流，
//        // 内存用 rt_plugin_free 释放。描述格式：
//        //   {"ok":true,"kind":"cmd","argv":["journalctl","-f",...]}
//        //   {"ok":true,"kind":"tty","path":"/dev/ttyS0","baud":115200,
//        //    "readonly":true}
//        //   {"ok":false,"error":"..."}
//        // 宿主只执行描述里的动作，不接受插件自己开 fd/起线程。
//
// 线程模型：invoke 可能被多个线程并发调用，插件自己保证线程安全；宿主只保证
// unload 等待所有进行中的 invoke 返回后才 dlclose。shutdown 返回后插件不得再
// 使用宿主传入的指针，也不得留下线程或 fd。
//
// ABI 版本：
//   1 - id/name/version/description/ui_json/ops_json
//   2 - 追加 arch/doc_md/default_enabled/build_time
//   3 - 追加 kind/host_min，宿主 API 追加 host_kind/host_version；三类宿主统一。

#ifdef __cplusplus
extern "C" {
#endif

#define RT_PLUGIN_ABI 3

// 界面 schema 的版本。ui_json 顶层写 "schema_version": N；缺省按 1 处理
// （引入版本号之前发布的插件）。高于本值的插件会被宿主拒绝加载——宁可报
// 「界面版本不兼容」，也不要让新 schema 在旧渲染器里静默变形。
#define RT_UI_SCHEMA_VERSION 5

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
    // 追加（按 size 判断存在）：宿主当前 agent 构建对应的 root helper 指纹。
    // 插件与 helper 分开构建，编译期指纹可能不同；插件初始化时必须用它对齐，
    // 否则升级 agent/helper 后旧插件调用特权 op 会全部报「不兼容」。
    const char* (*helper_id)(void);

    // ---- ABI 3：统一宿主 ----
    // 宿主类型："agent" | "relay" | "client"
    const char* (*host_kind)(void);
    // 宿主版本号（agent/relay/client 各自 --version 的值）
    const char* (*host_version)(void);
} rt_host_api;

typedef struct rt_plugin_desc {
    int abi;  // 必须等于 RT_PLUGIN_ABI
    const char* id;
    const char* name;
    const char* version;
    const char* description;   // 一句话说明，表格/列表里用
    // 界面 schema，见 docs/design/agent-plugins.md；可为空。
    const char* ui_json;
    // [{"name":"users","title":"用户","write":false,"timeout_ms":9000}]；
    // 未在这里声明的 op 会被宿主直接拒绝。
    const char* ops_json;

    // ---- ABI 2 ----
    // 目标架构：x86_64 / armv7l / aarch64 / all。宿主安装前校验。
    const char* arch;
    // Markdown 功能说明（支持表格、围栏代码里的 ASCII 图）。安装包里通常还会
    // 带一份 README.md，那份优先。
    const char* doc_md;
    // 首次安装时是否默认加载；之后以设备上的配置为准。
    int default_enabled;
    const char* build_time;

    // ---- ABI 3：统一宿主 ----
    // 插件类型，必须与宿主一致："agent" | "relay" | "client"
    const char* kind;
    // 可选：最低宿主版本（如 "1.6.220"），空串表示不限制
    const char* host_min;
} rt_plugin_desc;

typedef const rt_plugin_desc* (*rt_plugin_entry_fn)(void);
typedef int (*rt_plugin_init_fn)(const rt_host_api* host);
typedef void (*rt_plugin_shutdown_fn)(void);
typedef int (*rt_plugin_busy_fn)(void);
typedef char* (*rt_plugin_invoke_fn)(const char* op, const char* params_json);
typedef char* (*rt_plugin_stream_fn)(const char* op, const char* params_json);
typedef void (*rt_plugin_free_fn)(char* s);

#ifdef __cplusplus
}
#endif
