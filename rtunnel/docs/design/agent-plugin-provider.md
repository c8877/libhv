# 第三路：Agent 插件承载编程 Agent（详细方案，本地文档）

> 目标：解决「relay 的 IDE / AI 助手如何调用设备端编程 Agent（codebuddy-code / kimi /
> deepseek-harness / dsh）」的问题；前两条路（relay 本机 CLI provider、relay shell）已分别
> 受限于运行用户环境与交互通道，本方案走第三路：**设备端 Agent 插件 + relay 通用 agent-plugin
> provider**。
> 范围：只改 libhv（rtunnel）仓库；目标环境 https://192.168.1.133:9443 与设备 d843aee615cd。

## 1. 背景与约束

1. relay 通道：
   - AI 助手模型调用入口是 `aiModelSend`（ai_chat.cpp），上层有 AI 对话、连通性测试、
     表单辅助（ai_assist.cpp）、插件 IDE AI（api_plugin_ide.cpp）。
   - 现有 provider 只有 `http`（OpenAI 兼容）与 `cli`（relay 本机子进程）。
   - relay 到设备的通用能力是插件调用：`plugin_call`（读）/ `plugin_call_write`（写），
     经 `RelayFacade::startSysopQuery` 发 `SYSOP_REQ` 帧，结果走 `SYSOP_INFO`。
2. 设备端约束：
   - agent 以 `rtunnel` 用户运行，需要 root 的操作走 `rtunnel-agent-root`（本方案不需要 root；
     执行编程 CLI 只需 `rtunnel` 可执行对应命令）。
   - 单帧 `SYSOP_REQ` / `SYSOP_INFO` payload 上限 32768 字节；响应 >24000 字节会 gzip，
     首字节 `0x01` 标记，解压上限 4MB；压缩后仍 >32000 字节会被替换为「结果过大」。
   - 插件 op 的 `timeout_ms` 由宿主钳制在 500..300000ms；relay 侧按插件声明的 `timeout_ms + 2s` 等待（上限 305s），前端数据通道按同样上限等待。
3. 安全：
   - 插件调用路由要求 `device.plugin.read`，写调用额外要求 `device.plugin.write`（或插件
     op 声明的 `perm`）；设备必须在当前账号授权范围（含租户）内。
   - 模型调用在独立后台线程执行，线程内 tl_actor 为空，权限判断必须用发起请求时的
     `AdminActor` 快照（`actorPermAllowed` + 设备归属校验），不能沿用 thread_local。
4. 元数据/发布/部署：
   - `plugin.json` schema 2：`publisher=official`，type/category 必须在索引字典中
     （本插件用 `type=tool`、`category=other`）；首次发布版本 1.0.0；后续修改必须递增并写 changelog。
   - CMake 必须调用 `rtunnel_add_plugin(agent coding-agent)`，否则配置期报错。
   - 构建/发布/部署统一走 `deploy/build.sh`、`deploy/build_plugins.sh`、`deploy/publish_plugins.sh`、
     relay 插件部署接口（写 tasks，调度器推包 + `plugin_install`）。

## 2. 总体架构

```
管理台 AI 助手 / 表单辅助 / 插件 IDE
        │  (同一套 openai-compatible choices[0].message 形状)
        ▼
relay aiModelSend ── kind=http ──> 上游 OpenAI 兼容接口
        │
        ├── kind=cli ──> relay 本机子进程（已有）
        │
        └── kind=agent ──> aiAgentPluginComplete()
                              │ 权限：AdminActor 快照 + 设备归属 + plugin 权限
                              │ 拼提示词：aiCliPrompt(messages)
                              │ relayCallPluginSync(devid, write, plugin, op, params)
                              ▼
                     RelayFacade::startSysopQuery → SYSOP_REQ（>32KB 自动 gzip 0x01）
                              ▼
                     rtunnel-agent handleSysopReq → plugin_call/_write → rtplug::call
                              ▼
                     coding-agent 插件（设备端）：
                       probe / config_get / config_set / about / run
                       run：读配置 → 解析命令/PATH/env → fork+exec CLI → 解析输出 → 截断
                              ▼
                     codebuddy-code / kimi / deepseek-harness / dsh / 自定义包装器
```

## 3. 设备端插件 `coding-agent`

### 3.1 元数据（plugin.json）

- id: `coding-agent`，kind: `agent`，version: `1.0.0`，arch: `all`
- name: `编程 Agent`；type: `tool`；category: `other`
- publisher: `official`；license: `BSD-3-Clause`；host_min: `1.6.0`；default_enabled: true
- description：在设备上执行编程 CLI（codebuddy-code/kimi/deepseek-harness/dsh 或自定义包装器），
  供管理台 AI 助手、表单辅助与插件 IDE 经 relay agent-plugin provider 调用。
- changelog：首次发布：配置/探测/执行编程 Agent，支持输出解析、超时、输出截断与自定义 env。

### 3.2 ops 与权限

| op | write | timeout_ms | 说明 |
|---|---|---|---|
| `about` | false | 5000 | 说明与使用指引（text） |
| `probe` | false | 20000 | 探测各 agent 命令是否可执行、路径与版本（只读，执行 `--version` 短超时） |
| `config_get` | false | 5000 | 返回当前配置表（env 只回键名不回值） |
| `config_set` | true | 5000 | 新增/修改某 agent 配置、默认 agent、超时、env、workdir 等 |
| `run` | true | 120000 | 执行指定 agent：参数 `prompt`（必填，≤256KB）、`agent`、`model`、`timeout_ms` |

- 写 op 未声明专用 `perm`，relay 侧按默认 `device.plugin.write` 鉴权；本地页可执行写调用
  （按现有 `plugin_call_write` 本地规则），但界面仍需写权限提示。
- 所有结果返回统一信封 `{ok:true,data:{...}}` / `{ok:false,error:"..."}`。

### 3.3 配置模型（插件 data_dir/config.json，0600）

data_dir 由宿主注入 `host->data_dir()`（设备上为 `/opt/data/etc/plugins/coding-agent`）。

```json
{
  "schema": 1,
  "default_agent": "codebuddy",
  "max_output_bytes": 12000,
  "agents": {
    "codebuddy": {
      "command": "codebuddy-code",
      "args": ["--print","--output-format","text","--tools","","--no-session-persistence","--max-turns","1","{prompt}"],
      "model_args": ["--model","{model}"],
      "model": "",
      "env": {"PATH": "..."},
      "workdir": "",
      "timeout_ms": 60000
    }
  }
}
```

内置预设（无配置文件时生效）：
- `codebuddy`: `codebuddy-code --print --output-format text --tools "" --no-session-persistence --max-turns 1 {prompt}`
- `kimi`: `kimi --prompt {prompt} --output-format text`
- `deepseek`: `deepseek-harness -p {prompt}`
- `dsh`: `dsh -p {prompt}`
- `custom`: 命令为空，由配置指定（默认参数 `-p {prompt}`）

参数模板规则：`{prompt}` / `{model}` 占位符替换；`model` 非空时才追加 `model_args`；
args 中没有任何 `{prompt}` 占位符时把 prompt 追加到末尾。配置保存时校验 agent 名、
command、args（JSON 数组或按行）、env 键值、workdir 存在性、timeout_ms 钳制 500..115000；
写文件用临时文件 + rename + 0600 原子替换。

### 3.4 执行细节

- 用 `fork` + `setpgid(0,0)` + `execve` 启动（自定义 env 时用合并后的 environ，解析出的绝对路径），
  stdin 重定向 /dev/null，stdout/stderr 双管道非阻塞 `poll` 并发读取，避免管道写满死锁。
- 超时：按配置/调用参数（≤115000ms），到期 `kill(-pid, SIGKILL)` 杀整个进程组并回收；
  返回 `{ok:false,error:"执行超时（N ms）"}`。
- 输出上限：捕获最多 2MB（超出继续排空但不再追加，标记截断）；解析回复后按
  `max_output_bytes`（默认 12000，最大 16000）按 UTF-8 边界截断，并最后保证整个 data JSON
  序列化 ≤22000 字节，避免超过 SYSOP 单帧上限。
- 输出解析：去 ANSI；纯文本；单 JSON（`choices[0].message.content` / `result` / `content` /
  `text` / `message`）；NDJSON（`assistant.message.content` / `delta` / `result`）。
- `run` 返回 `data`：`agent, command, model, reply, text, elapsed_ms, output_bytes, truncated`；
  relay AI 取 `reply` 作为模型回答。

### 3.5 界面（kUi，schema_version 3）

一个分组「编程 Agent」，四张卡片：
1. `text`（load: `about`，key: `text`）：用途与配置提示。
2. `table`（load: `probe`，data_path: `items`）：可用 CLI（agent/command/model/available/resolved/version）。
3. `form`（submit: `run`，write: true，show_result，result_path: text，result_meta）：
   执行 Agent（prompt/agent/model/timeout_ms），带 confirm。
4. `form`（submit: `config_set`，write: true）：修改 Agent 配置（agent/command/args/model_args/
   model/env/workdir/timeout_ms/set_default）。
5. `table`（load: `config_get`，data_path: `items`）：当前配置总览。

## 4. relay AI 新增 provider `agent-plugin`

### 4.1 类型与配置

- `ProviderDef.kind` 增加第三种 `"agent"`；预置：
  key `agent-plugin`，label「Agent 插件（设备端编程 CLI）」，无默认 endpoint/model，
  requires_key=false。
- `AiProfile` 增加（内存字段，不落库明文）：
  `is_agent, agent_devid, agent_plugin, agent_op="run", agent_write=true`，
  以及运行时身份 `actor(AdminActor), actor_label`（仅本次调用使用，不持久化）。
- 持久化复用 `aiProfileSave` 的 `advanced` JSON：
  `agent_devid/agent_plugin/agent_op/agent_write`；provider=agent-plugin 时 endpoint 为空、
  model 可选（传给插件 run 的 model 参数）。
- `ready()`：devid/plugin/op 均非空；`missing()` 明确缺设备/插件/操作。

### 4.2 配置接口

- `GET /api/v1/ai/config`：增加返回 `kind`（http/cli/agent）、`agent_devid`、`agent_plugin`、
  `agent_op`、`agent_write`；providers 目录含 agent-plugin。
- `PUT /api/v1/ai/config`：
  - 当 provider 为 agent-plugin：读取 `devid/plugin/op/write/model`（缺省沿用当前配置或
    provider 切换默认 op=run/write=true）；校验格式与长度；校验设备归属与当前账号权限
    （`device.plugin.read`；write 时再加上 `pluginWritePerm(devid, plugin, op)`，默认
    `device.plugin.write`）；保存到 advanced，endpoint 清空。写审计。
  - HTTP/CLI 分支保持原逻辑不变（CLI 仍只要求命令非空）。

### 4.3 调用链

- `aiModelJson(d, prof, ...)` / `aiModelSend(d, prof, ...)` 增加 `const AdminDeps&` 参数；
  所有调用点（AI 对话/预热/test、表单辅助、插件 IDE）传入自己的 `d`，并在加载 profile 后
  写入 `prof.actor = currentActorSnapshot(); prof.actor_label = ...`。
- `aiModelSend` 在 `is_cli` 分支前增加 `is_agent` 分支：
  - `tools` 非空时追加同 CLI 的说明（插件路径不执行结构化工具调用）；
  - 调用 `aiAgentPluginComplete(d, prof, msgs, timeout_s, doc, err)`；
  - 流式时把最终回复一次性回调 `onDelta`；输出仍组装成 `choices[0].message`。
- `aiAgentPluginComplete`（新文件 ai_agent_plugin.cpp）：
  1. 权限：设备归属 `actorOwnsDevid`（含客户端租户判断）；读权限；写权限。
  2. 提示词：复用 `aiCliPrompt(messages)`（ai_cli.cpp 暴露非匿名包装）；>256KB 报错。
  3. 参数：`{prompt, model?, timeout_ms?}`，按 `timeout_s` 派生进程超时与 relay 等待时长
     （等待上限 305000ms；插件 op 上限 300000ms）。
  4. 调用 `relayCallPluginSync`：     - 在线检查、`agentSysopCap==1` 检查、构造 `plugin_call[_write]` payload、`startSysopQuery`；
     - 在后台线程轮询 `takeSysopResult`（50ms，最长 wait_ms）；
     - 解析 JSON；超时/离线/版本过旧给出明确错误。
  5. 解析插件结果：`ok=false` 取 error；从 `data.reply/text/content` 提取回复，空则报错。
  6. 写审计：`aiAudit(d.audit, actor_label, "ai.agent.plugin", "device", devid, ok/error, "plugin=... op=...", "")`。
  7. 返回 choices 形状，model=prof.model 或 agent-plugin。
- 权限失败/超时/插件报错/无权限等均走原有上层错误展示逻辑。

### 4.4 请求帧与超长提示词

- `RelayServer::startSysopQuery`：
  - 计算可用 wire 长度 = MAX_PAYLOAD - 2（Writer::str 的 u16 长度占 2 字节）。
  - 若 JSON 超过上限，gzip 压缩并以 `0x01` 前缀发送；压缩后仍超限返回明确错误
    「请求数据过大」并让调用方报错（不静默截断）；用 `Writer::strn` 发送二进制，检查
    `rtnp::send` 返回值。
- 设备 `handleSysopReq`：若请求字符串首字节为 `0x01`，先 gzip 解压（上限 4MB，防 zip 炸弹），
  再按 JSON 解析。旧的大小请求路径保持原样。
- 兼容性：仅超大请求才压缩；正常请求字节不变。老 agent 遇到超大请求会得到错误响应（原先是
  发送失败/超时）；新 agent + 新 relay 支持大提示词。

### 4.5 插件等待时长

- `plugin_perm.hpp` 的缓存扩展记录每个 op 的 `timeout_ms`（plugin_list 响应自带）。
- 新增 `pluginCallWaitMs(devid, plugin, op)`：命中时 `min(305000, max(33000, timeout_ms+2000))`，
  未命中 33000。
- `forwardSysop` 的 `plugin_call/plugin_call_write` 与插件 RPC WS 的 `runJob` 使用该等待，
  使 `coding-agent/run`（120s）不会在 33s 被误判超时；订阅拉取仍限 15s，避免坏设备占满 worker。

### 4.6 管理台 UI（AiChat.vue）

- 头部配置 tag：agent 类型显示 `providerLabel · devid/plugin`（未知则模型/命令）。
- 模型设置弹窗：
  - 选择 provider=agent-plugin 时显示：设备（下拉已有设备列表）、插件 id（默认 coding-agent）、
    操作（默认 run）、写操作开关（默认开）、模型（可选）；隐藏 API Key/接口地址/证书。
  - 表单校验：devid/plugin/op 必填；model 可选。
  - 保存/测试连接提交字段：`provider, model, insecure, devid, plugin, op, write`。
  - 保存后未 ready 的提示按类型区分（agent 缺设备/插件，http 缺 API Key）。
- 仅用 Element Plus 组件，符合 check:ui 规则，无页内二次滚动。

## 5. 文档与测试

- 文档：`rtunnel/relay/admin/web/src/shared/api-docs.js`（AI config 出入参与 provider 列表）、
  `rtunnel/docs/relay/admin.md`（第三路使用与配置）、`prompt_library.md`（助手平台知识补充）。
- 本地自动化测试：
  - 新增 `rtunnel/tests/agent_plugin_ai_e2e.py`：本地起 relay + agent（bundled coding-agent 插件），
    假 CLI 脚本记录 argv/stdin；覆盖 plugin probe/run/config_set/config_get、大 prompt 压缩请求、
    AI config 保存/校验/ready、/api/v1/ai/test、/api/v1/ai/chat 非流式、插件 IDE AI、权限失败路径。
  - 回归：`plugin_ide_api_test.py`、`plugin_host_test`、`check:ui`。
- 133 真机验证：发布插件到 133 仓库 → 部署到 d843aee615cd → probe 真实 CLI → 配置 agent-plugin →
  AI test/插件 IDE AI 端到端 → 管理台截图审阅（桌面+手机）→ commit/发布/push。
