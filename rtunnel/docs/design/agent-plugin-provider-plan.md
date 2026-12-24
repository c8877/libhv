# 第三路 Agent 插件 详细可执行与验证规划（本地规划，不纳入 git）

> 依据方案：`rtunnel/docs/design/agent-plugin-provider.md`。
> 执行原则：每阶段可验证后再进入下一阶段；代码/文档变更只提交本任务文件；发布与 133 验证按
> `rtunnel/deploy/DEPLOY.md` 与现有脚本收尾。

## 阶段 0：基线与检查（验证：git clean + 现有测试通过）

- 0.1 `cd /home/zhangshichong/.openclaw/workspace/work/libhv && git status --short` 应为空。
- 0.2 确认目标设备与 atk：`GET /api/v1/agents` 含 d843aee615cd（x86_64，在线）；`/tmp/atk-publish` 可用。
- 0.3 确认构建方式：`build_static` 存在；`rtunnel/deploy/build.sh` 支持 `--component plugin --kind agent`。

## 阶段 1：设备端 coding-agent 插件（验证：本地编译 + plugin_host/plugin 行为）

- 1.1 新建 `rtunnel/plugins/agent/coding-agent/{plugin.json,README.md,plugin_coding_agent.cpp}`：
  - plugin.json：schema=2, id=coding-agent, kind=agent, version=1.0.0, type=tool, category=other,
    publisher=official, arch=all, host_min=1.6.0, default_enabled=true。
  - ops：about(读)/probe(读)/config_get(读)/config_set(写)/run(写, timeout_ms=120000)。
  - 实现：默认预设、配置读写(0600 原子)、命令解析、env/PATH、fork+execve 进程组、
    poll 双管道、超时 kill、输出截断、ANSI/JSON/NDJSON 解析、结果 JSON ≤22000 字节。
  - kUi：schema_version=3，五张卡片（说明/可用 CLI 表/执行表单/配置表单/当前配置表），
    全部使用渲染器既有卡片类型与 Element 组件。
- 1.2 `rtunnel/CMakeLists.txt` 增加 `rtunnel_add_plugin(agent coding-agent)`。
- 1.3 验证：
  - 配置/构建：`cmake --build build_static --target rtunnel-plugins-agent -j`（或 build.sh 对应步骤），
    产物 `build_static/plugins/agent/coding-agent/{libcoding-agent.so,plugin.json,README.md}`；
    `nm -D` 只导出 rt_plugin_entry/invoke/free，`ldd` 不依赖 libhv.so。
  - 元数据校验：JSON 可解析；type/category 在字典内；版本 1.0.0。

## 阶段 2：SYSOP 请求压缩与超时能力（验证：本地 agent 单测/e2e）

- 2.1 `rtunnel/agent/agent_query.cpp`：`handleSysopReq` 支持 `0x01 + gzip` 请求解压（上限 4MB）。
- 2.2 `rtunnel/relay/relay_device_ops.cpp`：`startSysopQuery` 超过 wire 上限时 gzip + 0x01 前缀，
  用 `strn` 发送并检查发送结果；压缩后仍超限返回错误。
- 2.3 `rtunnel/relay/admin/backend/device/plugin_perm.hpp`：缓存 ops.timeout_ms，新增
  `pluginCallWaitMs(devid, plugin, op)`；`agent_query.cpp` 的 `forwardSysop` 与
  `api_plugin_rpc_ws.cpp` 的 `runJob` 改用该等待；订阅仍限 15s。
- 2.4 验证：编译通过；e2e 中大 prompt（>40KB JSON）经 SYSOP_REQ 压缩到设备并被插件完整收到；
  普通小请求路径不变（已有 test 通过）。

## 阶段 3：relay AI agent-plugin provider（验证：接口/e2e）

- 3.1 `ai_internal.hpp`：ProviderDef 注释、AiProfile 新字段与 ready/missing、aiModelJson 加
  `const AdminDeps&`、声明 `aiCliPrompt` 与 `aiAgentPluginComplete`。
- 3.2 `ai_common.cpp`：新增 provider `agent-plugin`（kind=agent）；`loadAiProfile` 解析 advanced。
- 3.3 `ai_config.cpp`：GET 返回 kind/agent_*；PUT 处理 agent-plugin 分支（字段校验、设备归属、
  权限校验、保存、审计）。
- 3.4 `ai_agent_plugin.cpp`（新）+ `RTUNNEL_ADMIN_SOURCES` 注册：
  `relayCallPluginSync`（或放 device 模块并声明到 agents_internal.hpp）实现设备插件同步调用；
  `aiAgentPluginComplete` 实现权限/提示词/参数/调用/审计/choices 组装。
- 3.5 `ai_chat.cpp`：aiModelSend 增加 agent 分支；aiCallModel/aiModelJson 传递 d；
  handleAiChat/handleAiTest 写入 prof.actor；handleAiTest 响应补充 agent 信息。
- 3.6 `ai_assist.cpp`、`api_plugin_ide.cpp`：写入 prof.actor/actor_label 并传 d 调用 aiModelJson。
- 3.7 `ai_cli.cpp`：暴露 `aiCliPrompt`。
- 3.8 验证：本地编译；`plugin_ide_api_test.py` 通过；新 e2e 通过；用非授权用户/无权限用户验证
  config 保存 403、调用权限不足报错（无凭证 401）。
- 3.9 设备调用权限用 `AdminActor` 快照，禁止 background 线程读空 tl_actor。

## 阶段 4：管理台 UI 与文档（验证：check:ui + 构建 + Playwright 截图）

- 4.1 `AiChat.vue`：agent provider 表单字段（devid/plugin/op/write/model）、校验、保存/测试、
  头部 tag、未 ready 提示；复用 devices 列表。
- 4.2 `api-docs.js`、`docs/relay/admin.md`、`ai/prompt_library.md` 同步。
- 4.3 验证：`cd rtunnel/relay/admin/web && npm run check:ui`；`npm run build` 成功；
  133 或本地页面 Playwright 截图（桌面 1440 + 手机 390）并逐张 ViewImage 审阅模型设置/header。

## 阶段 5：本地集成测试（验证：全部通过）

- 5.1 新增 `rtunnel/tests/agent_plugin_ai_e2e.py`：
  - 起 relay + agent（`RTUNNEL_PLUGIN_DIR/STATE` 指临时目录，插件由 build_static/plugins/agent 随包发现）。
  - 假 CLI 脚本（555）：记录 argv 与 prompt 到文件，按输入输出固定/解析结果。
  - 用例：
    a) plugin_list 含 coding-agent（version 1.0.0，run timeout_ms 120000）；
    b) config_set 合法 + config_get 返回；非法 timeout/空 command(自定义) 报错；
    c) probe 返回 available（假命令）+ 默认预设；
    d) run 执行返回 reply、elapsed_ms；argv 记录正确（含 model/args/prompt）；
    e) 大 prompt（构造 >32KB JSON payload）成功（验证 SYSOP 请求 gzip）；
    f) AI config 保存 agent-plugin → ready/kind/agent_*；空 devid/非法 plugin/无权限 403/400；
    g) /api/v1/ai/test 返回 ok、reply；/api/v1/ai/chat 非流式返回回答并落会话；
    h) /api/v1/plugin-ide/ai 成功返回 spec（假 CLI 输出合法 JSON）；
    i) 无凭证调用 AI config 401。
  - 运行：`python3 rtunnel/tests/agent_plugin_ai_e2e.py`，断言全 PASS。
- 5.2 回归：`python3 rtunnel/tests/plugin_ide_api_test.py` 全 PASS；如有 `plugin_host` 测试目标运行。
- 5.3 可选：`build_static` 现有 e2e 子集不回归。

## 阶段 6：发布与 133 真机验证（验证：真实环境）

- 6.1 构建发布：
  - `./rtunnel/deploy/build.sh --component all --arch x86_64 --build-type release --link static`
  - 构建 agent 插件：`./rtunnel/deploy/build_plugins.sh --kind agent --arch x86_64`（或由 build.sh 收集）
  - 发布：`RT=https://192.168.1.133:9443 ATK_FILE=/tmp/atk-publish ./rtunnel/deploy/publish.sh --component all --version <new_ver> --arch x86_64 --build-type release --link static --insecure`
    （发布脚本对未变版本插件会报 400；用 `publish_plugins.sh --kind agent --arch x86_64 --ids coding-agent` 单独发布新插件，避免旧插件被拒。）
- 6.2 133 relay 自更新：`POST /api/v1/relay/self-update {"version":"<new_ver>"}`，轮询状态直到运行新版本。
- 6.3 设备部署：`POST /api/v1/plugins/deploy` `{action:"install",kind:"agent",id:"coding-agent",version:"1.0.0",arch:"x86_64",devids:["d843aee615cd"]}`；
  `GET /api/v1/plugins/jobs?batch=...` 确认成功；`plugin_list` 验证版本/loaded。
  （若设备 agent 版本需升级以支持请求压缩：部署/OTA 最新 agent 包到 d843aee615cd 并验证版本。）
- 6.4 真机配置与端到端：
  - `plugin_call_write coding-agent/config_set` 配置本机可用 CLI（优先真实 codebuddy-code，带需要的
    PATH/env；若 rtunnel 账号认证不可用，记录原因并用可执行包装器验证插件执行链路，同时 probe
    展示真实 CLI 探测结果）。
  - `plugin_call probe/run` 返回真实输出。
  - AI config PUT agent-plugin（devid=d843aee615cd, plugin=coding-agent, op=run, write=true）；
    `POST /api/v1/ai/test` 返回 ok；`POST /api/v1/plugin-ide/ai` 返回 spec。
- 6.5 管理台 UI 截图：Playwright 打开 `https://192.168.1.133:9443/#/assistant`，打开模型设置
  （选 agent-plugin 后的表单）与设备插件页 coding-agent，桌面+手机各截图并 ViewImage 审阅；
  清理临时截图脚本，不提交测试脚本。
- 6.6 收尾：`git add` 本任务代码/文档（不含本地 plan）→ `git commit -m "<单行中文>"`（pre-commit 升版本）→ 重跑 build/publish → 再 133 自更新到最终版本 → `git push github rtunnel`。
  汇报：版本、服务状态、插件版本/状态、隧道、AI 端到端结果、截图审阅结论。
