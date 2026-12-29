# 设备编程 Agent 部署配置与插件 IDE 智能开发平台设计

> 范围：修复/增强 `rtunnel-agent` 的 `coding-agent` 插件（编程 Agent 的安装、更新、配置与界面），
> 以及 `rtunnel-relay` 插件开发 IDE（设备 + 编程 Agent 选择、模板生成、开发/调试/验证/编译/打包/
> 发布/部署流水线、提示词库与自演化）。只改 libhv（rtunnel）仓库。
>
> 目标环境：relay `https://192.168.1.133:9443`，设备 `d843aee615cd`（x86_64，`enplus`）。
> 默认编程 CLI：`codebuddy-code`、`deepseek-harness`（`dsh`/`@deepseek-ai/dsh`）、`kimi`。

## 1. 目标与边界

### 1.1 目标

1. **设备端编程 Agent 可部署可运维**：`coding-agent` 不只“探测 + 执行”，还要负责默认三个编程 CLI
   （codebuddy-code / deepseek-harness / kimi）的安装、更新、配置、状态展示，全部在插件页面完成，
   不需要 root、不需要登录设备终端。
2. **IDE 可选目标设备与 Agent 类型**：插件 IDE 的 AI 辅助不再只能走全局 AI 助手配置，用户可以明确选择
   “哪台设备 + 该设备上的哪种编程 Agent（+ 模型）”，由 relay 经 `rtunnel-agent` 调用设备端
   `coding-agent` 完成 AI 生成、开发、调试。
3. **IDE 具备完整插件工程流水线**：从自然语言需求出发，自动完成：
   需求 → spec/模板 → 源码实现 → 静态验证 → 编译（真实 .so）→ 修复循环 → 打包 → 发布到插件中心 →
   部署到设备。每一步都有事件、状态、产物和错误信息。
4. **提示词库落库并持续演化**：各阶段提示词作为版本化记录存数据库，可编辑、激活、对比、统计成功率；
   失败/成功记录作为下一轮“提示词提炼”的输入，由设备编程 Agent 产出新版本提示词，保存备用；
   新版本激活后立即被后续流水线使用，形成“运行 → 记录 → 提炼 → 验证 → 激活”的闭环。
5. **安全可审计**：设备调用继续走现有权限（`device.plugin.read/write`）、设备归属校验与审计；
   编译在 relay 本地受限环境执行；发布/部署复用现有插件中心校验、签名、权限与审计。

### 1.2 非目标

- 不在 relay 本机新增 CLI provider；设备编程 Agent 仍由第三路 `agent-plugin` 承载。
- 不引入新的数据库或消息队列；复用 admin sqlite 与现有后台线程池 `d.spawn`。
- 不改变插件 ABI；不引入插件间共享 C++ 类型。
- 不实现任意 shell 执行接口；安装命令只执行预设 npm 或管理员显式配置的 `install_command`。
- 不做多租户共享的全局编译缓存；每次编译使用独立临时目录，产物按项目保存。

## 2. 现状与问题

| 现状 | 问题 |
|---|---|
| `coding-agent` v1.0.1 只有 `about/probe/config_get/config_set/run` | 只能探测和跑已经装好的 CLI；不能安装/更新 |
| 预设 `deepseek` 命令是 `deepseek-harness`，实际包提供 `dsh` | 设备上 `available=false`，需要手动改配置 |
| 预设 `kimi` 依赖 PATH 上有 `kimi`，实际装在用户目录 | 设备 `rtunnel` 用户不可见，无法直接使用 |
| IDE `/api/v1/plugin-ide/ai` 只读全局 AI profile | 不能在 IDE 内选择设备和 Agent 类型，也不能按项目/任务隔离 |
| IDE 只有 generate/refine spec 与模板骨架 | 没有 develop/verify/compile/publish/deploy 全流程；源码实现仍靠外部手工 |
| IDE 提示词硬编码在 `api_plugin_ide.cpp` | 无法积累、版本化、按成功率迭代 |
| 插件发布/部署只有 HTTP 导入路径 | IDE 产物无法一键进入插件中心并下发设备 |

## 3. 总体架构

```
管理台 插件 IDE（PluginIdePane.vue）
  ├─ 目标选择：设备 devid + 编程 Agent 类型(codebuddy/kimi/deepseek) + 模型
  ├─ AI 辅助（generate/develop/debug）
  ├─ 一键流水线（generate→develop→verify→compile→publish→deploy）
  └─ 提示词库（查看/编辑/激活/运行记录/AI 提炼）
        │ HTTP /api/v1/plugin-ide/*
        ▼
relay admin 后端
  ├─ 目标解析：target → agent-plugin profile（复用 aiAgentPluginComplete）
  ├─ 提示词服务：plugin_ide_prompts（DB 版本化/激活/统计）+ 内置种子
  ├─ 流水线引擎：plugin_ide_jobs + 后台线程 + 项目事件
  ├─ 静态验证：spec/source 规则检查
  ├─ 编译服务：嵌入式插件 SDK + g++ → lib<id>.so
  ├─ 发布核心：复用 plugin commit（校验/签名/DB）
  └─ 部署核心：复用 plugin deploy（tasks + 调度器）
        │ SYSOP_REQ / SYSOP_INFO（>32KB gzip）
        ▼
rtunnel-agent 插件宿主 → coding-agent 插件
  ├─ probe / config_get / config_set
  ├─ install / update（npm --prefix / install_command）
  └─ run → codebuddy-code / kimi / dsh（deepseek-harness）
```

## 4. 设备端：coding-agent 部署与配置

### 4.1 托管预设与包来源

默认四个 Agent，其中前三个为“可安装/可更新”的托管预设：

| 预设名 | 显示 | 默认命令 | npm 包 | bin | 默认参数模板 |
|---|---|---|---|---|---|
| `codebuddy` | CodeBuddy Code | `codebuddy-code` | `@tencent-ai/codebuddy-code` | `codebuddy-code` | `--print --output-format json {prompt}`（运行时归一，保留会话记录） |
| `kimi` | Kimi Code | `kimi` | `@moonshot-ai/kimi-code` | `kimi` | `{extra} --output-format stream-json --prompt {prompt}` |
| `deepseek` | DeepSeek Harness | `dsh` | `@deepseek-ai/dsh` | `dsh` | `-p {prompt}` |
| `custom` | 自定义 | （空） | — | — | `-p {prompt}` |

- 别名：`codebuddy-code`→`codebuddy`，`deepseek-harness`/`dsh`→`deepseek`（仅 install/update/config_set 入口做归一）。
- 兼容旧配置：已保存的 `agents.dsh` 保留不删，不自动迁移用户手工配置。
- 托管安装目录：`<plugin_data_dir>/agents/<agent>/`（`npm --prefix`），无需 root。
- 安装后的可执行文件解析优先于系统 PATH：`<prefix>/node_modules/.bin/<npm_bin>`；同时把该 bin 目录加入
  该 Agent 运行时 `PATH` 前缀，保证 CLI 子进程也能找到自身依赖。

### 4.2 配置模型（config.json schema=3，兼容 schema=1/2）

```json
{
  "schema": 3,
  "default_agent": "codebuddy",
  "max_output_bytes": 65536,
  "agents": {
    "codebuddy": {
      "command": "/opt/data/.../coding-agent/agents/codebuddy/node_modules/.bin/codebuddy-code",
      "args": ["--print", "..."],
      "model_args": ["--model", "{model}"],
      "model": "custom-local:hy4flash",
      "api_key": "（仅存盘，不回显）",
      "base_url": "https://api.example.com/v1",
      "reasoning_effort": "high",
      "context_window": "400k",
      "mode": "cli",
      "permission_mode": "acceptEdits",
      "env": {"PATH": "..."},
      "workdir": "/tmp",
      "timeout_ms": 115000,
      "npm_package": "@tencent-ai/codebuddy-code",
      "npm_bin": "codebuddy-code",
      "install_command": "",
      "managed": true,
      "installed_version": "2.191.5",
      "installed_path": "/opt/data/.../node_modules/.bin/codebuddy-code",
      "installed_at": 1798097000000
    }
  }
}
```

- 新增字段均可选：`npm_package`（≤200）、`npm_bin`（≤100）、`install_command`（≤1000，可含
  `{prefix}`、`{version}`、`{package}` 占位）、`managed`、`installed_version`、`installed_path`、
  `installed_at`。`config_set` 可修改 `npm_package/npm_bin/install_command`，安装状态只由 install/update 写。
- 模型配置字段：`api_key`/`base_url`/`reasoning_effort`/`context_window`/`mode`/`permission_mode`（均可选，`api_key` 不回显、`config_get` 只返回 `api_key_status`）。
  **工作模式 `mode` 与执行权限 `permission_mode` 是两个独立维度**：前者决定 Agent 组合（工具/系统提示词/工作流，如 DeepSeek `standard` 33 工具直调 vs `ptc` 仅 `run_code`，CodeBuddy `cli/ptc/minimal/create`，Kimi 无预设），
  后者只决定沙箱/审批（CodeBuddy `--permission-mode`/`-y`、Kimi `-y/--auto/--plan`、DSH `DSH_PERMISSION_MODE`）；两者可同时指定任意组合，互不别名。
  codebuddy 运行时写入 `CODEBUDDY_API_KEY/CODEBUDDY_BASE_URL` 与 `--model/--effort/--context-window/--tool-mode/--permission-mode`（`ptc`/`minimal` 额外设置 `CODEBUDDY_CODE_MODE_ENABLED=1`，模型未声明 `code_mode` 时 CLI 回退标准模式）；
  kimi 填了 API Key/Base URL/推理强度时在 `<data>/agents/kimi/home/config.toml` 生成隔离配置（`KIMI_CODE_HOME`）并追加 `-y/--auto/--plan`；
  dsh 写入 `DEEPSEEK_API_KEY/DEEPSEEK_BASE_URL/DSH_PERMISSION_MODE`，隔离 `DSH_HOME`；默认走 `dsh --profile sdk-preset --patch <每次运行独立补丁>` 的 SDK JSON-RPC（stdio）：
  补丁写 `agent-preset-registry.config.default=<mode>` 与 `agent-default-model` 的模型/推理强度，工作模式决定预设；`run` 走 initialize → (session/resume) → session/query → session.event 折叠到 idle → shutdown，
  续聊经 `session/resume` 传 `permissionMode` 应用当前权限（历史会话沿用日志记录的预设）；显式配置了其它 `--profile` 时保留旧 CLI 路径。
  默认参数仍为 `--profile headless {prompt}`（v2 旧默认加载时自动迁移，不动用户自定义参数）；SDK 路径忽略其中的 `headless`/`{prompt}`/`--json`/`--session-id`。
- 已有 `env` 仍按“配置覆盖进程环境”合并；安装状态不改变用户显式设置的 env（只在解析命令时自动补全
  managed bin 到 PATH）。

### 4.3 ops 设计

| op | write | timeout_ms | 参数 | 返回/说明 |
|---|---|---|---|---|
| `about` | 否 | 5000 | — | 使用说明（含安装/更新/配置/调用路径） |
| `probe` | 否 | 20000 | — | 每个 Agent 的 available/resolved/version/installed_version/managed/install_package |
| `config_get` | 否 | 5000 | — | 配置总览（env 只回键名），含安装字段 |
| `config_set` | 是 | 5000 | agent, api_key, clear_api_key, base_url, model, reasoning_effort, context_window, mode, permission_mode, command, args, model_args, env, workdir, timeout_ms, max_output_bytes, set_default, npm_package, npm_bin, install_command | 保存配置（原子写 0600） |
| `install` | 是 | 300000 | agent, version? | 未安装则安装；已安装则提示并可改用 update；返回版本/路径/输出摘要 |
| `update` | 是 | 300000 | agent, version? | 重新安装最新/指定版本并原子更新配置中的命令路径 |
| `run` | 是 | 120000 | prompt, agent?, model?, timeout_ms? | 执行 CLI，解析为文本 reply |

安装/更新实现：

1. 归一化 agent 名，读取配置；找不到 agent 且不是预设名时报错并列出可用项。
2. 来源选择：`install_command` 非空则用 `/bin/sh -c <渲染后的命令>` 执行（管理员显式配置）；
   否则使用 `npm install --prefix <prefix> --no-fund --no-audit --loglevel=error <package>@<version>`。
   `version` 缺省 `latest`；`npm` 解析优先 `env.PATH`，其次常见路径 `/usr/local/lib/node_v24/bin`、
   `/usr/local/bin` 等；找不到 npm 返回明确错误。
3. 成功后定位 `<prefix>/node_modules/.bin/<npm_bin>`（或 `install_command` 约定的路径），检查可执行，
   执行 `--version` 获取版本（失败则用 `requested version`/空）。
4. 更新 AgentCfg：`command=安装路径`、`managed=true`、`installed_path/version/at`，保留 args/model/env 等。
   保存失败时返回错误，不落半截配置。
5. 失败：返回 stderr/stdout 尾部（UTF-8 截断 ≤500 字）、退出码/超时信息，不修改现有配置。
6. 结果 JSON 控制长度，避免超过 SYSOP 输出上限（捕获输出仍限制 2MB，返回只回摘要）。

### 4.4 探测与解析规则

- `resolveAgentCommand(agent, cfg, env)`：先看 managed 安装路径（若存在且可执行），再看
  `cfg.command`（绝对路径或 PATH）；PATH = managed bin 目录 + 合并后的 env.PATH + 默认系统路径。
- `probe` 对每个 Agent 执行版本探测（3s 超时），返回安装来源与版本；安装后刷新即可看到 updated 版本。
- `run` 使用同一解析函数，保证安装后不用手工改 command。

### 4.5 界面（kUi schema_version=6）

「编程 Agent」页签外层用 `el-tabs` 按 Agent 分页（总览 / codebuddy / kimi / deepseek / custom），
每个 Agent 页签内再用二级 `el-tabs` 组织五个分区：
**会话 / 版本与状态 / 安装 / 更新 / 高级配置**。codebuddy / kimi / deepseek 的会话为 `harness_chat`
会话工作台；custom 的测试表单归会话，包装器配置与当前配置归高级配置。

1. **总览**：运行环境（Node/npm）与各 Agent 版本表（当前/已安装/可升级版本与安装包）。
2. **会话**（harness_chat，codebuddy / kimi / deepseek）：左侧最近 100 个历史会话（标题/工作区/相对时间），
   点击通过 `session_get` 加载消息流；底部输入框可临时选择模型/规格/权限并发送，新会话直接 `run`，
   历史会话带 `session_id` 续聊（沿用会话录制时的 cwd）；右上角「配置」抽屉用 `config_fields`
   读写 `config_get`/`config_set`；品牌/产品名/占位与空态文案由卡片 schema 字段按 Agent 提供。
   - deepseek：插件内嵌 Node 脚本解析 dsh 多帧 zstd jsonl 与投影缓存，只列 `session-` 前缀根会话；`--session-id` 续聊。
   - codebuddy：读取 `$CODEBUDDY_CONFIG_DIR`（或 `~/.codebuddy`）`projects/<cwd>/<sid>.jsonl`，列表读文件头、
     消息从尾部按块限量读取；运行时归一 `--output-format json` 并去掉 `--no-session-persistence`，`--resume` 续聊。
   - kimi：读取 `$KIMI_CODE_HOME`（或 `~/.kimi-code`）`state.json` 与 `agents/main/wire.jsonl`；
     `--output-format stream-json`，`--session` 续聊，`session.resume_hint` 取 session_id。
   - custom：会话分区为测试表单（run）。
3. **版本与状态**（kv，load=agent_status）：当前版本 / 已安装版本 / 可升级版本 / Node 版本等。
4. **安装 / 更新**（form, submit=install/update, write, confirm）：按 Agent 固定目标，version 留空为 latest。
5. **高级配置**：命令与运行参数（form, submit=config_set，直接展开）与当前配置（table, load=config_get）：
   显示当前模型、权限、版本等；custom 为包装器配置（命令/参数/默认模型）与当前配置表。

所有卡片沿用既有 Element Plus 渲染器，不新增页内滚动；表格分页由 schema 渲染器统一处理。

## 5. Relay 插件 IDE：目标选择与智能开发

### 5.1 目标设备与编程 Agent 选择

- IDE 请求新增可选 `target`（扁平参数兼容）：`devid`、`agent`（设备上 coding-agent 的 Agent 名，
  如 `codebuddy`/`kimi`/`deepseek`）、`model`、`timeout_ms`。
- 解析优先级：
  1. 请求带 `devid`：构造临时 `AiProfile`（is_agent=true, provider=agent-plugin,
     agent_plugin=coding-agent, agent_op=run, agent_write=true, agent_devid=devid,
     agent_type=agent, model=model），权限与归属仍由 `aiAgentPluginComplete` 按请求身份快照校验；
  2. 未带 `devid`：沿用全局 AI profile（兼容现有行为）。
- `/api/v1/plugin-ide/targets?devid=xxx`：返回当前账号可见设备列表（devid/online/name）以及所选设备
  coding-agent 的 Agent 列表（来自 `probe`/配置：name/available/version/model/models/command；
  `models` 为该 Agent 可选大模型 `[{label,value}]`，前端模型下拉用）。设备离线或
  插件不可用时仍返回设备列表并标记原因，前端提示。
- 调用审计：`ai.agent.plugin` 记录 target 设备与 `coding-agent/run`；`plugin.ide.ai` 记录使用阶段与模型。

### 5.2 提示词库

#### 5.2.1 数据表

`plugin_ide_prompts`：id, stage, name, version, status(active/draft/archived), content, description,
variables_json, tags_json, source(builtin/user/ai), parent_id, use_count, success_count, fail_count,
avg_ms, last_used_ms, created_by, created_ms, updated_ms。

`plugin_ide_prompt_runs`：id, prompt_id, prompt_version, stage, project_id, devid, agent, model, ok,
error, duration_ms, feedback, notes, created_by, created_ms。

- 每个 stage 默认一个 active 版本；首次启动/首次访问时把内置提示词写入 DB（source=builtin）。
- 运行记录用于统计：每次 AI 调用写一条 run；结束时更新 prompt 的 use/success/fail/avg_ms。
- 版本：修改内容通过新建版本（或 PATCH 仅用于草稿/激活版本热修）；`iterate` 自动生成 version+1。

#### 5.2.2 阶段与内置提示词

| stage | 用途 | 输出约定 |
|---|---|---|
| `generate` | 自然语言 → 完整 spec + 需求/ops/ui/验证 | `{summary,notes,spec}` |
| `develop` | 骨架 + spec → 完整插件源码 | `{summary,notes,spec:{source, ...}}`，保留 kOps/kUi 与导出符号，无 TODO |
| `debug` | 静态验证/运行错误 → 修复源码 | 同上，带 `{{error}}` 上下文 |
| `compile_fix` | 编译器错误 → 修复源码 | 同上，带编译 stderr 摘要 |
| `verify` | 审查 spec/source 完整性与风险（可选 AI 复核） | `{summary,notes,issues,spec?}` |
| `iterate` | 基于当前提示词、统计与近期失败案例提炼新提示词 | `{summary,content,variables?}` |

模板变量：`{{intent}}`、`{{error}}`、`{{kind}}`、`{{plugin_id}}`、`{{stage}}`；标准 payload
（taxonomy/hosts/current_spec/limits）继续由后端注入 user 消息，提示词只描述“怎么做/必须遵守的规则”。
内置提示词从现有 `ideAiSystemPrompt()` 拆分，避免两份规则漂移：generate 复用完整规则；其余阶段引用同一
spec 约束摘要。

#### 5.2.3 提示词迭代提炼

`POST /api/v1/plugin-ide/prompts/iterate`：
1. 读取 stage 当前 active 提示词、最近 N 条 run（成功/失败、错误摘要、耗时）和可选人工 guidance。
2. 用 `iterate` 提示词构造请求，经所选设备编程 Agent 生成新提示词文本。
3. 解析 `{summary, content}`，插入新版本（status=active 或 draft，由 `activate` 决定），
   parent_id 指向旧版本，source=ai；写审计 `plugin.ide.prompt.iterate`。
4. 记录 iterate 运行记录；返回新版本与统计对比。
5. `GET /api/v1/plugin-ide/prompts/runs` 提供运行记录；前端提示词库展示成功率、使用次数、最近错误。

保护：内容长度限制 64KB；AI 输出非法/空则报错不落库；同一 stage 同一时刻只允许一个 active。

### 5.3 分阶段能力与开发流水线

`POST /api/v1/plugin-ide/projects/:id/pipeline` 创建异步作业（`plugin_ide_jobs`），返回 job_id；
后台线程顺序执行所选阶段，每阶段写 job result_json（阶段状态/耗时/错误/产物）与项目事件
（`pipeline.start`、`ai.generate`、`ui.load_skeleton`、`project.update`、`ai.develop`、`project.verify`、
`project.compile`、`project.publish`、`project.deploy`、`pipeline.done`）。

默认阶段序列：

1. **generate**：若项目 spec 无有效 ops 或传入 intent，则用 active `generate` 提示词 + 设备 Agent 生成 spec；
   校验 normalizeSpec。
2. **skeleton**：`generateFiles` 生成模板，把骨架 source 写入当前 spec 作为 develop 输入
   （事件 `ui.load_skeleton`）。
3. **develop**：若 source 缺失/含 TODO/“未实现”，用 active `develop` 提示词 + 设备 Agent 生成完整源码；
   normalizeSpec 校验（source ≤256KB、导出符号存在）。
4. **verify**：静态检查（`plugin_ide_verify`）：
   - spec 校验、文件生成成功；
   - source 长度、无 TODO/未实现、包含 `rt_plugin_entry` 与 `RT_PLUGIN_INVOKE|rt_plugin_invoke`、`rt_plugin_free`；
   - include 白名单（标准库 + `rt_plugin.h/plugin_meta_generated.h/rt_plugin_json.hpp/cpputil/json.hpp`）；
   - 可选 AI verify 提示词复核（输出 issues 写入结果，不直接阻断除非配置）。
5. **compile**：嵌入式 SDK 编译为 `lib<id>.so`（见 5.4）。失败则进入 compile_fix 循环：
   使用 active `compile_fix`（或 `debug`）提示词，把编译器 stderr 摘要作为 `{{error}}` 发送设备 Agent，
   要求返回修复后的完整 source；重复 verify+compile，最多 `max_fix` 次（默认 2），超限作业失败并保留日志。
6. **package**：把 `lib<id>.so` + `plugin.json` + `README.md` 打成插件包并保存构建产物
   （`<state_dir>/ide_builds/<project_id>/<version>/<arch>/`），记录 sha256/大小。
7. **publish**（可选，需 `plugin.publish`/`plugin.write`）：以 `plugins/_incoming/<kind>/<随机>` 写入
   `lib<id>.so`，构造 v2 元数据与 README，调用插件中心 commit 核心完成校验/签名/入库/状态
   （direct 权限直发 published，否则 pending）；事件记录状态与版本。
8. **deploy**（可选，需 `plugin.write` 且已发布）：复用插件中心部署核心为 `deploy_devids` 创建 tasks，
   记录 batch_id/created/skipped；调度器后续推包安装。

阶段可裁剪：请求 `stages` 只跑指定阶段（如只 generate/develop 或从 verify/compile 重跑）；每阶段开始前
检查前序结果是否满足（例如无 spec 不能 compile），不满足报错并停止。

作业状态：`queued → running → succeeded/failed/canceled`；`GET /api/v1/plugin-ide/projects/:id/pipeline`
列表最近作业，`GET /api/v1/plugin-ide/pipeline/:job_id` 查看详情；每个阶段在 job.result_json.stages 里
记录 `{name,status,started_ms,finished_ms,error,detail}`。

### 5.4 编译服务

- 编译依赖 4 个 SDK 文件：`rt_plugin.h`、`rt_plugin_json.hpp`、`cpputil/json.hpp` 与按项目生成的
  `plugin_meta_generated.h`（仅声明 `rt_plugin_meta_<id>` 结构体，字段来自 spec.plugin）。
- 前三个文件在构建期嵌入 relay 二进制（CMake 生成 `ide_sdk_embedded.h`，raw string 存储），
  运行时写入每次编译的临时目录，保证 relay 单文件自更新后仍可编译。
- 编译命令：`g++ -std=c++11 -shared -fPIC -O2 -fvisibility=hidden -Wl,--gc-sections
  -I <tmp>/sdk -o lib<id>.so src.cpp`；本机编译器按 `RTUNNEL_IDE_CXX`、`g++`、`c++` 查找；
  跨架构可设置 `RTUNNEL_IDE_CXX_ARMV7L`、`RTUNNEL_IDE_CXX_AARCH64` 或 `RTUNNEL_IDE_CXX_X86_64`，
  未配置时查找仓库约定的 MP135 工具链或 PATH 中对应的交叉编译器；找不到明确报错。
  交叉工具链须提供 `libstdc++.a` 和 `libgcc.a`；缺失时停止编译和打包，不交给 AI 改源码，也不改为动态链接。
- 安全：不经过 shell（argv 直传）；源文件 include 白名单校验；临时目录随作业清理；
  编译超时（30s）与输出截断；编译产物落盘前验证 ELF 存在与架构（与请求 arch 匹配）。
- arch 判定：显式请求优先；Agent 流水线默认按编程设备上报架构，其他情况按 spec.plugin.arch；
  配置为 `all` 且无设备架构时使用 Relay 本机架构。Relay 插件只能安装本机架构产物。

### 5.5 发布/部署复用

- 将 `handlePluginCommit` 的核心逻辑抽取为 `pluginCommitCore(d, actor, req, out, status, err)`
  （参数与现有 `/api/v1/plugins/commit` 一致），HTTP handler 与 IDE 发布都调用它，避免两套元数据校验。
- 将 `handlePluginDeploy` 的核心逻辑抽取为 `pluginDeployCore(d, actor, req, out, status, err)`，
  IDE 部署与现有部署接口共用 tasks/审计逻辑。
- IDE 发布构造的 `plugin.json` 来自 spec.plugin（schema=2、id/kind/name/version/arch/description/
  type/category/tags/keywords/license/host_min/changelog/publisher），README 来自 `generateFiles` 的
  `README.md`；若 spec 未填 publisher 则按现有 commit 规则从请求/开发者成员自动推断。
- 编译产物与项目下载包分离：项目包继续是源码工程（带 docs/scripts），发布包是插件中心标准三件套。

### 5.6 API 汇总

| 方法 | 路径 | 权限 | 说明 |
|---|---|---|---|
| GET | `/api/v1/plugin-ide/targets?devid=` | plugin.read | 设备列表 + 所选设备 Agent 列表 |
| POST | `/api/v1/plugin-ide/ai` | plugin.read + ai.chat | 支持 target/devid/agent/model/stage/error，沿用 generate/refine |
| POST | `/api/v1/plugin-ide/verify` | plugin.read | 对提交的 spec 做静态验证（可带 compile） |
| GET | `/api/v1/plugin-ide/prompts?stage=` | plugin.read | 提示词列表（含统计） |
| POST | `/api/v1/plugin-ide/prompts` | plugin.publish\|plugin.write | 新建提示词版本 |
| PATCH | `/api/v1/plugin-ide/prompts/:id` | plugin.publish\|plugin.write | 编辑内容/描述/状态 |
| POST | `/api/v1/plugin-ide/prompts/:id/activate` | plugin.publish\|plugin.write | 激活为 stage 当前版本 |
| DELETE | `/api/v1/plugin-ide/prompts/:id` | plugin.publish\|plugin.write | 删除（至少保留 active） |
| GET | `/api/v1/plugin-ide/prompts/runs?stage=&project_id=` | plugin.read | 运行记录（分页） |
| POST | `/api/v1/plugin-ide/prompts/iterate` | plugin.read + ai.chat | 调设备 Agent 提炼新提示词版本 |
| POST | `/api/v1/plugin-ide/projects/:id/pipeline` | plugin.publish\|plugin.write | 启动流水线作业 |
| GET | `/api/v1/plugin-ide/projects/:id/pipeline` | plugin.read | 某项目流水线列表 |
| GET | `/api/v1/plugin-ide/pipeline/:job_id` | plugin.read | 作业详情/进度 |
| POST | `/api/v1/plugin-ide/projects/:id/compile` | plugin.read | 单独编译并保存产物 |
| POST | `/api/v1/plugin-ide/projects/:id/publish` | plugin.publish\|plugin.write | 单独编译+发布 |
| POST | `/api/v1/plugin-ide/projects/:id/deploy` | plugin.write | 部署已发布版本到设备 |

> 所有写操作写审计；所有异步/耗时的 AI/流水线操作在后台线程执行，HTTP 不阻塞。

### 5.7 数据库

新增三张表（`db_schema.cpp` 中 `CREATE TABLE IF NOT EXISTS`，老库自动迁移）：
`plugin_ide_prompts`、`plugin_ide_prompt_runs`、`plugin_ide_jobs`（字段见 5.2.1、5.3）。
索引：prompts(stage,status,updated_ms)、prompt_runs(stage,created_ms)、jobs(project_id,id)。

### 5.8 前端界面

1. **设备编程 Agent 配置（会话输入区按钮 + 抽屉）**：
   - 目标配置收进 `el-drawer`（「配置设备编程 Agent」），由会话输入区上方的「配置编程 Agent」按钮弹出；页面顶部工具栏只保留「我的项目」「开发任务」和「更多工具」菜单（新建会话/规范与模板检查/三类宿主框架/提示词库），会话卡片头部保留「开发历史」和「放大会话」。页面不保留单独的 AI 辅助开发卡片与目标摘要，以节省空间。
   - 抽屉内 `el-form`：设备 el-select（/api/v1/plugin-ide/targets 设备列表，显示在线状态）、
     Agent 类型 el-select（选中设备后加载该设备 coding-agent 的可用 Agent，显示版本/可用）、
     模型 el-select（可选，filterable/clearable/allow-create，选项来自 targets 返回的 Agent `models`；清空则用 Agent 默认模型，切换 Agent 时重置为该 Agent 默认模型），以及刷新设备/Agent 与 Agent 探测信息 `el-descriptions`。
   - 选择状态按登录账号保存到数据库 `user_prefs`（key `plugin_ide_target`，JSON：devid/agent/model），接口 `GET/PUT /api/v1/plugin-ide/target`（需要 plugin.read；PUT 校验设备在当前账号授权范围内，写审计 `plugin.ide.target`）；再次打开 IDE 或刷新页面时自动恢复并重新拉取该设备的 targets，多账号互不共享；若保存的设备已不在当前账号可见设备列表里则自动清空并保存。调用 /plugin-ide/ai 与流水线时带 devid/agent/model。
2. **智能编程会话**：
   - 首屏是「智能编程会话」卡片：自然语言输入 + 多图粘贴（去重、保留首次出现顺序）+ 唯一发送按钮；提交后自动
     创建项目并启动异步任务，后续轮次在同一项目继续。会话卡片可放大到主内容区。
   - 目标架构、编译失败最多修复次数、AI 审查、是否发布/部署等选项在「规范与模板检查」抽屉和构建选项里，不占首屏。
   - 只填开发需求即可启动，元数据必填项未填完不拦截：前端先创建占位草稿项目（合法最小 spec，插件 id
     `ide-draft-*`），由流水线 generate 阶段用设备编程 Agent 生成完整方案并回写到项目和表单；元数据完整时先静默保存草稿。
     调用 pipeline 接口；轮询作业详情。
   - 卡片内用表格展示阶段状态（等待/运行/成功/失败）+ 错误 + 产物（包 sha、
     发布版本/状态、部署 batch），完成后刷新项目与开发历史。
3. **提示词库**：
   - 「更多工具」菜单打开 el-drawer，页签「提示词」与「运行记录」。
   - 提示词表（el-table + el-pagination 每页 10 行，禁止页内滚动）：stage/name/version/status/source/
     使用次数/成功率/更新时间；操作：查看编辑（el-dialog + textarea + save）、激活、删除。
   - 「AI 提炼新版本」按钮：选 stage + guidance，调用 iterate，返回后刷新并提示新版本号。
   - 运行记录表：时间/stage/项目/设备/Agent/模型/结果/耗时/错误摘要。
4. 规则：只用 Element Plus；不写页内二次滚动；不使用 setInterval（轮询用现有共享轮询工具或
   组件内可清理的 timeout）；改完跑 `npm run check:ui` 与构建。

### 5.9 自演化闭环

1. 每次 AI 调用写入 `plugin_ide_prompt_runs` 并更新 prompt 统计。
2. 流水线的 verify/compile 结果决定成功/失败，作为该次 AI 调用的真实反馈（compile_fix 次数越少越好）。
3. 用户或定时触发 `prompts/iterate`：把当前提示词 + 近期失败样本/错误摘要交给设备编程 Agent，
   生成新提示词版本（draft/active）。
4. 新提示词激活后进入下一次流水线；运行记录可对比版本成功率，低效版本可归档/删除，实现积累。

## 6. 兼容性与迁移

- `coding-agent` 版本升到 `1.1.0`；旧 config.json（schema=1）可直接加载，新字段缺省；旧 `dsh`
  条目保留。新插件需重新发布并部署到设备。
- 现有 `/api/v1/plugin-ide/ai` 请求（mode/intent/kind/spec）保持兼容；不传 target 时走全局 AI profile。
- IDE 已有项目/事件/下载/回放接口与数据不变，流水线事件追加在原有事件序列中。
- DB 只新增表，不改旧表结构；旧库启动自动建表。

## 7. 安全与权限

- 设备目标调用：设备归属（含租户）+ `device.plugin.read` + 写调用 `pluginWritePerm`；后台线程使用
  请求身份快照（`AdminActor`），不读 thread_local。
- 安装/更新：不接受任意 shell 字符串来自 AI；只有管理员经 config_set 写入的 `install_command` 才执行，
  默认 npm 参数固定、无 shell 拼接；prefix 限定在插件 data_dir 下、agent 名白名单校验。
- 编译：argv 直传、include 白名单、受限超时/输出截断、临时目录隔离；编译产物只用于插件中心标准流程。
- 发布/部署：复用插件中心权限（`plugin.publish/write`）、开发者归属校验、v2 元数据校验、签名与审计。
- 提示词库：内容与变量长度限制；iterate 输出需通过结构校验才落库；写操作审计。

## 8. 验证方案

1. **本地接口 e2e**（新增 `rtunnel/tests/plugin_ide_platform_e2e.py`）：
   - coding-agent `install/update`（fake npm/install_command 生成可执行文件 → probe available →
     config 更新 → run 成功）、失败路径不破坏原配置；
   - `/plugin-ide/targets` 返回设备与 Agent；`/plugin-ide/ai` 带 target 经设备 fake CLI 生成 spec；
   - 提示词库种子、列表、编辑、激活、运行统计、iterate 生成新版本；
   - 流水线 generate→develop→verify→compile（真实 g++）→publish；错误注入触发 compile_fix 修复循环；
   - 权限失败（无 plugin.write/无 ai.chat/无权限设备）与审计记录。
2. **回归**：`plugin_ide_api_test.py`、`agent_plugin_ai_e2e.py`、`plugin_platform_api_test.py`、
   `plugin_host_test`、`npm run check:ui` + `npm run build`。
3. **真实环境**：发布 relay/plugin → 133 自更新 → 设备部署 coding-agent 1.1.0 → probe 展示
   codebuddy/deepseek（dsh）状态、kimi 安装或探测 → 用设备 codebuddy 在 IDE 跑一个插件项目流水线
   （至少 generate → develop → verify → compile，发布/部署按权限验证）→ 提示词运行记录与统计 →
   Playwright 桌面+手机截图逐张审阅目标选择/提示词库/流水线界面。
