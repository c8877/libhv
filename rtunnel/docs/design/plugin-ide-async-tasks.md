# 插件 IDE 长耗时开发任务异步化与多任务管理设计

> 范围：只改 libhv（rtunnel）仓库。涉及设备端 `rtunnel/plugins/agent/coding-agent` 插件与
> relay 管理台插件 IDE 后端/前端，以及对应文档和测试。
> 目标环境：relay `https://192.168.1.133:9443`，目标设备 `d843aee615cd`（x86_64，`enplus`）。
> 前置约束：继承 `coding-agent-ide-platform.md`——编程 Agent 能力仍由设备端 `coding-agent`
> 插件提供，不在 relay 本机新增 CLI provider。

## 实现约束

- 同一项目只允许一个运行中或排队任务，避免并发覆盖草稿和构建产物；不同项目、不同设备可独立排队或运行。
- IDE 流水线要求指定设备，不走全局模型兜底；独立的 AI 调用接口仍沿用原有模型选择。
- Relay 用 SQLite 同时提交公开阶段结果和私有运行游标；本地短阶段交给有界后台 worker，仅设备上的编程任务可能长时间运行。
- IDE 公开进度只保留阶段、设备状态、耗时、输出字节和心跳，不向任务列表或详情转发 CLI 原始输出。设备级 `job_get/job_list` 可能含 CLI 输出，按编程写权限管理。
- 取消须等设备确认已结束；设备失联无法确认时标失败并明确说明，不把未确认或已产生外部副作用的执行宣称为撤销。

## 1. 背景与问题

### 1.1 现状证据

| 现状 | 位置 | 问题 |
|---|---|---|
| 设备端 `coding-agent` 的 `run` 是同步 op，`kMaxTimeoutMs=115000`、`kDefaultTimeoutMs=60000` | `rtunnel/plugins/agent/coding-agent/plugin_coding_agent.cpp` | 单次开发任务超过约 115s 被固定超时杀死，无法继续运行 |
| relay `pluginideai::prepareProfile` 把 `timeout_ms` 限制在 `5000..115000` | `rtunnel/relay/admin/backend/plugins/plugin_ide_ai.cpp` | 目标配置的超时上限同样只有 115s |
| `aiAgentPluginComplete` 经 `plugin_call_write` + `sysopRoundTrip` 同步等设备返回，等待上限约 125s | `rtunnel/relay/admin/backend/ai/ai_agent_plugin.cpp` | relay 线程阻塞在设备调用上，无法管理多任务/刷新恢复 |
| 流水线在 `d.spawn` 后台线程里顺序同步执行 `generate→...→deploy`，各阶段调用 `pluginideai::call` 是同步阻塞的 | `rtunnel/relay/admin/backend/plugins/plugin_ide_pipeline.cpp` | 阶段边界才写库，无实时进展/心跳；relay 重启后运行中作业永久停在 running |
| `plugin_ide_jobs` 只有 `(project_id,id)` 索引，只支持按项目查询 | `rtunnel/relay/admin/backend/plugins/admin_db_plugin_ide_ai.cpp` / `core/db_schema.cpp` | 没有跨项目/跨设备的进行中任务列表；只能在当前页面内存里看当前作业 |
| 前端 `pipeline` 状态仅保存在 `PluginIdePane.vue` 组件内存，启动后 2s 轮询当前 job | `rtunnel/relay/admin/web/src/components/plugin/PluginIdePane.vue` | 刷新/重新进入后丢失正在看的任务，也不能选择不同设备的进行中任务 |

### 1.2 目标

1. **设备端异步执行**：`coding-agent` 提供异步任务操作（提交、查询、列表、取消），开发任务在设备端后台
   进程组里运行，不再受 115s 固定超时限制；同时上报状态、耗时、输出字节、最近输出等实时进展。
2. **relay 非阻塞调度**：流水线不再由长驻线程同步阻塞等待设备；作业状态/执行位置/设备任务 ID 等落库，
   由 relay 任务引擎每秒 tick 扫描进行中任务，异步下发/轮询设备查询并推进状态机。
3. **数据库多任务管理**：同一 relay 可同时管理多个设备、多个项目、多个进行中/历史任务；权限与审计
   沿用现有模型；relay 重启后能从数据库恢复进行中任务并继续轮询设备任务。
4. **IDE 任务管理界面**：插件 IDE 页面展示进行中与历史任务列表（按状态/设备筛选、分页），刷新或重新
   进入后自动展示；选择任务即可加载其详情与项目，实时查看当前阶段、进度、设备任务状态、输出进展；
   支持取消任务。桌面与手机均可用，遵循 Element Plus 组件与禁止页内二次滚动规则。
5. **兼容既有能力**：现有 `run` 同步 op 保留（供 AI 助手/表单辅助等短调用使用），现有项目/历史/提示词库/
   单项编译发布部署接口与 1.6.259 的“只填需求直接启动”行为不变。

### 1.3 非目标

- 不在 relay 本机新增或托管编程 CLI provider。
- 不引入新的数据库/消息队列/外部依赖，继续使用 admin sqlite、现有 `RelayFacade` 与任务引擎。
- 不改变插件 ABI；不增加插件间共享 C++ 类型。
- 不做设备端任务跨重启持久化执行（agent 重启后丢失的在途设备任务由 relay 明确报失败并提示重新启动）。
- 不做任务暂停/恢复、优先级队列、跨 relay 迁移。

## 2. 总体架构

```
管理台 插件 IDE（PluginIdePane.vue）
  ├─ 任务列表（进行中/全部、设备筛选、分页、选择加载、取消）
  ├─ 任务详情（阶段表、实时进展、设备任务状态、产物结果）
  ├─ 启动智能开发（只创建任务，立即返回）
  └─ 项目编辑/历史/提示词库（保留）
        │ HTTP /api/v1/plugin-ide/*
        ▼
relay admin 后端
  ├─ API：pipeline start（建任务+runtime 后返回）
  │        pipeline list（跨项目/设备/状态，owner 或管理权限）
  │        pipeline get（含 progress）
  │        pipeline cancel（写 cancel_requested）
  ├─ 调度器：AdminServer::idePipelineTick(now)  每秒 tick
  │    ├─ 取 active jobs（queued/running）
  │    ├─ 状态机推进：阶段步骤 + AI 调用准备/校验/结果处理
  │    ├─ 设备调用：startSysopQuery(rid) 下发，下一 tick takeSysopResult(rid) 取回
  │    ├─ 设备任务轮询：按 2s 节奏调用 job_get，更新 progress_json
  │    └─ 取消/超时/重试/重启恢复
  ├─ pluginideai：提示词构建 + 校验逻辑复用（同步 call 与异步状态机共用）
  └─ AdminDb：plugin_ide_jobs（+设备/进度/取消字段）、plugin_ide_job_runtime（调度内部状态）
        │ SYSOP_REQ / SYSOP_INFO（帧内 op=plugin_call[_write]，单次短请求）
        ▼
rtunnel-agent 插件宿主 → coding-agent 插件（1.4.0）
  ├─ run（保留同步短任务，仍上限 115s）
  ├─ job_start / job_get / job_list / job_cancel（异步长任务，默认 30min / 上限 60min）
  ├─ 后台任务线程 + 进程组管理 + 实时进度统计（state/elapsed/output_bytes/tail）
  └─ rt_plugin_busy / rt_plugin_shutdown（保活与停机清理）
```

## 3. 设备端设计：coding-agent 异步任务（1.4.0）

### 3.1 操作协议（插件 op）

新增 4 个 op，全部保持插件 ABI 与信封约定（外层 `{ok,data}` / `{ok:false,error}`）：

| op | write | timeout_ms（声明） | 参数 | 返回 / 说明 |
|---|---|---|---|---|
| `job_start` | 是 | 10000 | 同 `run` 的 prompt/agent/model/session_id/reasoning_effort/mode/permission_mode/timeout_ms，另加可选 `request_id`（≤128） | 立即返回 `{job_id, state:"running", started_ms, timeout_ms, agent, model, mode, permission_mode}`；参数校验同步完成（缺 prompt/未知 agent/命令不可执行等直接失败，不创建任务） |
| `job_get` | 是（保护编程输出） | 10000 | `id`（或 `job_id`） | 返回任务快照；不存在/过期返回 `ok:false`（错误含“任务不存在或已过期”） |
| `job_list` | 是（保护编程输出） | 10000 | `active_only`（可选 bool） | 返回最近/进行中任务快照数组（进行中优先，最多 64 条；`reply/text` 等大字段省略） |
| `job_cancel` | 是 | 10000 | `id`（或 `job_id`） | 设置取消标记并终止子进程组；立即返回快照（`cancel_requested:true`），线程在 100ms 内收尾并置 `state:"cancelled"` |

`run` 保留原语义与 115s 上限，避免影响 AI 助手同步请求；流水线改用异步 op。

任务快照字段：

```json
{
  "id": "cg-<pid>-<seq>-<rand>",
  "request_id": "ide-12-3",
  "agent": "deepseek",
  "model": "deepseek-v4-pro",
  "state": "running",              // running | succeeded | failed | cancelled | timeout
  "phase": "running",              // starting | running | finalizing | done
  "started_ms": 1766...,
  "updated_ms": 1766...,
  "finished_ms": 0,
  "elapsed_ms": 12345,
  "timeout_ms": 1800000,
  "output_bytes": 4096,
  "progress": "最近输出片段（去 ANSI，最多约 1KB）",
  "cancel_requested": false,
  "error": "",
  // state=succeeded 时直接附带 run 的结果字段：reply/text/model/session_id/elapsed_ms/exit_code/truncated/...
}
```

`job_start` 只负责创建任务并唤醒后台线程，调用应在 1s 内返回；设备插件宿主对 op 声明的超时
（10s）足够。`job_get` 快速读取内存状态，不等待子进程。

### 3.2 任务执行与超时

- 复用 `run` 的构建逻辑：将现有 `doRun` 拆成 `buildRunPlan(p, max_timeout, plan, err)`（参数解析、会话续聊、
  环境/模型/权限准备、解析命令与构造 argv）和 `executeRunPlan(plan, ctrl)`（`runProcess` + 输出解析 + 结果组装）。
  `doRun` 用 `max_timeout=115000` 同步执行；`job_start` 用 `max_timeout=3600000` 构建 plan 后交给后台线程。
- 异步任务超时：参数未传时默认 `1800000ms`（30 分钟），钳制 `60000..3600000ms`（60 分钟上限）。
  到时由 `runProcess` 杀整个进程组并置 `state:"timeout"`、`error:"执行超时（N ms）"`。
- 取消：`runProcess` 主循环每轮检查取消标记（`RunCtrl.cancel`），触发后 `kill(-pid, SIGKILL)`，置
  `state:"cancelled"`、`error:"任务已取消"`；不阻塞 `job_cancel` 调用方。
- 进度采集：改造 `runProcess` 支持可选 `RunCtrl*`，在读取 stdout/stderr 时累计 `output_bytes`、更新
  `last_output_ms`、保存最近约 1KB 输出去 ANSI 片段作为 `progress`；每 100ms poll 一次使取消响应及时。
  即使 CLI 输出很少，`job_get` 仍返回实时 `elapsed_ms` 与 `state`，调度器可据此维持心跳。
- 并发限制：同一设备同时最多 4 个运行中的异步任务（`kMaxActiveJobs=4`），超过时 `job_start` 返回
  “同时进行的编程任务已达上限（4），请稍后再试”；保留最近 64 个已完成任务快照（超出按完成顺序淘汰）。
- 幂等：`request_id` 非空且已存在保留任务时，`job_start` 直接返回已有任务快照，不重复启动进程；
  用于 relay 等待 `job_start` 回包超时后的重试以及 relay 重启恢复。
- 生命周期：插件导出 `rt_plugin_busy()`（存在未完成任务返回 1，宿主空闲回收跳过本插件）和
  `rt_plugin_shutdown()`（给所有运行中任务置取消并 join 线程；线程在锁外 join，避免死锁）。
- 设备重启/插件重载后内存任务丢失：`job_get` 对未知 id 明确返回“任务不存在或已过期”，由 relay 将任务
  置失败并给出“设备任务丢失（agent 可能重启或插件重载），请重新启动”的明确错误。

### 3.3 插件元数据与文档

- `plugin.json` 版本 `1.4.0`，changelog 说明异步长任务与操作；补充 `README.md`、`about` 说明异步 ops、
  默认/最大超时、并发限制与取消语义；`kOps` 注册 4 个新 op。
- 133 上已发布 1.3.6 不可覆盖，发布新版本 1.4.0 并部署到目标设备。

## 4. relay 数据模型

### 4.1 `plugin_ide_jobs` 扩展列（增量迁移）

在现有建表 SQL 增加并在 `migrate()` 中用 `PRAGMA table_info` + `ALTER TABLE` 为老库补列：

| 列 | 类型/默认 | 用途 |
|---|---|---|
| `device_id` | TEXT NOT NULL DEFAULT '' | 目标设备（从 target 写入），用于按设备筛选/索引 |
| `title` | TEXT NOT NULL DEFAULT '' | 任务展示标题（项目名 / 插件名，创建时冗余，避免项目删除后无法显示） |
| `progress_json` | TEXT NOT NULL DEFAULT '{}' | 对外实时进展快照（见 4.3），列表与详情直接返回 |
| `cancel_requested` | INTEGER NOT NULL DEFAULT 0 | 用户请求取消标记，由调度器消费 |
| `heartbeat_ms` | INTEGER NOT NULL DEFAULT 0 | 调度器最近一次推进/轮询时间 |

新增索引：`idx_plugin_ide_jobs_status(status, updated_ms)`、`idx_plugin_ide_jobs_device(device_id, id)`、
`idx_plugin_ide_jobs_owner(owner_user_id, id)`。

### 4.2 `plugin_ide_job_runtime`（调度器内部状态，不对外暴露）

```sql
CREATE TABLE IF NOT EXISTS plugin_ide_job_runtime(
  job_id INTEGER PRIMARY KEY,
  state_json TEXT NOT NULL DEFAULT '{}',
  updated_ms INTEGER NOT NULL DEFAULT 0
);
```

`state_json`（由调度器整块读写）主要字段：

```json
{
  "actor": { "id": 12, "username": "u", "role": "manager", "super": false,
             "perms": ["..."], "devices": ["..."], "all_devices": false, "tenant_id": 0 },
  "actor_label": "u#12",
  "stage_index": 0,
  "substate": "enter",
  "attempt": 0,
  "fixes": 0,
  "rid": 0, "rid_kind": "", "rid_deadline_ms": 0,
  "next_ms": 0,
  "device_job_id": "",
  "device_async": true,
  "call_seq": 0,
  "job_timeout_ms": 1800000,
  "context": { "messages": [], "max_tokens": 6144, "stage": "develop", "...": "..." },
  "detail": {},
  "poll_fails": 0,
  "call_started_ms": 0,
  "sync_token": ""
}
```

- 作业创建时（`pluginidepipeline::start`）同时写入 runtime 初始记录（含 actor 快照、actor_label、
  stage_index=0、substate="enter"）。若 active job 缺少 runtime（旧版本遗留或异常），调度器直接置失败并写明确错误。
- 公开接口（job row）只返回 `plugin_ide_jobs` 字段与 `progress_json`，不返回 runtime/context（其中可能有
  大体积提示词与权限清单）。

### 4.3 公开进展 `progress_json`

```json
{
  "stage": "develop",
  "stage_index": 2,
  "stage_count": 8,
  "completed_stages": 2,
  "percent": 25,
  "stage_status": "running",
  "step": "ai_running",           // 面向人的内部步骤标识：queued/ai_wait_device/ai_running/local/compile_fix/cancelling 等
  "attempt": 0,
  "call_started_ms": 1766...,
  "elapsed_ms": 54321,
  "updated_ms": 1766...,
  "device": {
    "devid": "d843aee615cd", "agent": "deepseek", "model": "deepseek-v4-pro",
    "job_id": "cg-...", "state": "running", "elapsed_ms": 12345,
    "output_bytes": 4096, "progress": "最近输出片段", "updated_ms": 1766...
  },
  "message": "AI 正在开发实现（已 54s）"
}
```

- `percent` 按已完成阶段数计算（`completed_stages * 100 / stage_count`），阶段内不虚构时间进度；
  界面同时显示当前阶段、设备任务耗时、输出字节与最近输出片段。
- 每次调度 tick 推进/轮询后更新 `updated_ms`/`heartbeat_ms`；轮询间隔约 2s。

## 5. relay 非阻塞调度设计

### 5.1 任务引擎挂载

在 `AdminServer::start()` 注册任务引擎阶段：

```cpp
task_engine_.add({"ide-pipeline", false, [this](long long now) { idePipelineTick(now); }});
```

`taskLoop` 每秒串行调用一次，所有 n 设备/任务共享同一调度线程；任何设备交互都必须走
`startSysopQuery` + 下一 tick `takeSysopResult` 的非阻塞模式（仿照
`rtunnel/relay/admin/backend/plugins/plugin_scheduler.cpp` 的 `pluginTick`），禁止在 tick 里
`sysopRoundTrip` 等待设备或睡眠。`idePipelineTick` 流程：

1. `pluginIdeActiveIds()` 取 `status IN ('queued','running')` 的任务 id（限制每 tick 处理上限，如 64）。
2. 对每个 id：读 job + runtime + project（按需），捕获异常不让单个任务拖垮 tick。
3. 若任务状态已终态跳过；若 `cancel_requested` 转取消流程；否则推进状态机（5.2）。
4. 本地纯计算步骤（generate 准备、skeleton、verify 静态校验、compile 编译、package、publish、deploy）
   在 tick 内同步完成；这些步骤耗时通常为秒级（编译约数秒），不阻塞任何 HTTP worker 线程。
   设备调用/等待阶段一律立即返回，由后续 tick 推进。

### 5.2 流水线状态机

阶段顺序沿用现有：`generate → skeleton → develop → verify → compile → package [→ publish [→ deploy]]`。

续开发（`revise:true`）要求已保存源码和本次需求，固定执行 `develop → verify → compile → package`。
设备收到当前实现与新意图，不重生成骨架或更换插件身份；可同步更新操作和 UI 契约。输出不改源码则视为校验失败。
新版本源码写入独立历史快照；检查产物后再单独发布和部署。
runtime 用 `stage_index` 指向 `job.stages`（初始阶段名来自 `stages_json`），`substate` 表示当前阶段内步骤。

通用阶段生命周期：

- `substate="enter"`：在 `result_json.stages` 追加当前阶段的 running 记录（`name/status=running/started_ms/detail`），
  写库并把 job.stage 设为当前阶段名；随后按阶段分支进入准备/本地执行。
- 阶段成功：把该阶段记录置 `succeeded` + `finished_ms` + `detail`，写事件，`stage_index++`、`substate="enter"`；
  若 `stage_index >= stages.size()`，生成 summary 并把 job 置 `succeeded`（写 `finished_ms`、`progress percent=100`、
  `pipeline.done` 事件）。
- 阶段失败：把阶段记录置 `failed` + `error`，写 `pipeline.done` 事件，job 置 `failed`（`finished_ms`、错误）。
- 取消：job 置 `cancelled`，错误“任务已取消”；阶段记录置 `failed`，error“已取消”；写 `pipeline.done` 事件。

各阶段：

| 阶段 | substate | 执行/设备交互 | 阶段结果 |
|---|---|---|---|
| `generate` | enter → AI 准备/提交/轮询 | 需求（intent 或默认）存在或 spec 无 ops 时调用 AI；否则跳过 | AI 输出 spec 校验通过后保存项目、写 ai.generate / project.update 事件，detail 含 summary/notes/model/plugin_id/version/prompt_id/prompt_version |
| `skeleton` | enter → local | 调用现有 norm + generateFiles，缺 source 时写入骨架并保存 | detail files/has_source，事件 ui.load_skeleton |
| `develop` | enter → AI 准备/提交/轮询 | 源码已实现且无 TODO/未实现则跳过；否则构造规范 spec 调用 AI | 保存 spec、写 ai.develop / project.update 事件，detail summary/model/source_bytes/prompt |
| `verify` | enter → verify_local → 可选 verify AI | 先静态校验；开启 verify_ai 再异步调用 AI 审查（失败只记 ai_verify_error，不使阶段失败） | detail ok/issues/ai_issues/ai_verify_error，事件 project.verify；静态校验存在 error 时阶段失败 |
| `compile` | enter → compile_try ↔ AI compile_fix | 编译成功完成；失败且 fixes<max_fix 时进入异步 AI 修复（尝试后保存/校验/重编译）；AI 修复调用失败直接失败；编译失败写 project.compile 事件 | detail ok/arch/size/sha256/path/elapsed_ms/fixes/output；每次修复写 ai.compile_fix 事件 |
| `package` | enter → local | 读取 build 目录 `.so`，生成 plugin.json/README.md/tar.gz 保存到 ide_builds | detail ok/path/file/sha256/size/arch/version/so_sha256，事件 project.package |
| `publish` | enter → local | 权限 `plugin.write|plugin.publish` 校验后调用 `pluginpublish::commitCore` | detail 回应 + version/arch/job_id，事件 project.publish |
| `deploy` | enter → local | 权限 `plugin.write` 校验后调用 `pluginpublish::deployCore` | detail batch_id 等，事件 project.deploy |

### 5.3 AI 调用状态机（设备异步主路径）

`pluginideai` 新提供可重入的异步上下文（同步 `call` 仍复用同一套提示词/校验逻辑）：

1. **准备**（`buildAsyncCall`）：解析 target（`devid/agent/model/timeout_ms`，无 devid 时用全局 AI profile；
   若全局 profile 本身是 coding-agent 设备 provider 也走异步路径），读取当前激活提示词、构建与同步 `call`
   完全一致的 system/user 消息与 payload（taxonomy/hosts/limits/intent/error/current_spec/project_id），
   生成 `AsyncContext`（messages、max_tokens、prompt_id/version、devid/agent/model、job_timeout_ms、
   actor_username 等）。设备异步任务超时：target 配置 `timeout_ms` 位于 `60000..3600000` 时采用，
   否则默认 `1800000`。权限校验与同步路径一致：`actorOwnsDevid`、`device.plugin.read`、
   `pluginWritePerm(devid,"coding-agent","job_start")`；校验失败立即阶段失败并记录提示词失败记录。
2. **提交**（`substate=ai_submit`，设备路径）：生成唯一 `request_id = "ide-<job_id>-<call_seq>"`；
   通过 `startSysopQuery` 异步发送 `{op:"plugin_call_write", params:{id:"coding-agent", op:"job_start",
   params:{prompt: aiCliPrompt(messages), agent, model, timeout_ms, request_id}}}`；保存 `rid`、
   `rid_kind="job_start"`、`rid_deadline_ms=now+15000`。若发送即失败（设备离线等），按 3s 退避重试，
   最多 5 次后失败（“设备离线或不存在/无法下发到设备”）。
3. **等待 start 结果**（`substate=ai_start_wait`）：每 tick 调用一次 `takeSysopResult(rid)`；
   返回空且超过 deadline 时用**同一 request_id** 重新发送（设备端幂等去重），超过重试次数失败。
   取得回包：外层非 ok → 记录提示词失败与 audit 并失败（若错误表示插件版本不支持 job_start，附加提示
   “目标设备的 coding-agent 不支持异步任务，请升级插件”）；ok 时保存 `device_job_id=data.id`，
   `substate=ai_poll_send`，`next_ms=now+1000`。
4. **轮询设备任务**（ai_poll_send / ai_poll_wait）：
   - `ai_poll_send`：至少间隔 2s（首次 1s）后异步发送 `{op:"plugin_call", params:{id:"coding-agent",
     op:"job_get", params:{id: device_job_id}}}`，记录 rid/deadline（15s），转 `ai_poll_wait`。
   - `ai_poll_wait`：取回包；超时或设备暂时不可达则 `poll_fails++` 并按 2s 退避重发，连续超过 15 次
     （约 30s）失败“设备无响应”；若设备返回 `ok:false` 且错误为“任务不存在或已过期”直接失败并提示
     设备任务丢失；其他暂态错误按重试处理。
   - 回包 `state="running"`：用快照更新 job.progress_json（device.state/elapsed_ms/output_bytes/progress/
     updated_ms 与统一 stage 进度），写回 runtime `next_ms=now+2000`、`substate=ai_poll_send`；
     同时校验调用总超时（`call_started_ms + job_timeout_ms + 60000`）：超时则发送 `job_cancel` 后失败
     “设备任务超时”。
   - 回包终态：`timeout` → 失败（error 取设备 error 或“编程任务执行超时”）；
     `failed`/`cancelled` → 失败（error 取设备 error）；`succeeded` → 进入结果校验。
5. **结果校验**（与同步 `call` 共用同一校验函数）：
   - 从快照取 `reply/text`（content）与 `model`；调用共享的 `validateModelContent` 执行与现有同步代码
     完全一致的规则：spec 解析、`fillFromCurrent`、`normalizeSpec`、verify issues 解析、develop/compile_fix
     source 校验、TODO/未实现拒绝。
   - 通过：记录 `plugin_ide_prompt_runs` 成功（duration=call_started 至今）、audit `ai.agent.plugin` 成功，
     返回 Output（spec/analysis/issues/summary/notes/content/model/prompt_id/version）给阶段应用。
   - 未通过且 `attempt==0`：按同步规则把 assistant content 与纠错 user 消息追加进 `context.messages`
     （finish_reason=length 时 `max_tokens=8192`），`attempt=1`、`substate=ai_submit`（下一 tick 用新
     `call_seq/request_id` 重新提交设备任务）。
   - 未通过且已重试：记录 prompt run 失败与 audit 失败，阶段失败，error 与同步路径一致
     （“AI 生成的方案未通过校验：...”等）。
6. **取消/超时**：外部取消（job.cancel_requested）在任意 substate 被 tick 检查：
   - 如果已有 `device_job_id` 或正在等待 job_start：先发送 `job_cancel`（write，异步 rid 10s 超时）；
     其回包到达或超时后把 job 置 `cancelled`。若只有任务尚未触碰设备（queued/enter）则直接置 cancelled。
   - 若设备任务已结束或取消请求未发出，同样确保最终状态为 cancelled；写事件/audit。
   - 阶段调用总超时与设备超时同样走“先 job_cancel 再失败”的收尾。

### 5.4 非设备目标

流水线不接受未指定设备的请求，也不会在 Relay 本机启动编程 CLI。独立 AI 接口不受此约束。

### 5.5 重启恢复与一致性

- relay 进程重启后，任务引擎从 DB 读取 active jobs + runtime：
  - `ai_start_wait` / `ai_poll_wait` 中旧的 rid 已随进程失效：`takeSysopResult` 为空，到 deadline
    后按同一 request_id 重发 job_start（设备幂等）或重发 job_get（按 `device_job_id`），继续推进。
  - 设备任务仍在设备端后台运行，因此恢复后仍能拿到进展与最终结果。
  - 发布或部署在 Relay 中断时不自动重放；提示核对已有仓库版本或部署任务。
- 所有 DB 更新使用 `AdminDb` 的互斥锁；调度单线程串行写入，避免同一任务被并发推进。
- `pluginIdeJobProgress` 在同一事务更新公开作业和私有游标；旧写入方法不再保留。

## 6. 接口设计（/api/v1/plugin-ide）

### 6.1 启动（保留路径与请求体）

`POST /api/v1/plugin-ide/projects/:id/pipeline`

- 请求体不变（intent/devid/agent/model/arch/max_fix/verify_ai/publish/deploy/publisher/changelog/deploy_devids/
  stages/kind_hint/timeout_ms）。
- 行为变化：创建 job（status=queued，写 device_id/title）+ runtime 初始行后立即返回 `{job_id, stages}`，
  不再占用 `TaskGroup` 线程、不阻塞等待设备。权限与审计（`plugin.ide.pipeline`）保持不变。
- `pluginidepipeline::start` 仍校验/解析 stages；写 `pipeline.start` 事件由调度器首次推进时写入。

### 6.2 跨项目/设备任务列表（新增）

`GET /api/v1/plugin-ide/pipeline?scope=active|all&status=&devid=&project_id=&page=1&page_size=10`

- 权限：`plugin.read`；`canManageAll`（super 或有 `plugin.write`）可看所有任务，否则只返回
  `owner_user_id = 当前账号` 的任务（与项目/作业详情权限一致）。
- 参数：`scope=active` 只返回 `queued/running`；`status=succeeded|failed|cancelled|queued|running`
  过滤单状态；`devid` 精确过滤；`project_id` 可选；分页默认 10、最大 100。
- 返回 `data: {items:[jobRow...], total, page, page_size}`；每条在现有 job 字段基础上含
  `device_id/title/progress/cancel_requested/heartbeat_ms`，并 join 项目表补充 `project_name/plugin_id`
  （项目已删则回退 title/项目 id）。按 `id DESC` 排序（最新在前）。

### 6.3 作业详情（路径不变，字段扩展）

`GET /api/v1/plugin-ide/pipeline/:job_id`：返回当前 job（含 `progress`、`cancel_requested`、
`heartbeat_ms`、`device_id/title`；stages 同现有结构实时更新），权限保持 owner 或 `canManageAll`。

### 6.4 取消任务（新增）

`POST /api/v1/plugin-ide/pipeline/:job_id/cancel`

- 权限：路由 `plugin.publish|plugin.write`；再按 `loadJobAllowed` 校验 owner 或 `canManageAll`。
- 已终态返回 400“任务已结束，不能取消”；否则置 `cancel_requested=1`，写审计
  `plugin.ide.pipeline.cancel`（含 job/项目/设备），返回更新后的 job（状态将由调度器推进为 cancelled）。
- 幂等：重复取消返回 200。

### 6.5 审计与事件

- 原有 `plugin.ide.pipeline` 启动审计、`ai.agent.plugin` 设备调用审计、`plugin.commit/plugin.deploy`
  审计继续；异步任务完成/失败时补记 `ai.agent.plugin` 审计（含 plugin/op/model/结果摘要）。
- 事件保持 `pipeline.start / ai.generate / ai.develop / ai.compile_fix / project.* / pipeline.done`，
  并补充任务取消时的 `pipeline.done`（status=cancelled）。

## 7. IDE 页面设计（PluginIdePane.vue）

### 7.1 任务列表区域

顶部工具栏的「开发任务」按钮打开 `el-drawer`（独立抽屉，不再嵌在流水线卡片内）：

- 工具条（`el-form inline`）：
  - 状态筛选 `el-select`：进行中（默认）/全部/已完成/失败/已取消；
  - 设备筛选 `el-select`（来自 `/plugin-ide/targets` 的 devices，可清空）；
  - 「刷新」按钮；右侧显示进行中数量/总数。
- `el-table`（无 `max-height`，10 行/页 + `el-pagination`）：列：
  - 作业（`#id` + 项目名/插件 id）；
  - 设备（`devid` + agent/model）；
  - 状态（`el-tag`，含 cancelled）；
  - 当前阶段 + 阶段进度（`已完成阶段/总阶段`，运行中显示 `el-progress` 百分比条）；
  - 实时进展摘要（运行中：设备任务状态、耗时、输出字节；完成：结果摘要/错误截断）；
  - 时间（创建 / 更新或完成）；
  - 操作：「查看」打开任务详情抽屉；详情内提供「取消任务」（仅运行中且 owner/有写权限，`ElMessageBox.confirm`）。
- 选择任务：点击「查看/加载」或行主操作 → `GET /pipeline/:id` 载入 `pipeline.job`；
  若 `project_id` 对应项目仍存在则调用项目读取（复用 `applySpec/setPreview`，不覆盖未保存内容时先提示或
  直接加载，作为显式选择动作）；启动/恢复 2s 详情轮询；若选择的是运行中任务则任务列表也 2s 刷新。
- 刷新/重新进入恢复：页面挂载时调用任务列表接口（默认进行中），并把最近选择的 job id 存到
  `localStorage`（如 `ide:selectedJobId`）；挂载时若保存的 id 仍存在（含进行中/刚结束）自动加载其详情并恢复轮询；
  若无权/不存在则清除。即使没有选中也能在列表看到所有进行中任务并选择加载。
- 启动新任务后自动选中新 job 并刷新任务列表。

### 7.2 任务详情与实时进展

现有 job 详情保留并增强：

- `el-descriptions` 增加「当前阶段/进度」「最近心跳」；运行中显示阶段进度 `el-progress`（百分比=已完成阶段/总阶段，
  文字如“3/8 阶段”）。
- 新增「实时进展」块（运行中或最近任务）：`el-descriptions` 显示：
  当前步骤（如等待设备接收/AI 生成中/执行编译/等待修复）、设备任务 ID、设备任务状态、设备任务耗时、
  输出字节、最近心跳时间；最近输出片段用普通等宽块展示（后端已限制约 1KB/数行，不设 `max-height/overflow`
  做页内滚动，过长自动折行）。
- 阶段表格沿用，运行中阶段耗时按 `Date.now()` 展示（轮询刷新触发重算）；状态含 pending/cancelled 文案。
- 取消按钮：运行中且在详情区提供「取消任务」，调用新接口并 `ElMessage` 提示，等待轮询变为 cancelled/failed。
- 作业状态文案补充 cancelled（已取消）。

### 7.3 交互与规范

- 全部使用 Element Plus 现成组件（`el-table/el-pagination/el-select/el-tag/el-progress/el-descriptions/
  el-button/ElMessageBox/el-form inline`），不手写表格/页码/下拉；不引入 `setInterval`（使用
  `useVisiblePoll`）；列表分页每页 10 条，表格不设 `max-height`，页面唯一滚动容器为 `.page`。
- 手机（390px）：任务列表列较多时按现有页面策略隐藏次要列（时间/操作合入或保留关键列），筛选控件折行；
  按钮/分页不自绘；不得横向溢出。
- 与现有「我的项目」「开发历史」「提示词库」入口并存，不改变 5 步表单与只填需求启动流程。

### 7.5 开发历史与源码回放

- 生成方案、写入骨架、保存实现以及通过编译后保存修复版本时，把当时的 spec（含源码）写入已有 IDE 历史事件。验证、打包、发布、部署等事件只记录结果，回放沿用此前最近的快照。
- 回放只复原界面与源码，不执行 AI、编译、发布、部署等操作。旧事件缺少快照时只能沿用当时已有的上一个快照，不能从最终源码反推旧版本。
- 旧 133 验收链路的数据与边界见执行规划：已在真机确认 126.7 秒异步执行和网页取消、刷新恢复；旧浏览器样本只验证了事件播放，不能证明历史源码还原。

## 8. 兼容性、权限与安全

- 旧版作业（1.6.259 及以前创建）在新调度器上线后若无 runtime，首次 tick 置失败并提示“任务状态缺失
  （relay 重启或升级导致中断），请重新启动”；不尝试盲目续跑。
- 旧版 coding-agent（无异步 ops）下启动任务会明确失败并提示升级插件；同步 `run` 与现有 AI 助手不受影响。
- 任务列表/详情/取消严格复用 owner 或 `canManageAll` 规则；设备归属/权限在任务创建及每次设备调用前按
  runtime 中 actor 快照校验（与现有后台线程快照一致）；取消写审计。
- runtime 中的 actor/上下文不下发给前端；设备任务输出片段限制长度、去 ANSI，避免超大响应与日志注入。
- 不在日志/DB 打印 API Key；设备任务仍沿用 coding-agent 既有配置权限与隔离环境。

## 9. 验收标准

1. 设备端：`job_start/job_get/job_list/job_cancel` 通过真实 coding-agent 测试；任务可运行超过 115s
   （异步最大 60 分钟）不被固定超时打断；进度/耗时/输出字节/取消生效；插件忙时不被空闲卸载，停机关闭进程。
2. relay：启动任务立即返回；任务引擎 tick 持续更新阶段与进展；支持同设备/多设备并发多任务；取消与超时
   正确收尾；relay 重启后进行中任务能恢复并完成（设备任务仍存活时）。
3. 列表/权限：跨项目/设备任务列表、状态/设备筛选、分页、owner 隔离、管理权限可见全部、取消审计正确。
4. 前端：刷新/重新进入可看到并选择进行中任务，实时状态更新；桌面/手机截图逐张审阅无溢出/错位；
   `npm run check:ui`、`npm run build`、UI 用例通过。
5. 真实环境（133 + 设备 d843aee615cd）：构建、发布、relay 自更新、coding-agent 1.4.0 发布与部署、
   真实临时账号 Playwright 验证任务列表/刷新恢复/进度/取消/长任务；清理临时账号、项目、任务与临时文件。
