# Agent 插件框架

设备侧功能不再全部编译进 `rtunnel-agent`。可选的系统能力以 `lib<id>.so` 的形式安装到设备，
由 agent 用 `dlopen/dlsym/dlclose` 加载、卸载和重载；插件的界面用 JSON 描述，前端按 schema
动态生成表格、表单和动作按钮，不再为每个功能写一套 Vue 页面。

系统运维（`sysop`）是第一个迁移到该框架的功能，用来验证 ABI、权限和界面 schema 是否够用。

## 1. 边界与取舍

- **插件是设备上的原生代码**，以 `rtunnel` 账号在 agent 进程内运行，不提供沙箱。
  因此安装插件等价于在该设备上以 agent 权限执行代码，只有 `device.plugin.write`
  权限的主体可以安装/删除。插件不能自行提权；需要 root 的操作仍走
  `rtunnel-agent-root` 的 op 白名单，由插件调用宿主提供的 `root_call`。
- **ABI 只暴露 C 接口和 JSON 字符串**。插件不链接 libhv、不共享 agent 的 C++ 类型，
  避免编译器/STL 版本差异导致崩溃；插件只依赖 `rt_plugin.h` 和 libc。
- **一个插件一个 `.so`**，文件名 `lib<id>.so`，`id` 只允许 `[a-z][a-z0-9_-]{1,31}`。
  同一 id 同时只能加载一个实例。
- **调用线程**：`invoke` 可能在 agent 的查询线程或 HTTP 工作线程上并发调用，
  插件必须自己保证线程安全；宿主只保证同一插件的 `unload` 不会与进行中的
  `invoke` 并发（引用计数归零后才 `dlclose`）。
- **卸载不是热更新银弹**：插件自己打开的 fd、起的线程、注册的回调必须在
  `rt_plugin_shutdown` 里释放，否则 `dlclose` 只是解除映射，资源仍然泄漏。
  `reload` 的语义是 `shutdown → dlclose → dlopen → init`，不保留任何内存状态。

## 2. 目录与安装布局

```
/opt/rtunnel/agent/versions/<ver>/plugins/libsysop.so   # 随包分发（只读）
/opt/data/plugins/<id>/lib<id>.so                      # 现场安装（可写）
/opt/data/etc/plugins.json                             # 启用状态与安装记录
```

查找顺序：`/opt/data/plugins` → `<agent 二进制目录>/../plugins` → `<agent 二进制目录>/plugins`。
同名 id 以先找到的为准；随包插件被现场安装的同 id 插件覆盖，便于灰度替换。

`plugins.json` 只存元数据（id、文件、版本、启用状态、安装时间、sha256），
不存插件自己的配置。插件配置放 `/opt/data/etc/plugins/<id>.json`，由插件自己读写
（宿主提供 `config_path`）。

## 3. ABI

`rtunnel/agent/plugin/rt_plugin.h`：

```c
#define RT_PLUGIN_ABI 1

typedef struct rt_host_api {
    int size;                                   // 结构体大小，向后兼容用
    const char* (*root_call)(const char* op, const char* params_json, int timeout_ms);
    void (*log)(int level, const char* msg);
    const char* (*data_dir)(void);
    const char* (*agent_version)(void);
} rt_host_api;

typedef struct rt_plugin_desc {
    int abi;                 // 必须等于 RT_PLUGIN_ABI
    const char* id;
    const char* name;
    const char* version;
    const char* description;
    const char* ui_json;     // 界面 schema，可为空
    const char* ops_json;    // [{"name","title","write","timeout_ms"}]，调用白名单
} rt_plugin_desc;

// 必须导出：
const rt_plugin_desc* rt_plugin_entry(void);
// 可选：
int rt_plugin_init(const rt_host_api* host);   // 返回 0 成功
void rt_plugin_shutdown(void);
// 必须导出：成功/失败都返回 JSON 对象（{"ok":true,"data":...} / {"ok":false,"error":...}）。
// 返回值由插件 malloc，宿主调用 rt_plugin_free 释放。
char* rt_plugin_invoke(const char* op, const char* params_json);
void rt_plugin_free(char* s);
```

`rt_host_api` 的字符串只在本次调用期间有效。`root_call` 返回的字符串由宿主释放前
拷贝；插件不要保存指针。宿主对 `ops_json` 做白名单校验，未声明的 op 直接拒绝。

## 4. 生命周期

| 动作 | 过程 | 失败处理 |
|---|---|---|
| install | 上传到临时文件 → 校验 ELF/ABI/id → 原子 rename 到 `plugins/<id>/` → 尝试加载 | 加载失败保留文件并标记 `broken`，可删除或重装 |
| load | `dlopen(RTLD_NOW|RTLD_LOCAL)` → 校验 `rt_plugin_entry`/ABI/id → `rt_plugin_init` | 失败 `dlclose`，返回可读原因 |
| unload | 等待引用计数归零（超时 5s）→ `rt_plugin_shutdown` → `dlclose` | 有调用未返回时返回 `busy`，不强行卸载 |
| reload | unload → load，保留 enabled 状态 | 失败时保持 unloaded，状态里带错误 |
| delete | unload → 删除目录与状态记录 | 文件被占用时返回原因，不删状态 |

启动时按 `plugins.json` 的 enabled 列表加载；没有记录时加载 `plugins/` 下所有
`lib<id>.so` 并记为 enabled。加载失败的插件不影响 agent 启动，只在插件列表里显示
`broken` 与原因。

## 5. HTTP 接口

agent（本地页与管理台共用，管理台经 relay 代理）：

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/v1/plugins` | 列表：id/name/version/state/enabled/error/ui 摘要 |
| GET | `/api/v1/plugins/<id>/schema` | 该插件的 UI schema |
| POST | `/api/v1/plugins/<id>/call` | 只读 op；写 op 走 `plugin_call_write`（管理台需 `device.plugin.write`） |
| POST | `/api/v1/plugins/install` | 原始 `.so` 字节，`X-Plugin-File: lib<id>.so` |
| POST | `/api/v1/plugins/<id>/load` | 加载 |
| POST | `/api/v1/plugins/<id>/unload` | 卸载 |
| POST | `/api/v1/plugins/<id>/reload` | 重载 |
| DELETE | `/api/v1/plugins/<id>` | 删除 |

`install` 的请求体上限 16 MiB，只接受 `\x7fELF`，并校验 `rt_plugin_entry` 与
声明 id 和文件名一致。管理台接口在 relay 侧用 `device.plugin.read`（列表/schema/call 只读 op）
与 `device.plugin.write`（安装/生命周期/写 op）控制；所有写动作落审计。

协议上复用现有的 SYSOP 请求通道：插件调用编码成 `plugin_call`（只读）或
`plugin_call_write`（写），参数 `{"id":...,"op":...,"params":...}`。这样不需要新增帧类型；
只读权限的账号也能看插件界面，写 op 由 relay 校验 `device.plugin.write`、agent 再按
`ops_json` 的 `write` 标记拒绝走只读入口的写调用。

## 6. UI schema

```json
{
  "title": "系统运维",
  "nav": [
    { "id": "host", "label": "设备", "cards": [ ... ] },
    { "id": "net", "label": "网络", "widget": "sysop-net", "props": { "devid": "$devid" } }
  ]
}
```

- `nav[]`：页签。`id` 与设备页 `?cat=` 一致；`widget` 用于复杂面板（网络配置、
  外设这样有强交互的），前端按名字找注册组件，`props` 只传 `$devid`/`$isLocal`
  这类宿主变量。新插件应优先用 cards。
- 卡片类型：
  - `table`：`load`（op）、`columns[{key,label,type,width,align,format}]`、
    `actions[{label,op,params,confirm,danger,when}]`、`empty`、`refresh_ms`。
  - `form`：`fields[{key,label,type,required,options,min,max,placeholder,show_if}]`、
    `submit`（op）、`submit_text`、`confirm`、`danger`、`ai_form`。
  - `kv`：`load`、`items[{label,key,format}]`。
  - `text`：`load`、`key`、`meta`、`copy`。
  - `actions`：一组 `{label,op,params,confirm,danger}` 按钮。
- 表达式只支持 `$devid`、`$isLocal`、`$row.<key>`、`$form.<key>`，由前端解析；
  不支持任意脚本。
- 值格式：`bytes` / `time_ms` / `mono` / `tag` / `bool` / `percent`。
- `show_if: { "field": "cmd", "equals": "dmesg" }`、`options_from` 从同一卡片
  已加载数据里取 `data.<path>`，用于“链”“接口”这类动态下拉。
- action 的 `params` 里 `$row.x` 取当前行，`$form.x` 取同卡片表单值；
  未声明的字段不传给后端，避免前端拼任意参数。

前端组件：`components/PluginView.vue`（渲染 nav + cards）、
`components/plugin/PluginCard.vue`（table/form/kv/text/actions）、
`components/plugin/PluginForm.vue`。复杂面板通过 `widget` 注册表复用现有组件，
不为插件再写页面级表格和弹层。

## 7. sysop 迁移

`libsysop.so` 直接编译现有的 `sysop_service.cpp`（不重写业务逻辑），导出
`rt_plugin_invoke` 转发到 `rtsysop::run`。这样做的好处：

- 行为、参数校验、root helper 协议完全不变，迁移风险集中在加载路径；
- agent 核心的 `rtsysop::run` 变成到插件的桥（`sysop_bridge.cpp`），
  服务启停、电源、进程信号这些内部调用也走同一条路径，插件缺失时报
  「系统运维插件未加载」，不会静默降级；
- `rtunnel-agent-root` 仍静态编译 `sysop_service.cpp`，helper 不依赖插件。

UI 迁移分阶段进行，保证任何时刻不出现第二份实现：

1. 第一版插件页只渲染已经转成 schema 的分组（设备信息、资源限制、用户），
   系统运维页签仍保留原有完整面板；两边共用同一个插件后端，不存在第二份业务逻辑。
2. 后续每个分组先在插件 schema 里补齐 `table/form/kv/text`（必要时用 `widget`
   复用现有组件），再从 SysopPanel 删除对应面板；删完一个分组再迁下一个。
3. 网络配置、外设这类交互密集的面板最终通过 `widget` 注册表复用，不复制页面。

## 8. 版本与兼容

- `rt_plugin_abi` 只增不改：结构体尾部追加字段时调用方按 `size` 判断。
- 插件版本与 agent 版本解耦；agent 只校验 ABI，不校验插件版本。
- `ops_json` 在加载时解析，格式错误视为加载失败。
- 升级 agent 不自动删除插件；插件在 `init` 里自行判断宿主能力（`host->size`）。

## 9. 测试

- `make unittest` 增加 `plugin_host_test`：安装/加载/卸载/重载/删除、非法 ELF、
  错误 ABI、未声明 op、卸载时有并发调用、重复 id。
- `rtunnel/tests/ui/admin/plugins.js`：插件列表、加载/卸载、schema 渲染的表单提交。
- sysop 用例保持现有断言，验证迁移后行为不变。
