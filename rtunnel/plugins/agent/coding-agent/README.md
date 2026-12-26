# 编程 Agent

在设备上安装、更新、配置并执行编程 CLI（codebuddy-code / kimi / deepseek-harness），把输出解析成纯文本回复，供管理台 AI 助手、表单辅助与插件 IDE 使用。

## 能力

- **默认预设**：`codebuddy`（codebuddy-code）、`kimi`（kimi-code）、`deepseek`（deepseek-harness / dsh）、`custom`。
- **安装/更新**：`install` / `update` 通过 `npm --prefix <插件数据目录>/agents/<agent>` 安装到托管目录（无需 root），
  或执行管理员在配置里写的 `install_command`（支持 `{prefix}`/`{version}`/`{package}` 占位）；
  安装后自动定位可执行文件、执行 `--version` 并回写 command 与安装信息。
- **模型配置**：按 Agent 提供 API Key（密码框，保存后不回显，只返回是否已配置）、API Base URL、
  大模型选择（下拉+可自定义输入）、模型规格（推理强度/上下文窗口）、工作模式（`mode`）与编程 Agent 权限选择
  （`permission_mode`，两者独立）；
  codebuddy 写入 `CODEBUDDY_API_KEY/CODEBUDDY_BASE_URL` 与 `--model/--effort/--context-window/--permission-mode`，
  工作模式映射 `--tool-mode cli|ptc|minimal|create`（ptc/minimal 自动设 `CODEBUDDY_CODE_MODE_ENABLED=1`），
  kimi 生成插件隔离的 `KIMI_CODE_HOME/config.toml`（provider+model+thinking.effort）与 `-y/--auto/--plan`
  （无工作模式预设），
  deepseek(dsh) 写入 `DEEPSEEK_API_KEY/DEEPSEEK_BASE_URL/DSH_PERMISSION_MODE`，默认以
  `--profile sdk-preset --patch <每次运行独立补丁>` 走 stdio JSON-RPC（`initialize → session/resume? → session/query →
  session.event → session.status idle → shutdown`），补丁设置 `agent-preset-registry.default`（工作模式
  standard/chat/ptc/minimal/cordis，默认 standard）与 `agent-default-model`（model/reasoningEffort），运行后删除补丁；
  续聊由 SDK `session/resume` 沿用历史会话记录的预设，权限仍走 `DSH_PERMISSION_MODE` 与 resume `permissionMode`。
- **高级配置**：命令、参数模板（`{prompt}`/`{model}` 占位）、模型参数、环境变量、
  工作目录、超时、npm 包/命令名/安装命令。
- **运行环境与版本**：`runtime` 读取设备上的 Node/npm 版本与路径；`probe` 支持 `agent` 过滤与
  `check_updates`，返回各 Agent 的可用性、解析路径、当前版本、已安装版本、托管状态、安装包、
  可选大模型清单（`models: [{label,value}]`，供插件 IDE 目标配置下拉）、
  可升级版本（`npm view <npm_package> version --json`，5 分钟内存缓存）与可升级判断；
  `agent_status` 取单个 Agent 的同一份版本信息并带上 Node 版本。
- **界面**：外层用 `el-tabs` 按 Agent 分页（总览 / codebuddy / kimi / deepseek / custom），总览显示
  Node/npm 与各 Agent 版本表；每个 Agent 页签内再用二级 `el-tabs` 组织
  「会话 / 版本与状态 / 安装 / 更新 / 高级配置」。codebuddy / kimi / deepseek 的会话为 `harness_chat` 会话工作台，
  custom 的会话为测试表单，包装器配置与当前配置在高级配置。
- **会话工作台（codebuddy / kimi / deepseek 通用）**：`harness_chat` 卡片呈现会话页面——左侧列出
  最近 100 个历史会话（标题/工作区/相对时间），中间消息流（user 文本与 assistant text 块），底部输入框带
  模型/规格/工作模式/权限选择；右上角「配置」抽屉复用 config_get/config_set。点击历史会话调用 `session_get`
  加载消息并用记录的 cwd 作为工作目录续聊，新会话落在插件数据目录的 `agents/<agent>/workspace`。
  - deepseek：读取 `$DSH_HOME/sessions` 下多帧 zstd 的 `session.v4.jsonl.zstd` 与投影缓存（只列 `session-` 根会话），
    续聊用 SDK `session/resume {sessionId, permissionMode?}`，新会话由客户端生成 `session-<hex>` 并在 `session/query` 提交。
  - codebuddy：读取 `$CODEBUDDY_CONFIG_DIR`（或 `~/.codebuddy`）`projects/<cwd>/<sid>.jsonl`，列表只读文件头，
    消息从尾部按块倒序限量读取（单文件可能接近 1GB）；运行时归一为 `--output-format json` 并移除
    `--no-session-persistence`，续聊用 `--resume <sid>`，从 result JSON 取 `session_id`/`result`。
  - kimi：读取 `$KIMI_CODE_HOME`（或 `~/.kimi-code`）`sessions/<wd>/<sid>/state.json` 与
    `agents/main/wire.jsonl`；运行时用 `--output-format stream-json`，续聊用 `--session <sid>`，
    从 `session.resume_hint` 取 session_id、assistant 行取最终文本。
  输入框选择的模型/规格/工作模式/权限按次覆盖配置；`run` 统一返回 `session_id/session_cwd/session_title/session_turns/session_updated_at`。
- **执行**：`run` 用 fork+exec 启动独立进程组，并发读 stdout/stderr，超时杀进程组，输出按 UTF-8 截断；deepseek SDK 路径用
  stdin/stdout 非阻塞 JSON-RPC 管道，取消/超时同样杀进程组，结束清理本次运行补丁。
- **异步长任务**：`job_start` 提交后立即返回任务快照，后台线程执行 CLI；`job_get` 查看状态/阶段/耗时/输出字节/最近输出，
  `job_list` 列出任务（`active` 优先、按开始时间倒序），`job_cancel` 取消并杀掉进程组。默认超时 30 分钟、上限 60 分钟，
  支持 `request_id` 幂等（重复提交返回同一任务），并发上限 4、保留最近 64 个任务；运行中导出 `rt_plugin_busy` 阻止空闲回收，
  宿主卸载时 `rt_plugin_shutdown` 取消并回收所有任务线程。

## 限制

- 运行用户是 `rtunnel`（agent 账号）；托管安装落在插件数据目录下，不需要 root。
- `run` 提示词上限 256KB；单次输出默认上限 65536 字节（可在配置里调小）。
- 配置存于插件数据目录 `config.json`（0600，schema=3），API Key 与 env 值不回显；
  `config_get` 只返回 `api_key_status`（已配置/未配置）与 env 键名，`agent` 过滤时额外返回 `current` 供表单预填。

## op

| op | 写 | 说明 |
|---|---|---|
| `about` | 否 | 使用说明与配置路径 |
| `probe` | 否 | `{agent?, check_updates?}` 探测各 Agent 可用性、当前/已安装/可升级版本、托管状态与可选模型 `models`、工作模式 `modes`、权限 `permissions` |
| `runtime` | 否 | 读取设备 Node/npm 版本与路径、默认 Agent 与配置路径 |
| `agent_status` | 否 | `{agent?, check_updates?}` 读取单个 Agent 的版本/可升级版本与 Node 版本 |
| `config_get` | 否 | `{agent?}` 当前配置总览（API Key 只显示状态、env 只显示键名；指定 agent 时返回 `current` 预填值） |
| `config_set` | 是 | 模型配置（api_key/base_url/model/reasoning_effort/context_window/mode/permission_mode/clear_api_key）与高级配置（command/args/model_args/env/workdir/timeout_ms/npm_*/install_command/set_default） |
| `install` | 是 | `{agent, version?}` 安装到托管目录并写回命令 |
| `update` | 是 | `{agent, version?}` 更新托管目录中的命令 |
| `sessions` | 否 | `{agent?, limit?}` 读取 codebuddy/kimi/deepseek 最近 N（≤100）个历史会话（标题/工作区/模型/更新时间） |
| `session_get` | 否 | `{agent?, session_id}` 读取单个会话消息（最近 80 条、最多 110KB，截断标记；跳过 reasoning/think 与工具事件） |
| `run` | 是 | `{prompt, agent?, model?, session_id?, reasoning_effort?, mode?, permission_mode?, timeout_ms?}` 同步执行并返回 reply/text（超时上限 115s）；三个 Agent 传 session_id 时按历史会话 cwd 续聊并返回 session_* 元数据 |
| `job_start` | 是 | `{prompt, agent?, model?, session_id?, reasoning_effort?, mode?, permission_mode?, timeout_ms?, request_id?}` 提交异步长任务（默认 30 分钟、上限 60 分钟），立即返回 `{job_id, state, phase, started_ms, ...}`（含 mode/permission_mode）；`request_id` 幂等 |
| `job_get` | 否 | `{id}` 查看任务快照（`state/phase/elapsed_ms/timeout_ms/cancel_requested/output_bytes/last_output_ms/progress`），成功时合并 `reply/text/session_*` 结果 |
| `job_list` | 否 | `{active_only?}` 列出任务，返回 `{items,total,active}`（运行中优先、按开始时间倒序，最多 64 条） |
| `job_cancel` | 是 | `{id}` 请求取消，终止 CLI 进程组并置 `phase=cancelling`，任务随后进入 `cancelled` |
