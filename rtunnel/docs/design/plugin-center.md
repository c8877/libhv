# 插件中心与统一插件框架规划

> 状态：**已实施**（P0–P5 完成：统一插件框架 ABI 3、三类插件仓库与管理台插件中心、Relay/Client 宿主与 CLI/SDK、文档同步）。
>
> 关联文档：现有 agent 插件运行时与 ABI 见 [`agent-plugins.md`](agent-plugins.md)，
> 信息架构/术语见 [`plugin-design-system.md`](plugin-design-system.md)，插件开发规范见
> [`plugin-dev.md`](plugin-dev.md)，卡片与通道契约见 [`plugin-ui.md`](plugin-ui.md)；开放平台层（开发者/发布审核/评分/排行/推荐）见
> [`plugin-platform.md`](plugin-platform.md)。

## 0. 目标

1. 管理台侧栏「插件」改为「**插件中心**」。
2. 插件中心用 `el-tabs` 分为 **Agent 插件 / Relay 插件 / Client 插件** 三个页签，
   统一管理三类插件的仓库、发布、版本、说明与部署/安装状态。
3. 定义并落地**统一插件框架**：一套 ABI、一套宿主运行时、一套元数据/包格式/仓库/版本规范；
   agent / relay / client 只是同一框架的三个宿主（kind），不再各写一套插件系统。
4. 端到端验收：单元测试、管理台与客户端 UI 测试、四维度构建发布、133 真实 relay、
   设备 OTA、本机 client 实际加载调用插件、文档/脚本/提示词同步、推送 github。

## 1. 现状与差距（证据）

| 项 | 现状 | 差距 |
|---|---|---|
| 侧栏/路由 | `relay/admin/web/src/shared/nav.js:36` 路径 `/plugins`，`router.js:39-40` 标题「插件」 | 需要改名为「插件中心」，详情路由需要带 kind |
| 仓库布局 | `plugins/<id>/<version>/<arch>/`（`plugins/plugin_repo.cpp:283-294`），只有 agent 一种 | 无 kind 维度；列表/详情/删除/下载无法区分三类 |
| 仓库 API | `relay/admin/backend/plugins/api_plugins.cpp` 只有 agent 仓库与设备批量部署 | 需要按 kind 过滤/入库/删除；relay/client 的安装入口 |
| 插件 ABI | `agent/plugin/rt_plugin.h`（ABI 2），`agent/plugin/plugin_manager.*` 全部在 agent 下，宿主 API 含 `root_call`/`agent_version`/stream | ABI 与运行时绑定 agent；relay/client 没有插件宿主 |
| 插件源码 | `rtunnel/agent/plugins/<id>/`，CMake `rtunnel_add_plugin(id)`（`CMakeLists.txt:340`）只认 agent | 需要 `plugins/<kind>/<id>/` 与按 kind 构建 |
| Relay | 单二进制，无插件运行时 | 需要 relay 插件宿主 + 管理面 API + 本机安装/加载/调用 |
| Client | `client/client_plugin.cpp` 只是操作 relay 仓库的 CLI，不是客户端插件运行时 | 需要 client 插件宿主、本地 API/控制台与 CLI 安装 |
| 界面 | `pages/plugins.vue` 内层页签「插件仓库 / 部署任务」，只针对 agent；`PluginCards.vue` 绑死设备 WS 传输 | 需要三层 kind 页签、kind 感知详情页、可注入传输的卡片渲染 |

## 2. 统一插件框架规范

### 2.1 三类宿主

同一套 ABI、生命周期与 JSON 界面 schema，按宿主类型（`kind`）区分：

| kind | 宿主进程 | 插件目录 / 状态文件 | 调用入口 | 安装/分发 | 权限 | 界面位置 |
|---|---|---|---|---|---|---|
| `agent` | `rtunnel-agent` | `/opt/data/plugins`、`/opt/data/etc/plugins.json`（不变） | 设备插件 op（HTTP / WS `plugin-rpc`） | 插件中心 → 推送 tar.gz 到设备 `plugin_install` | `device.plugin.read/write` | 设备详情 · 插件页签 |
| `relay` | `rtunnel-relay`（管理面同进程） | `<state_dir>/plugins`、`<state_dir>/plugins.json` | `POST /api/v1/relay-plugins/:id/call` | 插件中心 → 当前 relay 从仓库同步安装 | 仓库 `plugin.read/write`；调用读/写同左并审计 | 插件中心 · Relay 插件 · 详情「界面」 |
| `client` | `rtunnel-client` | `--plugin-dir`（默认 `~/.rtunnel/plugins`）、`~/.rtunnel/plugins.json` | 客户端本地 API `POST /api/v1/plugins/:id/call`、CLI `client-plugin call` | 客户端本地控制台上传本地包，或 `rtunnel-client client-plugin install` 从仓库下载 | 本地控制台 token；仓库下载需 atk 的 `plugin.read` | 客户端本地控制台 · 插件页 |

约束：

- **插件 id 全局唯一**（跨 kind 不重复），避免命令、日志、界面混淆；仓库入库时校验。
- 插件是宿主进程内的原生代码（无沙箱）；安装/写 op 都必须有写权限并写审计。
- 插件只依赖 libc + `rt_plugin.h`，不链接 libhv、不共享宿主 C++ 类型；跨边界只传 JSON 字符串。
- 三类宿主共用同一套生命周期：安装 → 加载/卸载 → 开机自启 → 重新加载 → 切换版本 →
  回滚 → 删除版本/移除；按需加载 + 空闲回收 + `rt_plugin_busy` 保护（默认 5 分钟，可按宿主配置）。

### 2.2 源码与目录布局

```
rtunnel/
├── plugin/                         # 统一插件框架（唯一一份）
│   ├── rt_plugin.h                 # ABI 3（从 agent/plugin 移入，全局共享）
│   ├── rt_plugin_json.hpp          # RT_PLUGIN_INVOKE 等公共辅助
│   ├── plugin_host.hpp / .cpp      # 通用宿主运行时（安装/加载/版本/按需回收/调用）
│   └── plugin_package.hpp / .cpp   # ELF/架构/清单/tar.gz 校验与解包
├── plugins/
│   ├── agent/<id>/{plugin.json,README.md,*.cpp}   # 现有 12 个插件迁移过来
│   ├── relay/<id>/...
│   └── client/<id>/...
├── agent/plugin/plugin_manager.*   # 只保留 rtplug 兼容薄壳，内部委托 PluginHost(kind=agent)
├── relay/plugin_host.*             # relay 侧持有 PluginHost(kind=relay)
└── client/client_plugin_host.*     # client 侧持有 PluginHost(kind=client)
```

- 现有 `rtunnel/agent/plugins/*` 用 `git mv` 迁到 `rtunnel/plugins/agent/*`，同步改
  `CMakeLists.txt`、`deploy/build_plugins.sh`、文档与测试里的路径。
- CMake 插件函数改为 `rtunnel_add_plugin(<kind> <id> [额外源文件] [LIBS ...])`；
  配置期遍历 `plugins/<kind>/*/plugin.json` 生成元数据头，漏调用仍直接报错。
- 三类插件产物分目录：`build/deploy/plugins-<kind>-<arch>/`（含 `manifest.json`）；
  agent 打包只收集 `agent` 目录，relay/client 插件通过插件中心发布，不强制随二进制分发。

### 2.3 ABI v3

`rtunnel/plugin/rt_plugin.h`：

```c
#define RT_PLUGIN_ABI 3

typedef struct rt_plugin_desc {
    // ... ABI 1/2 字段保持前缀不变 ...
    const char* arch;
    const char* doc_md;
    int         default_enabled;
    const char* build_time;
    // ---- ABI 3 ----
    const char* kind;        // "agent" | "relay" | "client"，必填
    const char* host_min;    // 可选，最低宿主版本（如 "1.6.220"），空表示不限制
} rt_plugin_desc;

typedef struct rt_host_api {
    // ... ABI 1/2 字段保持前缀不变：root_call/log/data_dir/agent_version/helper_id ...
    // ---- ABI 3 追加 ----
    const char* (*host_kind)(void);     // "agent" | "relay" | "client"
    const char* (*host_version)(void);  // 宿主版本号
} rt_host_api;
```

规则：

- 导出符号不变：必须 `rt_plugin_entry/invoke/free`，可选 `rt_plugin_init/shutdown/busy/stream`。
- 宿主加载时校验：`abi == RT_PLUGIN_ABI`、`kind` 与宿主一致、`id` 合法、`arch` 与宿主一致、
  `host_min` 不高于宿主版本、`ops_json`/`ui_json` 合法；失败给出可读原因并拒绝加载。
- `root_call` 仅 agent 提供（relay/client 为 `NULL`）；`rt_plugin_stream` 仅 agent 支持
  （relay/client 调用流式 op 返回明确错误）。后续需要宿主专属能力时只追加 `rt_host_api` 尾部字段，
  按 `size` 判断存在，不改前缀。
- JSON 界面 schema（v4）、`ops_json` 白名单、`RT_PLUGIN_INVOKE`、返回体大小限制（30KB）、
  线程安全约定、`rt_plugin_busy` 语义三类宿主完全一致。
- 按需加载/空闲回收：默认 `on_demand=true`、`idle_ttl_ms=300000`；relay/client 可调
  （环境变量/配置项），卸载后 `malloc_trim(0)` 释放堆页；跨卸载状态由插件自己落盘到 `data_dir`。

### 2.4 通用宿主运行时 `PluginHost`

把 `agent/plugin/plugin_manager.cpp` 中与 agent 无关的逻辑抽成 `rtplug::PluginHost`：

- 配置项：`kind`、`host_version`、`arch`、`primary_dir`、`bundled_dirs`、`state_file`、
  `on_demand`、`idle_ttl_ms`、`allow_stream`、`root_call` 回调、`host_api` 构造回调。
- 能力：扫描元数据（不 dlopen）、安装（`.so` 或 tar.gz，校验清单/ELF/架构/id/kind/sha256，
  可选验签）、版本目录 + `current` 软链 + 状态文件、加载/卸载/重载/启用/禁用/切换/回滚/
  删除版本/移除、按需加载、引用计数保护卸载、空闲回收、租约/`pin`、ops 白名单、超时调用、
  schema 校验、并发安装串行与唯一暂存目录。
- 保留 agent 现有行为与接口：`rtplug::init/list/call/install/...` 变为薄壳，内部委托
  `PluginHost(kind=agent)`；现有 `rtunnel-plugin-test` 用例必须全部继续通过。
- 新增通用单测：kind 不匹配拒绝、ABI 不匹配拒绝、host_min 校验、relay/client 宿主
  安装/调用/回滚/空闲回收、非法 op 拒绝、写 op 标记。

### 2.5 元数据、包格式与仓库

`plugin.json` 统一字段（元数据唯一来源）：

```json
{
  "id": "relay-netprobe",
  "kind": "relay",
  "name": "网络探测",
  "version": "1.0.0",
  "arch": "all",
  "description": "从 relay 侧做 TCP/HTTP 连通性探测",
  "host_min": "1.6.220",
  "default_enabled": true,
  "changelog": "首个版本"
}
```

- 包内容不变：`plugin.json` + `lib<id>.so` + `README.md` 打成 `<id>-<ver>-<arch>.tar.gz`。
- 仓库布局：`plugins/<kind>/<id>/<version>/<arch>/`；上传暂存
  `plugins/_incoming/<kind>/<随机目录>/`；入库时校验 kind、id 全局唯一、ELF 与架构、
  写 `plugin.json`/`README.md`/tar.gz。
- 旧布局 `plugins/<id>/...` 不再扫描；发布切换时把现有 agent 插件重新发布到
  `plugins/agent/...`，并清理 133 仓库里的旧目录（开发阶段不做兼容迁移）。
- 版本规则不变：版本独立于宿主版本；宿主现场保留最新 3 个版本（当前/上一版始终保留）；
  `activate`/`rollback` 切 `current` 软链与状态文件。
- 签名：设备部署继续用 Ed25519 签名并强制校验；relay/client 安装校验 sha256 + ELF/ABI/kind/arch
  + 清单，配置了信任公钥时走同一套验签代码。

### 2.6 权限与审计

- 仓库与发布（所有 kind）：`plugin.read` / `plugin.write`。
- relay 插件运行时：读 op 需要 `plugin.read`，写 op 需要 `plugin.write`；安装/启停/回滚/
  删除版本写审计（`plugin.write`，target 带 kind/id/version/action）。
- agent 设备插件保持 `device.plugin.read/write` 不变。
- client 本地 API 只监听回环或带 `--web-token`，沿用同源校验；CLI 发布/下载仓库用 atk。

### 2.7 构建、发布与 CLI

- `build.sh --component plugin --kind all|agent|relay|client --arch <arch>`（`all` 构建三类，
  `build.sh --component all` 构建并收集三类产物，agent 打包只取 agent）；
  `build_plugins.sh --kind <...>` 输出 `build/deploy/plugins-<kind>-<arch>/` 与 `manifest.json`
  （含 kind/版本/架构/sha256/导出符号与无 libhv 依赖校验）。
- `publish.sh --component plugin --kind <...> --arch <arch>` 发布对应 kind 插件。
- `rtunnel-client plugin` 增加 `--kind`（list/get/doc/download/delete/publish/deploy），
  `publish` 从 manifest 自动按 kind 入库；`deploy` 只接受 kind=agent。
- 插件版本独立递增：改动插件实现必须递增该插件 `plugin.json` 的 `version`。

## 3. 插件中心（管理台）改造

### 3.1 菜单、路由与导航

- `router.js`：`/plugins` 的 `meta.title` 改为「插件中心」；详情路由改为
  `/plugins/:kind/:id`（kind ∈ `agent|relay|client`），移除旧 `/plugins/:id`。
- `nav.js` 路径/图标/权限不变，菜单名继续从 router 取（改一处即生效）。
- 同步入口文案：`overview.vue` 快捷卡片、`docs/guide.md`、`prompt_library.md`、
  CommandPalette/帮助文档里的「插件」入口与 UI 用例断言。
- 深链：`/plugins` 一级视图按任务分四块：`market`（插件市场，`tab=agent|relay|client`、
  `sub=discover|repo`）、`publish`（发布与部署，`sub=review|jobs|developers`）、`ops`（平台运营，
  仅 `plugin.moderate` 可见，`sub=slots|ranking|types|categories|tags`）、`develop`（开发，
  `sub=guide|dev|ide`）。旧链接 `?view=developers|review|recommendations|taxonomy|guide|dev|ide`
  与 `?view=market&sub=...` 自动改写为新视图；详情页返回时回到对应 kind 页签；无权限视图
  （如无 `plugin.review` 访问 `view=review`）回退到插件市场并显示 `permNotice`。
- 开发 · 插件 IDE 独立直出整页工作台（不套插件中心头部与两级页签），首屏是「智能编程会话」：输入自然语言需求
  并点「发送并开发」，支持多图粘贴去重，提交后自动创建项目并启动设备编程 Agent 的异步任务；只填需求即可启动，
  元数据未填完时自动建占位草稿项目由 AI 生成并回填，不弹出必填校验拦截。会话输入区上方「配置编程 Agent」按钮
  打开抽屉选择目标设备/编程 Agent 类型/模型；顶部工具栏是「我的项目」「开发任务」「更多工具」（新建会话、规范与模板检查、
  三类宿主框架、提示词库）；会话卡片头部是「开发历史」「放大会话」；人工 5 步表单、生成预览、保存草稿与下载项目包
  收在「规范与模板检查」抽屉。不再保留单独的 AI 辅助开发卡片或首屏流水线表单。
- 开发 · 插件 IDE 界面建模支持 `fs`（文件管理，复用宿主 FileManagerCard）与 `console` 卡片、
  多页签 `ui.nav`（表单编辑页签 ID/名称与首页签，加载多页签项目时提示并合并其余卡片）、表格
  行选择与列宽/阈值；步骤 5「实现源码（可选）」可粘贴实现或「载入当前骨架」后编辑，下载包
  `<id>.cpp` 使用该源码（留空为 TODO 骨架），AI refine 保留当前源码。

### 3.2 页面结构（含开放平台视图）

```
插件中心（页头：标题 + 简短说明 + [上传插件] [刷新]）
├─ el-alert permNotice（无权限深链回退提示）
└─ el-tabs.plg-views（一级视图，按任务分组）
   ├─ 插件市场 market
   │  ├─ el-segmented.plg-kind-seg（宿主筛选：Agent / Relay / Client）
   │  └─ el-tabs.plg-tabs（发现 discover | 全部插件 repo）
   ├─ 发布与部署 publish
   │  └─ el-tabs.plg-tabs（审核队列/我的发布 review | 部署任务 jobs | 开发者 developers）
   ├─ 平台运营 ops（仅 plugin.moderate，页签本身不渲染）
   │  └─ el-tabs.plg-tabs（推荐位 slots | 榜单与审核 ranking | 插件类型 types |
   │                       功能分类 categories | 标签与别名 tags）
   └─ 开发 develop
      └─ el-tabs.plg-tabs（开发指南 guide | 开发文档 dev | 插件 IDE ide）
```

层级固定为两级：一级按任务分组，二级每个页签只做一件事；`PluginRecommendPane` 与
`PluginTaxonomyPane` 通过 `section` prop 渲染单个分区，内部不再有第三层 `el-tabs`。

- **插件市场**：`PluginDiscoverPane`（「发现精选」自适应卡片网格 + 榜单维度/时间窗/类型/分类/标签/搜索，
  分页 20，复用 `usePaged`；发现页总数只在榜单标题右侧显示一次）；`PluginRepoPane`（props: kind，
  三 kind 共用仓库表、浅底工具条、筛选、搜索、分页、空态与详情跳转；收紧列宽，手机端插件格汇总版本/开发者/
  评分/时间；Agent 支持多选批量部署与「部署任务」，Relay 显示本机状态与「安装到本 relay」，Client 给复制安装命令）；
  上传对话框字段完整 v2（kind/id/名称/版本/架构/publisher/type/category/tags/keywords/license/
  homepage/description/changelog/Markdown 说明/.so），桌面 720px 双栏、按「发布信息 / 二进制与文档」分组，
  先分片上传再 `commit`，按返回状态进入审核或仓库。
- **开发者**（`PluginDevelopersPane`）：浅底工具条搜索/分页、新建开发者；详情抽屉分「基本信息/成员/发布令牌/插件」，
  基本信息桌面双列、手机单列，成员管理按 owner/管理员权限；发布令牌明文只显示一次（`atk-` 一次性展示 + 复制按钮），
  重新打开不再出现。
- **审核**（`PluginReviewQueue`）：按状态/类型/publisher 过滤，行操作预览（`el-drawer` + `MarkdownView`）、
  通过、驳回（必填原因 1–500 字）、下架/废弃/重新上架；支持勾选批量通过；无 `plugin.review` 的开发者只看到
  「我的发布」（`mine=1`）且没有审核/驳回按钮。
- **评分与评论**（详情页 `PluginReviews`）：均分/人数/评论数 + 浅底 1–5 星分布条、写/改评分（`el-rate` +
  `el-form` 校验，标签置顶）、提交/更新/删除我的评分、评论分页列表，管理员可隐藏/恢复评论；
  评论输入框保持粘贴/拖入多图、去重、红框标注，不做页内二次滚动。
- **详情页** `/plugins/:kind/:id`：页头左侧为名称与 kind/ID，右侧集中主操作；描述、最新版 meta、
  浅底摘要条（状态/徽标/开发者/类型分类/评分/下载安装与标签）统一收在页头下方；页签
  「概览 / 版本 / 说明 / [Relay 本机状态与界面] / [Client 安装与使用] / 评分与评论 / 相似推荐 / [Agent 部署记录]」，
  版本/说明/部署记录/本机状态工具条统一为浅底条；概览/评分/相似推荐 lazy 加载；相似推荐展示相似度、
  理由、操作；部署记录成功行可「查看界面」直达设备插件页。
- **平台运营 · 推荐位**（`PluginRecommendPane section="slots"`）：浅底工具条 + 推荐位人工增删改
  （slot/kind/plugin/sort/生效时间窗/备注，分页 20），手机端操作收进下拉。
- **平台运营 · 榜单与审核**（`section="ranking"`）：桌面双栏配置，左栏热度权重（3 列数值输入），
  右栏上下为推荐位补位算法与发布审核模式，底部粘性行动条保存/重读；手机单列。
- **平台运营 · 插件类型 / 功能分类 / 标签与别名**（`PluginTaxonomyPane`）：类型/分类浅底工具条与统一表格；标签页
  桌面双栏（标签别名表单+列表 / 合并标签），下方通栏为标签使用情况；类型/分类新建编辑（启用状态、
  所属类型、排序），标签别名增删，标签合并（旧标签变别名）；只维护登记字典，不旁路 `plugin-taxonomy` 接口。
- **卡片渲染复用**：`PluginCards.vue` 传输层可注入（`call(pluginId, op, params)` / `subscribe`）。
  设备页用 WS `plugin-rpc`；relay 详情页用 HTTP `/api/v1/relay-plugins/:id/call`；client 本地控制台用本地 API。
- 所有列表分页 20、禁止页内二次滚动、只用 Element Plus 组件与 `AsyncState`/`usePaged`/`useVisiblePoll`，
  遵守 `npm run check:ui`；插件的分类/类型字典共用 `src/shared/plugin-taxonomy.js` 缓存。
- **视觉与布局约定**：页头简短说明不重复；一级/二级页签固定两级，二级内容统一包在 `.plg-sub-body`；
  各页工具条使用浅底圆角卡片（`.rec-bar-wrap` / `.tx-bar` / `.dev-bar` / `.plg-repo-bar` /
  `.rvq-bar` / `.pd-ver-bar` 等），表格不设固定列遮挡、宽度按容器收敛，手机端仅保留主列 +
  `更多` 下拉；详情/开发者/上传/部署对话框桌面双列、手机单列。

### 3.3 客户端本地控制台

- `relay/admin/web/src/client` 增加「插件」页面（左侧导航新增一项）：
  列出本机已安装 client 插件（版本、启停、加载状态、空闲时间），按 schema 渲染卡片并可调用
  op；支持上传本地 `.so`/tar.gz 安装、加载/卸载/重载/启停/回滚/删除版本/移除。
- 调用本地 API：`GET /api/v1/plugins`、`/schema`、`/doc`、`POST /call`、`POST /install`、
  `POST /:id/action`、`POST /rescan`；沿用同源校验与 web token。
- 控制台与 CLI 共用同一插件目录/状态文件；CLI 离线安装后控制台点「刷新」触发 rescan。

## 4. 后端与 API 改造

### 4.1 仓库 API（按 kind）

| 方法 | 路径 | 权限 | 说明 |
|---|---|---|---|
| GET | `/api/v1/plugins?kind=` | `plugin.read` | 仓库列表（按 kind 过滤，返回带 kind） |
| GET | `/api/v1/plugins/:kind/:id` | `plugin.read` | 插件与版本详情 |
| GET | `/api/v1/plugins/:kind/:id/doc?version=&arch=` | `plugin.read` | Markdown 说明 |
| GET | `/api/v1/plugins/:kind/:id/download?version=&arch=` | `plugin.read` | 下载 `.so`/包 |
| DELETE | `/api/v1/plugins/:kind/:id?version=&arch=` | `plugin.write` | 删除版本 |
| POST | `/api/v1/plugins/upload/:name?kind=&dir=plugins/_incoming/...` | `plugin.write` | 分片上传 |
| POST | `/api/v1/plugins/commit` | `plugin.write` | body 带 `kind`，校验/入库/签名 |
| POST | `/api/v1/plugins/deploy` | `plugin.write` | 仅 kind=agent；非 agent 报错说明用对应入口 |
| GET | `/api/v1/plugins/jobs` | `plugin.read` | agent 部署任务（不变） |

`plugin_repo` 内部接口加 `kind` 参数/字段（`Pkg.kind`）；`list/get/find/commit/remove/readDoc`
都按 kind 定位目录。

开放平台层路由（开发者/成员/发布令牌、审核队列/通过/驳回/状态、评分评论、榜单/相似/推荐/权重配置、
字典/别名/合并）分别在 `plugins/api_plugin_{developers,review,reviews,rank,taxonomy}.cpp`，
权限键 `plugin.publish/plugin.review/plugin.developer/plugin.moderate` 与内置 `developer` 角色；
写操作都记审计，成功响应统一 `apiJson`、错误统一 `apiBad/apiError`，接口契约与字段见
[`plugin-platform.md`](plugin-platform.md) §7–§8，`npm run check:docs` 与路由一一对表。

### 4.2 Relay 插件宿主

- relay 启动时初始化 `PluginHost`：`kind=relay`、`host_version=relay 版本`、`arch=uname`、
  `primary_dir=<state_dir>/plugins`、`state_file=<state_dir>/plugins.json`、`on_demand=true`、
  `idle_ttl_ms` 默认 300000（可用环境变量 `RTUNNEL_RELAY_PLUGIN_IDLE_TTL_MS` 调）。
- 管理面新增路由（`plugins/api_relay_plugins.cpp`）：

| 方法 | 路径 | 权限 | 说明 |
|---|---|---|---|
| GET | `/api/v1/relay-plugins` | `plugin.read` | 当前 relay 已装插件与状态（loaded/enabled/active/versions/idle_ms） |
| GET | `/api/v1/relay-plugins/:id/schema` | `plugin.read` | 界面 schema |
| GET | `/api/v1/relay-plugins/:id/doc` | `plugin.read` | 说明 Markdown |
| POST | `/api/v1/relay-plugins/:id/call` | 读 op `plugin.read` / 写 op `plugin.write` | 调用 op，写 op 审计 |
| POST | `/api/v1/relay-plugins/install` | `plugin.write` | body `{id,version,arch}`，从仓库取包同步安装 |
| POST | `/api/v1/relay-plugins/:id/action` | `plugin.write` | `load/unload/reload/enable/disable/activate/rollback/delete_version/remove` |

- 安装前校验仓库包 `kind=relay`；文件落 `<state_dir>/plugins/<id>/versions/<ver>/`；
  安装/启停/回滚/删除写审计。当前版本只管理本 relay；多 relay 下发不在本期范围（见 §8）。

### 4.3 Client 插件宿主与 CLI

- `ClientApp` 持有 `PluginHost(kind=client)`：目录 `--plugin-dir`（默认 `~/.rtunnel/plugins`，
  可用 `RTUNNEL_CLIENT_PLUGIN_DIR` 覆盖），状态 `~/.rtunnel/plugins.json`；启动只扫描元数据。
- 本地控制台 API（`client_web.cpp`）：`GET /api/v1/plugins`、`GET /api/v1/plugins/:id/schema|doc`、
  `POST /api/v1/plugins/:id/call`、`POST /api/v1/plugins/install`（本地包上传或指定本机路径）、
  `POST /api/v1/plugins/:id/action`、`POST /api/v1/plugins/rescan`；调用线程安全由 PluginHost 保证。
- CLI 新增 `rtunnel-client client-plugin <sub>`（与现有 `plugin` 仓库命令分开）：
  `list / install --id --version --arch [--rt --atk-file] / enable / disable / load / unload /
  reload / rollback / remove / call --id --op [--params JSON] / doc`；
  `install` 从仓库下载 tar.gz 并按共享包校验写入本地插件目录；运行中的 client 通过控制台
  「刷新」或重启加载。

## 5. 首批插件与迁移

1. **现有 12 个 agent 插件迁移**：`git mv` 到 `plugins/agent/<id>/`；`plugin.json` 增加
   `"kind": "agent"`；按 ABI 3 重新构建；每个插件版本递增一个 patch（如 `1.2.13 → 1.2.14`），
   重新发布到 `plugins/agent/...` 并验证设备批量部署/回滚/按需加载/空闲回收不变。
2. **Relay 示例插件 `relay-netprobe` 1.0.0**（`plugins/relay/relay-netprobe/`）：
   - ops（只读）：`tcp_connect`（host/port/timeout_ms，返回 ok/latency_ms/error）、
     `http_get`（url/timeout_ms/max_bytes，返回 status/latency_ms/body 摘要）；
   - schema v4：表单 + 结果 kv/文本卡片，验证 relay 详情页「界面」渲染与调用；
   - README 说明用途、权限与返回字段；仅依赖 libc + ABI 头。
3. **Client 示例插件 `client-netprobe` 1.0.0**（`plugins/client/client-netprobe/`）：
   同样的 `tcp_connect` / `http_get`，从开发者本机发起，验证客户端本地控制台插件页、
   schema 渲染、CLI 安装/调用与按需加载。
4. 单测里保留一个测试用写 op 插件，用于验证写权限/审计/拒绝路径，不发布到仓库。

## 6. 实施阶段与退出标准

### P0 统一框架抽取与 agent 迁移

- 新增 `rtunnel/plugin/`：ABI 3 头文件、`PluginHost`、包校验；`agent/plugin/plugin_manager.*`
  改薄壳；现有 12 个插件移到 `plugins/agent/` 并加 `kind`；CMake `rtunnel_add_plugin(kind id)`；
  `build_plugins.sh`/`build.sh` 按 kind 输出。
- 退出：agent 构建通过；`rtunnel-plugin-test` 全部通过并新增 ABI/kind/host_min 用例；
  agent 按需加载/空闲回收/并发安装回归通过；agent 包与插件产物仍能正常打包。

### P1 仓库/API/CLI 按 kind 化

- `plugin_repo`、`api_plugins.cpp`、`client_plugin.cpp`（仓库 CLI）、`publish.sh` 按 kind；
  `plugins/<kind>/<id>/...`；入库校验 id 全局唯一与 kind；旧布局不扫描。
- 退出：单测/接口验证三类 kind 的 upload→commit→list→doc→download→delete；
  agent 批量部署与签名链路不变；CLI `plugin publish/list/get/delete` 带 `--kind` 通过。

### P2 Relay 插件宿主与示例

- `relay/plugin_host.*`、管理面 `api_relay_plugins.cpp`、路由注册、权限/审计；
  `relay-netprobe` 插件；relay 启动初始化宿主；状态目录可配置用于测试。
- 退出：本机 relay 上安装→加载→调用 tcp/http→schema→切换版本/回滚→卸载/移除全通；
  写 op 权限与审计用例通过；重启 relay 后状态保留且按需加载正常。

### P3 Client 插件宿主、本地控制台与示例

- `client/client_plugin_host.*`、`client_web.cpp` 插件 API、客户端 SPA 插件页、
  `client-plugin` CLI、`client-netprobe` 插件；`--plugin-dir` 测试隔离。
- 退出：CLI 从仓库安装/回滚/删除；本地控制台展示状态与 schema 卡片、调用 op、上传本地包安装；
  卸载后 RSS 回落/空闲回收验证；`client/web` UI 套件通过。

### P4 插件中心 UI

- `pages/plugins.vue` 一级视图 market/developers/review/recommendations/taxonomy，market 内三 kind 页签 +
  子页签 discover/repo/jobs/review；`PluginRepoPane` 复用仓库表，新增 `PluginDiscoverPane`/
  `PluginDevelopersPane`/`PluginReviewQueue`/`PluginReviews`/`PluginRecommendPane`/`PluginTaxonomyPane`；
  详情页 `/plugins/:kind/:id` 增概览/评分与评论/相似推荐；上传对话框完整 v2 字段；无权限视图深链回退提示。
- 退出：`npm run check:ui`、`check:docs`、`build`、`build:local`、`build:client` 通过；
  `admin/plugins`、`admin/plugin-center-ui`、`admin/plugin-center-kinds`、`admin/plugin-detail`、
  `admin/plugin-platform`、`admin/plugin-platform-open`（开放平台全流程 60 用例）、`admin/plugin-upgrade`、
  `client/web` 等 UI 套件全部通过。

### P5 文档、发布与真实环境验收

- 更新 `AGENTS.md`、`docs/README.md`、`docs/design/agent-plugins.md`、`plugin-dev.md`、
  `plugin-design-system.md`、`uiue.md`、`prompt_library.md`、`docs/guide.md`；
  `consistency.md` 如出现重复实现登记处理。
- 四维度（x86_64/armv7l × static/dynamic）构建并发布 relay/agent/client 与三类插件；
  relay 自更新；设备 OTA；133 仓库发布三类插件并清理旧布局；
  真实 relay 安装并调用 relay-netprobe；真实设备验证 agent 插件；
  本机 client 安装并调用 client-netprobe；提交并推 github。

## 7. 验收清单

- **单测**：`rtunnel-plugin-test`（ABI 3、kind/host_min、按需加载、空闲回收、并发安装、
  版本/回滚、非法包/非法 op）；relay/client 宿主用例；仓库 kind 路径与 id 唯一校验用例。
- **接口**：三类 kind 仓库 CRUD/上传/下载/说明/删除；relay 插件安装/调用/schema/回滚；
  client 本地 API；权限拒绝（无 `plugin.read/write`、写 op 无权限）与审计记录。
- **UI**：管理台「插件中心」三页签、上传入库、详情版本/说明/界面、relay 安装调用；
  客户端控制台插件页；现有设备插件页与插件部署流程不回归。
- **真实环境**：133 relay 升级并管理三类插件；两台设备 OTA 后 agent 插件仍正常；
  本机 client 实际加载 client 插件并调用返回正确结果；卸载后内存/线程回落。
- **发布**：四维度包发布成功、版本号一致、`plugin.json` 版本递增、github 推送完成。

## 8. 风险与待确认项

1. **仓库布局切换**：`plugins/<id>` → `plugins/<kind>/<id>` 是不兼容变更，旧目录不扫描；
   需重新发布现有 agent 插件并清理 133 旧目录（开发阶段不做兼容层）。是否确认？
2. **Relay 插件范围**：本期只管理当前 relay 进程的插件（安装/启停/回滚/调用），
   不做多 relay 批量下发；是否接受？
3. **Client 插件分发方式**：插件中心管理 client 插件的仓库/版本/发布；客户端通过本地控制台
   上传安装或 `rtunnel-client client-plugin install` 从仓库拉取，不由 relay 远程推送。是否接受？
4. **权限复用**：relay 插件仓库与运行时统一用现有全局 `plugin.read/plugin.write`，
   不新增权限键；是否接受？
5. **示例插件**：首批落地 `relay-netprobe`、`client-netprobe` 作为框架端到端验证；
   是否需要指定其他具体业务插件？
6. **ABI 3 迁移成本**：12 个 agent 插件需全部重建、递增版本并重新发布，设备需 OTA 新 agent；
   验收会覆盖这一整条链路。