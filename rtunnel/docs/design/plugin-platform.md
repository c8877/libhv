# 插件开放平台规划

> 状态：**已实施并验收**（P0–P5 全部落地；回归脚本 rtunnel/tests/plugin_platform_api_test.py、UI 套件 rtunnel/tests/ui/admin/plugin-platform-open.js，真实环境 133 已完成发布→审核→评分/排行/推荐→设备/客户端调用验收）。
>
> 开发者文档与指南：面向插件开发者的步骤与规范在 [`../plugin-guide.md`](../plugin-guide.md) 与 [`../plugin-dev.md`](../plugin-dev.md)，
> 管理台插件中心「开发 → 开发指南 / 开发文档」页签（`#/plugins?view=develop&sub=guide|dev`，`PluginDocPane.vue` 以 `?raw` 直接渲染仓库文档）与仓库同源；
> 账号页「账号」角色下拉已补 `developer`（与 `api_users.cpp` 的 `roleKnown/canManage/canCreateRole` 对齐）。
>
> 关联文档：插件中心三类页签与统一插件框架见 [`plugin-center.md`](plugin-center.md)，
> 插件开发与 ABI 规范见 [`plugin-dev.md`](plugin-dev.md)、[`agent-plugins.md`](agent-plugins.md)，
> 卡片与通道契约见 [`plugin-ui.md`](plugin-ui.md)，信息架构与术语见
> [`plugin-design-system.md`](plugin-design-system.md)。本文档只定义**开放平台层**：
> 开发标准、发布标准、开发者账号、类型/功能/标签、评分、排行、推荐位与整套平台机制；
> 宿主运行时（ABI 3）与三类仓库结构以 `plugin-center.md` 为准，不重复。

## 0. 目标与非目标

### 目标

把插件中心从「按 kind 存放 .so 的仓库页面」升级为**插件开放平台**：

1. **开发标准**：`plugin.json` 元数据 v2、类型/功能分类、标签/关键词、文档规范、
   构建/打包/签名规范、本地自检（lint）。
2. **发布标准**：版本不可变、发布状态机、审核（提交/通过/驳回/下架/废弃）、
   签名与验签、变更日志要求、多架构发布。
3. **开发者与开发者账号**：开发者主体（devkey/命名空间）、开发者成员账号、
   插件归属、发布令牌（最小权限 + 归属校验）、验证徽标与停用。
4. **评分与评论**：登录账号对插件 1–5 星评分与文字评论、每账号每插件唯一、
   聚合均分/分布、审核隐藏、防刷与审计。
5. **排行**：按 kind/类型/分类/标签过滤的综合热度、评分、下载、安装、最新、
   趋势榜；公式可配置、可单测。
6. **平台推荐**：人工运营位（精选/置顶/时间窗/排序）+ 算法补位（热门/新品/
   相似推荐），所有推荐给出可解释的 `reason`。
7. **整套平台系统**：数据模型、API 契约、权限矩阵、管理台 UI、审计、迁移、
   验收与真实环境验证步骤。

### 非目标

- 不引入插件沙箱/进程隔离；插件仍是宿主进程内原生代码（维持 ABI 3 约束）。
- 不做付费插件/结算（后续需要时基于租户与计费模块另立规划）。
- 不改变三类宿主（agent/relay/client）的安装、加载、回收语义。
- 开发阶段不写旧数据兼容层：现有仓库里没有元数据 v2 的插件在 P1 后重新发布补齐即可。

## 1. 现状与差距（证据）

| 能力 | 现状（文件:位置） | 差距 |
|---|---|---|
| 插件元数据 | `plugins/<kind>/<id>/plugin.json` 只有 `id/kind/name/version/arch/description/host_min/default_enabled/changelog`（`rtunnel/relay/admin/backend/plugins/plugin_repo.cpp:213-233` 生成清单） | 无 `developer/type/category/tags/keywords/license/homepage/repository` |
| 仓库列表 | `pluginrepo::list` 按 `plugins/<kind>/<id>/<version>/<arch>` 扫描（`plugin_repo.cpp`）；`GET /api/v1/plugins?kind=` 按 kind+id 聚合（`api_plugins.cpp:132-160`） | 只能按 kind 过滤；无搜索/类型/分类/标签/排序/分页/状态 |
| 发布入库 | `POST /api/v1/plugins/commit` 直接写入仓库生效（`api_plugins.cpp:220`；`plugin_repo.cpp:commit`），校验 ELF/大小/签名后即发布 | 无开发者归属、无审核状态机、同版本可覆盖、无下架/废弃状态 |
| 开发者/账号 | 只有管理台 `users`（`core/db_schema.cpp` users 表）与 `admin_tokens`、权限组；所有仓库写操作统一 `plugin.write` | 无开发者主体、成员、归属、最小权限发布令牌、验证状态 |
| 类型/功能/标签 | 只有 UI 内部的 `category/order`（插件 schema），平台层无分类与标签 | 无受控类型/功能字典，无 tag/keyword 规范与检索 |
| 评分/评论 | 无 | 无表、无接口、无页面 |
| 指标/排行 | 无下载/安装计数、无评分统计、无榜单 | 无事件统计、无排行接口、无公式 |
| 推荐 | 无 | 无运营位、无算法补位、无相似推荐 |
| 权限资源 | `plugin.read`/`plugin.write` 两个资源（`auth/perm_resources.cpp:31-32`），角色映射 `presetResources`（`perm_resources.cpp:120-145`） | 缺 `plugin.publish/review/developer/moderate` 与 `developer` 内置组 |
| 前端插件中心 | `pages/plugins.vue` 三类 kind 页签 + `PluginRepoPane.vue` 搜索/表格/行操作；详情 `pages/plugin-detail.vue` | 无发现页、排行、评分评论、开发者、审核、推荐、字典管理页 |
| 接口文档与守卫 | `src/shared/api-docs.js` 与 `check-api-docs.mjs`（211/211，裸 Handle 登记 `RAW_ALLOW`）；`npm run check:ui` 检查列表分页/禁止 `setInterval` | 新接口必须同步登记并过检查 |

## 2. 总体架构与数据流

```
开发者机                          relay（管理面 + 插件平台）                     插件中心（Web）
┌──────────────┐  上传/commit   ┌────────────────────────────┐   GET/POST   ┌───────────────┐
│ plugin.json  │ ─────────────▶ │ api_plugins (发布/审核)     │ ◀──────────▶ │ 发现/全部/详情 │
│ lib<id>.so   │  (签名/校验)    │ plugin_repo (文件仓库)      │              │ 开发者/审核    │
│ README.md    │                │ plugin_platform (DB 元数据) │              │ 推荐/字典      │
└──────────────┘                │  ├ developers / versions   │              └───────────────┘
      │ rtunnel-client plugin   │  ├ reviews / stats / metrics│
      │ publish --token         │  └ recommendations / taxonomy│
      ▼                         │ plugin_rank (纯函数计算)    │
 本地构建 build_plugins.sh        └────────────┬───────────────┘
                                              │ 下载/安装/部署事件
                              设备 / 本机 relay / 本机 client
```

原则：

- **文件仓库仍是二进制真源**：`plugins/<kind>/<id>/<version>/<arch>/` 继续存
  `lib<id>.so`、`plugin.json`、`README.md`、tar.gz、`plugin.sig`；DB 保存平台层元数据、
  状态、统计、评分、推荐。二者在 `commit` / 审核 / 删除时同步。
- **发布状态只以 DB `plugin_versions.state` 为准**，列表/下载/部署默认只认 `published`；
  DB 丢失时可通过重新发布恢复（不做自动重建）。
- **计算逻辑纯函数化**：热度公式、评分聚合、相似度、推荐补位放在
  `plugins/plugin_rank.{hpp,cpp}` 等无 IO 函数中，供接口与单测共用。
- **写操作全部审计**：沿用 `writeAudit/writeAuditEx`，action 统一 `plugin.*` 前缀。

## 3. 插件开发标准

### 3.1 目录与命名（沿用 ABI 3）

- 源码：`rtunnel/plugins/<kind>/<id>/{plugin.json,README.md,*.cpp}`，三 kind 共用
  `rtunnel/plugin/rt_plugin.h`、`plugin_host.cpp`（见 `plugin-center.md`）。
- `id`：2–40 位小写字母开头，只含 `a-z0-9_-`（`pluginrepo::validId`），**跨 kind 全局唯一**，
  与目录名、`lib<id>.so`、`plugin.json.id` 完全一致。
- 版本：独立于宿主版本，按内容递增；发布平台按 **SemVer** 校验
  （`MAJOR.MINOR.PATCH[-prerelease][+build]`，仓库仍接受 `validVersion` 字符集，但平台签发对新版本要求 SemVer，`0.x` 允许）。
- `arch`：`all` 或 `x86_64|armv7l|aarch64|i386`；多架构分别发布，`arch=all` 只用于纯逻辑/无架构差异插件。

### 3.2 `plugin.json` v2（唯一元数据来源）

在现有字段上**只增不改**，新增 `"schema": 2`：

```json
{
  "schema": 2,
  "id": "sysop-svc",
  "kind": "agent",
  "name": "服务",
  "version": "1.2.13",
  "arch": "all",
  "description": "systemd 服务列表、启停与 journal 日志",
  "host_min": "1.6.0",
  "default_enabled": true,
  "changelog": "修复多实例环境下的 unit 过滤",

  "publisher": "acme",
  "type": "ops",
  "category": "service",
  "tags": ["systemd", "日志"],
  "keywords": ["service", "journal", "unit"],
  "license": "MIT",
  "homepage": "https://example.com/sysop-svc",
  "repository": "https://example.com/repo/sysop-svc"
}
```

| 字段 | 必填 | 规则 |
|---|---|---|
| `schema` | 发布必填（源码可缺省为 1） | 平台元数据版本；v2 为当前标准 |
| `id/kind/name/version/arch/description` | 是 | 既有规则；`kind` 必须与存放/构建 kind 一致 |
| `host_min` | 是（默认 `1.5.0`） | 宿主最低版本；ABI 3 起统一字段名（旧 `agent_min` 已删） |
| `default_enabled` | 否 | 随包默认启用，缺省 false |
| `changelog` | 新版本必填 | 1–2000 字；同 id 第二次发布起缺省拒绝 |
| `publisher` | 提交必填/可服务端推断 | 开发者 `devkey`；服务端按发布者所属开发者校验，不一致拒绝 |
| `type` | 是 | 插件类型（一级，受控字典，见 §3.3） |
| `category` | 是 | 功能分类（二级，受控字典，需属于该 type） |
| `tags` | 推荐 | 2–8 个，规范化后 2–20 字符，小写字母/数字/中文/连字符；服务端归一化去重 |
| `keywords` | 否 | 搜索用别名（≤16 个，规则同 tags），不展示为标签 |
| `license` | 是 | SPDX 标识或 `Proprietary`，1–40 字符 |
| `homepage/repository` | 否 | 仅允许 `http://` 或 `https://`，≤300 字符 |

校验失败返回可读中文原因（HTTP 400），不允许「带病入库」。

### 3.3 插件类型（type）与功能分类（category）

两级受控字典，存 DB（`plugin_types` / `plugin_categories`），启动时种子写入、可在管理台维护：

**一级类型（type）默认种子**：

| key | 名称 | 含义 |
|---|---|---|
| `ops` | 运维管理 | 服务、进程、文件、网络配置等设备/主机运维 |
| `observability` | 观测采集 | 指标、日志、存储、网络等只读采集 |
| `network` | 网络诊断 | 探测、扫描、连通性、链路与端口诊断 |
| `security` | 安全合规 | 主机安全基线、账号/权限检查、合规项 |
| `integration` | 集成通道 | 告警通知、外部系统对接、数据外送 |
| `automation` | 自动化 | 巡检、作业、自愈动作、批量编排 |
| `tool` | 通用工具 | 其他不归类的实用工具 |

**二级功能分类（category）默认种子（示例，按 type 归属）**：

| key | 名称 | 所属 type |
|---|---|---|
| `service` | 服务管理 | ops |
| `process` | 进程管理 | ops |
| `files` | 文件管理 | ops |
| `system` | 系统配置 | ops |
| `metrics` | 指标监控 | observability |
| `storage` | 存储/目录统计 | observability |
| `log` | 日志采集 | observability |
| `tcp` | 端口/连通探测 | network |
| `dns` | DNS 解析 | network |
| `scan` | 网络扫描 | network |
| `account` | 账号与权限检查 | security |
| `alert` | 告警通知 | integration |
| `http` | HTTP/Webhook 集成 | integration |
| `inspection` | 巡检作业 | automation |
| `peripherals` | 外设/总线(I2C/GPIO/CAN) | ops |
| `other` | 其他 | tool |

规则：

- 新增分类只能在管理台 `#/plugins?view=ops&sub=categories` 维护，需 `plugin.moderate`，写审计。
- 一个插件只能选择一个 `type` 和一个 `category`；`category` 必须归属该 `type`。
- 分类禁用（`enabled=0`）不影响已发布插件展示，但新发布不可选。

### 3.4 标签与关键词（tags/keywords）

- 规范化：去首尾空白、转小写、全角转半角、合并连续空白为 `-`；去除标点；长度 2–20；
  校验通过后写入 `plugin_tags`（首次出现创建）与 `plugin_profiles.tags_json`。
- 同义词：`plugin_tag_aliases(alias, tag)`，搜索时 `q` 命中别名等价于命中主标签；
  管理台可新增/删除别名（`plugin.moderate`）。
- 数量：每插件 tags ≤ 8、keywords ≤ 16；总长度 ≤ 4000 字符。
- 搜索匹配范围：`id/name/description/tags/keywords/developer.devkey/developer.name`；
  `q` 为空不限制；大小写不敏感。
- 展示：详情页 tags 用 `el-tag`，关键词只在搜索索引使用。
- 受控词表生命周期：`plugin_tags.usage_count` 在发布审核通过/插件删除时重算；
  管理台提供标签合并（把 A 合并到 B，更新 profiles 与 aliases）。

### 3.5 文档标准（README.md）

发布必需文件之一，Markdown，≤256KB（`pluginrepo::readDoc` 上限）。必须包含：

1. `# <name>` 一级标题；
2. `## 功能` 一段以上说明；
3. `## 权限与影响` 说明需要 host 能力（是否 `root_call`/写操作/网络访问）；
4. `## 操作`（若 `ops_json` 非空）列出 op 与用途；
5. `## 界面`（若 `ui_json` 非空）说明卡片分组；
6. `## 变更日志` 与 `plugin.json.changelog` 对应。

发布校验器对上述 1/2/3/6 做自动检查（存在二级标题即可），缺失返回 400 并指明缺哪节。

### 3.6 构建、打包、签名标准

- 统一产物：`rtunnel/deploy/build.sh --component plugin --kind <agent|relay|client> --arch <x86_64|armv7l>`
  → `build/deploy/plugins-<kind>-<arch>/{manifest.json,plugins/<kind>/<id>/{lib<id>.so,plugin.json,README.md}}`。
- 二进制 strip、只导出 `rt_plugin_*`、不链接 libhv、架构匹配（已有 `build_plugins.sh` 校验）。
- **签名**：relay 入库时用 `pluginsign::signPackage`（Ed25519，`plugin-signing.key`）对 tar.gz
  原始字节签名，写入 `plugins/<kind>/<id>/<version>/<arch>/plugin.sig`，并在
  `plugin_versions.signature` 记录；设备端已有信任公钥校验链路。签名失败不发布。
- **本地自检（新增）**：`rtunnel-client plugin lint --build-dir DIR` / `--dir rtunnel/plugins/<kind>/<id>`
  校验 `plugin.json` v2 字段、SemVer、type/category 合法性（从 `/api/v1/plugin-taxonomy` 拉取或内置种子）、
  tags/keywords 规则、README 必备章节、产物文件名与架构；`publish` 前自动执行，失败即退出。

### 3.7 发布命令（扩展现有 CLI）

```bash
# 现有：构建 + 打包
rtunnel/deploy/build.sh --component plugin --kind agent --arch x86_64

# 本地自检（不需要令牌）
rtunnel-client plugin lint --build-dir build/deploy/plugins-agent-x86_64

# 发布（devkey 可省略：发布账号只属于一个开发者时自动推断；令牌是 atk- 且带 plugin.publish）
rtunnel-client plugin publish --kind agent --build-dir build/deploy/plugins-agent-x86_64 --token "$ATK" --developer acme --version 1.2.13
```

`publish` 行为变化：commit 后返回 `state=pending`（若发布账号有 `plugin.review` 或开发者
`auto_publish=1` 则直接 `published`），CLI 打印状态与审核提示；不再宣称「已发布」。

## 4. 插件发布标准与生命周期

### 4.1 状态机

```
（上传+commit）──▶ pending ──approve──▶ published ──unlist──▶ unlisted
                     │                      │  ▲                  │
                     └──reject──▶ rejected  │  └────publish───────┘
                                 │           └──deprecate──▶ deprecated
                                 └──resubmit(同版本重传)/新版本──▶ pending
```

状态定义（`plugin_versions.state`）：

| 状态 | 可下载/安装 | 列表可见 | 说明 |
|---|---|---|---|
| `pending` | 仅开发者本人与审核员预览 | 仅审核页/开发者视图 | 等待审核 |
| `published` | 是 | 是 | 正常发布 |
| `rejected` | 否 | 否（审核页可见原因） | 带驳回原因 `reject_reason` |
| `unlisted` | 否（已安装设备不受影响） | 否 | 管理台下架，可重新上架 |
| `deprecated` | 是（仅兼容旧设备拉取？默认是，页面标废弃） | 是（带废弃标记，排序降权） | 不再推荐新装 |

规则：

- 同一 `(kind,id,version,arch)` 发布通过后**不可覆盖**；重复提交同版本直接 400
  「版本已存在，请先递增版本号」（草稿/被驳回的版本允许重传覆盖 pending 记录）。
- 插件整体可见状态由其最新 published 版本决定；所有版本均下架则插件从默认列表消失。
- 审核动作：`approve`（可批量按 `(kind,id,version)` 全架构通过）、`reject {reason}`；
  写审计 `plugin.review.approve/reject`，记录 `reviewed_by/reviewed_ms`。
- 开发者不能自审（除非 `plugin.write` 超管）；对自己的插件审核动作被拒绝。

### 4.2 版本与变更日志

- 首次发布必填 `changelog`；后续版本 `changelog` 必填且不得与上一 published 版本完全相同。
- 禁止版本回退发布：新版本号必须大于同插件已 published 的最大 SemVer（允许先发布 `0.x`）；
  架构维度分别校验（同一版本可补发新 arch）。
- 同版本多架构：`plugin_versions` 主键含 `arch`，详情按 version 聚合展示架构标签。

### 4.3 发布检查清单（服务端 commit 强制执行）

1. 调用者身份：`plugin.publish` 或 `plugin.write`；`plugin.publish` 必须是目标 `publisher`
   开发者成员（owner/member），且插件未被其他开发者占用。
2. 文件：incoming 目录存在、体积 ≤32MB、ELF 架构与声明一致、文件名 `lib<id>.so`。
3. 元数据：`plugin.json` v2 校验（§3.2）、`kind/id/version/arch` 一致、SemVer、type/category
   存在且匹配、tags/keywords 规范化、`publisher` 匹配、license 非空。
4. 文档：README 必备章节（§3.5）。
5. 版本：新版本号 > 已发布最大版本（首次除外）、changelog 必填、同版本不可覆盖已发布。
6. 资产：tar.gz 重新打包、sha256 记录、Ed25519 签名成功。
7. 审计与状态：写 `plugin_versions(pending|published)`、更新 `plugin_profiles.latest_version`、
   写审计 `plugin.commit`。

### 4.4 删除与下架

- 下架/废弃：`POST /api/v1/plugins/:kind/:id/state`，需 `plugin.review`；
  可指定版本或整个插件；写审计。
- 物理删除（`DELETE /api/v1/plugins/:kind/:id?version=&arch=`）：仅 `plugin.write`；
  删除文件仓库目录 + DB 版本记录 + 重算 stats；有已安装设备的引用时仅警告不回滚设备。
- 发布后不可变校验同样作用于文件仓库（已存在 published 目录拒绝重写）。

## 5. 开发者与开发者账号

### 5.1 身份模型

复用现有账号体系，不新建登录体系：

- **开发者主体** `plugin_developers`：`devkey`（全局唯一命名空间，2–24 位小写字母开头
  `a-z0-9-`）、显示名、简介、联系信息、主页、状态（`active|suspended`）、
  `verified`（人工验证徽标）、`auto_publish`（可信开发者直发）、`owner_user_id`。
- **成员** `plugin_developer_members`：`(developer_id, user_id, role owner|member)`；
  只有 owner 能管理成员/令牌/插件归属；一个用户可属于多个开发者（发布时用 `--developer` 指定）。
- **账号**：开发者成员就是现有 `users` 账号（`admin_db` 的 `DbUser`）；新增内置角色/权限组
  `developer`，默认资源仅 `plugin.read` + `plugin.publish` + `device.plugin.read`，
  接口内再按成员归属收窄数据（只能看/改自己开发者的插件与统计）。
- **令牌**：发布用 `admin_tokens`（`purpose='plugin_publish'`），创建时绑定用户与权限组
  「插件开发者」（`plugin.read, plugin.publish`），在开发者页生成/吊销，明文仅显示一次，
  与现有 atk 认证链路一致（`Authorization: Bearer atk-...`）。不使用 `plugin.write`。

### 5.2 权限与数据隔离

新增资源（`auth/perm_resources.cpp` 的 `kPermRes`）：

| 资源 | 分类 | 名称 | 说明 |
|---|---|---|---|
| `plugin.publish` | 插件 | 发布插件 | 向插件中心提交自己名下开发者的插件版本 |
| `plugin.review` | 插件 | 审核插件 | 查看待审核队列、通过/驳回、下架/废弃/重新上架、隐藏评论 |
| `plugin.developer` | 插件 | 管理开发者 | 开发者主体创建/改名/验证/停用、成员维护 |
| `plugin.moderate` | 插件 | 运营插件中心 | 类型/功能分类/标签字典、推荐位、榜单权重配置 |

角色默认（`presetResources`）：

- `admin`：全部（含新资源）；
- `manager`：新增 `plugin.review/developer/moderate`（不含 `plugin.write` 以外的系统级）；
- `operator`：`plugin.read`（评估后可加评论评分）；
- `viewer`：`plugin.read`（原只有 device.plugin.read，增加 plugin.read 以便浏览检查）；
- 新内置组 `developer`（role=developer）：`plugin.read`、`plugin.publish`、`device.plugin.read`。

数据隔离规则（每个 `plugin.publish` 接口统一走 `pluginActorScope()`）：

- 超管/`plugin.write`：不受开发者归属限制；
- 普通发布者：必须能在 `plugin_developer_members` 找到 `(publisher, actor.id)`；
- 首次发布某 `(kind,id)` 自动归属该 publisher；已被其他开发者占用则 403；
- 列表/详情/统计对发布者只返回所属开发者的插件（查询加 `publisher` 过滤），
  超管/审核员可看全部（含 pending/rejected）。
- 停用开发者（`suspended`）不能发布新版本，已有已发布版本保留，可由管理员转移归属。

### 5.3 开发者接口

- `GET /api/v1/plugin-developers`（`plugin.read` 或开发者本人：本人只看所属）
  返回 `{items, total}`，筛选 `q`。
- `POST /api/v1/plugin-developers`（`plugin.developer`）`{devkey,name,bio,contact,homepage}`。
- `GET /api/v1/plugin-developers/:id` 返回主体 + 成员列表 + 插件统计摘要。
- `PATCH /api/v1/plugin-developers/:id`（`plugin.developer` 或 owner 改自身非审核字段）
  支持 `name/bio/contact/homepage`；`status/verified/auto_publish` 仅 `plugin.developer`。
- `POST /api/v1/plugin-developers/:id/members` `{user_id, role}`；
  `DELETE /api/v1/plugin-developers/:id/members/:user_id`（`plugin.developer` 或 owner，至少保留一个 owner）。
- 发布令牌沿用现有 `/api/v1/tokens` 逻辑或新增便捷接口
  `POST /api/v1/plugin-developers/:id/tokens`（生成 `purpose=plugin_publish` 的 atk）；
  列表/吊销走既有 `/api/v1/tokens`。
- 审计：`plugin.developer.create/update/member.add/member.remove/token.create/token.revoke`。

## 6. 数据模型（SQLite）

新增表在 `rtunnel/relay/admin/backend/core/db_schema.cpp` 建表（`CREATE TABLE IF NOT EXISTS`），
DAO 放 `plugins/admin_db_plugin_platform.cpp/.hpp`（或按域拆：`admin_db_plugin_dev.cpp`、
`admin_db_plugin_review.cpp`），SQLite 锁内事务写入。

```sql
-- 开发者主体
CREATE TABLE IF NOT EXISTS plugin_developers (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  devkey TEXT NOT NULL UNIQUE,
  name TEXT NOT NULL DEFAULT '',
  bio TEXT NOT NULL DEFAULT '',
  contact TEXT NOT NULL DEFAULT '',
  homepage TEXT NOT NULL DEFAULT '',
  status TEXT NOT NULL DEFAULT 'active',      -- active|suspended
  verified INTEGER NOT NULL DEFAULT 0,
  auto_publish INTEGER NOT NULL DEFAULT 0,
  owner_user_id INTEGER NOT NULL DEFAULT 0,
  created_ms INTEGER NOT NULL,
  updated_ms INTEGER NOT NULL,
  verified_ms INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS plugin_developer_members (
  developer_id INTEGER NOT NULL,
  user_id INTEGER NOT NULL,
  role TEXT NOT NULL DEFAULT 'member',        -- owner|member
  created_ms INTEGER NOT NULL,
  PRIMARY KEY (developer_id, user_id)
);

-- 平台层插件档案（跨版本）
CREATE TABLE IF NOT EXISTS plugin_profiles (
  kind TEXT NOT NULL,
  plugin_id TEXT NOT NULL,
  developer_id INTEGER NOT NULL DEFAULT 0,
  type TEXT NOT NULL DEFAULT 'tool',
  category TEXT NOT NULL DEFAULT 'other',
  tags_json TEXT NOT NULL DEFAULT '[]',
  keywords_json TEXT NOT NULL DEFAULT '[]',
  license TEXT NOT NULL DEFAULT '',
  homepage TEXT NOT NULL DEFAULT '',
  repository TEXT NOT NULL DEFAULT '',
  state TEXT NOT NULL DEFAULT 'pending',      -- 由版本状态聚合
  featured INTEGER NOT NULL DEFAULT 0,
  latest_version TEXT NOT NULL DEFAULT '',
  created_ms INTEGER NOT NULL,
  updated_ms INTEGER NOT NULL,
  PRIMARY KEY (kind, plugin_id)
);

-- 版本记录（与仓库目录同步）
CREATE TABLE IF NOT EXISTS plugin_versions (
  kind TEXT NOT NULL,
  plugin_id TEXT NOT NULL,
  version TEXT NOT NULL,
  arch TEXT NOT NULL,
  state TEXT NOT NULL DEFAULT 'pending',      -- pending|published|rejected|unlisted|deprecated
  changelog TEXT NOT NULL DEFAULT '',
  meta_json TEXT NOT NULL DEFAULT '{}',
  sha256 TEXT NOT NULL DEFAULT '',
  pkg_sha256 TEXT NOT NULL DEFAULT '',
  signature TEXT NOT NULL DEFAULT '',
  size INTEGER NOT NULL DEFAULT 0,
  pkg_size INTEGER NOT NULL DEFAULT 0,
  submitted_by INTEGER NOT NULL DEFAULT 0,
  submitted_ms INTEGER NOT NULL,
  reviewed_by INTEGER NOT NULL DEFAULT 0,
  reviewed_ms INTEGER NOT NULL DEFAULT 0,
  reject_reason TEXT NOT NULL DEFAULT '',
  published_ms INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (kind, plugin_id, version, arch)
);

-- 评分与评论（一账号一插件一条）
CREATE TABLE IF NOT EXISTS plugin_reviews (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  kind TEXT NOT NULL,
  plugin_id TEXT NOT NULL,
  user_id INTEGER NOT NULL,
  username TEXT NOT NULL DEFAULT '',
  score INTEGER NOT NULL,                     -- 1..5
  content TEXT NOT NULL DEFAULT '',
  version TEXT NOT NULL DEFAULT '',
  status TEXT NOT NULL DEFAULT 'visible',     -- visible|hidden
  created_ms INTEGER NOT NULL,
  updated_ms INTEGER NOT NULL,
  UNIQUE (kind, plugin_id, user_id)
);

-- 聚合统计（每个插件一行）
CREATE TABLE IF NOT EXISTS plugin_stats (
  kind TEXT NOT NULL,
  plugin_id TEXT NOT NULL,
  rating_sum INTEGER NOT NULL DEFAULT 0,
  rating_count INTEGER NOT NULL DEFAULT 0,
  rating_avg REAL NOT NULL DEFAULT 0,
  ratings_json TEXT NOT NULL DEFAULT '[0,0,0,0,0]',
  review_count INTEGER NOT NULL DEFAULT 0,
  download_count INTEGER NOT NULL DEFAULT 0,
  install_count INTEGER NOT NULL DEFAULT 0,
  install_success_count INTEGER NOT NULL DEFAULT 0,
  view_count INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (kind, plugin_id)
);

-- 每日指标（榜单时间窗）
CREATE TABLE IF NOT EXISTS plugin_metric_daily (
  day TEXT NOT NULL,                          -- YYYY-MM-DD (UTC)
  kind TEXT NOT NULL,
  plugin_id TEXT NOT NULL,
  downloads INTEGER NOT NULL DEFAULT 0,
  installs INTEGER NOT NULL DEFAULT 0,
  install_fail INTEGER NOT NULL DEFAULT 0,
  views INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (day, kind, plugin_id)
);

-- 类型/功能字典
CREATE TABLE IF NOT EXISTS plugin_types (
  key TEXT PRIMARY KEY, name TEXT NOT NULL, description TEXT NOT NULL DEFAULT '',
  sort INTEGER NOT NULL DEFAULT 0, enabled INTEGER NOT NULL DEFAULT 1
);
CREATE TABLE IF NOT EXISTS plugin_categories (
  key TEXT PRIMARY KEY, type_key TEXT NOT NULL, name TEXT NOT NULL,
  description TEXT NOT NULL DEFAULT '', sort INTEGER NOT NULL DEFAULT 0,
  enabled INTEGER NOT NULL DEFAULT 1
);
CREATE TABLE IF NOT EXISTS plugin_tags (
  tag TEXT PRIMARY KEY, display TEXT NOT NULL DEFAULT '',
  usage_count INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS plugin_tag_aliases (
  alias TEXT PRIMARY KEY, tag TEXT NOT NULL
);

-- 推荐位（人工运营）
CREATE TABLE IF NOT EXISTS plugin_recommendations (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  slot TEXT NOT NULL,                         -- featured|banner|kind_top|category_top
  kind TEXT NOT NULL DEFAULT '',
  plugin_id TEXT NOT NULL,
  sort INTEGER NOT NULL DEFAULT 0,
  start_ms INTEGER NOT NULL DEFAULT 0,
  end_ms INTEGER NOT NULL DEFAULT 0,          -- 0=长期
  remark TEXT NOT NULL DEFAULT '',
  created_by INTEGER NOT NULL DEFAULT 0,
  created_ms INTEGER NOT NULL,
  UNIQUE (slot, kind, plugin_id)
);
```

说明：

- `plugin_profiles.state` 聚合规则：有 published 版本→`published`；仅有 pending→`pending`；
  全部 unlisted→`unlisted`；全部 deprecated→`deprecated`；有 rejected 且无其他→`rejected`。
- `featured` 为历史兼容标记，推荐位以 `plugin_recommendations` 为准（详情/列表计算 `badges`）。
- 榜单权重、推荐补位数量等配置放现有 `settings` 表（见 §8.6），不新建配置表。
- 标签为动态字符串，不需要 `plugin_profile_tags` 关联表——profiles 里 `tags_json` 已足够，
  统计/检索用 SQLite JSON 或扫描过滤（插件量级小）；标签使用数在审核/删除时重算。

## 7. API 契约

所有接口在 `/api/v1` 下，复用 `api_reply.hpp`（`apiOk/apiJson/apiBad/apiNotFound/apiError`）、
`reqObj/reqBodyObj`、`reqStr/reqInt/reqBool`；分页统一 `page`（从 1）、`page_size`（默认 20，最大 100），
返回 `{items,total,page,page_size}`。写接口写审计。所有新路由同步登记
`rtunnel/relay/admin/web/src/shared/api-docs.js`，否则 `npm run check:docs` 失败。

### 7.1 发现 / 列表 / 详情

**`GET /api/v1/plugins`**（扩展，`plugin.read`；发布者按归属过滤）

查询参数：`kind`（可选）、`q`、`type`、`category`、`tag`、`publisher`（devkey）、
`state`（默认 `published`；审核员/发布者可传 `pending|rejected|unlisted|all`）、
`sort`（`hot|rating|downloads|installs|new|updated|name`，默认 `hot`）、`page`、`page_size`。

响应 `items[]`（保持旧字段兼容并新增）：

```json
{
  "kind": "agent",
  "id": "sysop-svc",
  "name": "服务",
  "description": "systemd 服务列表、启停与 journal 日志",
  "type": "ops",
  "category": "service",
  "tags": ["systemd", "日志"],
  "keywords": ["service", "journal"],
  "license": "MIT",
  "homepage": "",
  "publisher": {"devkey": "acme", "name": "Acme", "verified": true},
  "state": "published",
  "latest_version": "1.2.13",
  "updated_ms": 1734500000000,
  "stats": {
    "rating_avg": 4.6, "rating_count": 12, "review_count": 9,
    "download_count": 140, "install_count": 88, "install_success_rate": 0.95,
    "hot_score": 72.4
  },
  "badges": ["featured", "verified"],
  "versions": [ { "version": "1.2.13", "arch": "all", "size": 12345, "sha256": "...", "mtime_ms": 0, "kind": "agent", "doc": true, "download": "..." } ]
}
```

**`GET /api/v1/plugins/:kind/:id`**：在原 `pluginrepo::get` 基础上增加
`profile`（type/category/tags/keywords/license/homepage/repository/publisher/developer/state/latest_version）、
`stats`、`badges`、`recommendations`（所在推荐位）、`similar`（前 5 相似插件，见 §8.5）、
`reviews_summary`（均分/分布/数量）。版本列表带 `state/changelog/signature`。

**`GET /api/v1/plugins/taxonomy`**（`plugin.read`）：返回
`{types:[{key,name,description,sort}], categories:[{key,type_key,name,sort}], tags:[{tag,display,usage_count}]}`。

### 7.2 排行、推荐与相似

**`GET /api/v1/plugins/rankings`**（`plugin.read`）

参数：`kind`、`type`、`category`、`tag`、`dimension`（`hot|rating|downloads|installs|new|trending`，
默认 `hot`）、`window`（`7d|30d|all`，仅 `hot/dimension=trending/downloads/installs` 生效，默认 `7d`）、
`page`、`page_size`。响应 `{items:[{...同列表项, rank:1, score:.., reason?}], total, dimension, window}`。

**`GET /api/v1/plugins/recommended`**（`plugin.read`）

参数：`slot`（`featured|banner|kind_top|category_top`，默认 `featured`）、`kind`、`type`、
`category`、`tag`、`limit`（默认 6，最大 20）。响应 `{slot, items:[{...列表项, source:"manual|algorithm", reason:"运营推荐|近7日热门|新上架"}]}`。
解析顺序：人工位（时间窗内按 sort 升序）→ 不足则按维度补位（featured/banner 用 `hot`，
kind_top 用该 kind 的 `hot`，category_top 用该分类的 `hot`；`new` 场景在无 hot 时用最新发布）。

**`GET /api/v1/plugins/:kind/:id/similar`**（`plugin.read`，`?limit=5`）
响应同推荐项，每条带 `reason`（如 `同标签: systemd,日志`）。

### 7.3 评分与评论

**`GET /api/v1/plugins/:kind/:id/reviews`**（`plugin.read`）
参数 `page`、`page_size`（默认 20，最大 50）、`sort=new|rating`（v1 支持 `new`）；
响应 `{items:[{id,user_id,username,score,content,version,created_ms,updated_ms,status}],
summary:{rating_avg,rating_count,review_count,ratings:[0,0,0,0,0]}, mine:{score,content}|null, total,page,page_size}`；
隐藏评论对普通用户不返回，审核员返回带 `status`。

**`POST /api/v1/plugins/:kind/:id/reviews`**（`plugin.read` 登陆账号；写审计）
body `{score:1..5, content?:"<=1000", version?}`；同一账号 upsert；只能评价 published 插件；
更新后立即重算 `plugin_stats`（rating_sum/count/avg/ratings_json/review_count），
并写审计 `plugin.review.rate`（只有首次或变更时写）。

**`DELETE /api/v1/plugins/:kind/:id/reviews/mine`**：删除本人评论并重算聚合。

**`PATCH /api/v1/plugins/:kind/:id/reviews/:review_id`**（`plugin.review` 或 `plugin.write`）
body `{status:"visible"|"hidden"}`；隐藏时重算 `plugin_stats`（只统计 visible），写审计。

防刷规则（v1）：认证账号 + 一账号一插件一条 UNIQUE + 一小时最多改 20 次（内存/DB 计数）+
评论仅 `plugin.read` 已登录账号（rtk 接入账号与 atk 令牌不允许），管理员隐藏恶意评论保留记录。

### 7.4 开发者

见 §5.3 列表。补充：

**`GET /api/v1/plugin-developers/:id`** 响应包含 `members:[{user_id,username,role}]` 与
`plugins:[{kind,id,state,latest_version,downloads,rating_avg}]`（仅本人/管理员可见全部，他人在
`GET /api/v1/plugins?publisher=` 查公开信息）。

### 7.5 审核与状态

- `GET /api/v1/plugins/review/queue`（`plugin.review`；发布者传 `mine=1` 可看自己 `pending/rejected`）
  参数 `state`（默认 `pending`）、`kind`、`publisher`、`page`、`page_size`；返回版本级队列项
  （含 `submitted_by/username/submitted_ms/changelog/meta`）。
- `POST /api/v1/plugins/review/:kind/:id/:version/approve`（`plugin.review`）body `{arch?}`；
  省略 arch 则通过该版本所有 pending 架构；拒绝自审（actor 属于该 publisher 且非 `plugin.write`）。
- `POST /api/v1/plugins/review/:kind/:id/:version/reject` body `{reason, arch?}`；reason 必填。
- `POST /api/v1/plugins/:kind/:id/state`（`plugin.review`）body `{state:"published"|"unlisted"|"deprecated", version?, arch?}`。
- 审核通过时：`plugin_versions.state='published'`、写 `published_ms`、更新 `plugin_profiles.latest_version/state`、
  增量更新 `plugin_tags.usage_count`、写审计 `plugin.review.approve`，可触发事件总线通知。

### 7.6 分类、标签与推荐位管理

- `POST /api/v1/plugin-taxonomy/types`、`PATCH .../types/:key`（`plugin.moderate`）
- `POST /api/v1/plugin-taxonomy/categories`、`PATCH .../categories/:key`；删除改禁用（`enabled=0`）
- `POST /api/v1/plugin-taxonomy/tags/merge` body `{from,to}`；`POST .../aliases` body `{alias,tag}`；`DELETE .../aliases/:alias`
- `GET /api/v1/plugins/recommendations`（`plugin.read` 公开内容；管理视图需 `plugin.moderate`）
  参数 `slot/kind`；管理条目带 `id/sort/start_ms/end_ms/remark`。
- `POST /api/v1/plugins/recommendations` body `{slot,kind,plugin_id,sort,start_ms?,end_ms?,remark?}`（`plugin.moderate`）
- `PATCH /api/v1/plugins/recommendations/:id`（调整 sort/时间窗）、
  `DELETE /api/v1/plugins/recommendations/:id`（`plugin.moderate`）
- `GET/PATCH /api/v1/plugins/rank-config`（`plugin.moderate`）读写权重与补位配置（存 settings）。

### 7.7 现有接口兼容与调整

- `POST /api/v1/plugins/commit`：权限从 `plugin.write` 调整为「`plugin.write` 或 `plugin.publish`」，
  handler 内做归属与状态校验；body 增加 §3.2 新字段；响应增加 `state`。
  发布路径不变（upload 仍用 `plugins/_incoming/<kind>/<sub>`）。
- `GET /api/v1/plugins`：旧调用方（CLI `plugin list`、前端）仍能读 `items[].kind/id/name/description/versions`；
  新增字段只增不改。`kind` 缺省仍返回全部三类。
- `GET /api/v1/plugins/:kind/:id/download`：默认只提供 published；`include_pending=1` 仅审核员/所属开发者；
  `pkg=1` 行为不变。每次下载（成功）记录 `plugin_metric_daily.downloads+1` 与 `plugin_stats.download_count+1`
  （同一账号/令牌/IP 同插件 10 分钟内去重可选，v1 直接计数并在文档注明）。
- `POST /api/v1/plugins/deploy`（agent 批量部署）、relay `/api/v1/relay-plugins/:id/install`、
  client `client-plugin install`：校验版本状态为 published；任务成功回调更新 `install_count/install_success_count`
  与 `plugin_metric_daily.installs`（在现有 `plugin_scheduler`/install 成功点埋点）；
  失败只加 `install_fail`。
- `DELETE /api/v1/plugins/:kind/:id`：保留 `plugin.write`；同步删 DB 版本与重算档案。

> 路由顺序注意：`/api/v1/plugins/rankings`、`/recommended`、`/taxonomy`、`/review/...`、
> `/recommendations`、`/rank-config` 必须在 `/:kind/:id` 之前注册（与现有 `jobs/signing-key` 做法一致）。

### 7.8 权限矩阵（摘要）

| 接口组 | 查看 | 写/管理 |
|---|---|---|
| 仓库列表/详情/文档/下载/排行/推荐/评论读 | `plugin.read` | — |
| 提交/发布（commit） | — | `plugin.publish`（归属校验）或 `plugin.write` |
| 审核队列/通过/驳回/上下架/隐藏评论 | `plugin.review` | 同左 |
| 开发者/成员/发布令牌 | `plugin.read`（本人）/管理员 | `plugin.developer`（成员与令牌含 owner） |
| 类型/分类/标签/推荐位/榜单权重 | `plugin.read` | `plugin.moderate` |
| 删除插件包/部署任务 | `plugin.read` | `plugin.write` |
| 评分/评论 | `plugin.read` 已登录 | 本人写/删 + `plugin.review` 隐藏 |

## 8. 评分、排行与推荐算法

### 8.1 评分聚合

- 只统计 `status='visible'` 的 reviews；
  `rating_count = COUNT`, `rating_sum = SUM(score)`, `rating_avg = sum/count`（无评分=0），
  `ratings_json` 为 1–5 星计数数组（索引 0→1 星）。
- 所有写（评论新增/修改/删除/隐藏）在同一 SQLite 事务内重算该插件 `plugin_stats`。
- 贝叶斯评分（榜单/推荐用）：`bayes = (C * m + rating_sum) / (C + rating_count)`，
  默认 `C=5, m=4.0`（可配），避免 1 个 5 星登顶。

### 8.2 指标事件

- 下载：`GET .../download` 成功响应前 `plugin_metric_daily(day=UTC 当天, downloads+1)` +
  `plugin_stats.download_count+1`。
- 安装：relay 本机安装、client 安装、agent 部署任务成功 → `installs+1` 与
  `install_count+1/install_success_count+1`；失败任务 `install_fail+1`。
- 浏览：详情页请求可统计 `views`（节流/去重可选，v1 每次详情计数）。
- 日切：`day` 统一用 UTC `YYYY-MM-DD`，跨天由写入时计算，无定时任务；
  `all` 窗口用 `plugin_stats` 累计值，`7d/30d` 用 `plugin_metric_daily` 聚合。
- 指标写入必须幂等/轻量：单条 INSERT ... ON CONFLICT DO UPDATE，不阻塞主流程；
  失败不影响下载/安装主响应。

### 8.3 综合热度公式（`hot`）

候选集：该过滤条件（kind/type/category/tag）下全部 published 且非 deprecated 插件。
先算各分项到 [0,1]，再加权求和乘 100：

```
bayes      = (5*4.0 + rating_sum) / (5 + rating_count) / 5          # 0..1
freshness  = exp(-days_since(latest published 或 profile.updated_ms) / 60)
success    = (install_success_count + 5*0.9) / (install_count + 5)  # 平滑，缺失=0.9

logNorm(x) = x <= 0 ? 0 : min(1, log1p(x) / log1p(max_x))

hot = 100 * (
  0.30 * logNorm(installs_7d) +
  0.15 * logNorm(installs_30d) +
  0.15 * logNorm(downloads_7d) +
  0.20 * bayes +
  0.10 * freshness +
  0.10 * success
)
```

- `max_x` 取当前候选集对应指标最大值，保证对同一筛选规模内可比；max=0 时该项全 0。
- 权重存 settings：`plugin_rank_weights` JSON
  （默认 `{"installs_7d":0.30,"installs_30d":0.15,"downloads_7d":0.15,"rating":0.20,"freshness":0.10,"success":0.10,"bayes_c":5,"bayes_m":4.0,"freshness_days":60}`），
  `GET/PATCH /api/v1/plugins/rank-config` 可调，保存时校验和>0、各项 [0,1]、sum≈1（不强制严格 1，归一化）。
- 平局按 `kind,id` 大小升序，保证分页稳定。

### 8.4 榜单维度

| dimension | 排序键 | 说明 |
|---|---|---|
| `hot` | hot（默认） | 综合热度 |
| `rating` | bayes, rating_count | 评分（贝叶斯防刷） |
| `downloads` | window 内 downloads, 累计 | 下载榜 |
| `installs` | window 内 installs, 累计 | 安装榜 |
| `new` | 最新 published_ms 降序 | 新上架/最近更新 |
| `trending` | （本窗口 installs+downloads）相对上一窗口增长率 | 7d 对前 7d；无上期按绝对值兜底 |

`window` 只影响基于每日指标的字段（hot 中的 7d/30d 固定，downloads/installs 按 window 排序，
trending 固定 7d/前 7d）。`deprecated` 在所有榜单位次乘以 0.5 或不进入推荐位（人工位除外）。

### 8.5 推荐与相似

**人工推荐位**（`slot`）：
- `featured`：插件中心发现页顶部精选（发现页每个 kind 或全局）；
- `banner`：顶部横幅；`kind_top`：某 kind 顶部；`category_top`：某分类顶部。
- 只取时间窗内（`start_ms<=now<=end_ms` 或 `end_ms=0`）且插件为 published 的条目，按 `sort` 升序；
  失效/下架的条目自动跳过并在管理页提示。
- 不足 `limit` 时算法补位：按 `hot`（或指定 `sort=rating|new`）取未在人工位中的插件，
  `source="algorithm"`，`reason="近7日热门"` 等。

**相似推荐**：
```
相似度 = 0.5 * Jaccard(tags∪keywords, 自身) +
        0.2 * (同 category ? 1 : 同 type ? 0.5 : 0) +
        0.3 * (hot / 100)
```
排除自身、只取 published；按相似度降序取 top N（默认 5），相同分数按 id 升序。
`reason` 取贡献最大的项：如「同标签: systemd」「同分类: 服务管理」「同类型: 运维管理」。
所有推荐结果可在接口响应中解释来源，前端展示为小标签/提示，不写死排序。

**配置**（settings）：
- `plugin_recommend_fallback`：补位策略 JSON `{"featured":"hot","banner":"hot","kind_top":"hot","category_top":"hot","limit_max":20}`；
- `plugin_review_mode`：`"always"`（默认，需审核）|`"trusted"`（开发者 `auto_publish=1` 或 `plugin.review` 直发）
  （P3 起生效，P2 可先只支持 always）。

### 8.6 实现位置与纯函数测试

- `relay/admin/backend/plugins/plugin_rank.hpp/.cpp`：
  - `double bayesRating(sum,count,c,m)`
  - `double freshness(now_ms, updated_ms, days)`
  - `double hotScore(const RankInput&, const RankMax&, const RankWeights&)`
  - `double similarity(const PluginFeatures&, ...)`
  - `std::vector<Ranked> rankPlugins(std::vector<...>, dimension, window, weights)`
- 单测：`rtunnel/tests/plugin_platform_test.cpp`（编入 `rtunnel-plugin-test` 或独立二进制），
  用固定输入断言：贝叶斯边界、无评分/无指标、平局稳定、时间窗聚合、相似度与 reason、
  推荐人工+补位顺序、权重配置归一化；不依赖数据库（DB 聚合用接口测试覆盖）。

## 9. 管理台插件中心 UI

### 9.1 信息架构与路由

保持 `/#/plugins` 为插件中心入口（不新开侧栏一级菜单，避免导航膨胀）。一级视图按任务分四块
`view=market|publish|ops|develop`，二级每个页签只做一件事，层级不超过两层：

| 路由 | 视图 | 权限 |
|---|---|---|
| `/plugins`（默认 `?view=market&tab=agent&sub=discover`） | 插件市场：宿主筛选 `tab=agent|relay|client` + 页签「发现 `discover` / 全部插件 `repo`」 | `plugin.read` |
| `/plugins?view=publish&sub=review` | 发布与部署 · 审核队列 / 我的发布（pending/rejected，版本级，通过/驳回、批量） | 管理员 `plugin.review`；开发者看「我的发布」（`plugin.read`+本人范围） |
| `/plugins?view=publish&sub=jobs` | 发布与部署 · 部署任务（Agent 插件安装/卸载任务、重试、取消、查看界面） | `plugin.read`；重试/取消需 `plugin.write` |
| `/plugins?view=publish&sub=developers` | 发布与部署 · 开发者列表/详情抽屉（主体、成员、验证、发布令牌） | `plugin.read` 本人/管理员；编辑 `plugin.developer` 或 owner |
| `/plugins?view=ops&sub=slots` | 平台运营 · 推荐位管理（按 slot/kind 筛选、排序/时间窗） | `plugin.moderate` |
| `/plugins?view=ops&sub=ranking` | 平台运营 · 榜单权重、补位算法与发布审核模式 | `plugin.moderate` |
| `/plugins?view=ops&sub=types` | 平台运营 · 插件类型字典 | `plugin.moderate` |
| `/plugins?view=ops&sub=categories` | 平台运营 · 功能分类字典（归属类型） | `plugin.moderate` |
| `/plugins?view=ops&sub=tags` | 平台运营 · 标签别名、标签合并与使用情况 | `plugin.moderate` |
| `/plugins?view=develop&sub=guide` | 开发 · 开发指南 | `plugin.read` |
| `/plugins?view=develop&sub=dev` | 开发 · 开发文档 | `plugin.read` |
| `/plugins?view=develop&sub=ide` | 开发 · 插件 IDE（5 步表单、扩展卡片/多页签、实现源码、配置编程 Agent 与智能开发流水线） | `plugin.read`；保存/删除/启动流水线需 `plugin.publish` 或 `plugin.write`；流水线 generate/提示词提炼另需 `ai.chat` 与模型配置 |
| `/plugins/:kind/:id` | 插件详情（概览、版本与更新日志、评分与评论、相似推荐、安装/部署/下载、本机状态） | `plugin.read` |
| `/relay-plugins[?plugin=<id>]` | Relay 本机插件：已安装列表、活动版本、功能与使用说明；不依赖仓库条目 | `plugin.read`；管理和写调用需 `plugin.write` |

旧链接 `?view=developers|review|recommendations|taxonomy|guide|dev|ide` 与 `?view=market&sub=...`
在 `applyRoute()` 中自动改写为新视图路由。权限不足的视图/页签不渲染入口（「平台运营」页签
仅 `plugin.moderate` 可见）；深链到无权限视图跳回发现页并提示缺哪个权限（与设备页签约定一致）。

### 9.2 页面规格

**发现页（每个 kind 内）**
- 顶部「发现精选」：`el-card` 自适应网格（每项：名称、简要徽标、简介两行截断、`el-rate` 只读均分、
  下载/安装数、tags `el-tag`、底部开发者与类型分类），点击进详情；卡片较少时自动铺宽，超过 3 张自动多列。
- 榜单区：标题行放维度 `el-segmented`（综合/评分/下载/安装/最新/趋势）与总数；下方浅底工具条放过滤
  （搜索框 + 类型/分类/标签 `el-select` + 时间窗 `el-segmented`）；列表用 `el-table` + `el-pagination` 每页 20
  （`usePaged` 或服务端分页），列：排名、插件（名称+徽标）、类型/分类、开发者、评分（`el-rate` 只读 + 数量）、
  下载、安装、版本、更新时间、操作（详情）。手机端插件格内补类型/分类、评分、下载/安装、版本与时间。
- 无插件时用 `AsyncState` 空态。

**全部插件页（原 PluginRepoPane 升级）**
- 浅底工具条：搜索 + 类型/分类/标签/状态（管理员）/发布者过滤 + 排序 + 刷新；表格列增加开发者、
  评分、下载/安装、状态、标签；行操作保留：详情、部署（agent）、安装到本 relay（relay）、
  复制安装命令（client）、下载；批量部署保留（仅 agent，published 版本）。列宽按容器收敛、不设固定
  列遮挡，手机端只留插件列（版本/开发者/评分/下载安装/时间汇总）+「更多」下拉。分页每页 20
  （保持 `usePaged`/`el-pagination`）。

**Relay 本机插件**
- 从仪表盘、侧栏或插件中心打开。列表只读当前宿主，市场删除、下架或读取失败不影响本机功能。
- 用 `?plugin=<id>` 深链打开 schema 卡片、使用说明及折叠管理区。市场仍负责查找和安装；三个运行态按
  启用/加载区分，异常单独提示。

**插件详情页**
- 头部：左侧名称与 kind/ID，右侧集中主操作（部署/安装到本 relay/复制安装命令/下载/刷新）；描述、
  最新版 meta、浅底摘要条（状态徽标、开发者可点、类型/分类、`el-rate` 均分+数量、下载/安装统计、
  tags）、`el-descriptions` 展示 license/homepage/repository/最新版本/更新时间/推荐原因；
  页签工具条（版本/说明/部署记录/本机状态）用浅底圆角条。
- 页签：说明（README，`MarkdownView`）、版本与更新日志（表格 + 状态 + 签名标记 + 下载/部署）、
  评分与评论（摘要分布 + `el-rate` 打分表单 + 评论列表分页 + 本人评论编辑/删除 + 管理员隐藏）、
  相似推荐（卡片列表带 reason）、本机状态/部署记录（保留现有 kind 专属页签）。
- 评论用 `el-rate`（Element Plus 原生），禁止自绘星星；列表分页 `el-pagination` 每页 20。

**审核页**：浅底工具条 + `el-table` 版本级队列（插件、版本/架构、开发者、提交人/时间、changelog、状态），
行操作「通过」「驳回（弹窗必填原因）」，支持勾选批量通过；`el-drawer` 预览元数据与 README；
手机端只留插件列和操作下拉。

**开发者页**：列表（devkey、名称、验证、状态、插件数、创建时间），`el-drawer` 编辑/成员/令牌；
令牌生成后一次性展示明文（复制按钮），列表只显示前缀。

**推荐页 / 字典页**：推荐位列表为浅底工具条 + 表格（手机端操作下拉）；榜单与审核配置桌面双栏
（左栏热度权重 3 列数值输入、右栏补位算法与审核模式），底部行动条保存/重读，手机单列；标签与别名页
桌面双栏（别名表单+列表 / 合并标签）、下方通栏标签使用情况；类型/分类页用浅底工具条 + 统一表格；
操作立即刷新列表，写操作失败用 `ElMessage` 明确原因。

### 9.3 组件与守卫

- 全部使用 Element Plus：`el-tabs/el-segmented/el-table/el-pagination/el-rate/el-tag/el-card/el-descriptions/el-drawer/el-dialog/el-select/el-form/el-input/el-alert/el-empty`；列表页必须 `el-pagination`，
  禁止 `max-height` 和页内二次滚动（`npm run check:ui`）。
- 轮询用 `useVisiblePoll`，禁止 `setInterval`。
- 新页面/组件放 `src/pages/plugins.vue`、`src/pages/plugin-detail.vue`、`src/components/plugin/`
  （如 `PluginDiscoverPane.vue`、`PluginReviewPane.vue`、`PluginDevelopersPane.vue`、
  `PluginRecommendPane.vue`、`PluginTaxonomyPane.vue`、`PluginReviews.vue`）。
- 新增接口写入 `src/shared/api-docs.js`；改页面后跑 `npm run check:ui`、`npm run check:docs`、
  `npm run build`、`npm run build:local`、`npm run build:client`（全过）。

## 10. 安全、租户与审计

- 认证：全部管理面接口沿用现有 session / atk 认证；评分评论拒绝 `rtk_` 接入账号与 `atk` 服务令牌，
  仅管理台登录账号（`AdminActor.is_client==false && token_id==0`）。
- 授权：先路由级权限（`onRoute`），再 handler 级归属（`pluginActorScope`）；开发者不能越权提交/篡改他人插件，
  不能自审。
- 上传安全：沿用 `plugins/_incoming/<kind>/<随机>` 校验、路径防穿越、ELF/架构校验、体积上限。
- 注入/异常：统一 `reqBodyObj/reqStr/reqInt`，不裸 `json::parse().value()`；`page_size` 限 100；
  `q`/`tag` 长度限制（≤100）；URL 字段只允许 http/https；README 渲染走现成 `MarkdownView`（已转义）。
- 审计：所有写动作 action 以 `plugin.` 开头并带 target（`kind:id@version` 或开发者/推荐 id）：
  `plugin.commit/review.approve/review.reject/state/developers.../recommendations.../taxonomy.../review.rate`；
  `onRoute*` 会检查写方法是否产生审计。
- 租户：插件平台为全局资源（`plugin.*` 均为全局权限），租户/接入账号不参与发布与管理；
  后续若需租户私有插件再扩展 `tenant_id`（本期不做）。
- 速率/防刷：评分改评限流；上传/commit 沿用服务端体积与并发（`install_mu` 等）约束。

## 11. 兼容与迁移

1. **现存插件元数据补齐**：P1 起给现有 12 个 agent、1 个 relay、1 个 client 插件 `plugin.json`
   增加 `schema:2, publisher:"official", type, category, tags, keywords, license`，
   版本号各自 +1，重新构建发布并重发审核状态为 published（`publisher` 先建 `official` 开发者，
   可由管理员批量导入）。
2. **仓库文件保留**：既有 `plugins/<kind>/<id>/<version>/<arch>/` 不动；`plugin_versions` 在首次
   列表/审核/发布时按文件回填（启动一次性回填或懒回填：扫描仓库中无 DB 记录的版本，赋予
   `published`、`publisher=official`）。这是开发阶段的迁移，不做永久兼容分支。
3. **CLI/脚本**：
   - `rtunnel-client plugin publish` 保留参数，新增 `--developer`、`lint` 子命令；输出状态；
   - `deploy/publish.sh` 透传可选 `--developer`；发布后打印 `pending/published` 状态；
   - `rtunnel-client plugin list/get` 输出新增字段（`--json` 全量透传）。
4. **前端旧链接**：`/#/plugins/:kind/:id` 保持；插件中心旧 `/#/plugins` 默认落在「发现」，
   Agent 的部署任务仍在页签中可直达；无 `plugin.review/moderate/developer` 权限的账号不看到新管理页签。
5. **文档同步**：实现每阶段同步 `AGENTS.md`、`docs/design/plugin-dev.md`（元数据 v2 与标准）、
   `docs/design/plugin-center.md`、`docs/consistency.md`（新增条目）、`uiue.md`（如新增页面范式）、
   `prompt_library.md`（AI 手册提及插件中心新能力）、`DEPLOY.md`（发布/审核命令变化）。
6. **不写兼容代码**：旧 `plugin.json`（无 schema/type/category）在 P1 上线前统一补齐；
   未补齐的版本被 commit 拒绝并提示缺哪些字段。

## 12. 分阶段实施计划（可执行、可验证）

每阶段完成后跑对应验收，再进入下一阶段；阶段结束同步文档与提交。

### P0 基础设施与数据模型

- [x] `core/db_schema.cpp` 新增 §6 全部表；`admin_db_plugin.cpp` 增加 DAO 基础函数
      （开发者 CRUD/成员、profiles/versions upsert/查询、reviews、stats、metric 累加、taxonomy 种子、recommendations）。
- [x] `auth/perm_resources.cpp` 新增 `plugin.publish/review/developer/moderate` 与 `developer` 角色；
      `presetResources` 更新。
- [x] 分类/类型种子写入（`pluginSeedTaxonomy()`，幂等）。
- [x] 验收：
      - `make unittest` 编译；新增 DB/权限单测（建表、唯一约束、种子幂等、角色资源映射）；
      - 本地启动 relay 后 `sqlite3 admin.db ".tables"` 可见新表；
      - `curl /api/v1/me` / 权限组接口体现新资源。

### P1 元数据 v2、开发者账号与发布审核

- [x] `plugin_repo` 支持 `plugin.json` 新字段读取与 commit 校验（§3.2/§3.5/§4.3），
      `plugin_versions/profiles` 同步、状态 `pending/published`、签名落 `plugin.sig`。
- [x] 新增 `plugins/api_plugin_developers.cpp`（开发者/成员/令牌）、
      `plugins/api_plugin_review.cpp`（队列/approve/reject/state）、
      `plugins/api_plugin_taxonomy.cpp`（字典/标签/别名）；更新 `api_plugins.cpp`
      列表/详情/下载过滤状态、commit 权限与归属。
- [x] `plugin_store` 归属校验辅助（`pluginActorScope`）；审计写入。
- [x] 现有 14 个插件 `plugin.json` 补 v2 字段并递增版本；创建 `official` 开发者归属。
- [x] CLI：`plugin lint`、`publish --developer`、状态输出；`publish.sh` 透传。
- [x] 验收：
      - 接口测试（curl）：无权限 commit 403；开发者 A 提交开发者 B 的插件 403；
        缺字段/README 缺节/同版本覆盖/SemVer 回退 400；重复发布新版本成功；
        approve 后出现在 `GET /api/v1/plugins` 且可下载；reject 带原因且不可下载；
        unpublish 后消失；自审被拒；审计含 `plugin.review.approve`。
      - 真机/本地：创建开发者、成员、发布令牌，用 `rtunnel-client plugin lint/publish` 发布
        `sysop-host` 新版本 → 审核通过 → 设备/relay 安装成功。
      - `npm run check:docs` 通过（新接口 + 文档）；`check:ui` 通过。

### P2 评分、指标与榜单

- [x] `plugins/plugin_rank.{hpp,cpp}` 纯函数；`rtunnel/tests/plugin_platform_test.cpp` 单测。
- [x] `plugins/api_plugin_reviews.cpp`（list/upsert/delete/mine/hide）；
      stats 聚合与 `ratings_json`；下载/安装/部署成功点埋点（`api_plugins` 下载、
      `plugin_scheduler` 任务成功、`api_relay_plugins` 安装、client 安装成功上报/下载计数）。
- [x] `plugins/api_plugin_rank.cpp`（`/plugins/rankings`、`/plugins/recommended`、
      `/plugins/:kind/:id/similar`、`/plugins/rank-config`）；列表 `sort=*` 接入同一套排序。
- [x] 验收：
      - 纯函数单测全过（贝叶斯、热度、时间窗、趋势、相似 reason、平局顺序、权重配置）。
      - 接口：两个账号评分后均分/分布正确；同账号二次评分覆盖不新增计数；隐藏评论后均分变化；
        下载/安装后榜单顺序随指标变化；7d/30d/all 窗口结果符合预期；`deprecated` 降权。
      - 真实 133 环境验证下载/安装计数增长与榜单接口返回。

### P3 推荐位、审核直发与运营配置

- [x] `plugins/api_plugin_recommend.cpp`（推荐位 CRUD、榜单权重/补位配置、标签合并/别名）；
      `plugin_review_mode=trusted` 与开发者 `auto_publish` 生效；审核通知（事件总线/告警可选）。
- [x] 推荐位解析逻辑（人工优先+补位+过期/下架跳过）与 `reason`；管理操作审计。
- [x] 验收：
      - 接口：设置人工位后 `/recommended` 顺序/来源正确；时间窗外自动失效；不足 limit 算法补齐；
        权重 PATCH 后榜单变化；可信开发者提交直接 published；标签合并后旧标签搜索命中新标签。

### P4 管理台插件中心 UI

- [x] `pages/plugins.vue` 重构为 kind 页签 + 发现/全部插件/部署任务/待审核；
      `components/plugin/` 新增 DiscoverPane、ReviewPane、DevelopersPane、RecommendPane、TaxonomyPane、
      Reviews 组件；`pages/plugin-detail.vue` 增概览/评分评论/相似推荐/开发者；`router.js` 子视图路由与标题。
- [x] 列表统一 `el-pagination` 每页 20、`el-rate`、`useVisiblePoll`/无 `setInterval`、无 `max-height`。
- [x] 验收：
      - `npm run check:ui`、`check:docs`、`build`、`build:local`、`build:client` 全通过。
      - Playwright UI 套件 `rtunnel/tests/ui/admin/` 新增 `plugin-platform` 用例并登记 `run-ui.sh`：
        发现页推荐位/榜单切换、全部插件筛选分页、评分提交与显示、审核通过/驳回、开发者创建与成员、
        推荐位增删、字典维护；直连本机 relay + agent + client 全绿。
      - 权限 UI：无 `plugin.review` 账号看不到审核页签且深链回退。

### P5 全量发布、真实环境验收与收尾

- [x] 文档同步（§11.5）、`consistency.md` 新增条目、`plugin-dev.md`/AGENTS/uiue/prompt_library/DEPLOY。
- [x] 四维度构建发布：`deploy/build.sh --component all --arch {x86_64,armv7l} --build-type release --link {static,dynamic}`；
      `publish.sh --component all --version <ver> ... --insecure`（含三类插件）。
- [x] 133 relay 自更新；两台设备 OTA；插件重新发布并走审核；本机 client 安装/调用；
      评分/排行/推荐在真实数据下核对；`git push github rtunnel`。
- [x] 验收：见 §13（接口脚本与 Playwright UI 套件全绿；真实 133 用登录会话签发开发者令牌，
      `pending`→审核通过→下载/评分/隐藏/榜单/推荐/字典，以及两台设备与 client 插件加载调用均通过；
      修复真实环境暴露的文档/下载 Content-Type、老库 viewer 内置组 `plugin.read` 迁移缺口与删除最后版本残留空档案）。

## 13. 总验收标准与测试矩阵

| 层 | 内容 | 通过条件 |
|---|---|---|
| 单元 | `plugin_rank` 公式/相似度/推荐补位、DB DAO 唯一约束/聚合、元数据校验器 | `make unittest` 中全部通过 |
| 接口 | 开发者/发布/审核/状态机/评分/榜单/推荐/字典/权限/审计 | 脚本化 curl 断言全过（失败/成功/无权限三路径） |
| UI | `npm run check:ui/check:docs/build/build:local/build:client` | 0 错 |
| UI 端到端 | `rtunnel/tests/ui/admin/plugin-platform*.js`（登记 `run-ui.sh`） | Playwright 全绿 |
| 真实环境 | 133 relay：开发者+令牌发布→审核→安装；两台设备（5a8e2223b9ef/3ebb6bc04e14）OTA 与插件部署；评分/榜单/推荐 | 接口与页面结果一致，计数增长，审计可查 |
| 构建发布 | 四维度产物与 `publish.sh`、relay 自更新、client 安装 | 产物存在、运行版本号正确、仓库 latest 正确 |
| 安全 | 越权发布/自审/跨开发者/未登录评分/路径穿越/畸形 body | 全部被拒且给出可读中文原因 |
| 文档 | AGENTS、plugin-dev、plugin-center、consistency、api-docs、DEPLOY、prompt_library | 与实现一致，`check:docs` 通过 |

## 14. 风险与取舍

- **插件量级小**：榜单/推荐在请求时用 SQL 聚合 + 内存排序（MVP 足够）；规模上来后再加缓存/定时物化，
  接口契约不变。
- **迁移成本**：现有 14 个插件需要补元数据与版本号；用管理员批量脚本生成 + 重新发布，避免手写遗漏。
- **审核流程阻塞发布**：默认 `plugin_review_mode=always`，通过 `auto_publish`/可信开发者放宽；
  平台管理员本身有 `plugin.review` 可一键通过。
- **指标计数准确性**：下载/安装由服务端埋点，重复下载会计数；v1 不做复杂去重，榜单用 log 归一化降低噪声；
  后续可加每日 actor 去重表。
- **评分真实性**：一账号一条 + 已登录管理账号限制 + 管理员隐藏；后续可要求「设备已安装」校验作为
  可信标识（不在本期范围）。
- **文件仓库与 DB 一致性**：commit 事务顺序为「校验→写仓库→写 DB→签名→回滚清理」，
  DB 写失败删除已写目录；删除同理先 DB 后文件（失败留待清理并记日志）。

### 评论采纳与修复回链

具有插件发布权限且有权访问关联 IDE 项目的维护者，可以从文字评论选择「采纳并迭代」。
评论原文留档，只有维护者确认的修改需求才提交编程 Agent；确认页区分问题版本、当前保存源码的版本与目标修复版本。
未记录发布来源的老插件只列出同宿主、同 ID 的可访问项目，由维护者显式确认，不自动猜测；已关联的优先使用原项目。
会话仅在相同项目、提交身份、目标设备和编程 Agent 下自动续接，缺失时记录回退，不影响基于源码的新会话。

反馈任务只到候选包，不自动发布或部署。测试候选包后填写实际回归步骤及结果，在任务中提交该作业绑定的候选包；
发布继续走现有审核，尚未通过审核不标记为已修复。原评论展示发布版本和架构；评论被编辑后视为新反馈。