# Agent 插件框架

设备侧功能不再全部编译进 `rtunnel-agent`。可选的系统能力以 `lib<id>.so` 的形式安装到设备，
由 agent 用 `dlopen/dlsym/dlclose` 加载、卸载和重载；插件的界面用 JSON 描述，前端按 schema
动态生成表格、表单和动作按钮，不再为每个功能写一套 Vue 页面。

agent 的功能按「有特权的操作」和「只读采集」两类拆成插件：

- 系统运维 6 个：`sysop-host`、`sysop-proc`、`sysop-svc`、`sysop-sec`、`sysop-net`、`sysop-dev`
- 只读采集 4 个：`sysinfo-proc`（进程）、`sysinfo-net`（网络）、
  `sysinfo-storage`（存储）、`sysinfo-metrics`（监控）

每个插件只含自己那组 op，单独安装/升级/回滚；agent 核心按 op 归属把调用路由到对应插件，
不再链接这些实现。

同一套运行时也支撑 relay 侧的插件平台：包仓库、版本与说明文档、批量安装/卸载/回滚，
见第 8 节。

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
- **按需加载 + 空闲回收**：agent 启动只扫描元数据（`probeFile` 读描述符，不调
  `rt_plugin_init`、不起线程），**不 dlopen 任何插件**；第一次 `invoke`/`stream`
  或收到 relay 的租约时才加载。空闲超过 `idle_ttl_ms`（默认 5 分钟）且没有在途
  调用、没有插件流、租约已到期、`rt_plugin_busy()` 返回 0 的插件会被自动卸载
  （只 `dlclose`，**不改 enabled 与状态文件**，下次调用再按需拉起）。因此插件的
  内存状态（采样环形缓冲、作业进度）在卸载后就没了：需要跨卸载保留的必须自己落盘，
  有长任务不能被打断的必须导出 `rt_plugin_busy`。

## 2. 目录与安装布局

```
<primary>/<id>/versions/<ver>/lib<id>.so      # 现场安装的版本（可写）
<primary>/<id>/versions/<ver>/plugin.json     # 版本、架构、说明、changelog
<primary>/<id>/versions/<ver>/README.md       # Markdown 说明（表格/ASCII）
<primary>/<id>/current -> versions/<ver>      # 当前激活版本
<primary>/<id>/versions/<ver>/<id>-<ver>-<arch>.tar.gz  # 仓库生成的安装包
<state_file>                                  # enabled / active_version / previous_version

<bundled>/<id>/lib<id>.so                     # 随包分发（只读，单版本）
<bundled>/<id>/plugin.json
<bundled>/<id>/README.md
```

- `primary` 默认 `/opt/data/plugins`，`state_file` 默认 `/opt/data/etc/plugins.json`；
  `RTUNNEL_PLUGIN_DIR` / `RTUNNEL_PLUGIN_STATE` 可覆盖（测试用，避免多个实例共用目录）。
- `install.sh` 必须创建并交给运行用户：`/opt/data/plugins`（插件版本目录）、
  `/opt/data/files` 与 `/opt/data/files/plugins/stage`（relay 推包落脚点）。
  这些目录的父目录 `/opt/data` 是 `root:rtunnel 0750`，agent 自己建不了；
  缺 `files` 时批量部署会报「无法创建暂存目录」。
- `bundled` 依次尝试 `<agent 二进制目录>/../plugins` 与 `<agent 目录>/plugins`。
- **版本选择**：`current` 软链 > 状态文件 `active_version` > 版本号最高者；随包版本
  不建软链，删除现场版本后自动回落。
- **helper 指纹对齐**：`rt_host_api` 末尾追加 `helper_id`（按 `size` 判断存在）。sysop 插件在
  `rt_plugin_init` 里调用 `rtsysop::pluginInitHost(host)`，把宿主 agent 的 helper 指纹注入自己，
  不再依赖插件编译期指纹；因此 helper 重新构建后不需要把已经安装的插件全部重新部署（旧插件除外）。
- **包签名**：relay 在发布/部署时用 Ed25519 私钥对 tar.gz 原始字节签名（密钥保存在 admin sqlite
  同目录 `plugin-signing.key` 0600 / `plugin-signing.pub` 0644，首次使用生成；公钥可用
  `GET /api/v1/plugins/signing-key` 查看）。一键安装脚本会把该公钥写到设备
  `<配置目录>/rtunnel-agent.plugin-pub.pem`（默认 `/opt/data/etc/rtunnel-agent.plugin-pub.pem`，
  也可在 agent 配置里用 `plugin_pubkey_file` 指定）。设备端 `plugin_install` 在配置了公钥时
  强制要求 `signature` 参数并通过 Ed25519 验签，缺失或不匹配直接拒绝；没有该文件（裸包/旧设备）
  时仍做 sha256 校验并在插件部署日志提示未配置信任锚。
- **包校验**：批量部署推送与设备端 `plugin_install` 都会按任务里的 `sha256` 校验 tar.gz；
  设备安装后把 `.so` 的 `sha256` 写入该版本 `plugin.json`，扫描与加载前均复验，文件被替换/损坏
  的版本会被跳过并记录错误。
- **版本保留**：每个插件现场版本只保留最新 3 个（按版本号比较；当前版本与 `previous_version`
  始终保留），安装时和启动扫描时自动清理旧版本目录，避免设备上版本目录无限增长。
- **插件版本独立于 agent 版本**：内容变化就递增（当前 12 个插件，版本见各自 `plugin.json`）。仓库可以同时保留
  旧版本（如 `1.0.0`）作为回滚目标；安装版本与随包版本同号时，以**安装的那份**为准
  （`versions` 表里同一版本号只会有一行，来源显示「安装」）。
- **可更新提示**：设备详情插件页读取 `/api/v1/plugins`（需要 `plugin.read`），按设备
  `caps_arch` 挑出同架构最高版本，比设备当前 `active_version` 新就在管理表整行淡红 +
  红色 `可更新 <版本>` 标签。该提示只读，更新仍通过批量部署推送 tar.gz。
- 状态文件只存元数据（id、enabled、active/previous、安装时间、sha256），
  插件自己的配置放 插件数据目录（宿主通过 `data_dir()` 提供，当前为状态文件旁的 `plugins/<id>/`，如 `series.json`）。

## 3. ABI

`rtunnel/plugin/rt_plugin.h`（ABI 3，Agent / Relay / Client 三个宿主共用）：

```c
#define RT_PLUGIN_ABI 3

typedef struct rt_host_api {
    int size;                                   // 结构体大小，向后兼容用
    const char* (*root_call)(const char* op, const char* params_json, int timeout_ms);
    void (*log)(int level, const char* msg);
    const char* (*data_dir)(void);
    const char* (*agent_version)(void);

    // ---- ABI 3 ----
    const char* (*host_kind)(void);             // "agent" / "relay" / "client"
    const char* (*host_version)(void);
    const char* (*helper_id)(void);             // agent: root helper 指纹，可为空
} rt_host_api;

typedef struct rt_plugin_desc {
    int abi;                 // 必须等于 RT_PLUGIN_ABI
    const char* id;
    const char* name;
    const char* version;
    const char* description;
    const char* ui_json;     // 界面 schema，可为空
    const char* ops_json;    // [{"name","title","write","timeout_ms"}]，调用白名单

    // ---- ABI 2 ----
    const char* arch;        // x86_64 / armv7l / aarch64 / all
    const char* doc_md;      // 内嵌 Markdown（安装包里的 README.md 优先）
    int default_enabled;     // 首次安装是否默认加载
    const char* build_time;

    // ---- ABI 3 ----
    const char* kind;        // "agent" / "relay" / "client"
    const char* host_min;    // 宿主最低版本（host_version >= host_min）
} rt_plugin_desc;

// 必须导出：
const rt_plugin_desc* rt_plugin_entry(void);
// 可选：
int rt_plugin_init(const rt_host_api* host);   // 返回 0 成功
void rt_plugin_shutdown(void);
// 可选：有长任务在跑（扫描、导出…）时返回非 0，宿主空闲回收会跳过这个插件
int rt_plugin_busy(void);
// 必须导出：成功/失败都返回 JSON 对象（{"ok":true,"data":...} / {"ok":false,"error":...}）。
// 返回值由插件 malloc，宿主调用 rt_plugin_free 释放。
char* rt_plugin_invoke(const char* op, const char* params_json);
// 可选（流式 op）：返回执行描述，由宿主建流并管理生命周期：
//   {"ok":true,"kind":"cmd","argv":["journalctl","-f",...]}
//   {"ok":true,"kind":"tty","path":"/dev/ttyS0","baud":115200,"data_bits":8,
//    "parity":"N","stop_bits":1,"readonly":false,"monitor":false,"takeover":false}
//   {"ok":false,"error":"..."}
// 插件只能描述要打开什么，不能自己开 fd、起线程或持有连接。
char* rt_plugin_stream(const char* op, const char* params_json);
void rt_plugin_free(char* s);
```

`rt_plugin_stream` 与 `rt_plugin_invoke` 共用 `ops_json` 白名单，也共用同一个
`rt_plugin_free`。宿主负责：校验路径（只允许 `/dev/tty*`、`/dev/serial/*`、
`/dev/rfcomm*` 等串口节点）、打开 fd、termios、读回调与窗口流控。需要 root 才能
打开的节点（设备上 `root:dialout 660`）由 `rtunnel-agent-root` 以 SCM_RIGHTS 把 fd
递过来，插件不用关心权限；helper 不可用时才退回本进程打开。

`rt_host_api` 的字符串只在本次调用期间有效。`root_call` 返回的字符串由宿主释放前
拷贝；插件不要保存指针。宿主对 `ops_json` 做白名单校验，未声明的 op 直接拒绝。

## 4. 生命周期

| 动作 | 过程 | 失败处理 |
|---|---|---|
| install | 接受 `.so` 或 tar.gz（`plugin.json` + `.so` + `README.md`）→ 校验 ELF/ABI/id/架构 → 写入 `versions/<ver>/` → 切换 `current` → 按 enabled 加载 | 加载失败保留文件并记录 error，可回滚或删除 |
| load / enable | `dlopen(RTLD_NOW\|RTLD_LOCAL)` → 校验 ABI/id → `rt_plugin_init`；enable 同时把 enabled 落盘 | 失败 `dlclose`，返回可读原因 |
| unload | 等待引用计数归零（5s）→ `rt_plugin_shutdown` → `dlclose`；**enabled 置 false**，文件保留 | 有调用未返回时返回 busy，不强行卸载 |
| reload | unload → load，保留 enabled | 失败保持 unloaded，状态里带错误 |
| activate / rollback | 切换到指定版本（或 `previous_version`）并重新加载 | 版本不存在直接拒绝 |
| delete_version | 删除指定版本的目录；若它是当前版本，先卸载并回落到可用版本 | 当前版本仍被调用时等待后报 busy |
| delete | 删除全部现场版本并卸载；随包版本仍在时回落 | 随包版本不能删 |
| 空闲回收（自动） | 每 30s 扫一遍：已加载 && `inflight==0` && `pins==0` && 租约到期 && 空闲超 `idle_ttl_ms` && `rt_plugin_busy()` 为 0 → `rt_plugin_shutdown` + `dlclose`；**不动 enabled 与状态文件** | 状态文件不动，重启后仍是 enabled |

启动时只扫描元数据（版本、ops、界面 schema、说明），**不加载任何插件**；首次见到
随包插件时按 `default_enabled`（ABI 2）决定 enabled。三类宿主（agent/relay/client）
共用 `rtunnel/plugin/plugin_host.cpp` 的同一套安装/加载/空闲回收代码，各自只注入不同的
`rt_host_api` 能力；插件目录按 kind 分开：`plugins/<kind>/<id>/`。加载只发生在第一次调用、
收到 relay 租约或用户手动 load/enable 时，失败只影响该插件，不会拖住 agent。
`RTUNNEL_PLUGIN_EAGER=1` 退回「启动即加载」，`RTUNNEL_PLUGIN_IDLE_TTL_MS` 调空闲
时长（0 = 不回收）。页面打开期间 relay 按订阅周期下发 `PLUGIN_LEASE` 续租，插件流
（cmd/tty/monitor）打开期间插件被 pin 住，都不会被回收。

## 5. HTTP 接口

设备侧（本地页与管理台共用，管理台经 relay 代理）：

| op | 权限 | 说明 |
|---|---|---|
| `plugin_list` | 读 | id/name/version/loaded/enabled/idle_ms/builtin/versions/ops/doc 摘要 |
| `plugin_schema` | 读 | UI schema |
| `plugin_doc` | 读 | 当前版本 README.md（Markdown 原文） |
| `plugin_versions` | 读 | 版本列表、active/previous |
| `plugin_call` | 读 | 只读 op |
| `plugin_call_write` | 写 | 写 op（relay 先校验 `device.plugin.write`） |
| `plugin_install` | 写 | 安装设备上已存在的 `.so`/tar.gz 路径 |
| `plugin_load` / `plugin_enable` | 写 | 加载 / 设为默认加载 |
| `plugin_unload` / `plugin_uninstall` | 写 | 停止加载（文件保留） |
| `plugin_reload` | 写 | 重载 |
| `plugin_rollback` / `plugin_activate` | 写 | 回滚 / 切到指定版本 |
| `plugin_delete_version` | 写 | 删除指定版本 |
| `plugin_delete` | 写 | 删除插件全部现场版本 |
| `plugin_batch` | 写 | 单设备内的批量动作（最多 64 个 id） |

协议复用 SYSOP 请求通道，不新增帧类型。管理台入口是
`POST /api/v1/agents/:devid/plugin`，路由只要求 `device.plugin.read`，
写 op 在 handler 内再校验 `device.plugin.write` 并写审计。

relay 侧插件平台接口：

| 方法 | 路径 | 权限 | 说明 |
|---|---|---|---|
| GET | `/api/v1/plugins` | `plugin.read` | 仓库列表（按 id 聚合版本） |
| GET | `/api/v1/plugins/:id` | `plugin.read` | 版本、大小、sha、文档链接 |
| GET | `/api/v1/plugins/:id/doc` | `plugin.read` | Markdown 原文 |
| GET | `/api/v1/plugins/:id/download` | `plugin.read` | 下载 `.so` |
| POST | `/api/v1/plugins/upload/:name` | `plugin.write` | 分片上传到 `plugins/_incoming/<dir>` |
| GET | `/api/v1/plugins/upload-status/:name` | `plugin.write` | 查询已上传字节数（断点续传） |
| POST | `/api/v1/plugins/commit` | `plugin.write` | 收进 `plugins/<id>/<ver>/<arch>/` 并生成 tar.gz |
| DELETE | `/api/v1/plugins/:id?version=&arch=` | `plugin.write` | 删除仓库版本 |
| POST | `/api/v1/plugins/deploy` | `plugin.write` | 批量部署（action + devids） |
| GET | `/api/v1/plugins/jobs?batch=` | `plugin.read` | 批次任务与状态汇总 |
| POST | `/api/v1/plugins/jobs/:id/cancel` | `plugin.write` | 取消任务 |

发布/部署入口统一为 `rtunnel-client plugin <publish|list|get|doc|download|delete|deploy|jobs|cancel>`；
`deploy/publish_plugins.sh` 只是它的参数薄壳。

## 6. UI schema

```json
{
  "schema_version": 2,
  "title": "系统运维",
  "nav": [
    { "id": "host", "label": "设备", "cards": [ ... ] },
    { "id": "net", "label": "网络", "widget": "sysop-net", "props": { "devid": "$devid" } }
  ]
}
```

- `schema_version`：界面契约版本，缺省按 1（引入版本号之前发布的插件）。agent 加载时
  用 `RT_UI_SCHEMA_VERSION` 校验：不是整数、小于 1、或高于宿主支持的版本都会拒绝加载并
  给出原因；管理台前端再按自己的 `UI_SCHEMA_VERSION` 判一次，超版本时仍渲染已知卡片，
  但顶部提示“界面比管理台新”。新增卡片类型或改变已有字段语义时必须递增这个值，
  只加可选字段不用动。

- `nav[]`：页签。`id` 与设备页 `?cat=` 一致；`widget` 用于复杂面板（网络配置、
  外设这样有强交互的），前端按名字找注册组件，`props` 只传 `$devid`/`$isLocal`
  这类宿主变量。新插件应优先用 cards。
- 卡片类型：
  - `table`：`load`（op）、`load_params`、`columns[{key,label,width,min_width,align,format,map,sortable}]`、
    `actions[{label,op,params,confirm,danger,when}]`、`empty`、`page_size`。
    数据由接口整体返回时前端分页；接口自己分页时加 `server_page: true`，用
    `total_path`（如 `matched`、`tcp.matched`）取总数，翻页/排序会把
    `page/page_size/sort/dir` 传回 `load`，`sort_map` 把列 key 映射成接口的排序键。
    `default_sort: {prop, order}` 让表头显示默认排序。整列为空（非 root 时看不到
    进程归属）用列上的 `hide_if_empty: true` + 表级 `hide_empty_columns: true` 自动隐藏（分页表只据首页判断，主数据列不标）；列数太少时加一条
    `{key:"__fill", filler:true}` 空白列吃掉剩余宽度。
    `refresh_ms` 让表格自动重取（服务状态这类实时数据）；`filter:{key,options_from,
    option_label,option_value,auto_first,placeholder}` 在卡片头显示筛选下拉，选中值
    并进 `load` 参数并立即重载——GPIO 按芯片、I2C 按总线、Wi-Fi 按接口都用它。
    `auto_first` 只给“选错也无害”的列表用，扫描/探测类不要自动触发。
  
  - `form`：`fields[{key,label,type,required,options,min,max,placeholder,default,hint,show_if}]`、
    `submit`（op）、`submit_text`、`submit_hint`、`confirm`、`danger`、`ai_form`。
    `show_result: true` 把提交结果直接渲染在表单下方（`result_key` 取文本字段，
    默认 `text`，数组按行拼接），诊断/Ping/日志这类“输入+输出”用一张卡片即可；
    `result_refresh_ms` 让结果自动跟随（journal 日志）。
    `options_from` 的下拉加 `auto_first: true` 时默认选中第一项，避免必填项空着
    导致用户点了没反应。
    `default_from: {formKey: dataPath}` 先 load 一份数据，把当前值预填进表单。
    `load` 与 `form` 同时出现时，刷新卡片只重新取预填值，不会覆盖用户输入。
  - `kv`：`load`、`load_params`、`items[{label,key,format}]`、`columns`（手机自动降为 1 列）。
  - `tabs`：`tabs[{id,label,cards[]}]`，用 `el-tabs` 分页承载多组卡片（递归复用卡片渲染器），
    适合按对象（如编程 Agent）组织安装、配置、测试等界面；卡片 id 全插件唯一。
  - `stream`：长连接卡片（串口控制台、日志跟随）。
    `stream: {op, write, send_cr}` 指向插件声明的流 op；`write: true` 表示允许写方向，
    前端会在 URL 上带 `write=1`，后端额外检查 `device.plugin.write` 权限。
    `fields` 是连接前可改的参数（波特率、只读开关），`filter` 选目标端口；
    两者并进流参数后建立 `/ws/plugin/<devid>/<id>/<op>`。输出按二进制帧推送，
    `send_cr`（默认 true）决定回车是否自动补 `\r`；`allow_input: false` 可隐藏输入框。
    只读流在 relay 与 agent 两侧都丢弃写方向数据（但仍回窗口，避免窗口耗尽）。

  - `text`：`load`、`key` 或 `data_path`（支持 `sections[0].text`）、`meta`、`plain`
    （纯文本而不是代码块）、`hide_when_empty`（没有内容时整张卡片不占位）。
  - `actions`：一组 `{label,op,params,confirm,danger}` 按钮，`hint` 显示在按钮下方。
- 表达式只支持 `$devid`、`$isLocal`、`$row.<key>`、`$form.<key>`，由前端解析；
  不支持任意脚本。
- 值格式：`bytes` / `time_ms` / `mono` / `tag` / `bool` / `percent`。
- `show_if: { "field": "cmd", "equals": "dmesg" }`、`options_from` 从同一卡片
  已加载数据里取 `data.<path>`，用于“链”“接口”这类动态下拉。
- action 的 `params` 里 `$row.x` 取当前行，`$form.x` 取同卡片表单值；
  未声明的字段不传给后端，避免前端拼任意参数。
- 调用协议：`plugin_call` 的插件参数必须放在 `params` 里，即
  `{op:"plugin_call", params:{id, op, params:{...}}}`。平铺在顶层会被 agent
  静默丢弃，表现为表单提交、排序、分页都不生效。

界面规范与数据通道（订阅、增量推送、权限快照）见
[`plugin-ui.md`](plugin-ui.md)；下面是 schema 本身的字段。

前端组件：`components/PluginView.vue`（渲染 nav + cards）、
`components/plugin/PluginCards.vue`（table/form/kv/text/actions/stream，含分页、排序、
校验与结果内嵌）。复杂面板通过 `widget` 注册表复用现有组件，不为插件再写页面级
表格和弹层。

## 7. sysop 拆分

业务代码没有重写，只是按 op 归属拆到多个 `.inc`，每个插件编译其中一份：

| 插件 | 分组 | op |
|---|---|---|
| `sysop-host` | 设备 | info/host/host_set/time_set/limits/rlimit_set/coredump/core_set/rtc/rtc_sync |
| `sysop-proc` | 诊断 | diag/strace/proc_signal |
| `sysop-svc` | 服务 | svc_action/svc_logs |
| `sysop-sec` | 安全 | firewall/fw/fw_add/fw_del/users/user_lock/check_password |
| `sysop-net` | 网络 | ip/ping/net_link/net_rename/net_addr_*/net_config/net_static/net_dhcp/net_confirm/net_rollback/route_* |
| `sysop-dev` | 外设 | usb/gpio*/wpa/wifi*/modem*/ble*/i2c/spi |

- `agent/sysop_route.cpp` 维护唯一一份 op→分组表；核心桥接（`sysop_bridge.cpp`）、
  helper 合并入口（`sysop_service.cpp`）和各插件入口都用它，不会出现「插件里有、helper 不认」。
- 核心不再链接系统运维实现：`rtsysop::run` 按 op 找到 `sysop-<group>` 插件再调用，
  插件缺失时报「系统运维插件（sysop-xxx）未加载」。
- `rtunnel-agent-root` 静态编译全部 6 组（`sysop_service.cpp` 合并入口），helper 不依赖插件。
- 每个插件隐藏内部符号（`-fvisibility=hidden`）并只导出 `rt_plugin_*`；本机构建静态链接
  C++ 运行时，交叉构建用设备自带 `libstdc++.so.6`。
- 插件元数据（`plugin.json`/`README.md`）在构建期复制到输出目录，开发树与设备布局一致。

### 7.1 只读采集拆分

进程与网络快照原来直接编在 agent 里，现在各自是一个插件：

| 插件 | op | 原来的核心入口 |
|---|---|---|
| `sysinfo-proc` | list / detail / warm | `/api/v1/procs`、PROC_REQ、进程详情、30s 预热 |
| `sysinfo-net` | snapshot | `/api/v1/net`、NET_REQ |
| `sysinfo-storage` | mounts / about | 插件页挂载点表 + 复用 `FileManagerCard` 的 `fs` 卡片（文件管理） |
| `sysinfo-metrics` | series_config / series_points / series_latest / candidates / proc_candidates / series_set / series_update / series_add / series_add_proc / series_remove | 监控采样线程、环形缓冲与 `series.json`（写 op 需要 `device.metrics.write`） |

- 采样缓存（进程 35s、IPC 30s）跟着实现进插件，核心只保留调度：`sysinfo_bridge.cpp`
  把请求转成 `rtplug::call`，插件返回 `{ok, data}` 信封，桥再还原成原来的字段形状。
- 进程信号没有搬：它需要 root 提权，继续走 `sysop-proc` 的 `proc_signal`，
  核心统一调用 `rtsysop::run("proc_signal")`，不再自己判断身份。
- 插件未加载时接口返回「进程快照插件（sysinfo-proc）未加载」，前端按原有 error 字段展示。
- `sysinfo-storage` 只提供挂载点容量（`mounts`）；文件管理由宿主 `fs` 卡片复用设备
  「文件」页签的 `FileManagerCard`，不再有目录占用扫描线程、快照缓存与 `STORAGE_SNAP` 推送链路。
- 这两个插件也提供自己的 schema 界面（负载+进程表、连接统计+监听表），
  插件页直接可看，不必跳回专用页签。

设备页只有「插件」一个运维入口：已安装插件平铺成一级页签（`?plugin=` 记录当前插件），
按插件 schema 渲染界面；管理（安装/加载/卸载/版本/文档）收在底部折叠区。
旧的 `SysopPanel` / `PeripheralsGroup` / `DevicePanel` 与 `POST /agents/:devid/sysop`
已删除，深链 `?tab=sysop&cat=…` 由 `device-nav.js` 改写成
`?tab=plugins&plugin=…&group=…`，不保留第二套页面或第二套权限。

## 8. relay 插件平台

- **包仓库**：`plugins/<id>/<version>/<arch>/`，入库时校验 ELF、id/版本/架构并生成
  `plugin.json`、`README.md` 与 `<id>-<ver>-<arch>.tar.gz`。上传只允许写
  `plugins/_incoming/`，入库后清空暂存目录。
- **批量部署**：`POST /plugins/deploy` 按设备拆成 `tasks(kind='plugin')`，调度器逐台
  推送 tar.gz 到设备 `plugins/stage/<id>/<version>/`，再调用 `plugin_install`（带 `cleanup`，装完即删暂存包，不堆积）；加载/卸载/回滚/删除
  直接下发 op，不传文件。批次、阶段（pushing/installing）、错误都能在任务里看到。
- **安装需要设备文件通道**：推送走 agent 的文件接收（`--file-rw`）。没有开启的设备
  会在任务里报「设备未开启文件写入」，此时只能通过 agent 安装包随包升级插件，
  或在设备上打开文件写入后再部署。
- **权限**：仓库与批量部署用全局 `plugin.read` / `plugin.write`；设备上的插件调用
  仍用 `device.plugin.read` / `device.plugin.write`，两者不互相替代。
- **文档**：插件说明是 Markdown，支持表格与围栏代码里的 ASCII 图；管理台用
  `MarkdownView` 渲染，不在页面里拼 HTML。
- 设备安装的版本号以包内 `plugin.json` 为准：仓库里的版本与设备上装出来的版本一致，
  同一个 `.so` 可以打多个版本用于回滚演练。

## 9. 版本与兼容

- `rt_plugin_abi` 只增不改：结构体尾部追加字段时调用方按 `size` 判断。
- 插件版本与 agent 版本解耦；agent 只校验 ABI，不校验插件版本。
- `ops_json` 在加载时解析，格式错误视为加载失败。
- 升级 agent 不自动删除插件；插件在 `init` 里自行判断宿主能力（`host->size`）。

## 10. 测试

- `rtunnel-plugin-test`：按需加载（启动不 dlopen、首次调用加载）、空闲回收（pin/租约
  保护、空闲超时卸载且不改 enabled、卸载后再次调用自动加载）、版本信息、安装/覆盖/删除/回落、
  非法文件名、非 ELF、未声明 op、rescan 不卸载；覆盖 `.so` 与 tar.gz 两种安装包。
- `rtunnel/tests/ui/admin/plugins.js`：11 个功能插件都在、schema/文档/版本列表、
  只读入口拒绝写 op、停用后 sysop 入口报明确原因、重载恢复、页面渲染。
- `rtunnel/tests/ui/admin/plugin-platform.js`：上传→入库→文档→批量安装→切换版本→
  删除版本，全部经 relay 调度器与真实设备完成。
- `rtunnel/tests/ui/admin/plugin-*.js`（host/svc/proc/sec/net-variant/storage/serial 等）逐插件验证拆分后行为不变。