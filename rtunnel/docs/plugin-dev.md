# 插件开发文档

本文是 rtunnel 插件开放平台面向插件开发者的规范与参考：三类宿主共用插件框架、ABI 3、`plugin.json` v2 元数据、README 文档标准、界面 schema、构建产物约束、发布/审核/生命周期和调用方式。
第一次写插件请先按 `rtunnel/docs/plugin-guide.md`（管理台 插件中心 →「开发指南」）走一遍；内部设计推理与实现细节见
`rtunnel/docs/design/plugin-dev.md`、`plugin-ui.md`、`plugin-platform.md`，界面规范见 `uiue.md`。

管理台内对应位置：插件中心 → 开发 →「开发文档」（`#/plugins?view=develop&sub=dev`）与「开发指南」（`#/plugins?view=develop&sub=guide`）；
API 列表见 [接口文档](#/docs)，筛选分组 `plugin`。

## 1. 框架与边界 {#architecture}

| 项 | 规则 |
|---|---|
| 宿主 | `agent`（设备侧 `rtunnel-agent`）、`relay`（`rtunnel-relay` 本机）、`client`（`rtunnel-client` 本机） |
| 产物 | 每个插件一个 `lib<id>.so`，只依赖 libc，不链接 libhv，不共享宿主 C++ 类型 |
| 统一入口 | 头文件 `rtunnel/plugin/rt_plugin.h`；运行时 `rtunnel/plugin/plugin_host.cpp`；入口样板 `rtunnel/plugin/rt_plugin_json.hpp` |
| 代码位置 | `rtunnel/plugins/<kind>/<id>/{plugin.json,README.md,*.cpp}`（`id` 跨三类全局唯一） |
| 跨边界 | 只传 JSON 字符串；统一应答信封 `{"ok":true,"data":...}` / `{"ok":false,"error":"..."}` |
| 状态保存 | 插件可写目录由宿主提供 `host->data_dir()`（`/opt/data/etc/plugins/<id>`），不要写 `/etc` 或宿主配置目录 |
| 权限 | 插件以 `rtunnel` 运行；需要 root 的能力只能走宿主白名单 `host->root_call` |

插件做「失败时能独立回滚的能力」；会话、隧道、OTA、RTNP 帧等核心链路留在宿主。

## 2. ABI 3 速查 {#abi}

### 2.1 导出符号

| 符号 | 必选 | 说明 |
|---|---|---|
| `const rt_plugin_desc* rt_plugin_entry(void)` | 是 | 返回静态描述符（元数据来自生成头文件） |
| `char* rt_plugin_invoke(const char* op, const char* params_json)` | 是 | 用 `RT_PLUGIN_INVOKE(runFn, errText)` 生成 |
| `void rt_plugin_free(char* s)` | 是 | 释放宿主拿到的应答字符串（插件 `malloc`，插件 free） |
| `int rt_plugin_init(const rt_host_api* host)` | 否 | 初始化；保存宿主指针、对齐 helper 指纹；0 成功 |
| `void rt_plugin_shutdown(void)` | 否 | 卸载前清理，必须停掉自建线程/关闭 fd |
| `int rt_plugin_busy(void)` | 否 | 有长任务在跑时返回非 0，宿主跳过空闲回收 |
| `char* rt_plugin_stream(const char* op, const char* params_json)` | 否 | 流式 op 执行描述（由宿主建立流，插件不自己开 fd） |

**只允许导出 `rt_plugin_*`**；构建统一加 `-fvisibility=hidden`，否则插件的 C++ 符号（如内部 `rtsysop::run`）会覆盖宿主桥接符号，表现为无限递归。

### 2.2 `rt_plugin_desc`

字段顺序与定义见 `rtunnel/plugin/rt_plugin.h`：

- `abi`：必须等于 `RT_PLUGIN_ABI`（3）。
- `id/name/version/description/arch/kind/host_min/default_enabled`：全部引用 CMake 配置期生成的 `plugin_meta_generated.h` 的 `rt_plugin_meta_<id_下划线替换>` 命名空间；`plugin.json` 是唯一来源。
- `ui_json`：界面 schema JSON，可为空。
- `ops_json`：op 声明 JSON 数组，未声明的 op 会被宿主直接拒绝；格式：
  `[{"name":"list","title":"列表","write":false,"timeout_ms":9000}]`。
- `doc_md`：通常写 `nullptr`，优先使用包内 `README.md`。
- `build_time`：固定写 `""`（不要用 `__DATE__`/`__TIME__`，保证同一份源码重复构建产物一致）。

### 2.3 宿主 API（`rt_host_api`）

| 成员 | 说明 |
|---|---|
| `size` | 结构体大小；新版本追加字段，插件按 size 判断字段是否存在 |
| `root_call(op, params_json, timeout_ms)` | 调用 `rtunnel-agent-root` 白名单 op，返回 JSON 文本且只在本次调用有效；失败返回 `{"ok":false,"error":...}` |
| `log(level, msg)` | 日志：0=debug 1=info 2=warn 3=error |
| `data_dir()` | 插件可写目录（init 时已创建） |
| `agent_version()` | 宿主版本（兼容旧字段） |
| `helper_id()` | 当前宿主构建对应的 root helper 指纹 |
| `host_kind()` / `host_version()` | ABI 3：`agent`/`relay`/`client` 与宿主版本 |

宿主 API 指针在 init 时传入，必须保存到静态/全局对象，不能指向栈上临时对象；`shutdown` 之后不得继续使用。

### 2.4 线程、按需加载与卸载

- `invoke` 会被宿主多个线程并发调用（采集、卡片订阅、动作），插件自己保证线程安全；共享状态加锁。
- 宿主启动时**不 dlopen 任何插件**：首次调用/打开页面才加载；空闲约 5 分钟（无在途调用、无引脚租约、租约到期）自动 `shutdown` + `dlclose` 回收内存。
- 内存状态跨卸载会丢失：需要保留的采样/进度写 `data_dir`；运行时长任务必须导出 `rt_plugin_busy` 返回非 0，防止被回收打断。
- `rt_plugin_shutdown` 必须停止线程、关闭 fd，不能留下后台代码在卸载后继续运行。
- 单次应答上限 30KB；列表类 op 要支持分页/过滤/汇总，返回体太大时会被截断并报错。
- `RT_PLUGIN_INVOKE` 已处理：参数不是 JSON 对象按空对象、返回非对象用兜底错误、异常转 `{"ok":false,"error":...}`；不要再手写 `dupStr/dupJson` 分配。

### 2.5 特权操作

只读/普通操作直接在插件进程执行；需要 root 的动作（systemd 服务、进程信号、网络配置、重启、strace 等）必须在
`rtunnel/agent/sysop_service.cpp` 的根辅助白名单里定义 op（参数校验 + 固定 argv + 超时），插件内只调：

```cpp
json r = json::parse(host->root_call("svc_logs", params.dump(), 9000), nullptr, false);
```

helper 不可用时返回「root 辅助服务未运行」，不要回退本地执行或依赖设备上的 `sudo`。
新增/调整特权 op 后 helper 指纹变化：需要同时重新部署 agent 与受影响插件；插件在 `rt_plugin_init` 中把
`host->helper_id()` 对齐到宿主，避免升级后旧插件报「root 辅助程序不兼容」。

## 3. 元数据：`plugin.json` v2 {#metadata}

源码里 `plugin.json` 同时驱动 CMake 生成 `plugin_meta_generated.h`、lint 校验与仓库入库；已发布版本不可覆盖。
推荐模板：

```json
{
  "schema": 2,
  "id": "demo-hello",
  "kind": "agent",
  "name": "示例问候",
  "version": "1.0.0",
  "arch": "all",
  "description": "一句话说明（列表与详情显示）",
  "publisher": "acme",
  "type": "tool",
  "category": "other",
  "tags": ["示例", "demo"],
  "keywords": ["hello", "demo"],
  "license": "MIT",
  "homepage": "https://example.com/demo-hello",
  "repository": "https://example.com/repo/demo-hello",
  "host_min": "1.6.0",
  "default_enabled": true,
  "changelog": "首个版本：说明新增/修复内容"
}
```

| 字段 | 必填 | 规则（lint / 服务端会校验） |
|---|---|---|
| `schema` | 是 | 平台元数据版本，必须为 `2` |
| `id` | 是 | 2–40 位，小写字母开头，仅 `a-z0-9_-`；必须等于目录名、`lib<id>.so`；跨 kind 全局唯一 |
| `kind` | 是 | `agent` / `relay` / `client`，必须与目录一致 |
| `name` | 是 | 1–100 字显示名，无控制字符 |
| `version` | 是 | SemVer（`MAJOR.MINOR.PATCH[-pre][+build]`）；新版本必须大于同插件已发布最大版本 |
| `arch` | 是 | `all` 或 `x86_64` / `armv7l` / `aarch64` 等；需与 `.so` ELF 架构和发布 `--arch` 一致 |
| `description` | 是 | 1–500 字，无控制字符 |
| `publisher` | 是 | 开发者 `devkey`：2–24 位小写字母开头，仅小写字母/数字/`-`；发布账号必须是该开发者成员（或管理员） |
| `type` | 是 | 一级类型，必须为平台启用字典项 |
| `category` | 是 | 二级功能分类，必须属于该 `type` 且启用 |
| `tags` | 推荐 | 0–8 个字符串；单项去空白转小写后 2–20 字符（字母/数字/中文/`-`/`.`），服务端会归一化去重 |
| `keywords` | 可选 | 0–16 个，搜索用，规则同 tags（只是不展示为标签） |
| `license` | 是 | 1–40 字符，SPDX 标识（如 `MIT`/`BSD-3-Clause`）或 `Proprietary` |
| `homepage` / `repository` | 否 | 仅 `http://` 或 `https://`，≤300 字符 |
| `host_min` | 否 | 最低宿主版本，缺省 `1.5.0`；用到新宿主 API/ABI 时必须抬高 |
| `default_enabled` | 否 | 随包首次安装时是否默认加载，缺省 `false` |
| `changelog` | 是 | 1–2000 字；新版本必填，且不得与上一已发布版本的 changelog 完全相同 |

补充规则：

- **插件版本独立于 rtunnel 版本**；只改实现也必须递增 `plugin.json.version`，否则仓库与设备仍显示旧版本。
- **同版本多架构**：`kind/id/version` 相同但 `arch` 不同可以分别发布；同版本同架构已发布不可覆盖；被驳回/待审核版本可同版本重传覆盖。
- **删除最后版本** 会清理插件档案、统计、评论、推荐位；下架（`unlisted`）不影响已安装设备。

### 3.1 字典（type / category / tags）

- `GET /api/v1/plugin-taxonomy` 返回启用的 `types`、`categories`、`tags` 与别名；管理台在「插件中心 → 平台运营 → 插件类型 / 功能分类 / 标签与别名」维护。
- 默认类型：`ops`（运维管理）、`observability`（观测采集）、`network`（网络诊断）、`security`（安全合规）、`integration`（集成通道）、`automation`（自动化）、`tool`（通用工具）。
- 默认分类与父类型见 `plugin-taxonomy` 响应；新增分类需 `plugin.moderate`，禁用分类不可用于新发布，但已发布插件不受影响。
- 标签有同义词/别名表；`POST /api/v1/plugin-taxonomy/tags/merge` 合并后旧标签变别名，搜索旧标签仍命中新标签。

### 3.2 README.md 文档标准

- 文件位于插件目录/发布包内，Markdown，**≤256KB**；发布时作为插件说明入库，设备/详情/审核页渲染。
- 必须有一级标题（`# <name>`）和至少两个二级分节（`## ...`）；声明了 ops（`ops_json` 非空）时，至少一个二级标题包含「操作」或 `op`。
- 推荐章节结构：`## 功能`、`## 操作`（op 表）、`## 权限与影响`（是否写操作/root_call/网络/持久化）、`## 界面`（卡片分组）、`## 变更日志`。
- 文档只写纯 Markdown；管理台渲染器转义 HTML、过滤 `javascript:`，不执行脚本。

## 4. 操作（ops）与应答 {#ops}

- 所有可调用 op 必须在 `ops_json` 声明；未声明的 op 会被宿主拒绝。
- `write:true` 的 op 不能走只读调用路径：设备侧需 `plugin_call_write` 与 `device.plugin.write`，经 relay 记录审计；只读 op 用 `plugin_call`。
- `timeout_ms` 是宿主等待上限；超时返回 `{"ok":false,"error":"timeout"}`。阻塞动作不要 sleep 占线程，长任务要能取消（界面 schema 写 `cancel_op` 并实现取消）。
- 返回：
  - 成功：`{"ok":true,"data":{...}}`（`data` 可为对象/数组，遵循上限 30KB）
  - 失败：`{"ok":false,"error":"给现场看的中文原因"}`
- 设备侧公开调用入口：
  `POST /api/v1/agents/:devid/plugin`，body `{"op":"plugin_call","params":{"id":"<id>","op":"<name>","params":{...}}}`（写操作用 `plugin_call_write`）；`plugin_load` / `plugin_list` / `plugin_schema` / `plugin_install` 等同接口。
- Relay 插件：`POST /api/v1/relay-plugins/:id/call {"op":"...","params":{...}}`。
- Client 插件：本地控制台或 `rtunnel-client client-plugin call --id <id> --op <op> [--params JSON]`。

## 5. 界面 schema {#ui}

`ui_json` 是宿主按 JSON 声明渲染的界面描述，当前 `RT_UI_SCHEMA_VERSION = 6`；顶层写 `"schema_version": 6`。宿主只接受 Element Plus 组件能表达的能力，插件不能注入 HTML/样式/脚本。

```json
{
  "schema_version": 6,
  "order": 200,
  "category": "工具",
  "title": "示例问候",
  "nav": [
    {
      "id": "hello",
      "label": "问候",
      "cards": [
        {
          "id": "hello-card",
          "type": "kv",
          "title": "问候",
          "sub": "调用 hello op；数据来自宿主",
          "load": "hello",
          "columns": 2,
          "items": [
            {"label": "消息", "key": "message", "format": "mono"},
            {"label": "宿主", "key": "host", "format": "mono"}
          ]
        }
      ]
    }
  ]
}
```

- 顶层 `nav[]` 是一个功能分组（按任务/外设类别划分，别为单张卡单独开分组）；`card` 必须写 `type`、`title`、`sub`，表格写 `empty`。
- 支持的卡片类型：
  `table`（列表/筛选/排序/行内动作/分页/`row_edit`）、`form`（含 `display:"drawer"` 抽屉表单）、`kv`（`el-descriptions` 键值）、`text`、`actions`、`tree`、`fs`（文件管理复用）、`stream`、`chart`（采样曲线）、`console`（工具台/日志输出）、`tabs`（`tabs:[{id,label,cards}]` 页签分组，卡片递归渲染）、`html`（预留）。
- 表单字段类型：`text`/`textarea`/`password`/`number`/`select`/`multi_select`/`switch`/`radio`；校验与提交用宿主渲染的 `el-form`。
- 数据加载：卡片 `load`（op 名）、`refresh_ms`、`server_page`（大列表由插件分页）；卡片数据通过插件 WS 通道按订阅合并推送，**不要为单个插件写页面或自建轮询**。
- 刷新与交互规则：页面内禁止小区域二次滚动；表格每页 10 行（`el-pagination`）；危险动作 `danger:true` 必须带具名 `confirm`（支持 `$row.field` / `$form.field`）；依赖选择用 `filter` / `$sel.field`。
- 完整协议与原语见 `rtunnel/docs/design/plugin-ui.md`、逐插件示例见 `plugin-ia.md`；新加 `meta_scope` 需同步 `relay/admin/backend/device/plugin_meta.cpp` 的 `kScopes`。

## 6. 构建、产物与签名标准 {#build}

统一入口（不要在脚本外另写编译/打包流程）：

```bash
# 构建 + strip + 校验产物 -> build/deploy/plugins-<kind>-<arch>/
./rtunnel/deploy/build.sh --component plugin --kind <agent|relay|client> --arch <x86_64|armv7l>

# 仅重新收集/校验已有构建（复用 build 目录）
./rtunnel/deploy/build_plugins.sh --arch <x86_64|armv7l>
```

产物目录：

```text
build/deploy/plugins-<kind>-<arch>/
├── manifest.json                         # 版本/架构/大小/sha256 清单
└── plugins/<kind>/<id>/
    ├── lib<id>.so                        # strip --strip-all 后
    ├── plugin.json
    └── README.md
```

产物约束（构建脚本与服务端都会拦截）：

- **优化**：非 Debug 固定 `-Os -ffunction-sections -fdata-sections` + `--gc-sections`；Debug 保留符号供调试/测试。
- **strip**：发布产物必须已 `strip --strip-all`；构建树保留符号；`publish` 发现 `.symtab` 会拒绝（`--allow-unstripped` 仅排障）。
- **符号**：只导出 `rt_plugin_*`（必须含 `rt_plugin_entry/invoke/free`）；多导出或依赖 `libhv.so` 直接拒绝。
- **架构**：ELF 架构必须与 `--arch` 一致；x86_64 用 `build_static` 目录，armv7l 用 `build_mp135` 工具链。
- **体积**：单包 `.so` 上传上限 32MB；体积参考（strip 后）armv7l 约 80–170KB，x86_64 约 240–840KB。
- **签名**：relay 入库时对生成的 `tar.gz` 原始字节做 Ed25519 签名，写入 `plugins/<kind>/<id>/<version>/<arch>/plugin.sig`；设备端若配置了信任公钥会验签，缺签名/验签失败直接拒绝安装。

本地验证辅助：

```bash
# 生命周期/ABI/schema 单测（样本插件使用 sysop-host，其它 id 不要喂给它）
./build/bin/rtunnel-plugin-test build/plugins/sysop-host/libsysop-host.so

# 前端/schema 改动后
cd rtunnel/relay/admin/web && npm run check:ui
bash rtunnel/tests/ui/run-ui.sh admin/plugin-svc   # 按需选择用例
```

## 7. 仓库布局、发布与签名 {#publish}

### 7.1 管理面插件仓库

```text
<file_dir>/plugins/<kind>/<id>/<version>/<arch>/
├── lib<id>.so
├── README.md
├── plugin.json
├── <id>-<version>-<arch>.tar.gz   # relay 入库时生成
└── plugin.sig                      # Ed25519 签名
```

- 上传先落到 `plugins/_incoming/<kind>/<random>/`（分片协议：`POST /api/v1/plugins/upload/:name` + `upload-status`，`dir` 只允许这个前缀）。
- 入库走 `POST /api/v1/plugins/commit`：校验 v2 元数据、字典、README、版本/归属、ELF 与大小、签名，写版本记录与档案统计并写审计 `plugin.commit`。
- 删除用 `DELETE /api/v1/plugins/:kind/:id?version=&arch=`（`plugin.write`）；删除最后版本会清理档案/统计/评论/推荐位。

### 7.2 CLI `rtunnel-client plugin`

```text
rtunnel-client plugin list [--kind K] [--json]
rtunnel-client plugin get --id ID [--kind K] [--json]
rtunnel-client plugin doc --id ID [--kind K] [--version V --arch A] [--out F]
rtunnel-client plugin download --id ID [--kind K] [--version V --arch A] [--out F]
rtunnel-client plugin lint --build-dir DIR | --dir rtunnel/plugins/<kind>/<id> [--kind K] [--arch A] [--developer devkey]
rtunnel-client plugin publish --build-dir DIR [--kind K] [--arch A] [--ids a,b] [--version V] [--developer devkey] [--deploy devids] [--dry] [--force]
rtunnel-client plugin deploy --id ID [--version V] [--arch A] --devices dev1,dev2 [--action install]
rtunnel-client plugin jobs [--batch B] [--json]
rtunnel-client plugin cancel --job ID
rtunnel-client plugin delete --id ID --version V --arch A [--kind K]
```

通用选项：`--rt URL`（或环境变量 `RT`）、`--atk T` / `--atk-file F`（或 `ATK`）、`--tls-ca`、`--insecure`（仅调试）、`--chunk`（默认 8MiB）、`--timeout`。
`lint` 与 `publish --dry` 本地运行不需要令牌；带 `--rt` / `--atk-file` 时拉取线上启用字典；缺省使用内置种子字典。
`publish` 返回 `state=pending|published`；`--force` 允许覆盖同版本已有文件（仅排障用），`--allow-unstripped` 仅排障。
`publish` 要求令牌带 `plugin.read`（可额外发布到 `plugin.publish`/`plugin.write`）；`deploy`/残余管理动作需要 `plugin.write` 或管理员。

`rtunnel/deploy/publish.sh --component plugin --kind <kind> --arch <arch>` 与 `publish_plugins.sh` 只是上述命令的参数薄壳，按 `plugin.json.version` 发布，不手工拼仓库目录。

## 8. 发布状态机与权限 {#lifecycle}

```text
上传 + commit ──▶ pending ──approve──▶ published ──unlist──▶ unlisted
                   │                      │  ▲                  │
                   └──reject──▶ rejected  │  └──────publish─────┘
                                   │       └──deprecate──▶ deprecated
                                   └──同版本重传 / 新版本──▶ pending
```

| 状态 | 说明 | 市场/下载 |
|---|---|---|
| `pending` | 待审核，仅提交者/所属开发者与审核员可见 | 否 |
| `published` | 已发布 | 是 |
| `rejected` | 被驳回，带 `reject_reason` | 否 |
| `unlisted` | 下架（不影响已安装设备） | 否 |
| `deprecated` | 废弃（仍可见但降权，不再推荐新装） | 视接口标注 |

直发条件：`plugin.write` 或 `plugin.review` 权限；或开发者开启 `auto_publish` 且平台 `review_mode=trusted`。其余开发者成员提交为 `pending`。
不能审核自己名下开发者的提交（非 `plugin.write` 时）；驳回原因必填 1–500 字。审核/上架/隐藏评论写审计。

权限矩阵（节选）：

| 能力 | 资源键 |
|---|---|
| 浏览仓库/详情/文档/下载/排行/推荐/评论读 | `plugin.read` |
| 提交发布自己所属开发者的插件 | `plugin.publish`（或 `plugin.write`） |
| 审核队列/通过/驳回/上下架/隐藏评论 | `plugin.review` |
| 开发者主体/成员/发布令牌管理 | `plugin.developer`（owner 或管理员） |
| 字典/标签/推荐位/榜单权重 | `plugin.moderate` |
| 删除插件版本、设备部署任务 | `plugin.write` |
| 设备插件读取/写入/升级 | `device.plugin.read` / `device.plugin.write` |
| 评分/评论 | 登录管理台账号且 `plugin.read`（API Token/接入账号不允许） |

开发者发布令牌：用途 `plugin_publish`，只能通过**真实管理台登录会话**在开发者详情生成，明文 `atk-` 只返回一次；最多继承 `plugin.read`+`plugin.publish`，不能管理令牌、审核、评分。

## 9. 平台接口速查 {#api}

| 接口 | 用途 |
|---|---|
| `GET /api/v1/plugins` | 仓库/市场列表；支持 `kind/q/type/category/tag/publisher/state/sort/page/page_size`，发布者仅见所属开发者 |
| `GET /api/v1/plugins/:kind/:id` | 插件详情（档案/版本/统计/徽标/推荐/相似/评分摘要） |
| `GET /api/v1/plugins/:kind/:id/doc` / `download` | README（`text/markdown`）/ .so 或 `?pkg=1` tar.gz（`application/gzip`） |
| `POST /api/v1/plugins/upload/:name` / `upload-status/:name` / `commit` | 分片上传、状态查询、入库校验（`plugin.publish` 或 `plugin.write`） |
| `POST /api/v1/plugins/deploy` / `GET /api/v1/plugins/jobs` / `POST .../jobs/:id/cancel` | Agent 插件批量部署与任务（`plugin.write`） |
| `GET /api/v1/plugins/review/queue` / `POST /api/v1/plugins/review/:kind/:id/:version/{approve,reject}` | 审核队列与审批（`plugin.review`） |
| `POST /api/v1/plugins/:kind/:id/state` | 改状态 `published/unlisted/deprecated`（`plugin.review`） |
| `GET/POST/DELETE /api/v1/plugins/:kind/:id/reviews`、`PATCH .../reviews/:rid` | 评分/评论（登录账号）；管理员隐藏 |
| `GET /api/v1/plugins/rankings` / `recommended` / `/plugins/:kind/:id/similar` | 榜单/推荐位/相似（`plugin.read`） |
| `GET/PATCH /api/v1/plugins/rank-config`、`/api/v1/plugins/recommendations*` | 权重/审核模式/推荐位管理（`plugin.moderate`） |
| `GET /api/v1/plugin-taxonomy` / `POST / PATCH /api/v1/plugin-taxonomy/{types,categories}` | 类型/分类/标签字典 |
| `GET/POST /api/v1/plugin-developers`、成员接口、`POST .../:id/tokens` | 开发者/成员/发布令牌 |
| `POST /api/v1/agents/:devid/plugin` | 设备侧插件列表/加载/调用/安装等（`device.plugin.*`） |
| `GET/POST /api/v1/relay-plugins*` | relay 本机插件状态、schema/doc/call/install/action |
| `rtunnel-client client-plugin*` | client 本机插件管理（install/list/load/call/doc/rollback 等） |
| `GET /api/v1/plugin-ide/hosts`、`POST /api/v1/plugin-ide/analyze` | 宿主框架目录与表单规格分析预览（`plugin.read`） |
| `POST /api/v1/plugin-ide/ai` | AI 生成/完善插件规格（`plugin.read`+`ai.chat`+本账号已配置模型，审计 `plugin.ide.ai`） |
| `GET/POST /api/v1/plugin-ide/projects`、`GET/PATCH/DELETE .../projects/:id`、`GET .../download` | IDE 项目草稿 CRUD 与 tar.gz 下载（写操作需 `plugin.publish`/`plugin.write`；owner 或管理员可见） |
| `GET .../projects/:id/events`、`GET .../events/:eid`、`POST .../events` | 开发历史列表/详情/追加（读 `plugin.read`，追加 `plugin.publish`/`plugin.write`；owner 或管理员；写审计 `plugin.ide.events`） |

所有接口的完整参数、响应与 curl 示例在管理台「接口文档」（`#/docs`，筛选分组 `plugin`）；新接口必须同步
`rtunnel/relay/admin/web/src/shared/api-docs.js`，否则 `npm run check:docs` 失败。

## 10. 常见错误与排障要点 {#faq}

- **`API Token 不能创建发布令牌`**：发布令牌只能由真实登录会话在管理台创建；API Token 不能签发令牌。
- **`plugin.json 缺少 schema` / `publisher 不是合法 devkey`**：按 `3 补齐 v2 字段；devkey 小写字母开头 2–24 位，仅小写/数字/`-`。
- **`未知的功能分类` / `不属于类型 type`**：用 `GET /api/v1/plugin-taxonomy` 或「分类与标签」页确认启用项与父子关系。
- **`README.md 缺少操作说明章节`**：有 ops 时加 `## 操作` 或含 `op` 的二级标题；README 至少一个 `#` 标题和两个 `##` 分节。
- **`未 strip` / 多导出符号 / 依赖 libhv.so`**：只用 `deploy/build.sh --component plugin` 或 `build_plugins.sh` 的产物；不要上传构建树里的原始 .so。
- **`skip … sha256 已一致`**：同版本同二进制不会重复入库；递增 `plugin.json.version` 并更新 `changelog` 后重新发布。
- **`版本已发布且不可覆盖`**：已发布版本不可覆盖；递增 SemVer，且新版本 changelog 不得与上一已发布版本完全相同。
- **`不能以该开发者身份发布（非旗下成员）`**：发布账号不是 `publisher` 的成员；把账号加为成员/owner，或管理员用 `plugin.write` 发布。
- **调用报 `插件未加载`**：设备先 `plugin_load` 或打开插件页；client 先 `client-plugin load`；确认插件已 `published` 且安装成功。
- **`root 辅助程序不兼容` / `不支持的操作`**：插件与宿主 helper 指纹不一致，或 op 不在白名单；重新部署受影响插件/agent，并确保新特权 op 已登记在白名单。
- **`schema_version` 过高被拒加载**：宿主只支持到 `RT_UI_SCHEMA_VERSION`（当前 6），降低 schema 版本或升级宿主。
- **文档/包下载**：文档/包下载的 `Content-Type` 由接口设置（`text/markdown` / `application/gzip` / `application/octet-stream`）；保存文件时按 `Content-Disposition` 文件名处理。
- **改了前端 UI/schema**：按 `npm run check:ui`（管理台/本地页/client 共用检查）并跑相关 Playwright 用例；插件界面只用 schema 原语。

## 11. 插件 IDE 与项目包 {#ide}

管理台「插件中心 → 开发 → 插件 IDE」默认通过「智能编程会话」持续开发。首次发送创建项目，后续轮次在同一项目中保存；输入框可粘贴多张截图，相同内容保留首次出现。会话可以放大到管理台主内容区（桌面和手机都铺满主内容区、输入区在底部、无内层滚动）。人工填表、规范校验和项目包下载保留在「规范与模板检查」抽屉（顶部「更多工具」菜单打开）。项目与任务入口在顶部工具栏：「我的项目」「开发任务」「更多工具」（新建会话、规范与模板检查、三类宿主框架、提示词库）；「开发历史」在会话卡片头部。

### IDE 自动发布与真实部署验证

普通新建开发默认执行完整流水线：generate → skeleton → develop → verify → compile → package → publish → deploy。publish 会把制品提交到当前 Relay 的插件中心；发布版本会在编译前自动递增 patch，保证 .so 描述符、plugin.json 与仓库版本一致。当前账号只有一个开发者成员身份时自动使用其 devkey；多个身份必须显式指定 publisher。待审核版本不会进入安装验证。

- 生成方案缺少关键数据范围、宿主能力或验收条件时，任务进入「待补充需求」，问题原样保留在项目会话；不生成骨架、不开发、不编译、不发布或部署。回复后使用原项目、原编程 Agent 和原交付范围继续；原设备会话失效时明确标记为新会话回退。
- kind=relay：发布后安装到当前 Relay，按需启用，并调用首个无必填参数的只读 op 做真实验证；启用或调用失败会让任务失败并显示原因。
- kind=agent：默认按编程设备上报的架构编译并下发，等待每台设备安装，再执行 plugin_enable 与只读 plugin_call；校验激活版本与发布版本相同。设备离线、超时、架构不匹配或部分失败均不会标为验证通过。
- kind=client：Relay 没有客户端远程安装队列，只标记「已发布，需在目标客户端控制台/CLI 本机安装验证」，不会冒充已安装。
- 审核通过后可用 `POST /api/v1/plugin-ide/projects/:id/deploy` 为已发布版本重新排队验证；接口返回作业 ID，通过流水线作业查询实际结果。
- 续开发与反馈迭代仍只生成候选包，不自动发布或部署；反馈候选包必须独立回归并人工确认后再发布。
- 如果已恢复的旧项目输入明显的新插件/新宿主需求，IDE 会先提示新建会话，原项目与历史保留，避免误把新需求当成旧插件续开发。

带图会话先由已配置的 HTTP 视觉模型分析，然后把结构化观察结果交给设备编程 Agent；视觉分析失败会停止本轮开发。项目历史不依赖设备是否还能续接原会话。采纳评论后，文字、截图和红框保留在同一项目的会话中；候选包仍须独立回归、审核、发布和部署。

**生成逻辑只在后端 `relay/admin/backend/plugins/plugin_ide.{hpp,cpp}` 一份**：`hostCatalog()` 提供宿主目录，`normalizeSpec()` 和 `buildAnalysis()` 校验并分析，`generateFiles()` 和 `packageProject()` 生成文件并打包。草稿存规范与源码，不存生成文件树；前端不另维护模板。

**接口与权限**

| 接口 | 权限 | 说明 |
|---|---|---|
| `GET /api/v1/plugin-ide/hosts` | `plugin.read` | 三类宿主能力/目录/默认值、卡片类型目录、数量上限 |
| `POST /api/v1/plugin-ide/analyze` | `plugin.read` | 校验并返回规范化 spec、分析与 12 个文件预览（不落库） |
| `POST /api/v1/plugin-ide/ai` | `plugin.read` + `ai.chat` | AI 生成/完善规范化 spec 与 analysis（需当前账号已配置模型；审计 `plugin.ide.ai`） |
| `GET /api/v1/plugin-ide/projects?page=&page_size=&q=&kind=` | `plugin.read` | 列表分页 10；普通账号仅自己，管理员/`plugin.write` 可见全部 |
| `POST /api/v1/plugin-ide/projects` | `plugin.publish` 或 `plugin.write` | 创建草稿（审计 `plugin.ide.create`） |
| `GET /api/v1/plugin-ide/projects/:id` | `plugin.read` | 详情含 spec/analysis/files，owner 或管理员 |
| `PATCH /api/v1/plugin-ide/projects/:id` | `plugin.publish` 或 `plugin.write` | 更新草稿（审计 `plugin.ide.update`） |
| `DELETE /api/v1/plugin-ide/projects/:id` | `plugin.publish` 或 `plugin.write` | 删除草稿（审计 `plugin.ide.delete`） |
| `GET /api/v1/plugin-ide/projects/:id/download` | `plugin.read` | `application/gzip` 附件 + `X-Package-SHA256`（审计 `plugin.ide.download`） |
| `GET /api/v1/plugin-ide/projects/:id/events?page=&page_size=&order=` | `plugin.read` | 开发历史分页（默认 10/页、上限 100，默认 `seq desc`，`order=asc` 正序）；返回 `items`、`total`、`snapshot_count`、`first_ms`、`last_ms`；item 含 detail/diff/`has_snapshot` 不含完整 snapshot |
| `GET /api/v1/plugin-ide/projects/:id/events/:eid` | `plugin.read` | 单条详情 + 快照；事件自身无快照时回退最近一条前置非空快照并返回 `snapshot_seq`（无则 `snapshot=null`） |
| `POST /api/v1/plugin-ide/projects/:id/events` | `plugin.publish` 或 `plugin.write` | 追加历史事件；body 可为单条或 `{items:[...]}`（1-20 条，整批先校验字段、再按序逐条写入，一条审计 `plugin.ide.events`）；`ui.edit` 快照哈希与上一快照相同则 `dedup:true` 不入库；返回 `{events, count, dedup}` |

**卡片模型、多页签与实现源码**

- 卡片类型：`kv/form/table/text/actions` 加上运行时已支持的 `fs`（文件管理，复用宿主
  `FileManagerCard` + `fs` WS，不绑定 op；`path_from_sel` 可为字段名或 `{field}`，配合表格
  `select/select_key` 切换根目录）与 `console`（控制台/日志输出，绑定 `load` 或 `submit`，
  支持 `fields`、`presets`、`result_path`、`result_title`、`empty` 等）。卡片通用字段支持
  `span`、`refresh_ms`、`region`、`no_refresh`、`load_params`、`params`；kv 支持
  `label_width`；form 支持 `display(drawer|inline)`、`trigger`、`confirm`、
  `disabled_without_sel`、`default_from_sel`；actions 动作支持 `success`。
- 表格：支持 `data_path`、`empty`、`select(single|multi)`、`select_key`、`auto_select`、
  `hide_empty_columns`、`filter`、`search`、`facets`、行内 `actions`；列支持
  `width/min_width/warn_at/danger_at/align/sortable/phone_hide/phone_width/filler` 及
  `format`。所有字段按运行时 `PluginCards.vue` 的 schema 校验/裁剪，非法值直接 400。
- 多页签：`ui.nav` 为 `[{id,label,cards}]` 数组（最多 8 个页签、卡片总数 ≤20）；缺省时
  旧 `ui.cards` 规范化为单个页签（`ui.nav_id`/`ui.nav_label`，默认 `main`/`功能`）。
  规范化后的 `ui.nav` 写入 `spec/plugin-model.json`，`ui.cards` 仍汇总全部卡片。
- 实现源码 `spec.source`（可选字符串，≤256KB）：必须含 `rt_plugin_entry` 与
  `RT_PLUGIN_INVOKE`/`rt_plugin_invoke` 导出；非空时 `generateFiles()` 用这份源码直接覆盖
  项目包里的 `plugins/<kind>/<id>/<id>.cpp`，留空才生成 ABI 3 的 TODO 骨架。前端步骤 5
  「实现源码（可选）」可粘贴完整实现，或点「载入当前骨架」先取当前规格生成的骨架再改；
  AI `refine` 时模型若未返回 `source`，后端保留当前草稿的 `source`。

**开发历史与回放**

- 记录：每个项目的事件按 `seq` 递增写入 `plugin_ide_events`（`kind/source/title/step/detail_json/snapshot_json/snapshot_hash/diff_json`）。后端自动记录 `project.create`（带首快照）、`project.update`（带新快照、`step` 取请求体 0-4）、`project.download`（detail 含 `filename/sha256/size`，step=4）；界面记录 `ui.edit`（表单深度 watcher 1.2s 防抖，带当前 spec 快照与步骤）、`project.analyze`、`ai.generate`/`ai.refine`、`ui.load_skeleton`；外部可经 `POST .../events` 追加。
- diff 与标题：写入时有前置快照则用 `pluginide::diffJson` 生成字段级差异（对象按 key 对齐，含共享 `id/name/key/label` 的全对象数组按身份键对齐，路径如 `ops[history_op]`、`ui.nav[files]`），长值截断到 300 字符、单事件最多 200 条；标题缺省时按单项结构变更自动生成（如「新增操作 history_op」「新增卡片 files」），否则归并为「编辑表单：…（N 处）」。删除项目级联删除事件。
- 界面：会话卡片头部「开发历史」按钮（显示 `history_count`）与「我的项目」行「项目更多操作 → 开发历史」打开抽屉；抽屉含摘要 `el-descriptions`、回放控制条（从头回放/上一步/播放暂停/下一步/速度 0.5x-4x/退出）、`el-segmented` 排序、`el-table` 10 行分页，行选中显示详情（字段差异前后值、detail、可折叠快照 JSON、载入此步到表单/从这一步回放）。回放时 IDE 顶部显示 `el-alert` 横幅并锁只读（`pointer-events:none`），按事件快照回填表单、切到该步；Escape 关闭抽屉只暂停自动播放、不退出回放；退出回放保留当前快照并恢复编辑。手机端抽屉 100%，表格仅保留步序+操作列，无横向溢出。
- 权限：历史读取需 `plugin.read` 且 owner/`plugin.write`/超管；追加需 `plugin.publish` 或 `plugin.write` 且 owner/管理；越权 403、不存在 404、非法输入（kind/source/step/title/detail/spec 超限或类型错误）400。

**AI 辅助（`POST /api/v1/plugin-ide/ai`）**

复用 `ai/ai_internal.hpp` 的按账号模型配置与 `aiModelJson`（OpenAI 兼容），不另建模型客户端；
`mode=generate|refine`，上下文带启用字典（type/category）、精简宿主目录与限制，`refine` 额外带
`current_spec`。模型输出只接受包含 `spec` 的 JSON，并强制过 `pluginide::normalizeSpec` 校验：
缺失/不合法会带着具体校验原因重试一次（输出截断时提高预算并要求精简完整输出），仍失败返回 422；
上游错误 502；未配置模型 503；成功返回规范化 `spec/analysis/summary/notes/mode`。前端只回填
表单并刷新预览，不自动保存草稿，写操作审计 `plugin.ide.ai`。

**项目包结构**（根目录 `<id>/`，文件名 `<id>-plugin-ide-<version>.tar.gz`）

| 文件 | 用途 |
|---|---|
| `AGENTS.md` | 给本地编码 Agent 的交接契约：阅读顺序、约束、构建/验证命令与完成定义 |
| `README.md` | 项目总览与快速开始 |
| `docs/01-requirements.md` | 需求分析（背景/目标/角色/场景/输入输出/非目标/约束/验收/自动提示） |
| `docs/02-functional-model.md` | 功能模型（ops 参数/返回、UI 卡片表、能力声明） |
| `docs/03-design.md` | 设计方案（宿主边界、调用链路、权限/审计、数据与生命周期） |
| `docs/04-verification.md` | 实现与验证规划（本机/接口/UI/真机步骤与场景验收） |
| `spec/plugin-model.json` | 规范化 spec + analysis 的机器可读模型 |
| `plugins/<kind>/<id>/plugin.json` | v2 元数据（来自表单，字段与发布校验一致） |
| `plugins/<kind>/<id>/README.md` | 插件说明（满足 README 分节规范） |
| `plugins/<kind>/<id>/<id>.cpp` | 填写了 `spec.source` 时直接使用该实现；否则生成 ABI 3 源码骨架（导出 `rt_plugin_*`、`RT_PLUGIN_INVOKE`、每个 op 的 `handle_<op>` 与按能力生成的辅助函数） |
| `scripts/apply-to-libhv.sh` | 复制到 `rtunnel/plugins/<kind>/<id>/` 并幂等注册 `rtunnel_add_plugin(<kind> <id>)` |
| `scripts/verify.sh` | 调用 `deploy/build.sh --component plugin --kind <kind> --arch <arch>` 并跑 `rtunnel-client plugin lint` |

**校验与分析要点**

- 元数据复用 `pluginplatform::prepareMeta`（类型/分类必须来自启用字典、SemVer、devkey、
  tags≤8、keywords≤16、changelog 必填）；id 复用 `pluginrepo::validId`；ops≤20、每 op
  参数/返回≤20、卡片≤20、table `page_size` 固定 10；卡片绑定 op 必须已声明；`ui.nav`≤8 页签
  且页签 id 唯一；`console` 至少绑定 `load` 或 `submit`；`source` 需含两个导出符号。
- 警告（不阻止生成）：写 op 未绑定到 form/actions 卡片、非 Agent 使用 `root_call`/流式、
  `publisher=official`、需求目标/验收为空、未填 publisher。
- 风险等级：声明 `root_call` 为高，含写操作为中，只读为低。
- 归档复用 `pluginrepo::tarGz`，校验路径无 `..`/绝对路径且总计 ≤1MB；脚本模式 0755。

**验收**：`python3 rtunnel/tests/plugin_ide_api_test.py`（172 项断言：宿主目录、分析与警告、
项目 CRUD/分页/owner 隔离/权限、下载响应头与 tar 12 文件/权限、审计、坏 JSON 不崩溃；扩展卡片/
多页签/`source` 覆盖 cpp 与校验；AI 权限 403/未配置 503/缺参数 400/generate 与 refine/校验失败
重试/两次非法 422/上游 502/审计 `plugin.ide.ai`/AI 提示含 fs+console/refine 保留 source；开发历史自动事件、批量追加/去重/详情快照回退/diff 与标题/权限隔离/删除级联/审计）；UI 套件
`run-ui.sh admin/plugin-ide`（121 项，含 fs/console/表格行选择与列宽阈值、源码编辑与载入骨架、
多页签载入提示、项目回填、AI 卡片、开发历史抽屉/详情 diff/回放/载入步骤、手机端历史抽屉与无溢出、桌面/手机截图审阅）；按界面实际生成等效
`sysinfo-storage` 的 `storage-ide` 项目包后，`apply-to-libhv.sh` + `verify.sh x86_64` 编译与 lint
通过，测试设备 `plugin_call about/mounts` 输出与 `sysinfo-storage` 逐字段一致（临时插件与产物验证后
已移除，见 `docs/consistency.md`）。

## 12. 上线前检查清单 {#checklist}

- [ ] `plugin.json` v2 字段齐全且合法，`id`/目录名/`lib<id>.so` 一致，跨 kind 不重名，版本递增、changelog 新写
- [ ] `README.md` 有标题、功能、权限与影响、操作（有 ops 时）、界面与变更日志，≤256KB
- [ ] ABI 3：导出 `rt_plugin_*`（含 entry/invoke/free），描述符引用生成头文件，返回统一信封，ops 全声明、写操作标 `write:true`、超时合理
- [ ] 需要 root 的动作走 `host->root_call` 白名单；`data_dir` 落盘；长任务导出 `rt_plugin_busy`；`shutdown` 清理线程/fd
- [ ] UI schema：`schema_version` 6、卡片 `sub`、表格 `empty`、每页 10 行分页、危险动作具名 `confirm`，不引入手写页面/二次滚动
- [ ] `deploy/build.sh --component plugin` 产物通过 strip/符号/架构/libhv 校验；`plugin lint`（含线上字典）通过
- [ ] 开发者在发布令牌下提交成功，审核员通过/驳回路径验证，发布后市场可见、下载可装、可部署/加载/调用
- [ ] 升级版本按 SemVer 递增、回滚/下架/废弃路径明确；文档与 `changelog` 已同步
