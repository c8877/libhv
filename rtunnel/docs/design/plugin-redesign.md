# 插件 IA / UI / UX 普查与重设计

> 状态：**P0–P3 全部落地**（2026-12-17）：P0 渲染原语、P1 进程/服务/系统/网络/诊断、
> P2 安全/外设/存储/监控、P3 网络快照/局域网/nmap 都已按本文重排。
> 现行规范见 `plugin-ia.md` / `plugin-ui.md`；本文结论用于替换 `plugin-ia.md` §4 的逐插件规格，
> 并给 `plugin-ui.md` 增加新的布局与卡片原语。
>
> **落地映射（与下文的差异）**：
> - 页面布局用卡片级 `region: top|main|side|bar`（同组存在 `side` 即主从两列），没有顶层 `layout`。
> - 选择联动为 `table.select:"single"` + `$sel.<field>` + `sel_filter`；行详情为
>   `table.row_detail`（右侧抽屉），不新增顶层 `selection` 字段。
> - 抽屉表单为 `form.display:"drawer"` + `trigger` + `default_from_sel`（没有独立 `trigger` 卡）。
> - 控制台为 `type:"console"`（提交型或 `load`+`refresh_ms` 订阅型），取代 form.show_result 的输出区。
> - 回滚条做成 `form.rollback`（提交成功按返回秒数固定底部倒计时条），未做独立 `rollback_bar` 卡。
> - `stats` 支持 `percent_of`/`sub_key`，列与 stats 均支持 `format:"progress"`；实现全部落到
>   Element Plus 组件（`el-card` / `el-row` / `el-col` / `el-statistic` / `el-progress` /
>   `el-alert` / `el-affix` / `el-segmented` / `el-form inline` / `el-collapse-transition`），
>   不再自绘指标块、进度条、回执条与倒计时条。
- P2/P3 未新增 `tiles` 卡片：结果列表统一用现有表格（`row_detail` / `result_table.expand`），
  次要表用 `collapsible + default_collapsed` 收进可展开卡片（监控的「可添加指标」「添加进程指标」）。
- 存储挂载点用 `table.select` + `row.mount_from_sel` 联动目录树（保留下拉做兜底）；
  外设把 GPIO/连接/APN/串口配置全部改为抽屉，I2C 选中总线后 `$sel.bus` 才扫描；
  nmap 七个场景合并为单页作业台（页内 `scenario` 单选 + `show_if` 组合显隐）；
  局域网发现移除单独的说明卡，说明收进副标题与插件说明。
- 表单抽屉支持 `show_result`：保存后结果留在抽屉内（串口配置/GPIO 读写），关闭抽屉再继续。

现有插件平台把「页面」简化成「分组胶囊 + 一列卡片」，卡片又只有
`table / form / kv / text / actions / tree / stream / chart` 几种通用形态。
这套约束对「列几行、改几个字段」够用，但把 12 个插件都塞进同一种骨架后，
每个插件真正的任务被拆成了互不相关的表、表单和说明文字：看列表在一张卡、
选对象再在另一张卡的下拉里重选一次、输出挤在表单底部、改配置是永久驻留的表单。
下文先给出 12 个插件的普查结论，再给出按功能类型划分的重设计，以及渲染器需要补的
通用能力。

---

## 1. 普查方法与总体结论

普查范围：`agent/plugins/*/plugin_*.cpp` 的 `kUi`（不含 `lan-nmap` 动态构造的
schema）、`PluginView.vue` / `PluginCards.vue` 的渲染能力、`tests/ui/admin/plugin-*.js`。

### 1.1 用量统计（2026-12-17）

| 插件 | 分组 | 卡片 | 形态（按 schema 统计） | 典型问题 |
|---|---:|---:|---|---|
| sysop-host 系统 | 2 | 10 | 3×kv、4×form、1×table、1×actions + 1×table | 每项信息旁边常驻一个修改表单 |
| sysop-proc 诊断 | 1 | 2 | 2×form | 只有一个工具台，却用两张巨大表单呈现 |
| sysop-svc 服务 | 1 | 2 | 1×table + 1×form | 选服务行后无法直接看它，日志要重新下拉选服务 |
| sysop-sec 安全 | 2 | 7 | 1×kv、2×table、2×form、2×text | 说明文字是永久卡片；规则与原始文本各占一大块 |
| sysop-net 网络 | 3 | 11 | 4×table、5×form、1×actions | 现状与修改拆成两组卡片；高危回滚没有独立视觉位置 |
| sysop-dev 外设 | 8 | 20 | 11×table、5×form、1×stream + 3 张其它 | 每类设备的「扫描结果 → 连接/配置 → 控制台」彼此割裂 |
| sysinfo-proc 进程 | 1 | 4 | 1×kv、1×table、2×form | 进程详情要输 PID 重新查；信号表单与行内动作重复 |
| sysinfo-net 网络 | 1 | 3 | 1×kv、1×table(3 变体)、1×table | 统计是 6 项 kv 横排，信息密度低 |
| sysinfo-storage 存储 | 1 | 3 | 1×table、1×tree、1×text | 容量没有进度条；静态说明占一张卡 |
| sysinfo-metrics 监控 | 2 | 4 | 1×chart、3×table | 曲线与配置割裂，添加指标是多张独立表 |
| lan-scan 局域网 | 1 | 3 | 1×form(内嵌结果表)、1×text | 扫描入口与结果归在一张表单卡，说明常驻 |
| lan-nmap nmap | 7 | 7 | 7×(form+结果表) | 7 个场景各占一个分组、各一套表单，重复且难比较 |

合计：**28 个分组、74 张卡片**；通用卡片形态中 table 占一半以上。
卡片数量本身不是问题，问题是这些卡片的**组织方式**只有纵向堆叠一种。

### 1.2 共性缺陷

1. **没有「主从关系」**。列表选中某一行后，页面上没有任何区域跟着它变：
   - `sysop-svc`：服务表与日志表单是两张卡，日志要再在表单里选一次 unit
     （`plugin_svc.cpp:49-52,258-277`）。
   - `sysinfo-proc`：点进程只能看表，详情是另一张表单，要求用户把 PID 手输进去
     （`proc_plugin.cpp:349-356`）；进程信号也另开一张表单，与行内「结束/强杀」重复
     （`proc_plugin.cpp:368-383`）。
   - `sysop-dev` 的 Wi-Fi：扫描结果是一张独立表（`plugin_dev.cpp:455-496`），
     连接是一张独立表单（`:496-537`），扫到的 SSID 不能点一下带到连接表单。
2. **「修改入口」常驻成表单卡**。系统插件的设备信息、主机名、时间、core、RTC 是
   「看一张卡 → 下面常驻一张写入表单」（`plugin_host.cpp:80-178,278-334`）；网络插件的
   静态地址 / DHCP / 添加地址 / 添加路由 / 改名五张常驻表单（`plugin_net.cpp:389-520,
   571-668`）把「现状」挤到首屏以外。用户找的是「改这个对象」，而不是「填这张表」。
3. **输出没有独立容器**。诊断、strace、Ping、日志、防火墙原始规则全靠 `text` 或
   `form.show_result` 渲染（`plugin_proc.cpp:55-63,254-268`、`plugin_net.cpp:524-537`、
   `plugin_svc.cpp:258-277`、`plugin_sec.cpp:168-178`）：没有等宽终端观感、没有跟随/暂停、
   过滤、复制整段等通用操作；结果和设备状态混在同一个滚动流里。
4. **状态没有图形语义**。进程摘要 11 项 kv、网络快照统计 6 项 kv、存储挂载表只有数字
   列，没有进度条/用量条/负载趋势；GPIO 电平、Wi-Fi 信号、串口状态都只能靠读表格数字。
5. **分组 = 页签，而不是场景切换**。`lan-nmap` 把 7 个扫描场景做成 7 个分组
   （`plugin_lan_nmap.cpp:144-271,317-343`），用户每次都要先选「想扫什么」并重新加载
   一套几乎相同的表单；外设 8 个分组中 Wi-Fi / 4G / 蓝牙 / I2C / SPI / 串口 都只有
   2–3 张表，分组导航本身变成了翻页成本。
6. **静态说明占卡片**。`sysop-sec` 的「锁定与密码」、`sysinfo-storage` 的「统计口径」、
   `lan-scan` 的「说明」都是 `text` 卡（`plugin_sec.cpp:182-184`、`storage_plugin.cpp:308-310`、
   `plugin_lan_scan.cpp:181-183`），首屏被说明占位，实际数据后移；这些应当收进卡的
   `sub` 或「说明」抽屉。
7. **表单能力只有平面字段**。`show_if` 只在 nmap 用到；行内动作只有「点按钮立即执行」，
   缺少「行内选对象 → 打开针对该对象的表单/抽屉」的模式；危险操作的回滚倒计时没有
   专门的持久条（网络插件只能靠 `actions` 卡里的按钮，见 `plugin_net.cpp:668-670`）。

结论：**继续往 schema 里加卡片字段解决不了问题，需要先补「页面布局」与「对象交互」
两层原语，再按插件实际任务重排分组与卡片**。

---

## 2. 重设计原则

### 2.1 插件按实际任务分成 6 类

| 类型 | 代表插件 | 用户主要任务 | 页面形态 |
|---|---|---|---|
| **总览 + 设置** | 系统、安全 | 一眼看清状态，偶尔改一项配置 | 概览信息条/分区 + 按需打开的设置抽屉 |
| **主从列表** | 服务、进程、连接、USB、存储 | 在列表里找对象 → 看它 → 对它操作 | 列表/详情（行点击或选中联动）+ 上下文操作栏 |
| **设备类别面板** | 外设（Wi-Fi/4G/GPIO/蓝牙/串口/I2C/SPI） | 按外设类别扫描、查看、连接/控制 | 设备能力卡 + 可点选结果（网络/设备） + 控制台 |
| **工具台** | 诊断、strace、Ping | 选工具/参数 → 跑一次 → 读输出 | 预设工具条 + 参数条 + 独立输出区 |
| **作业控制台** | 目录扫描、局域网扫描、nmap 场景 | 发起长任务 → 看进度/取消 → 看结果 | 任务控制条 + 进度/阶段 + 结果聚合视图 |
| **图表/配置** | 监控 | 看曲线、调整采样项 | 图表主区 + 配置面板（抽屉或同页侧栏） |

### 2.2 页面是「工作区」，不是卡片清单

一个插件页由 3 类区域组成，schema 显式声明而不是靠卡片顺序猜：

```
┌ 概览条（可选）：状态 tiles / 用量 / 关键 KPI ──────────────┐
├ 主区 ──────────────────────────┬ 侧区/详情区（可选） ──────┤
│ 列表 / 图表 / 设备卡 / 控制台    │ 选中项详情、上下文表单     │
│                                │ / 作业进度                  │
└────────────────────────────────┴──────────────────────────┘
└ 底部/顶部常驻条（可选）：倒计时回滚、危险操作确认、全局动作 ┘
```

- **首屏回答「现在怎样」**：用 `kv`（`el-descriptions`）/`usage`/状态卡呈现；信息展示用 `el-descriptions`，不做统计卡方块。
- **选中即绑定**：列表行点击/选中产生一个 `selection`（行对象），同页其它区域
  可以 `$sel.<field>` 引用它，详情/操作跟着切换；不再让用户在同页第二个下拉里重选。
- **写入按需出现**：修改类 `form` 不默认占位，而是作为某个对象/按钮的
  `drawer_form`（点击「修改主机名」「添加地址」打开抽屉）；只有**一次性工具**（Ping、
  扫描参数）才常驻在工具台。
- **输出独立**：一次性命令的输出放进 `console` 区，保留等宽、复制、跟随/暂停、
  清空/重新运行；与设备的「当前状态」分开。
- **危险操作有固定可见性**：网络改地址后的倒计时回滚用 `rollback_bar` 常驻，
  显示剩余秒数与「保留 / 回滚」两个具名按钮，不依赖用户往下翻 `actions` 卡。
- **静态说明不占卡**：`about` 文本进插件「说明」抽屉或卡片 `sub`；只有规则原文这类
  需要对照的只读大文本才保留，并且默认折叠。

### 2.3 现有约束保留

- 只用 Element Plus 组件与现有卡片规约（`plugin-ui.md` §4/§6），不引入自定义页面脚本。
- 所有数据仍走现有 `plugin_call` 与订阅通道；新交互尽量复用已有 op，不为了界面新增
  「只为排版」的接口（确需新 op 的列在每节末尾）。
- 本地页只读规则不变（`readonly_local` / 权限裁剪仍按现有机制）。
- 不新增第三条页签栏；分组仍是胶囊，但**同一类任务的重复项不再拆成多个分组**。

---

## 3. 需要补的渲染原语（schema v3）

以下均为通用能力，任何插件可用；实现集中在 `PluginCards.vue` / `PluginView.vue`，
Element 组件实现。

| 原语 | 形态 | 解决什么 | 建议 schema |
|---|---|---|---|
| `layout`（页面级） | `stack`（现状）/ `split` / `grid` | 主区 + 侧区；概览条与主体分区 | 顶层 `layout: {type:"split", main:"...", side:"..."}` 或卡片 `region: "main"|"side"|"top"|"bar"`；默认仍为纵向 |
| `kv` 描述 | `el-descriptions` 键值表（值+单位+占比进度/色调） | CPU/内存/负载、连接数、主机信息；不再用统计卡方块 | `type:"kv", items:[{label,key,format,tone,percent_of,sub_key}]` |
| `table.row_detail` | 行点击/「详情」打开右侧抽屉或侧栏，复用 kv/text 渲染 | 服务↔日志、进程↔详情、接口↔地址、USB↔属性 | `row_detail:{title, op, params:{pid:"$row.pid"}, fields 或 load, sections:[{type:"kv"|"text"|"table", ...}]}` |
| `selection` 绑定 | 列表选中行写入页面选择态，其它卡/抽屉引用 `$sel.*` | 扫到的 Wi-Fi → 连接表单预填；选中分区 → 树根路径；选中服务 → 日志 | 表格 `select:"single"`；卡片 `load_params` / 表单 `default_from` 支持 `$sel.x` |
| `drawer_form`（动作表单） | 按钮/行操作打开抽屉表单，不常驻页面 | 主机名/时间/添加地址/路由/改名/限制/规则等「改一个对象」 | 卡片 `trigger:{label, type:"form", op, fields, default_from, confirm}` 或表单 `display:"drawer"`，由卡片头按钮打开 |
| `console` 卡 | 工具条（预设/参数）+ 输出区（等宽、复制、清空、跟随/暂停/重新运行） | 诊断、strace、Ping、日志、nmap 原始输出 | `type:"console", presets:[...], fields:[...], submit, output_path, follow_op, copyable:true` |
| `tiles` 卡 | 对象卡片网格（每块显示名称、状态、关键属性、快捷动作） | Wi-Fi 热点、USB 设备、GPIO 引脚、局域网/nmap 主机、挂载点 | `type:"tiles", items_path, card:{title,sub,meta,status,actions}, columns:{desktop:2-3, phone:1}` |
| 数值进度格式 | 表格/统计里的百分比增加 `progress` 呈现（条 + 数字） | 分区使用率、CPU/内存占比、信号强度 | 列 `format:"progress"`（沿用 `percent` 数值）；`stats` 项同理 |
| `rollback_bar` | 顶部/底部常驻危险操作条：倒计时、目标对象、「保留配置 / 回滚」 | 网络改地址/DHCP 的倒计时回滚、需要确认的临时配置 | `rollback:{load, seconds_key, target_key, keep_op, rollback_op, keep_text}` |
| `banner` / 条件提示条 | 按数据状态显示的一次性提示（如「已切除管理网口风险」） | 上下文提醒，不占卡片 | 卡片级 `banner:{when, text, tone}`（可作为 `show_if` 的补充） |
| 表单 `show_if` 通用化 | 字段依赖（nmap 已用，外设/网络可复用） | 减少无关字段 | 现有 `show_if` 提升为通用字段属性 |
| `about` 收口 | 不再允许常驻 `text` 说明卡；统一放插件说明/`sub`/折叠面板 | 首屏留给数据 | schema 校验与文档约定；`type:"text"` 仅作为原始输出用 |

schema 版本：新增 `stats / tiles / console / row_detail / selection / drawer_form /
rollback_bar` 会把 `RT_UI_SCHEMA_VERSION` 与前端 `UI_SCHEMA_VERSION` 从 2 升到 3；
旧宿主/旧前端仍保留当前卡片渲染与「未知卡片类型」占位逻辑。

---

## 4. 逐插件重设计

每节给：**现状问题 → 新的信息架构与页面布局 → 关键交互 → 数据/接口影响**。
卡片名后括号内是建议卡片类型。

### 4.1 sysop-host · 系统

**现状**：2 个分组 10 张卡；设备信息 kv + 修改主机名表单 + 设置时间表单；系统组
资源限制表 + 改限制表单 + core 配置 kv + 改 core 表单 + 转储文件表 + RTC kv + 时钟同步。

**新 IA**：不再按「设备 / 系统」分，按「现在怎样 → 改什么」组织为单页两级：

```
概览条：stats —— 主机名 / 系统内核 / 运行时长 / 时区 / NTP / 当前时间（RTC 状态）
「系统设置」操作区：四张可折叠/抽屉入口
  - 主机名            [修改]  → drawer_form
  - 时间               [修改]  → drawer_form（危险确认 + NTP 提示）
  - 资源限制           表 + 行内/抽屉修改（rlimit）
  - 崩溃转储           当前配置摘要 + 转储文件表（点击行看详情）
  - RTC 与时钟         当前 RTC 与系统时间对照 + 两个同步动作（保留/危险）
```

**关键交互**：
- 首屏全是「当前值」，修改入口是按钮/行操作，表单按需以抽屉出现；主机名、时间
  预填当前值（`default_from` 已有）。
- RTC 与系统时间并排成对照（stats/kv 两列），「系统→RTC」「RTC→系统」两个按钮紧挨
  对应方向，危险方向用红色并说明会覆盖哪边时间。
- 转储文件表与 core 配置同处一个「崩溃转储」区；点击文件名展开大小/时间/路径详情，
  不要让用户去猜路径。
- 静态说明（core 配置含义）放卡 `sub` 或折叠。

**接口**：现有 `host / host_set / time_set / limits / rlimit_set / coredump / core_set /
rtc / rtc_sync` 已够用，不需要新 op；`host` 已返回主机名/系统/内核/时间/RTC 等字段。

### 4.2 sysop-proc · 诊断

**现状**：两张巨大 form 并排纵向：诊断命令（选预设 + 行数/过滤 + 输出）、strace 跟踪
（PID + 秒数 + 输出），输出在表单底部 `pre`。

**新 IA**：一个「诊断工具台」：

```
工具条（tabs/segmented 或预设胶囊）：常用诊断 | 网络诊断 | 服务与日志 | strace 跟踪 …
当前工具参数条（单行紧凑：目标、行数、过滤）        [运行] [清空]
输出控制台（console）：等宽文本，右上角复制/下载/跟随/自动滚动
```

- 诊断项按用途分组为预设按钮（不是下拉里一长串），点选后只展示该工具需要的参数；
  **过滤/行数**属于每次运行参数，不常驻大表单。
- strace 作为同一控制台的「跟踪」工具：PID 输入旁给当前进程候选（取
  `sysinfo-proc list`？若跨插件读取不便则保留 PID 输入 + 提示「可在『进程』页复制 PID」），
  跟踪期间有「停止」按钮，输出实时跟随。
- 输出区支持关键词过滤、复制全部；运行耗时/退出码显示在输出头。
- 空态明确：`没有输出（命令返回 0 行）`、缺工具时说明缺哪个工具。

**接口**：现有 `diag / strace` 与选项接口；如需要「停止 strace」在插件侧增加
`diag_cancel` 或复用现有超时机制（当前按秒数自动结束，可接受）。

### 4.3 sysop-svc · 服务

**现状**：服务表 + 日志表单（下拉选 unit + 行数 + 结果）两张卡；选服务后不能在原地看它。

**新 IA（主从列表）**：

```
拆分视图（桌面左右，手机上下/抽屉）：
左：服务列表（搜索 + 状态分段：全部/运行中/失败/停止；开机版块）
    行内：启停/重启/禁用（按状态显隐）
右：选中服务面板
    - 头部：unit 名、Description、活动状态/开机状态标签、主操作按钮组
    - 日志：console 跟随 `svc_logs -f`，行数切换，复制/暂停/自动滚
    - 无选中时给「从左侧选择一个服务」空态
```

- 点服务行即选中（`selection`），右侧立即显示该服务日志，不再需要下拉重选。
- 首次进入自动选中第一个服务或记住上次选择（localStorage 可选）。
- 筛选「失败」时把失败项置顶/高亮；重启后状态与日志同时刷新。
- 危险动作仍带确认；禁用/屏蔽说明后果。

**接口**：`svc_list / svc_start / svc_stop / svc_restart / svc_enable / svc_disable /
svc_mask / svc_logs` 已够用；日志流式走已有 stream 或 `svc_logs` 跟随（当前是
`result_refresh_ms`，可保持轮询/订阅）。

### 4.4 sysop-sec · 安全

**现状**：防火墙组（kv 概况、规则表、添加规则表单、原始规则 text）+ 账号组
（说明 text、账号表、登录会话 text）。

**新 IA**：两个页面内工作区，概览压成一行：

```
防火墙：
  stats/kv 摘要行：后端 / 可编辑 / 规则数
  规则表（按链分组或加链列）：行内删除（危险确认）
  工具栏：[添加规则] 抽屉表单（链、规则写法）；[查看原始规则] 打开只读抽屉
账号：
  工具栏：搜索 + 分段（全部/普通账号/系统账号/已锁定）
  账号表：锁定/解锁行内动作（危险说明）
  [登录会话] 折叠面板或行点击详情，不常驻
```

- 「锁定与密码」说明压成账号卡 `sub`/交互提示，不再占卡。
- 原始规则不常驻：按需抽屉展示（等宽、可复制），避免和结构化规则抢视觉。
- 添加规则表单从卡片变为抽屉，由「添加规则」按钮打开；链下拉来自当前数据。

**接口**：`firewall / fw_add / fw_remove / users / user_lock / user_unlock / sessions`
等已够用；接口文档需同步卡片位置变化。

### 4.5 sysop-net · 网络

**现状**：3 组 11 卡：地址/网卡/路由/邻居四张表 + 添加地址/添加路由/改名表单、
Ping 表单、静态地址/DHCP 表单、保留回滚 actions。

**新 IA**：

```
概览条：「当前管理连接」提示（远程 IP/接口，若现有数据可推导）+ 接口状态 tiles
主区：网卡卡片/列表（每块：接口、状态、IP、MAC、收/发速率、错误）+ 地址/路由/邻居
      → 用分组内切换（当前代码已有类似分组，改成同级子视图 tabs/segmented）
      或用「网卡」列表选中 → 右侧/下方显示该接口地址、路由、邻居
配置区（危险）：当前配置来源（静态/DHCP）摘要 + [改静态地址] [切 DHCP] 抽屉
               [添加地址] [添加路由] [接口改名] 抽屉
              ⚠ 改地址/切 DHCP 后出现 rollback_bar：剩余秒数 + [保留配置] [回滚]
连通性：console 工具条（目标地址/次数）[开始 Ping]，输出等宽结果，保留最近结果
```

- 接口行点击选中接口后，地址/路由/邻居自动按该接口过滤（`$sel.ifname`），
  减少四张表全量堆叠；手机端用下拉选择接口。
- 「改名」前提示接口需先停用，并在接口行提供「启用/停用」（已存在动作）。
- 改地址与切 DHCP 的倒计时回滚条固定在页面顶部/底部，不随滚动消失；
  回滚按钮红色且具名。
- Ping 从表单卡改为工具台 + console；历史结果保留最近一次。

**接口**：`ip / net_static / net_dhcp / net_confirm / net_rollback / net_addr_add /
net_addr_del / route_add / route_del / net_rename / ping / link_up / link_down` 已够用；
倒计时秒数来自 `net_static` 等返回数据（保持现有字段，schema 用 `rollback_bar` 绑定）。

### 4.6 sysop-dev · 外设

**现状**：8 组 20 卡。按设备类别分组的思路正确，但每组是「表 → 表单 → 流」的机械排列：
Wi-Fi 扫描表与连接表单割裂；GPIO 表 + 设置表单 + 读取表单；串口配置表 + 保存表单 + 控制台。

**新 IA**：保留类别导航（USB / GPIO / Wi-Fi / 4G / 蓝牙 / I2C / SPI / 串口），
但每组改为「设备面板 + 上下文操作」：

| 分组 | 新页面 |
|---|---|
| USB | `tiles`/table 设备列表：名称、VID:PID、总线/设备；行点击抽屉看属性；无写操作 |
| GPIO | 引脚网格/表：编号、名称、占用者、方向、电平（高低用 tag/开关感）、行内设高/设低/释放；顶部芯片选择；[自定义引脚] 抽屉（GPIO apply）；[读取引脚] 放同一抽屉的第二个 tab 或独立按钮 |
| Wi-Fi | 当前接口状态卡（链路、SSID、IP、信号进度条、WPA）+ 断开（危险）；[扫描网络] → `tiles` 热点列表（SSID/信号/加密；点击某热点打开连接抽屉并预填接口/SSID）；连接表单作为抽屉 |
| 4G | 模块/网口状态卡 + 信号指标；APN 配置抽屉；连接/断开行内动作 |
| 蓝牙 | 适配器卡（开关上电/断电）+ [扫描设备] 结果列表（点击行配对/连接如 op 支持）；否则只读列表 + 刷新 |
| I2C | 总线选择 + 选中总线后才显示地址扫描按钮；结果表；不再自动扫描 |
| SPI | 设备节点 + 控制器两张表合并为同一页两段（或 tabs），无写操作 |
| 串口 | 配置表（端口/别名/参数/启用状态）+ [添加/修改配置] 抽屉；控制台独立主区：端口/模式/参数条 + 连接/断开 + 等宽输出 + 发送栏（只读提示）；错误/连接状态在控制台头部 |

- 扫描类（Wi-Fi/蓝牙/I2C）都是**用户触发**的一次性动作，不周期轮询；进入分组只展示
  「当前状态 + 扫描按钮」，点击后结果以可选对象呈现。
- GPIO/串口等危险动作保留确认与具名对象。
- 空态按工具缺失说明（`没有检测到 4G 模块（需要 ModemManager）`）。

**接口**：现有 `usb / gpio / gpio_apply / gpio_read / gpio_release / wifi / wifi_set /
modem / modem_set / ble / i2c / spi / serial / serial_config_save / serial_delete /
serial_open` 已够用；仅 `tiles`/`row_detail`/`drawer_form` 是渲染层能力。

### 4.7 sysinfo-proc · 进程

**现状**：系统负载 kv（11 项）+ 进程表 + 进程详情表单（输 PID）+ 自定义信号表单。

**新 IA**：

```
顶部 stats：进程总数/运行/睡眠/僵尸/线程、内存已用/总量（进度）、负载 1/5/15
工具栏：搜索（进程名/用户/命令行）、排序（CPU/内存/PID）、刷新
进程列表（主区）：行可点击/选中
  - 行内快速动作：结束（SIGTERM）、强杀（SIGKILL）——带确认
  - 点击行 → 右侧/抽屉详情：PID、命令、工作目录、状态、线程、内存占用、启动时间
    （调用 `detail`，`row_detail` 绑定 `$row.pid`）
  - 行选中后出现上下文条：暂停/继续/发送自定义信号（打开信号抽屉，默认信号 TERM，
    `detail` 与信号表单不再常驻）
```

- 删除「进程详情」独立表单卡：不再让用户手输 PID（仍可在搜索框按 PID 筛）。
- 系统负载从 11 项 kv 改为 stats + 内存/CPU占比条；负载趋势可复用监控曲线的迷你
  sparkline（若不想依赖 metrics 插件，先显示数值）。
- `proc_signal` 跨插件动作注明由「诊断」执行；失败原因透传。

**接口**：`list / detail / warm` + `sysop-proc` 的 `proc_signal` 已够用；`detail` 返回
字段需支撑 `row_detail` 的 sections（现有字段已含命令行/工作目录等，核对后可直接用）。

### 4.8 sysinfo-net · 网络

**现状**：连接统计 kv（6 项）+ 连接表（TCP/UDP/UNIX 变体）+ IPC 表。

**新 IA**：

```
顶部 stats：TCP 数 / UDP 数 / UNIX 数 / IPC 数 / 采集时间（按变体高亮当前类）
主区：连接表（保留变体切换：TCP(默认仅监听) / UDP / UNIX），进程/PID 合并显示
      工具栏：TCP 监听/全部切换、搜索（可选本地或 server）、刷新
折叠/二级：IPC 表（System V/POSIX）
```

- 统计从 kv 改为 4 个 stats 块，已足够；列表仍是核心，列与手机隐藏规则保持。
- 连接行点击可展开详情（进程、PID、完整地址）；无写操作。
- 按进程归属可考虑「按进程汇总」视图，但需要新增聚合（P1 之后视需求）。
- 本页不需要新交互形态外的东西；主要是统计条与列表层次、空态文案分组明确。

**接口**：`snapshot` 已够用。

### 4.9 sysinfo-storage · 存储

**现状**：挂载点表 + 目录树 + 统计口径 text。

**新 IA**：

```
挂载点：tiles/表格卡片——每块显示挂载点、类型、总量/已用/可用、使用率进度条（>90% 红色）
        点击某挂载点 → 下方/右侧目录扫描区以该挂载点为根
目录与大文件：
  - 未开始：显示所选挂载点 + [开始扫描]（取消/重新扫描已有）
  - 扫描中：进度条 + 已用时/已发现在目录与大小（若接口返回）
  - 完成后：面包屑 + 当前目录条目（目录/文件、大小进度条或占比），点击目录进入，
    点击文件看路径/大小详情
统计口径说明：折叠在卡 sub / 「口径」提示，不占首屏
```

- 挂载点选择与扫描树用 `selection` 联动，不再依赖树里的第二个下拉；手机兜底为下拉。
- 容量数字配进度条（`progress` 格式）。
- 目录/文件大小按字节格式化保留，手机隐藏次要列规则不变。

**接口**：`mounts / tree / cancel` 已够用；进度字段沿用 `tree` 返回的 state/entries/bytes。

**已落地补充（2026-12-17）**：按新需求把存储插件从只读统计扩成文件管理入口——
新增 `文件` 分组（挂载点表 + `filetree` 文件管理卡片），插件 op 增补
`file_list/file_stat/file_read/file_create/file_mkdir/file_delete/file_move`（写 op 需 `device.plugin.write`），
前端渲染器新增 `filetree` 卡片原语（schema v4，基于 `el-table` 树形表格 / `el-dropdown contextmenu` /
`el-drawer` / `el-descriptions` / `el-segmented`），原「统计」分组与按需扫描保持不变。

### 4.10 sysinfo-metrics · 监控

**现状**：采样曲线 chart + 采样配置表 + 可添加指标表 + 添加进程指标表。

**新 IA**：

```
采样曲线（主区）：
  工具栏：指标多选/全选/清空；时间窗（缓冲内全部/最近 1h 等，若支持）；[全量刷新]
  按单位分图（现有 chart.js 渲染）；图例显示当前值/最近值
采样配置（侧区抽屉或同页下方）：
  配置表：指标、间隔、保留、启用；行内启停/删除；[编辑] 行编辑抽屉
  [添加指标] → 抽屉：系统/网卡/串口候选（candidates）多选添加
  [添加进程指标] → 抽屉：进程候选表（搜索/刷新）行内加入 CPU/内存
```

- 把三张「可添加」表收进一个「添加指标」抽屉，按类别分 tab（系统/网卡/串口/进程），
  避免首屏被配置表占满；采样曲线首屏占主位。
- 曲线选择仍只是显示选择（现有约定），启停/删除明确指向采样配置。
- 本地页只读提示保留；写操作按 `device.metrics.write` 权限裁剪（现有 op 级权限）。

**接口**：`series_config / series_points / series_latest / candidates / proc_candidates /
series_set / series_update / series_add / series_add_proc / series_remove` 已够用；
「添加指标」抽屉复用现有 op。

### 4.11 lan-scan · 局域网

**现状**：扫描表单内嵌结果表 + 说明 text。

**新 IA**：

```
顶部扫描条（常驻但紧凑）：网段（默认本机网段提示）、端口（默认 22）、引擎、超时
                         [开始扫描] [停止?]
扫描中：进度/已扫数量（当前 op 同步返回，但可先显示 loading + 已用时间）
结果：
  - stats：目标网段/扫描数/在线数/用时/引擎
  - 结果 tiles 或表（主机卡片/行）：地址、端口、服务、RTT、已登记/新主机
    开放 22 的行给 [接入]（管理台 client 动作，需要 deploy 权限）
空态：正确区分为「未扫」「没扫到」「非法网段/无私有网段」
说明：从卡片移到插件说明/sub
```

- 扫描参数仍在页面上（工具台），但主体是「扫描结果」；结果表与说明分离。
- 说明文案并入 `sub`，首屏更紧凑；结果支持按已登记/新主机筛选（可选）。

**接口**：`scan / local / about` 已够用；`about` 进说明抽屉。

### 4.12 lan-nmap · nmap

**现状**：7 个场景分组、每个分组一张相同结构的 form + 结果表（内嵌 result_table）；
用户要先选场景页签，再填一套几乎重复的参数。

**新 IA**：把「场景」从分组导航降为页内选择，单页一个作业台：

```
扫描控制区（顶部）：
  目标（网段/主机，必填） + 排除地址 + 时序 -T + 重试 + 超时 + 跳过 DNS/主机发现等
  场景选择：7 张可点选卡片/分段（主机发现/端口扫描/服务识别/系统识别/脚本扫描/
            综合扫描/自定义），每张副标题写用途与耗时提示；默认选中「主机发现」
  场景专属参数按 `show_if`/选中场景显示（端口范围、服务版本强度、脚本组、-O 等）
  [开始扫描] [停止扫描]
作业进度区：状态（运行/完成/失败/取消）、已用时间、目标/场景摘要
结果区：
  - stats：在线主机数/开放端口数/用时/命令（可折叠）
  - 主机 tiles/列表：地址、名称、系统、开放端口数、端口摘要；点击主机展开该主机
    的端口表（端口/协议/状态/服务/版本）；22 开放主机给 [接入]
  - 原始输出（若接口返回/命令）放折叠 console，默认收起
```

- 场景不再拆 7 个分组 nav：切换场景是同一页内状态，目标地址等公共参数填一次可切换
  比较（这与「分组是功能域」一致；场景是同一功能域的不同模式）。
- 提交仍是 `start` → 作业号，`poll` 轮询；停止用 `cancel`。
- 结果聚合与展开层级用 `tiles` + `row_detail`；表格长文本折叠；截断提示保留。
- 空态明确区分 nmap 未安装 / 校验失败 / 没有扫到主机。

**接口**：`start / poll / cancel / info` 已够用；结果字段在插件内由 `nmap_run` 组装，
只需在 schema 里改用新卡片形态；如果 `poll` 返回是主机数组，`tiles` 与主机详情表
可直接消费。

---

## 5. 新 schema 原语落地方式（摘要）

1. **页面布局**：`PluginView` 支持 schema 顶层 `layout`（`stack` / `split` / `grid`）
   与卡片 `region`；默认仍 `stack`，旧插件不动。主从列表用 `split`，概览条用
   `region:"top"`，危险条用 `region:"bar"`。
2. **卡片**：
   - `stats`：`items[]` 每项 `{label,key,unit,format,tone,icon}`，值取 `data` 路径；
     周期同所属订阅。
   - `console`：现 `form` + 结果区抽成独立渲染（复用输出文本订阅、`result_refresh_ms`、
     复制/清空）；预设项 `presets` 只改字段默认值。
   - `tiles`：`items` 路径 + `card` 模板；行点击选中或触发 `client`/`op`。
   - `table.row_detail`：点行打开 `el-drawer`（桌面可作侧栏），内容 sections 复用
     kv/text/table 渲染，`params` 支持 `$row.*`；`detail_op` 提供数据。
   - `table.select:"single"`：选中态存页面 `selection`，其它卡 `$sel.*` 参数与
     `default_from` 可引用；切换选中即重订阅/重取相关卡片。
   - `form.display:"drawer"` 或卡片 `trigger`：按需抽屉，带 `default_from`/`confirm`。
   - `rollback_bar`：从卡片数据读取剩余秒数与目标，显示倒计时与具名按钮。
3. **可访问性/手机**：拆分布局在窄屏自动降为纵向（列表在上，详情在下/抽屉）；
   tiles 桌面 2–3 列、手机 1 列；console 横向滚动；危险条在 390px 仍可见。
4. **订阅与性能**：`$sel` 变化会产生新订阅键，由现有 WS 合并机制处理；不要把高频
   输入（搜索）绑定到多个订阅；详情抽屉按选中触发的单次 `call` 不建周期订阅。

---

## 6. 实施顺序与验收

### 阶段

1. **P0 渲染原语**：`stats`、`selection`、`row_detail`、`drawer_form`、`console`、
   `rollback_bar`、`progress` 格式、`layout: split`；schema v3，文档/校验同步。
2. **P1 高价值插件重排**：进程（主从 + stats）、服务（主从 + 日志控制台）、系统
   （概览 + 抽屉设置）、网络（接口选中 + 回滚条 + Ping 控制台）。
3. **P2**：外设（设备面板/抽屉/控制台）、监控（配置抽屉）、存储（用量条 + 选中联动）、
   安全（规则与账号重排）、诊断（工具台 + 控制台）。
4. **P3**：网络快照（stats 化）、局域网（结果 tiles + 说明收口）、nmap（场景页内化 +
   作业台）。

每阶段更新 `plugin-ui.md` 的卡片/字段表、`plugin-ia.md` 的逐插件规格（替换为本文
对应节），并同步 `plugin-dev.md` 的新插件模板；新增 UI 用例覆盖：
- 拆分/主从：点击行后详情/日志同步，切换行内容更新，手机折叠为上下/抽屉；
- 抽屉表单：默认值预填、校验、提交后本卡与关联卡刷新、失败保留抽屉；
- 控制台：运行/停止/复制/清空、跟随不抢滚动；
- 滚回条：倒计时可见、保留后消失、回滚动作生效且确认具名；
- 权限：写按钮按 op 权限置灰，本地页只读入口不出现。

### 验收命令（沿用现有）

```bash
cd rtunnel/relay/admin/web && npm run check:ui && npm run build && npm run build:local
./rtunnel/tests/ui/run-ui.sh admin/plugins-cards admin/plugin-grid-check
./rtunnel/tests/ui/run-ui.sh admin/plugin-svc admin/plugin-proc admin/plugin-dev \
                              admin/plugin-storage admin/plugin-net-variant admin/metrics
./rtunnel/tests/ui/run-ui.sh admin/nmap admin/lan-plugins admin/plugin-proc
./rtunnel/tests/ui/run-ui.sh local/page
```

真机核对：桌面与 390px 下逐插件确认首屏是现状/结果、选中对象后详情联动、危险动作
有固定退路、断链重连后状态恢复。
