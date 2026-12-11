# 插件界面与数据通道

插件不是「一段能返回 JSON 的代码」，而是设备页的主要界面形态：设备详情里的
**系统运维、外设、进程、服务、网络、存储**都已经由插件渲染。这份文档定两件事：

1. 插件界面长什么样、状态怎么变、交互按什么规则；
2. 界面上的数据从哪来 —— 一条 WebSocket 数据通道，服务端按订阅推送。

实现位置：`relay/admin/web/src/components/plugin/`（渲染）、
`shared/plugin-bus.js`（通道客户端）、
`relay/admin/backend/device/api_plugin_rpc_ws.cpp`（通道服务端）。
插件作者只写 `kUi` / `kOps`，不需要关心这些。

## 1. 原则

- **一套控件**：表格、表单、分页、排序、筛选、弹层全部用 Element Plus；
  不允许插件自带 HTML 或页面脚本。schema 只能声明「用什么」，不能注入样式与行为。
- **数据是推送来的**：界面不逐卡定时发请求。页面只声明「这张卡片要什么、多久要一次」，
  服务端合并采集后推回来。
- **刷新不打断操作**：翻页、勾选、输入法组词、滚动都不应该被后台刷新重置；
  数据没变时页面不重建 DOM。
- **失败可见但不夺权**：设备抖动时保留上一份数据并提示，不把表格清空、不弹模态框。
- **能力追平后删旧入口**：同一功能只留一处（存储/服务/进程页签已按这条删除）。

## 2. 信息架构

```
设备详情
└─ 插件
   ├─ 插件选择（左侧/顶部 tabs，来自 plugin_list）
   └─ 分组 nav（schema.nav[]）
      └─ 卡片（cards[]）按顺序纵向排列，宽度自适应
```

- 分组是**功能域**（服务、进程、外设、网络…），不是页面层级；不要为一张卡片单开分组。
- 一张卡片只做一件事：`列表`、`表单`、`说明` 不混在同一张卡片里（表单的提交结果除外）。
- 卡片顺序 = 使用频率：先总览/列表，再操作，最后是低频配置。
- 卡片标题说「是什么」，`sub` 说「怎么用/刷新节奏」，例如
  `服务` + `行内启停；状态每 5 秒刷新`。

## 3. 卡片类型

| 类型 | 用途 | 关键字段 |
|---|---|---|
| `table` | 列表与行内操作 | `columns`、`actions`、`server_page`、`sort_map`、`search`、`facets`、`filter`、`refresh_ms` |
| `form` | 读取或写入一组参数 | `fields`、`submit`、`confirm`、`show_result`、`result_refresh_ms` |
| `kv` | 只读键值（主机信息、限制） | `items`、`columns` |
| `text` | 一段说明/日志/诊断输出 | `key`、`plain`、`meta` |
| `actions` | 少量全局动作（重启服务、清缓存） | `items[]` + 每项 `confirm` |
| `tree` | 目录占用（扁平快照 + 逐层进入） | `filter`（挂载点）、`lazy`、`options_load` |
| `stream` | 串口/实时输出这类持续字节流 | `stream.op`、`fields`（端口/波特率）、`allow_input` |
| `html` | 预留，不鼓励 | — |

约定：

- 超过 100 行的列表用 `server_page`，插件自己排序分页；少量数据用本地分页即可。
- 只有「选错也无害」的联动筛选才设 `auto_first`；扫描/探测类不要自动触发。
- 依赖另一个下拉的表（I2C 扫地址、GPIO 选芯片）用 `filter`，选中值自动并进 `load` 参数。
- 行内操作要有 `when` 条件（运行中才显示「停止」），避免一堆永远点不动的按钮。
- 跨插件动作用 `action.plugin`：例如进程表由 `sysinfo-proc` 采样，信号交给 `sysop-proc` 执行。

## 4. 视觉与布局

- 卡片：1px 浅边框 + 8px 圆角 + 12/14px 内边距，卡片间距 12px；不要阴影和彩色底色。
- 卡片头一行：标题（600 字重）、灰色 `sub`、右侧状态标签/筛选/搜索/更新时间/刷新按钮。
- 表格 `max-height: 460`，超出内部滚动；分页固定在卡片底部右侧。
- 数字列右对齐（大小、百分比、端口计数），标识类用等宽字体（PID、地址、MAC、路径）。
- 状态列用 `el-tag` 且按语义上色：运行/已启用绿、失败红、停止/禁用灰、未知黄。
- 表格默认 `stripe`、`size=small`、`show-overflow-tooltip`；不要给每行加边框。
- 手机（<600px）：卡片内边距降为 10px，表单标签宽 78px，分页居中，隐藏次要列由插件声明。

## 5. 状态模型

一张卡片只有五种可见状态，不要出现第六种：

| 状态 | 触发 | 表现 |
|---|---|---|
| 首载 | 还没有任何数据 | 卡片内 `v-loading` 骨架（保留表头高度，避免跳动） |
| 已就绪 | 收到第一份数据 | 正常渲染，头部显示「更新于 HH:MM:SS」 |
| 静默刷新 | 后续推送 | **不显示 loading**；数据变了才替换；`same` 只更新时间 |
| 空 | 数据为空数组 | `el-empty`（图片 46px），文案由插件 `empty` 给出 |
| 失败 | 推送/调用失败 | 顶部 `el-alert`（不关闭、不遮罩），**保留上一份数据** |

补充规则：

- 首次进入才显示骨架；之后的刷新不得让表格高度归零，否则滚动位置会丢。
- 失败提示按内容去重：同一轮里多张卡片同一个错误只显示一次。
- 通道断开时卡片头出现「通道重连中」标签，数据保持，重连后自动补订阅。
- 页面切到后台（`document.hidden`）时通道暂停订阅，回来立即恢复并重取一次。
- 无权限、未加载的插件不调用任何 op，只渲染静态结构并说明原因。

## 6. 交互规范

- **排序**：表头交给 `el-table`，服务端排序用 `sortable="custom"` + `sort_map`；
  不允许自己画箭头、只排当前页。
- **分页**：`el-pagination`；`server_page` 时翻页就是重新订阅（参数变了）。
- **筛选**：卡片头下拉（`filter`）是「换数据源」；`search` 是本地筛选当前已加载的行；
  `facets` 是状态分段（运行/停止/失败），比下拉更直观。
- **行内操作**：文字按钮，危险动作红色并带 `confirm`；执行中该卡片 `saving` 锁按钮；
  成功后立即重取本卡片，并刷新同页其它卡片（配置类动作会影响别处）。
- **表单**：`el-form` + `rules` 校验；必填且只有一个选项时自动带上；
  提交成功后把结果留在卡片下方（`show_result`），列表型结果不要弹窗。
- **结果跟随**：日志/诊断用 `result_refresh_ms` 订阅同一份输出，滚动位置由用户控制，
  不自动抢焦点。
- **流**：串口控制台是唯一允许「连接/断开」显式会话的卡片；断开后保留最后输出，
  并在输入框上标明只读。

## 7. 数据通道

### 7.1 建连

- 路径：`/ws/plugin-rpc/<devid>`，每个设备页**一条**连接，所有插件、所有卡片共用。
- 鉴权在握手时完成（Cookie / 令牌 + `device.plugin.read`）；身份与写权限快照存进会话。
  WS 回调线程没有 thread_local 身份，不能再判一次权限。
- `Origin` 必须与 `Host` 一致（与其他 WS 通道同规则）。

### 7.2 帧格式

```jsonc
// 客户端 -> 服务端
{"t":"sub","id":"svc-list","plugin":"sysop-svc","op":"svc_list","params":{},"every":5000}
{"t":"unsub","id":"svc-list"}
{"t":"trigger","id":"svc-list","plugin":"...","op":"...","params":{}}   // 手动刷新
{"t":"call","rid":"r7","plugin":"...","op":"...","params":{},"write":true}
{"t":"ping"}

// 服务端 -> 客户端
{"t":"hello","devid":"...","write":true}
{"t":"data","id":"svc-list","seq":12,"ts":1700000000000,"ok":true,"data":{...}}
{"t":"data","id":"svc-list","seq":13,"ts":...,"ok":true,"same":true}
{"t":"data","id":"svc-list","seq":14,"ts":...,"ok":false,"error":"设备离线"}
{"t":"result","rid":"r7","ok":true,"data":{...}}
```

`id` 是卡片标识（前端用 `pluginId#cardId`，避免不同插件卡片重名）。

### 7.3 合并与节奏

- 订阅键 = `devid | plugin | op | 规范化 params`。同一键只保留**一份采集**，
  多个标签页、多个用户共享；新订阅者并入后立刻能收到下一次推送。
- 周期由卡片 `refresh_ms` 决定，服务端夹在 `[1s, 60s]`；`0` 表示只取一次（静态信息）。
- 采集走与 HTTP 入口相同的 `plugin_call`：在线检查 → 能力检查 → `SYSOP_REQ` → 轮询结果。
  超时表与 HTTP 共用一份，避免两条路径行为不一致。
- 两个后台 worker 轮转执行，一个设备卡住不会堵住其它订阅。
- 失败退避：周期订阅间隔翻倍，上限 30s；一次性订阅最多重试 3 次后停。
- 页面隐藏时前端发 `unsub` 暂停；恢复可见时按最新参数重新 `sub`。
- 连接断开自动重连（1s/2s/5s/10s），重连后补齐所有订阅并立刻取一次。

### 7.4 增量与渲染

- 服务端对 `data` 做 FNV 摘要；与上次相同则只发 `same:true` + `ts`，不发数据体。
- 前端收到 `same` 仅更新「更新于」，不替换 `data`，因此不会触发表格重建/滚动跳动。
- 首载与刷新走同一条 `data` 路径，只有「有没有数据」决定是否显示骨架。

### 7.5 调用与权限

- 表单提交、行内操作走 `call`；`write:true` 时服务端检查会话里的写权限快照，
  成功后写审计 `plugin.call`（内容：`devid plugin/op`）。
- 调用失败返回 `{t:"result", ok:false, error}`，前端按普通失败提示，不影响订阅。
- 通道不可用时（反向代理拦截 WS、连接尚未建立）前端自动退回 HTTP `plugin_call`，
  功能不因传输层缺失而消失。

### 7.6 设备本地页

设备本地页（agent 内嵌单页）没有 relay 的 WS 通道，仍走 HTTP 拉取：
只有一个用户、没有多标签页，轮询不会造成服务端放大。界面与状态规则完全一致。

## 8. 性能预算

| 项 | 上限 | 原因 |
|---|---|---|
| 每个设备页 WS 连接 | 1 | 多连接会让订阅无法合并 |
| 单卡片数据体 | ~30 KB | agent 帧上限，列表超过就分页 |
| 表格行 | 单页 ≤ 50 | Element 渲染成本；更长用 `server_page` |
| 订阅间隔 | ≥ 1s | 低于 1s 对设备是空转 |
| 单设备同时订阅 | ~20 | 超过说明卡片切得太碎，应合并 op |

插件作者自查：

- 采集型 op 要能在 1s 内返回；慢操作（扫描、strace、ping）不要设 `refresh_ms`。
- 列表接口支持 `page/page_size/sort/dir`，不要让前端拿全量再切。
- 返回结构稳定，字段缺失给 `null`/空数组，不要让前端猜类型。

## 9. 新增能力时改哪里

| 要加的东西 | 改哪里 |
|---|---|
| 新卡片类型 | `PluginCards.vue` 模板 + `plugin-ui.md` 第 3 节；先确认 Element 没有现成控件 |
| 新交互字段（如 `search.keys`） | 前端读取处 + schema 文档 + 一条 UI 用例 |
| 跨插件动作 | `actions[].plugin` / `write`，不需要新协议 |
| 推送节奏/合并策略 | `api_plugin_rpc_ws.cpp`，不要在各插件里自己定时 |
| 权限点 | `device.plugin.read/write` 之外新增要同步权限组种子与审计 |

## 10. 验收

改插件界面或通道后至少跑：

```bash
cd rtunnel/relay/admin/web && npm run check:ui && npm run build
./rtunnel/tests/ui/run-ui.sh admin/plugin-bus        # 通道：订阅、推送、增量、trigger
./rtunnel/tests/ui/run-ui.sh admin/plugins-cards     # 九插件卡片渲染
./rtunnel/tests/ui/run-ui.sh admin/plugin-svc admin/plugin-proc admin/plugin-dev admin/plugin-storage
./rtunnel/tests/ui/run-ui.sh local/page              # 本地页仍走 HTTP 且行为一致
```

真机上再核对一次：卡片有数据、刷新不闪、断网重连后能自己恢复。
