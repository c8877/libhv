# 插件界面与数据通道

> 本文负责：卡片类型、状态与反馈、WebSocket 数据通道。页面骨架与组件选型见
> `uiue.md`，逐插件字段见 `plugin-ia.md`，任务流见 `plugin-ixd.md`。

插件不是「一段能返回 JSON 的代码」，而是设备页的主要界面形态：设备详情里的
**系统运维、外设、进程、服务、网络、存储**都已经由插件渲染。这份文档定两件事：

1. 插件界面长什么样、状态怎么变、交互按什么规则；
2. 界面上的数据从哪来 —— 一条 WebSocket 数据通道，服务端按订阅推送。

实现位置：`relay/admin/web/src/components/plugin/`（渲染）、
`shared/plugin-bus.js`（通道客户端）、
`relay/admin/backend/device/api_plugin_rpc_ws.cpp`（通道服务端）。
插件作者只写 `kUi` / `kOps`，不需要关心这些。

信息架构、术语、页面规格与交互模式的约定见 **`plugin-design-system.md`**：
这份文档讲"怎么渲染"，那份讲"为什么这样组织、每个界面长什么样"。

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
| `form` | 读取或写入一组参数 | `fields`、`submit`、`confirm`、`show_result`、`result_table`、`result_refresh_ms` |
| `kv` | 只读键值（主机信息、限制） | `items`、`columns` |
| `text` | 一段说明/日志/诊断输出 | `key`、`plain`、`meta` |
| `actions` | 少量全局动作（重启服务、清缓存） | `items[]` + 每项 `confirm` |
| `tree` | 目录占用（扁平快照 + 逐层进入） | `filter`（挂载点）、`lazy`、`options_load` |
| `filetree` | 设备文件管理（层级树 + 打开/属性/新建/移动/递归删除） | `ops{list,stat,read,mkdir,create,delete,move,usage}`、`root`、`max_read`（可选 `mount_from_sel`，不使用 `filter` 下拉） |
| `stream` | 串口/实时输出这类持续字节流 | `stream.op`、`fields`（端口/波特率）、`allow_input` |
| `chart` | 时间序列曲线（监控采样） | `config_op`、`points_op`、`latest_op`、`refresh_ms`、`storage_key`、`readonly_local` |
| `console` | 工具台/日志/命令输出（等宽、复制、暂停、清空） | `fields`、`presets`、`submit`、`load`+`refresh_ms`、`result_path`、`result_meta` |
| `html` | 预留，不鼓励 | — |

约定：

- 超过 100 行的列表用 `server_page`，插件自己排序分页；少量数据用本地分页即可。
  所有表格每页固定 10 行（`el-pagination`），**禁止**用 `max-height` 把表格做成页内二次滚动。
- 只有「选错也无害」的联动筛选才设 `auto_first`；扫描/探测类不要自动触发。
- 依赖另一个下拉的表（I2C 扫地址、GPIO 选芯片）用 `filter`，选中值自动并进 `load` 参数。
- 行内操作要有 `when` 条件（运行中才显示「停止」），避免一堆永远点不动的按钮。
- 会破坏现场的动作（强杀、覆盖系统时间、删除规则）标 `danger: true`，渲染成红色按钮，
  并且必须带 `confirm`；同名操作不要既做成红色又做成蓝色。
- `confirm` 可以点名对象：写 `$row.unit`、`$form.ifname`，渲染器在弹框前替换成当前行/表单值，
  例如 `停止 $row.unit？`。不要在前端另拼「确定要停止吗」这类没有对象的文案。
- `action.target` 指定回执里的对象（`$row.unit`）；不写时取第一列的值。回执格式与失败重试
  见 `plugin-ixd.md` §3.3。
- `card.cancel_op` 给可取消的长任务（目录扫描）声明取消 op，参数与 `load` 一致；
  取消后渲染器会退订并回到未开始状态，不会自动重扫。
- `table.row_edit` 声明行编辑弹窗：`{op, title, params, fields}`；渲染器在操作列加「编辑」，
  弹窗按 `fields` 渲染 `el-form`（必填校验、数字范围），保存时把 `params` 与字段值合并调 `op`，
  成功后刷新卡片；`readonly_local: true` 的卡片在本地页隐藏该入口与行内写操作。
- `chart` 卡片：`config_op` 返回 `{items:[{series,label,group,enabled,...}], groups:[{key,title,unit}]}`，
  `points_op` 取历史点（`{series:[...], since_ts}` 返回 `{items:{series:{points:[...]}}}`），
  `latest_op` 订阅最新点（`{items:[{series,point,...}]}`）。选中的指标保存在 `storage_key + '.' + devid`
  的 localStorage；点位缓存与概览迷你曲线共用 `shared/metrics.js`。刷新与订阅走插件数据通道，参数变了重订阅。
- 跨插件动作用 `action.plugin`：例如进程表由 `sysinfo-proc` 采样，信号交给 `sysop-proc` 执行。
- **管理台动作**：结果行里需要管理台自己完成的事（「接入」打开部署对话框）用
  `client: "deploy_host"`，参数同样支持 `$row.*`。`perm` 声明它需要的权限，没权限就不渲染。
  设备侧插件不应该知道 relay 的部署接口，这条边界由渲染器转成页面事件。

### 3.1 页面原语（schema v3）

渲染器只负责把 schema 落到 **Element Plus 现成组件** 上，不另做一套等价控件：
卡片 `el-card`、信息展示 `el-descriptions`（`kv`）、用量/进度 `el-progress`、
回执与提示 `el-alert`、底部倒计时 `el-affix + el-alert`、分组切换 `el-segmented`、
工具条 `el-form inline`、详情/表单抽屉 `el-drawer + el-descriptions/el-form`、
折叠动效 `el-collapse-transition`。Element 没有对应能力的只有时间曲线（chart.js）、
等宽输出区（`pre`）和插件结果里由管理台执行的动作桥接，这三处才保留自建实现。

- **分区与主从布局**：卡片写 `region: "top" | "main" | "side" | "bar"`。同组有 `side` 卡片时
  渲染成「主区 + 侧区」两列（窄屏自动上下堆叠）；`top`/`bar` 占整行，否则保持原有两列网格。
- **选择联动（`selection`）**：表格写 `select: "single"`（可选 `select_key`、`auto_select`），
  点行后把该行设为页面选择态；其它卡片的 `params` / `load_params` / `confirm` / `sub`
  可用 `$sel.<field>` 引用，`sel_filter: "<field>"` 按选中行同名字段本地过滤列表。
  选中变化会重新订阅引用 `$sel` 的卡片（右侧日志/详情随之切换）。
- **行详情（`table.row_detail`）**：`{label, title, op, params, fields}`。点行或「详情」
  按钮打开右侧抽屉，`op` 返回的数据按 `fields`（`{label,key,format}`）渲染成键值；
  不写 `op` 时直接展示行本身字段。`params` 支持 `$row.*`。
- **抽屉表单（`form.display: "drawer"`）**：修改类表单项在页面上只显示一行入口
  （`trigger` 文本 + 按钮），点击后打开抽屉表单；`disabled_without_sel` 要求在列表中
  先选中对象，`default_from_sel` 把选中行字段预填到表单字段。失败时回执留在抽屉内，
  成功才关闭并刷新卡片（`show_result: true` 时保留抽屉并把结果/输出显示在抽屉里）；
  需要 `AI 辅助` 的整表/字段级 ✦ 与普通表单一致。
- **控制台（`type: "console"`）**：两种模式——① 提交型（`fields` + `submit` + 可选
  `presets:[{label,set,params}]`，适合诊断/Ping/strace）——工具条是 `el-form inline`、预设是
  `el-space` + `el-button`；② 订阅型（`load` + `refresh_ms`, 可 `requires_sel`，适合服务日志）。
  输出文本取 `result_path`（缺省 `text`，数组按行拼接；没有文本字段时把结构化结果按 JSON 展示），
  输出区保留等宽 `pre`，刷新/清空/复制/暂停跟随用 `el-button`。
- **键值（`type: "kv"`）**：信息展示统一用 `el-descriptions`（`columns` 控制列数，手机自动单列），
  数值格式化沿用 `format`（`bytes/kbytes/duration/bool/tag/mono`）；项写 `percent_of` 时在描述格里用
  `el-progress` 按两字段比值渲染进度条（`warn_at`/`danger_at` 着色），`sub_key`/`sub_format` 显示
  总量等次要数值；`tone` 给数值上状态色。不要再做统计卡方块布局（`el-statistic` 卡片网格已移除）。
  键值项与表格列都支持 `format: "progress"`（`el-progress` + `format` 文本）。
- **回滚倒计时（`form.rollback`）**：危险配置提交成功且结果里有 `seconds_key`（缺省
  `rollback_sec`）时，`el-affix position="bottom"` 固定 `el-alert` 倒计时条，带 `keep_op` /
  `rollback_op` 两个具名按钮（`keep_text`/`rollback_text`/`confirm`），到期自动消失；成功后刷新本页卡片。
- **回执（`receipt`）**：成功/失败都落在 `el-alert`（success/error，`show-icon`、不可关闭），
  失败带重试按钮；抽屉内的失败回执同样显示在抽屉里的 `el-alert`，不弹自绘提示块。
- **折叠卡片**：卡片写 `default_collapsed: true`（或 `collapsible: true`）时，标题栏出现
  「展开/收起」按钮（`expand_text`/`collapse_text` 可改文案），正文默认收起并使用
  `el-collapse-transition` 过渡；首屏只留主数据与配置表。
- **条件字段**：`field.show_if` 支持 `{field,equals}`、`{field,in:[...]}`、`{field,not_equals}`，
  以及组合 `{all:[...]}` / `{any:[...]}`；表单字段与 `options`/`fields` 随其它字段变化实时显隐。
- **挂载点联动**：`tree.mount_from_sel: true`（或 `{field}`）让上方挂载点表 `select:"single"`
  选中行同步到树的 `filter.mount`；树仍保留下拉，便于手机或未选中时直接切换。
- **文件管理（`type: "filetree"`，schema v4）**：由 `components/plugin/PluginFileTree.vue` 渲染，
  数据全走插件 op（不依赖设备 fs 通道）。文件列表是 `el-table` 树形表格：
  `row-key="path"` + `lazy` + `load` + `tree-props`（`hasChildren` 标目录、`checkStrictly: true`
  让勾选只作用于当前行），表头有勾选列、名称、类型、大小、修改时间、操作列；名称/类型/大小/
  修改时间支持 `sortable="custom"` + `@sort-change`，排序同步作用于根层与已加载子层
  （清空排序时恢复目录在前、按名称升序）。勾选后出现批量操作条（移动到… / 删除 / 清空选择），
  行操作列提供打开、属性与「更多」下拉，手机端隐藏类型/大小/时间列并把行操作收进「操作」下拉。
  界面不放挂载点下拉、上一级按钮和整行工具条：根目录只跟随上方挂载点表选中行
  （`mount_from_sel`），面包屑从根目录 `/` 开始列路径段（首项不显示后续分隔，避免出现 `//`），父级可点击返回，当前路径输入框用于直达。
  目录默认不自动统计空间占用：点大小列「统计」、右键「统计空间占用」或属性抽屉的「开始统计」时才调用
  `file_usage` 递归统计（du 口径：按块、不跨挂载点、硬链接只算一次、不跟随符号链接，有 6s/20 万条目上限
  并缓存 20s）；结果在大小列显示为 `≥ x` 并带文件/目录数提示，属性抽屉同时展示「目录空间占用」与
  「包含内容」。勾选多个目录后批量操作条出现「统计占用 (N)」（空白处右键菜单也有「统计选中项空间占用」）；
  文件树默认按占用空间从大到小排序（目录在前，未统计的目录排后），统计占用回填后保持当前页，不跳回第一页，
  N 计入所有已选目录（含级联选中的下级目录），一次调用 `file_usage` 批量统计并回填各行，
  多路径共享总时间预算并按路径均分。
  勾选列支持 Shift 范围多选：记住最近一次点选的行作为锚点，Shift 点击另一行时选中两行之间的全部可见行。
  目录勾选级联：选中目录会同时选中所有已加载的下级（含通过 Shift 选中目录），折叠目录展开时补选
  新加载的下级；取消某个下级时同步取消其祖先目录。
  节点与空白处共用同一个 `el-dropdown`（`virtual-triggering` + 虚拟锚点贴在指针坐标），
  `handleOpen()` + `updatePopper()` 负责替换当前菜单内容与位置，右键别的节点不会叠出多个菜单；
  `Escape`、点外部或树滚动会自动关闭。节点菜单含打开（目录进入 / 文件文本 / HEX / 尾部）、
  展开/收起、新建、属性、复制路径、移动、删除；空白处菜单含刷新、上一级（根目录禁用）、全展开/全收起（限制最多
  200 个目录/3000 节点并提示）、当前目录新建，以及勾选后的批量移动/删除/清空选择。
  空白表格用 `#empty` 放 `el-empty`。文件打开抽屉用 `el-segmented` 切换 txt/hex/tail
  （`file_read.mode` + `max_bytes`），HEX 复用 `utils.hexDump`；属性抽屉用 `el-descriptions` 展示
  `file_stat` 的完整 lstat（路径/类型/大小/块占用/权限/uid:gid/nlink/inode/链接目标/真实路径/
  mtime/atime/ctime）。写 op 按 `write` 走 `device.plugin.write` 与审计；删除目录由插件递归删除
  且不跟随符号链接，移动拒绝移动到自身/子目录或跨重名覆盖，`/proc`、`/sys`、`/dev` 与根目录禁止
  写/删/移。`filetree` 不需要 `refresh_ms`，也不做周期刷新。
- **行详情字段**：`row_detail.fields` 直接按行字段取值（不写 `op` 时展示选中行本身），
  适合连接表/USB 这种整行即完整对象的场景。
- 分区卡片顺序、`$sel` 订阅、抽屉与回执细节见 `plugin-redesign.md` §5。

### 3.2 版本协商

`kUi` 顶层写 `"schema_version": 4`（缺省按 1 处理；`chart`/`table.row_edit` 需要 2，
`console`/`row_detail`/选择联动/抽屉表单/`rollback` 需要 3（`stats` 已并入 `kv`），`filetree` 需要 4）。三层各管一段：

| 层 | 行为 |
|---|---|
| 插件安装/加载（agent） | `RT_UI_SCHEMA_VERSION` 校验；非整数、<1、超版本直接拒绝加载并给出原因 |
| 管理台前端 | `UI_SCHEMA_VERSION` 校验；超版本仍渲染已知卡片，顶部提示「界面比管理台新」 |
| 渲染器 | 未识别的卡片 `type` 显示占位行（`未知卡片类型`），不整页白屏 |

只加可选字段不必递增；新增卡片类型、改变字段语义（比如 `columns.key` 变成嵌套路径）
必须递增，并在插件的 changelog 里写清楚。

## 4. 视觉与布局

- 卡片：1px 浅边框 + 8px 圆角 + 12/14px 内边距，卡片间距 12px；不要阴影和彩色底色。
- 宽屏（≥1200px）两列网格：表格/目录树/流/说明文字占整行，`kv`（≤6 项）与
  表单（≤5 字段）并排在相邻位置；插件可用 `span:1|2` 覆盖。只有「紧邻下一张也是
  半宽」才留在半宽，否则自动占整行——不要留下半行空白。手机与窄屏一律单列（`grid` 不生效）。
- 卡片头一行：标题（600 字重）、灰色 `sub`、右侧状态标签/筛选/搜索/更新时间/刷新按钮。
  头部允许换行，`sub` 在手机独占一行。
- 插件内的分组（`nav`）是**筛选**不是页面，桌面用 `el-check-tag` 胶囊平铺；不要再加
  第三条页签栏——页签只保留「主页面」和「插件」两级。手机上分组收进 meta 行的下拉，
  只有一行胶囊的空间就给卡片。
- 管理类页面的手机端与设备页同一套规则：表格主列合并（版本/大小/时间折进名称格）、
  次要列 `v-if="!isPhone"`、操作收进「更多」下拉、弹窗宽度 `isPhone ? '94%' : 'xxx px'`。
- 表格不设 `max-height`，行数由 `el-pagination` 控制（每页 10 行）；分页固定在卡片底部右侧。
  页面里不做小区域二次滚动，长输出/日志直接随页面展开。
- 数字列右对齐（大小、百分比、端口计数），标识类用等宽字体（PID、地址、MAC、路径）。
- 状态列用 `el-tag` 且按语义上色：运行/已启用绿、失败红、停止/禁用灰、未知黄。
- 表格默认 `stripe`、`size=small`、`show-overflow-tooltip`；不要给每行加边框。
- 手机（<600px）：卡片内边距降为 10px，表单标签宽 78px，分页居中并省略总数（`pager-count=3`）。
  插件切换从一级页签改成下拉（`el-select`）：十几个插件的页签在 390px 下会挤成两三行，
  首屏一半被导航占掉。桌面仍用页签，一眼能看到装了哪些。
  卡片头允许换行：标题与控件一行、`sub` 独占第二行，`spacer` 在窄屏不占位。
- 表格在卡片内横向滚动（`overflow-x` 容器，表格宽度 = 列宽之和），
  **不许让表格把卡片顶出屏幕**；手机上操作列不 `fixed`，避免盖住数据列。
- 宽屏（≥1200px）表单字段 ≥3 个时排两列（`plg-form-2col`），单字段表单保持单列；
  数字输入与其他字段同宽，不要 220px 与 520px 混排。
- 列宽：数据列给 `width`，可伸缩的名字/路径列给 `min_width`（组件会把 `min_width`
  最大的那列设为弹性列）。短列（ID/key/权限这种）不要给 `min_width`，否则会被拉成
  一整行；这类表加一条 `{"key":"__fill","filler":true}` 让空白落在尾部。
- 手机上不做弹性列，表格宽度固定为列宽之和、在卡片内横向滚动并给出「左右滑动」提示
  —— 让某一列吃掉剩余宽度会把端口/状态整列推到屏幕外，看起来像数据丢了。
  地址/路径这类桌面需要宽的列再加 `phone_width`（例如 `"phone_width": 160`），
  否则 314px 的卡片里只能看到第一列。与主键无关、手机上放不下的次要列（开机状态、
  启动时间、说明）标 `phone_hide: true`，桌面仍是完整表——否则操作列永远在屏幕外。
- 手机上表格的操作列渲染成一个「操作」下拉（多个文字按钮会占 200px），这与管理台
  各页的「更多」下拉是同一套规则。
- `kv` 首屏同样用骨架，不要先渲染一排「—」——那看起来像设备返回了空值。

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
- **变体（`variants`）**：同一张表在几种数据源之间切换（TCP/UDP/UNIX、IPC 的四类），
  用卡片头的 `el-segmented`。每个变体各自带 `load_params`/`data_path`/`columns`/
  `total_path`/`sort_map`/`sub`/`empty`，卡片本身只写公共部分（`load`、`page_size`、
  `refresh_ms`、`hide_empty_columns`）。**同类数据不要再堆成多张卡片**——网络快照
  8 张降到 3 张就是这个规则。切换变体要重置列缓存与排序（前端已做）。
- **筛选**：卡片头下拉（`filter`）是「换数据源」；`search` 是本地筛选当前已加载的行；
  `facets` 是状态分段（运行/停止/失败），比下拉更直观。
  - `filter.default` 让下拉一进来就有值（连接范围「仅监听 / 全部」），不用用户先选一次；
    `filter.options` 可以是布尔值，值会原样进 `load_params`（插件侧要按类型宽松解析）。
  - `search.server: true` 时搜索交给插件（参数键 `search.key`，默认 `q`），输入防抖
    `search.debounce`（默认 350ms）后重取第一页；**服务端分页的表必须用这个**，否则本地
    只过滤当前页、总数还是错的。本地搜索只适用于一次性取全量的表。
  树/列表类卡片如果工具栏里已经有选择器，头部不要再渲染同一个 `filter`（会出现两个下拉）。
- **昂贵操作**：`lazy` 卡片（目录扫描）首次进入只取筛选项，用户点「开始扫描」才真正执行；
  未选目标时按钮禁用，头部的「刷新」在开始前不显示（避免绕过确认直接扫整盘）。
  扫描中禁用「重新扫描」。
- **状态映射**：列可带 `map` 把状态码翻成中文（`R→运行`），映射优先于 `format: tag`，
  否则 tag 会先返回原始字母。
- **行内操作**：`when` 支持 `equals` / `in` / `not_in` / `not_equals`，多条条件用
  `when.all: [cond, …]`（如「不是 lo 且状态为 UP」）。结果表里的动作同样按行判断：
  没有 `when` 才是每行都有，`when` 不成立就只在该行不渲染。
  文字按钮，危险动作红色并带 `confirm`；执行中该卡片 `saving` 锁按钮；
  成功后立即重取本卡片，并刷新同页其它卡片（配置类动作会影响别处）。
- **键盘**：有行内动作的表格容器可聚焦（`tabindex=0`），`↑↓` 选行、`Enter` 执行第一个
  可用动作、`Shift+F10` 打开动作菜单、`Esc` 退出；动作结束焦点回到原行。只读表不进 Tab 序。
- **跟随输出**：`result_refresh_ms` 的卡片默认跟随，用户可暂停/继续；暂停时退订采集而不是
  只隐藏更新。
- **停止长任务**：声明了 `cancel_op` 的表单卡，结果区在作业未结束时显示「停止」，参数里
  自动带上作业号（`result_job_key`）；停止后主动拉一次 `result_op`，等终态再退订。
  `plugin-ixd.md` 要求「能开始就得能停」，不要只给「等超时」。
- **表单**：`el-form` + `rules` 校验；必填且只有一个选项时自动带上；
  提交成功后把结果留在卡片下方（`show_result`），列表型结果不要弹窗。
- **结构化结果**：`result_table` 让表单的结果按表格渲染（`path` 取数组，
  `columns` 与 table 卡同构，`expand` 给展开行、`actions` 给行级 `client` 动作，
  `more_key` 说明被裁掉多少条）。扫描、探测这类「提交一次、返回一批行」的表单用它，
  不要把 JSON 塞进 `pre`。
- `result_table.known` 让结果与 relay 的部署主机库比对，加一列「已登记 / 新主机」：
  比对的键默认 `host` + `port`（`host_key` / `port_key` 可改，行里没有端口时用 `port` 常量，
  如 nmap 的接入固定走 22）。设备插件读不到 relay 数据，这条标注只能在管理台做；
  没有 `deploy.read` 时整列不出现。
- **卡片级可选键**（不在上面的主表里，但渲染器都实现了，写新插件时可以直接用）：

  | 键 | 作用 |
  |---|---|
  | `default_from` | 表单先 `load` 一份数据，再把 `{表单字段: 数据路径}` 里的当前值填进来（主机名、当前时间） |
  | `result_title` / `result_meta` | 结果区标题与右上角标签（`{label, key, format}`） |
  | `action_width` | 操作列宽度；默认按动作个数算 |
  | `no_refresh` | 不给「刷新」按钮（`about` 这类静态说明） |
  | `hide_when_empty` | 可选卡片：没有内容就整张不渲染 |
  | `options_unique` | 表单下拉的候选去重（同一接口多条地址） |
  | `options_exclude` | 候选里排除的值（接口下拉排除 `lo`） |
  | `ai_map` | `{提示词字段: 表单字段}` 的改名映射（`rollback → rollback_sec`） |
  | `ai_focus` | 字段级 ✦ 回填时读提示词里的哪个键 |
  | `ai_skip` | 这个字段不参与 AI（接口、目标网段、过滤词） |
  | `meta_scope` / `meta_key` | 表格可标注名称/备注：scope 名 + 行里的标识字段 |
  | `span` | 宽屏占两列（场景表单、宽表） |
  | `phone_width` / `phone_hide` | 手机上列宽与隐藏 |
  | `filler` | 空白列吃掉剩余宽度，数据列保持紧凑 |
  | `hide_empty_columns` | 整列为空的列（非 root 时的进程/PID）自动隐藏 |

- **长任务**：`result_op` + `result_job_key` 把「提交一次」与「查询结果」分开。
  `submit` 返回作业号后，渲染器用 `result_op`（默认 `submit`）按 `result_refresh_ms`
  轮询，并把 `params[result_job_key]` 换成作业号；`done` / `state=done|error|cancelled`
  时自动停。典型是 `lan-nmap` 的 `start` → `poll`。
- **表单字段类型**：`text`（默认）、`textarea`、`number`、`switch`、`select`、`radio`、
  `multi_select`。`multi_select` 用 Element 的多选（折叠标签）；数字范围写在 `min`/`max`。
    数字字段到达插件时可能是字符串（select 的 value、AI 回填），插件侧必须按宽松方式解析，
    不能让 `json.value<int>()` 抛异常——异常穿过插件 ABI 会带走整个 agent。
- **表单下拉**：`options_from` 指向卡片数据里的数组（如 `rows`），用 `option_label` /
  `option_value` 取字段；`options_exclude` 排除不可选的值（网络接口要排除 `lo`，
  `net_static`/`net_dhcp` 会直接拒绝修改回环）。排除项按 value 与 label 同时匹配。
- **AI 辅助**：表单声明 `ai_form`（提示词键）后，每个字段右侧出现 ✦，卡片底部有「帮我填
  完整张表」。`ai_skip: true` 跳过接口、路径这类必须从现场选的字段；字段名与提示词不一致时
  用 `ai_focus` 指向提示词里的键（如 `rollback_sec → rollback`）。只生成草稿，仍由原按钮提交。
- **名称 / 备注**：表格声明 `meta_scope` + `meta_key` 后，管理台出现「标注」；名称显示在主列，
  原名与备注用灰字跟在下面，接口是 `/api/v1/agents/:devid/plugin-meta`（存 relay，不写设备）。
- **结果跟随**：日志/诊断用 `result_refresh_ms` 订阅同一份输出，滚动位置由用户控制，
  不自动抢焦点。
- **流**：串口控制台是唯一允许「连接/断开」显式会话的卡片；断开后保留最后输出，
  并在输入框上标明只读。
- **采集成本要按设备算，不能按开发机算**：`refresh_ms` 的任务每次都会真跑一遍。
  `systemctl list-unit-files`、`systemctl show "*.service"` 这类「遍历所有单元」的命令
  在单核 ARM 板上要 3–4 秒（逐个 stat 单元文件），不能放进刷新路径；开机状态改为读
  `/etc/systemd/system` 与 `/run/systemd/system` 的 `*.wants`/`*.requires` 与 mask 链接
  （毫秒级），并随启停动作失效缓存。同理，整盘扫描必须 `lazy`，用户点了才跑。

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

### 7.6 流式通道（串口 / 日志）

卡片声明 `"stream": {"op": "...", "write": true}` 时，不走 rpc，而是单独开一条
`/ws/plugin/<devid>/<plugin>/<op>?params=<json>&write=1`。两条通道并存是有意的，不是历史遗留：

| | `/ws/plugin-rpc/<devid>` | `/ws/plugin/<devid>/<plugin>/<op>` |
|---|---|---|
| 用途 | 卡片取数（表格/表单/kv/进度） | 设备侧**持续产出**的字节流：串口输出、`svc_logs -f`、`exec` 日志 |
| 载荷 | JSON 文本，按 `(plugin,op,params)` 合并 | 二进制帧，一帧一段原始字节，**不合并、不摘要** |
| 连接数 | 每设备 1 条，所有卡片共用 | 每张卡片 1 条（用户点了「开始」才建） |
| 背压 | 不需要（周期采集，丢一帧无所谓） | 需要：每收一帧回 `WINDOW`，设备侧按窗口发 |
| 生命周期 | 页面打开期间常驻，隐藏时 `unsub` | 用户显式开关；关闭或出错即结束，不自动重连 |

- 鉴权与 rpc 同规则：握手时校验 `device.plugin.read`，`write=1` 再要 `device.plugin.write`；
  打开与关闭各写一条审计（`plugin.stream_open` / `plugin.stream_close`）。
- 前端读 `open_ok.readonly` 决定是否允许发送；写帧是 `{"op":"write","data":"<base64>"}`，
  用 base64 是因为同一通道既要传文本也要传 HEX 字节。
- 不自动重连是有意的：串口一旦断开，用户需要知道“我连的是哪一次会话”，静默重连会让
  看起来连续的两段输出其实来自不同的会话。卡片上保留「开始/停止」按钮由用户决定。
- 页面保留最近 150 KB（HEX 视图按 16 字节一行重排），超过就丢最早的，避免刷屏把内存拉满。

### 7.7 设备本地页

设备本地页（agent 内嵌单页）没有 relay 的 WS 通道，仍走 HTTP 拉取：
只有一个用户、没有多标签页，轮询不会造成服务端放大。为了同样的「不闪」体验，
HTTP 路径会在前端比一次内容，没变化只更新时间、不重设 `data`（等价于 WS 的 `same:true`）。

本地页是「人就在设备旁边」的控制台，**设备控制必须可用**：

- 允许 `plugin_call_write`（服务启停、进程信号、GPIO、Wi-Fi/4G 拨号、串口…），
  由 agent 校验 `sameOrigin` + 自定义头 `X-Requested-With`，挡住跨站/顶层导航触发的 CSRF。
- 插件包管理（安装、卸载、删除、版本切换）仍只在管理台：那需要 relay 的仓库与部署作业；
  本地页把这一列置灰并给一句说明。
- 本地页的写操作没有账号体系，靠 agent 自己的访问控制（默认只监听回环）；跨网段开放时
  必须先配 `--file-token` 或只走 relay 代理。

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
| 新卡片类型 | `PluginCards.vue` 模板 + `plugin-ui.md` 第 3 节；递增 `schema_version`；先确认 Element 没有现成控件 |
| 新交互字段（如 `search.keys`） | 前端读取处 + schema 文档 + 一条 UI 用例 |
| 跨插件动作 | `actions[].plugin` / `write`，不需要新协议 |
| 推送节奏/合并策略 | `api_plugin_rpc_ws.cpp`，不要在各插件里自己定时 |
| 权限点 | `device.plugin.read/write` 之外新增要同步权限组种子与审计 |

## 10. 验收

改插件界面或通道后至少跑：

```bash
cd rtunnel/relay/admin/web && npm run check:ui && npm run build
./rtunnel/tests/ui/run-ui.sh admin/plugin-bus        # 通道：订阅、推送、增量、trigger
./rtunnel/tests/ui/run-ui.sh admin/plugins-cards     # 十一插件卡片渲染
./rtunnel/tests/ui/run-ui.sh admin/plugin-svc admin/plugin-proc admin/plugin-dev admin/plugin-storage
./rtunnel/tests/ui/run-ui.sh local/page              # 本地页仍走 HTTP 且行为一致
```

真机上再核对一次：卡片有数据、刷新不闪、断网重连后能自己恢复。
