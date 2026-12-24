# 设备编程 Agent 与插件 IDE 智能开发平台规划

> 依据方案：`rtunnel/docs/design/coding-agent-ide-platform.md`。
> 原则：分阶段可验证；每阶段先编译/自测再进入下一阶段；最后统一发布、133 自更新、设备部署、
> 真实环境验证、UI 截图审阅与提交推送。
> 执行状态（2026-12-24）：阶段 1-7 已完成。本地 e2e 53/53、回归与 check:ui/check:docs 通过；
> 已构建发布、133 自更新、设备部署 coding-agent 1.1.0，并在 133 真实环境完成流水线开发/发布/部署、
> 提示词提炼、直接 IDE AI 调用与桌面/手机截图审阅修复。

## 阶段 0：基线与准备（验证：工作区与现有测试）

- 0.1 确认 `git status` 仅包含本任务设计文档与新改动；记录当前版本 `1.6.240`。
- 0.2 确认目标设备 `d843aee615cd` 在线、`coding-agent@1.0.1` 可调用；`/tmp/atk-publish` 可用。
- 0.3 跑一次现有 `python3 rtunnel/tests/plugin_ide_api_test.py` 作基线（通过后再改代码）。

## 阶段 1：coding-agent 安装/更新/配置（验证：编译 + 接口 + UI）

- 1.1 代码：`rtunnel/plugins/agent/coding-agent/plugin_coding_agent.cpp`
  - 预设调整：`codebuddy`、`kimi`、`deepseek`（命令 `dsh`、包 `@deepseek-ai/dsh`），保留 `custom`；
    agent 别名归一（codebuddy-code/deepseek-harness/dsh）。
  - AgentCfg 增加 `npm_package/npm_bin/install_command/managed/installed_version/installed_path/installed_at`，
    schema=2 读写兼容 schema=1；`config_set` 支持 npm_package/npm_bin/install_command。
  - 新增操作 `install` / `update`（write=true, timeout_ms=120000）：
    - npm `--prefix <data_dir>/agents/<agent>` 安装/更新；或执行管理员配置的 `install_command`；
    - 成功后定位 managed bin、执行 `--version`、更新 command/managed/installed_* 并原子保存配置；
    - 失败返回输出摘要且不改配置；`timeout_ms` 最多 115s；输出长度受限。
  - 解析命令优先 managed bin，PATH 注入 managed bin 目录；probe/config_get 返回安装字段。
  - kUi schema 4：状态表 columns 增加 installed_version/managed，新增安装/更新两张 form 卡，
    config_set 表单增加安装来源字段，保留既有卡片。
- 1.2 `plugin.json` 版本 `1.1.0`，更新 description/changelog；`README.md` 补安装/更新说明。
- 1.3 验证：
  - `./rtunnel/deploy/build.sh --component plugin --kind agent --arch x86_64`（或 cmake target）成功，
    导出符号与 `ldd` 不依赖 libhv。
  - 本地 agent e2e（临时脚本）用 fake `install_command` 验证 install/update/probe/run 全链路；
    验证失败路径不破坏配置、别名可用、超长输出截断。
  - 在 133 设备部署后 probe：`deepseek` 应能识别 `dsh`（修正默认 PATH/命令后），codebuddy 正常；
    （可选）对 kimi 或 deepseek 做一次真实 npm install 到托管目录并验证 run/probe。

## 阶段 2：relay AI provider 目标支持（验证：编译 + 接口）

- 2.1 `ai_internal.hpp`：AiProfile 增加 `agent_type`；声明 `aiAgentPluginCall(...)` 同步调用助手。
- 2.2 `ai_agent_plugin.cpp`：`aiAgentPluginComplete` 将 `agent_type` 放入 run 参数 `agent`；
  实现 `aiAgentPluginCall`（权限/归属校验 + sysopRoundTrip，返回 data JSON）。
- 2.3 `ai_internal.hpp` 的 aiModelJson/aiModelSend 签名不变，调用方按 target 构造 profile。
- 2.4 验证：编译通过；原有 AI e2e 不回归。

## 阶段 3：提示词库与 DB（验证：接口 + 数据）

- 3.1 `core/db_schema.cpp` 新建 `plugin_ide_prompts` / `plugin_ide_prompt_runs` / `plugin_ide_jobs`
  三表与索引（IF NOT EXISTS）。
- 3.2 `core/admin_db.hpp` 声明 + 新增 `plugins/admin_db_plugin_ide_ai.cpp` 实现：
  prompt 列表/创建/更新/激活/删除、版本号分配、运行记录插入/分页、统计更新、job 创建/更新/查询。
- 3.3 新增 `plugins/plugin_ide_prompts.cpp/.hpp`：
  - 内置提示词种子（generate/develop/debug/compile_fix/verify/iterate），首次访问自动落库；
  - active 提示词选择与模板变量渲染（`{{intent}}`/`{{error}}`/`{{kind}}`/`{{stage}}`/`{{plugin_id}}`）。
- 3.4 验证：新建本地库启动 relay，调用列表接口看到种子；CRUD/激活唯一 active/统计更新正确。

## 阶段 4：IDE AI 目标化与流水线后端（验证：接口 + 编译真实 .so）

- 4.1 `api_plugin_ide.cpp`：
  - `handleIdeAi` 支持 `devid/agent/model/stage/error` 与 target profile，复用阶段提示词；
    保留无 target 走全局 profile；结果写 prompt run 并更新统计；审计带阶段/目标。
  - `GET /plugin-ide/targets`：设备列表 + coding-agent probe/config_get 结果。
  - 提示词 API：list/create/patch/activate/delete/runs/iterate（iterate 经设备 Agent 生成新版本）。
  - 静态 verify API 与 `plugin_ide_verify` 规则（spec/source/导出/include 白名单）。
- 4.2 编译服务：CMake 生成 `ide_sdk_embedded.h`（嵌入 rt_plugin.h / rt_plugin_json.hpp /
  cpputil/json.hpp）；新增 `plugin_ide_compile.cpp/.hpp`：
  写临时 SDK + 生成 plugin_meta_generated.h + g++ 编译 `.so`，超时/输出限制/架构校验；产物保存。
- 4.3 发布/部署核心抽取：`api_plugins.cpp` 抽出 `pluginCommitCore` / `pluginDeployCore`，
  声明到新头文件；原 HTTP handler 改为调用核心。
- 4.4 流水线：新增 `plugin_ide_jobs` 驱动（可在 api_plugin_ide.cpp）：
  generate → skeleton → develop → verify → compile (+compile_fix 循环) → package → publish → deploy；
  后台线程 + 项目事件 + job 状态；支持 stages 裁剪与 max_fix。
- 4.5 验证：`plugin_ide_api_test.py` 回归；新 e2e 覆盖 verify/compile（真实 g++）/publish/部署任务；
  出错注入验证 compile_fix。

## 阶段 5：前端 IDE 界面（验证：check:ui + build + 截图）

- 5.1 `PluginIdePane.vue`：
  - AI 卡片增加目标设备/Agent 类型/模型选择（调用 targets 接口，展示在线/可用状态）。
  - 新增「一键智能开发」对话框（架构/发布/部署/修复次数）与作业进度（el-steps 或表格）、
    产物/版本/部署结果展示，轮询作业详情；完成后刷新项目与历史。
  - 新增「提示词库」抽屉：提示词表（10 行分页）、编辑/激活/删除、AI 提炼新版本、运行记录页签。
  - 保持 Element Plus 组件与禁二次滚动规则；不引入 setInterval（复用共享轮询或可清理 timeout）。
- 5.2 `api-docs.js`、`rtunnel/docs/relay/admin.md`、`ai/prompt_library.md`、插件 IDE 相关文档同步。
- 5.3 验证：`npm run check:ui`、`npm run build`；Playwright 截图（桌面 1440 + 手机 390）查看
  目标选择、流水线、提示词库，逐张检查排版后修问题。

## 阶段 6：自动化测试与回归（验证：全部通过）

- 6.1 新增 `rtunnel/tests/plugin_ide_platform_e2e.py`：本地 relay + agent + fake CLI + 真实编译；
  覆盖 coding-agent install/update/别名/失败保护、targets、带 target 的 IDE AI、提示词库 CRUD/激活/
  统计/iterate、verify/compile/publish、pipeline 全链路与 compile_fix 循环、权限/审计。
- 6.2 回归：`plugin_ide_api_test.py`、`agent_plugin_ai_e2e.py`、`plugin_platform_api_test.py`、
  `plugin_host_test`（如有目标）、`npm run check:ui`。

## 阶段 7：发布、真实环境验证与收尾

- 7.1 构建与发布：
  - `./rtunnel/deploy/build.sh --component all --arch x86_64 --build-type release --link static`
  - `publish.sh --component all --version <ver> --arch x86_64 --build-type release --link static ...`
    （插件按版本单独 `publish_plugins.sh --kind agent --arch x86_64 --ids coding-agent`）
  - `POST /api/v1/relay/self-update` 自更新 133，轮询确认版本。
  - 部署 `coding-agent 1.1.0` 到 `d843aee615cd`，确认 loaded/enabled。
- 7.2 真实链路：
  - 设备 probe 展示 codebuddy/deepseek（dsh）可用，kimi 安装或可安装；
  - 管理台插件 IDE 选设备 + codebuddy，用既有 hy4flash 生成并开发一个测试插件项目，
    跑 verify/compile（查看 133 编译结果），按权限验证 publish/deploy（必要时用开发者账号）；
  - 调一次 prompt iterate 验证新版本入库与运行记录统计；
  - 审计确认 `ai.agent.plugin`（coding-agent/run）、`plugin.ide.ai`、`plugin.ide.prompt.*`、
    `plugin.ide.pipeline`、`plugin.commit`、`plugin.deploy` 记录。
- 7.3 UI 截图审阅：桌面 + 手机打开插件 IDE，覆盖目标选择、流水线、提示词库；逐张看并修复。
- 7.4 收尾：更新设计/文档状态；`git add` → `git commit -m "<单行中文>"`（hook 升版本）→
  重跑 build/publish/self-update（最终版本）→ `git push github rtunnel`；清理临时账号/脚本/文件。

## 阶段 8：设备插件页版本信息与页签整理（已完成，coding-agent 1.2.0）

- 8.1 后端：新增只读 op `runtime`（设备 Node/npm 版本与路径）和 `agent_status`（单个 Agent 版本/
  可升级版本 + Node 版本）；`probe` 支持 `agent` 过滤与 `check_updates`（`npm view <pkg> version --json`，
  5 分钟内存缓存）返回 `current_version/latest_version/upgradable/upgrade_note`；`config_get` 支持 `agent` 过滤。
- 8.2 UI schema v5：新增 `tabs` 卡片（`tabs:[{id,label,cards}]`，`PluginCards.vue` 递归渲染、
  页签懒挂载）；coding-agent 按「总览 / codebuddy / kimi / deepseek / custom」分页，总览展示
  Node/npm 与各 Agent 可升级版本表，各页组织状态、安装、更新、配置、测试与当前配置。
- 8.3 测试：`agent_plugin_ai_e2e.py` 覆盖 runtime/agent_status/probe 过滤与可升级检查/schema v5；
  新增 `tests/ui/admin/plugin-coding-agent.js` 覆盖页签切换、版本展示与移动端。
