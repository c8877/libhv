# 插件 IDE 异步开发任务与多任务管理执行规划

> 依据设计：`rtunnel/docs/design/plugin-ide-async-tasks.md`。
> 原则：每阶段先实现/编译/测试再进入下一阶段；最终统一构建发布、133 自更新、插件发布部署、真实环境
> 验证、桌面/手机截图审阅、清理与推送。执行状态在阶段末尾更新。

## 当前执行结果

- 已实现：设备侧 coding-agent 1.4.0、SQLite 任务/运行游标、Relay 定时调度、任务列表/取消 API 和 IDE 任务抽屉。
- 本地双设备端到端：79/79；两个提交与取消接口均在 1 秒内返回，123 秒设备 CLI 跨 Relay 重启完成，取消在设备端确认。
- IDE API、设备编程 Agent 和插件平台 API 回归通过；本地 Playwright IDE 用例 125/125。
- 133：四个 1.6.260 主程序包发布并校验回读，Relay 与验收设备均运行 1.6.260。coding-agent 1.4.0 独立发布并实际装载，1.3.6 保留。
- 133 浏览器：两次提交均在 21ms 返回，刷新恢复选中项；手机取消后用设备 job_get 独立确认。桌面和手机截图已逐张检查。
- 133 设备异步接口：DeepSeek 测试在 116302ms 仍为 running、126740ms 成功并返回标记。该测试直调设备接口；跨 115 秒的完整 IDE 调度链路由本地 123 秒跨 Relay 重启用例覆盖。
- 133 项目 #40 / 作业 #10 从需求生成到打包成功，记录 11 个事件并验证网页回放推进。此旧样本只有一个方案快照，未发布或部署，测试项目已清理。
- 真机跨设备并发未验证：第二台在线设备未提供 coding-agent 的 probe 操作；不把本地双设备用例算作真机验收。
- 133 另有 13 个既存 Agent 插件项目（#19–#31），每项都有源码（6684–37452 字节）和开发历史（7–11 条、5–7 个快照）；未据此认定功能与原插件等价，也未据此认定逐项编译、部署或功能验收通过。
- 1.6.261 四包已回下载校验，133 Relay 自更新与验收设备 OTA 已完成。修复后的本地双设备 E2E 为 83/83。
- 133 保留项目 #41「整数序列统计（IDE 验收样例）」。网页提交作业 #11 完成生成至打包；历史分别保存初始草稿、生成方案、5359 字节骨架和 9640 字节实现。生成实现的返回信封经人工修正并在历史单独留痕；作业 #12 发布 0.1.0，并由设备任务 #323 实际安装。下载库 SHA256 与 IDE 编译一致；启用后验证正确结果和五种无效输入。
- 浏览器后续修复：长中文需求完整传入流水线，不再复制给占位元数据描述；上次任务的恢复不等待设备探测；源码快照定位到生成与下载步骤。本地 Playwright 125/125。
- 1.6.262（213f98de）：四包发布与回读校验通过；133 Relay 自更新及验收设备 OTA #324 均确认运行 1.6.262。桌面、手机在 #41 回放到第 7 条，读取原始实现快照。网页 1290 字符需求完整提交为 #42 / 作业 #13，刷新恢复后取消，项目删除后读回 404。
- 未迁移旧历史快照，也没有批量改写或替换 13 个既存插件。

## 133 既存 Agent 插件逐项验收

项目 #19–#31 均在 133 的 IDE 实际编译为 x86_64 共享库，历史各能独立取回第 3 条骨架和第 4 条实现快照，两个源码版本不同。下表对照原插件 ABI 声明。数量相同不代表响应结构、参数、UI、鉴权和设备行为等价；未全部通过功能验收，原同名产物未发布或覆盖。

| 133 项目 | 插件 | 原版 / 候选操作数 | 编译产物（字节） | 已确认差异 |
| --- | --- | ---: | ---: | --- |
| #19 | sysop-svc | 3 / 3 | 575360 | 操作名和读写标记一致；行为未验证 |
| #20 | sysop-host | 10 / 6 | 2317632 | 缺 core_set、coredump、rtc、rtc_sync |
| #21 | sysop-proc | 4 / 4 | 2047720 | strace 读写标记不同 |
| #22 | sysop-sec | 7 / 6 | 2212816 | 缺 fw；check_password 读写标记不同 |
| #23 | sysop-net | 13 / 6 | 2194704 | 缺 net_addr_add、net_addr_del、net_confirm、net_dhcp、net_link、net_rename、net_static |
| #24 | sysop-dev | 18 / 6 | 2113872 | 缺 12 项，包括 GPIO 读/写/释放、I²C、SPI、串口配置与打开；保留项有 5 个读写标记不同 |
| #25 | sysinfo-metrics | 11 / 4 | 2211848 | 缺 9 个原操作名，新增 series_config_get / series_config_set，仅 series_latest / series_points 名称相同 |
| #26 | sysinfo-proc | 3 / 3 | 572184 | warm 读写标记不同 |
| #27 | sysinfo-net | 1 / 1 | 2076040 | 操作名和读写标记一致；行为未验证 |
| #28 | sysinfo-storage | 2 / 2 | 522184 | 真机确认返回缺 ok/data 信封，字段也不同；无原版文件管理器集成 |
| #29 | lan-scan | 3 / 3 | 2109432 | 操作名和读写标记一致；行为未验证 |
| #30 | lan-nmap | 4 / 4 | 2023696 | cancel 读写标记不同 |
| #31 | coding-agent | 15 / 5 | 2186968 | 缺 10 项，包含安装/更新、会话和全部 4 个异步作业操作 |

第一个真机隔离样本：项目 #43 / ide-qa-storage-28 0.1.0 仅改测试 ID 和元数据，保留 #28 的处理逻辑。133 仓库发布后回下载 SHA-256 与发布记录一致（d523aef8…）；独立 Compile 操作的哈希不同（e5130781…），发布入口另行编译，不当作同一份构建产物。设备任务 #325（批次 a1d476fd）安装成功，初始停用；启用后验证 about、根挂载容量、23 条默认记录、ext4 过滤 2 条和不存在类型返回空。两个操作确有功能，但均返回裸对象，不符合原插件信封。验收后已停用并卸载该测试库（保留安装文件和仓库版本）；原 sysinfo-storage 1.3.18 仍启用、可调用，版本未变。

浏览器完整回放：13 个项目桌面各 1 次，#28 手机追加 1 次，14/14，共访问 116 个事件。逐条回放至末尾的编译记录，确认快照继承、第 3、4 条的不同源码，以及回放未发 IDE 写请求或重复编译。#28 桌面和手机截图均已目视确认选中的是第 4 条事件；手机回放按钮正常换行。

其余 12 个候选未部署实测。现有第二台设备的 coding-agent 无 probe；尚不能在两台真机并发验证 IDE 作业。普通流水线对未含占位符的已实现源码仍跳过 `develop`；1.6.264 起可显式「续开发当前源码」，不重新生成骨架，也不自动发布或部署候选。

133 的 #43 续开发任务 #14 使用真机 DeepSeek 将 14381 字节原源码修订为 12968 字节（SHA-256 `2d75ed7528e6…`）。事件 #333（序号 7）为独立源码快照，桌面和手机均从第 1 步回放到该事件，页面源码与快照逐字一致，未重放项目写操作。验证发现 `mntent.h`、`sys/statvfs.h` 缺少白名单声明，原任务停在静态验证，未编译或自动发布。修正只放行这两个系统头，回归仍拒绝仓库内部头。

`1.6.265`（`08fcb2ba`）四包回读与自更新通过，验收设备 OTA #328 成功。任务 #15 对 #333 原源码无改动完成验证、编译、打包；真机审查实测 libc 已解码挂载字段，任务 #16 续改去掉重复解码并通过全部四阶段，源码快照 #343（序号 17，11938 字节，SHA-256 `6d879a70345c…`）。#43 单独发布 `ide-qa-storage-28 0.1.1`，回下载 ELF 与发布 SHA-256 `c28d2dc10faa…` 一致；设备任务 #329 安装并启用后，两个只读 op 契约通过，4 条挂载点的路径、来源、文件系统、总容量、只读状态与原版一致。真实文件目录可浏览；根外挂载拒绝跳转并保留当前路径，未改设备授权。桌面与手机完整回放前 25 条事件并恢复第 17 条的源码，无项目或任务写请求，截图已审阅；验收结果追加为第 26 条（事件 #352）。项目源码包可下载；隔离库验收后停用，保留 `0.1.0` / `0.1.1`，不替换原 `sysinfo-storage 1.3.18`。

下一项：#26 的隔离项目 #44 用真机 DeepSeek 修订进程快照。任务 #17 开发阶段历时 295721 ms，成功保存 47432 字节源码（事件 #356）；三个操作均标为只读，静态验证因缺少 `pwd.h` 白名单声明未通过，未编译、发布或部署。

## 阶段 0：基线与准备

- 0.1 确认 `git status` 干净（当前 1.6.259，提交 `4ce459bc`）；本任务新增设计文档。
- 0.2 跑一次现有基线：`python3 rtunnel/tests/plugin_ide_platform_e2e.py`、`cd rtunnel/relay/admin/web && npm run check:ui`（记录结果供回归对比）。
- 0.3 确认 133 上 coding-agent 当前版本（1.3.6，不可覆盖），后续发布 1.4.0。

## 阶段 1：设备端 coding-agent 异步任务（1.4.0）

- 1.1 `plugin_coding_agent.cpp`：
  - 拆分 `buildRunPlan` / `executeRunPlan`；`doRun` 保持同步 115s 行为不变。
  - 改造 `runProcess` 支持 `RunCtrl*`（取消标记、字节计数、最近输出去 ANSI 尾部、输出活动时间）。
  - 新增异步任务管理器（全局 map + mutex、最多 4 活跃、保留 64 条、request_id 幂等、后台线程执行 plan）。
  - 新增 op `job_start/job_get/job_list/job_cancel` 与 `kOps` 声明；默认超时 1800000ms、上限 3600000ms。
  - 导出 `rt_plugin_busy`、`rt_plugin_shutdown`；完善 `about` 文本。
- 1.2 `plugin.json` 升 1.4.0、更新 changelog/description；更新 `README.md`。
- 1.3 验证：
  - 构建插件：`./rtunnel/deploy/build.sh --component plugin --kind agent --arch x86_64`（或本地 cmake 目标），
    确认导出符号/不依赖 libhv。
  - 单测/脚本：直接调用 `job_start/job_get/job_list/job_cancel`（fake CLI 支持延迟/输出/取消），校验
    幂等、并发上限、超时/取消状态、进度字段；确认 `run` 同步行为回归。

## 阶段 2：relay 数据层与任务列表/取消 API

- 2.1 `core/db_schema.cpp`：`plugin_ide_jobs` 建表新增列 + `plugin_ide_job_runtime` 表/索引 + 老库 ALTER 迁移。
- 2.2 `core/admin_db.hpp` + `plugins/admin_db_plugin_ide_ai.cpp`：
  - `rowJob` 输出新增字段/解析 progress；`pluginIdeJobCreate` 写入 device_id/title（签名扩展并更新调用点）。
  - 新增 `pluginIdeJobStateUpdate`、`pluginIdeActiveJobIds`、`pluginIdeJobListAll(filters)`、
    `pluginIdeJobSetCancel`、runtime `Init/Get/Set`（含按 sync_token 写入 sync_result）。
- 2.3 `plugins/api_plugin_ide.cpp`：
  - `GET /api/v1/plugin-ide/pipeline` 跨项目/设备列表（权限过滤、筛选、分页、join 项目展示名）。
  - `POST /api/v1/plugin-ide/pipeline/:job_id/cancel`（权限、终态校验、写审计、幂等）。
  - 保留详情/项目列表接口与现有路由不变；`api-docs.js`/文档同步。
- 2.4 验证：编译 relay；启动本地 relay 建库/迁移（新库与老库各一次），用 sqlite/HTTP 校验新列、列表筛选、
  权限隔离（owner/管理）、取消写库与审计。

## 阶段 3：relay 异步 AI 复用与流水线调度器

- 3.1 `ai/ai_agent_plugin.cpp` + `ai/ai_internal.hpp`：
  - 抽出异步校验/构造辅助：`aiAgentPluginAsyncStartPayload`（actor 归属/读权限/写权限校验 + 构造
    coding-agent job_start 的 sysop payload + 参数/错误提示）、`aiAgentPluginAudit`（终态审计）。
  - 同步 `aiAgentPluginComplete` 行为不变。
- 3.2 `plugins/plugin_ide_ai.cpp/.hpp`：
  - 抽出与同步 `call` 共用的消息构建与结果校验函数 `validateModelContent`（保持所有既有校验/纠错文案一致）。
  - 新增 `buildAsyncCall` / `AsyncContext`、`processAsyncContent`、`recordAsyncRun` 等供调度器使用；
    同步 `call/callRaw` 回归不变。
- 3.3 新增 `plugins/plugin_ide_scheduler.cpp`（声明在 `plugin_ide_pipeline.hpp`，注册到
  `AdminServer::start` 的 task_engine `ide-pipeline`）：
  - runtime 状态机：enter/阶段分支、AI 准备、异步 rid 提交/等待、设备 job_get 轮询、结果校验/重试、
    本地阶段（skeleton/verify/compile+fix/package/publish/deploy）执行、阶段/任务终态收尾、事件写入。
  - 取消处理（所有 substate）、调用超时、设备离线重试、重启恢复（旧 rid 超时重发、request_id 幂等）。
  - 流水线只走设备编程 Agent；`d.spawn` 只用于 Relay 本地短阶段，不等待编程进程。
- 3.4 `plugins/plugin_ide_pipeline.cpp`：`start` 改为建 job + runtime 初始行即刻返回，移除后台线程执行；
  保留 stages 解析与校验。
- 3.5 验证：
  - 本地编译通过；现有 `plugin_ide_api_test.py` 与 `plugin_ide_platform_e2e.py` 回归通过（pipeline 走异步路径）。
  - 新增/扩展 e2e 覆盖：启动立即返回；fake CLI 延迟时列表/详情显示进行中与 progress；多设备/多任务并发；
    取消；权限隔离；长任务（可设较长延迟/超时参数）不被 115s 截断；relay 重启恢复（若 harness 容易，否则单独脚本验证）。

## 阶段 4：IDE 前端任务管理与实时进展

- 4.1 `PluginIdePane.vue`：
  - 任务列表区块（状态/设备筛选、刷新、10 行分页 `el-table` + `el-pagination`、查看/加载、取消确认）。
  - 任务详情增强：阶段进度 `el-progress`、实时进展 `el-descriptions`（步骤/设备任务状态/耗时/输出字节/
    不转发原始 CLI 输出）、心跳；cancelled 状态文案/类型；取消按钮。
  - 页面挂载加载任务列表；选中任务载入详情+项目；`localStorage` 记住最近选择并在刷新/重进恢复；
    启动后自动选中新任务；运行中任务列表/详情可见轮询（`useVisiblePoll`，禁止 `setInterval`）。
  - 响应式：手机隐藏次要列、控件折行、无页内滚动。
- 4.2 `rtunnel/tests/ui/admin/plugin-ide.js` 更新 mock 与断言（任务列表、选择加载、刷新恢复、取消）；
  `npm run check:ui`、`npm run build`。
- 4.3 文档同步：`rtunnel/docs/relay/admin.md`、`rtunnel/docs/plugin-guide.md`、
  `rtunnel/docs/design/coding-agent-ide-platform.md` 相关章节、`ai/prompt_library.md` 能力手册、`api-docs.js`。

## 阶段 5：自动化测试与回归

- 5.1 新增 `rtunnel/tests/plugin_ide_async_e2e.py`（或扩展 `plugin_ide_platform_e2e.py`）：
  - device async ops：job_start/job_get/job_list/job_cancel/幂等/并发上限/进度/超时。
  - relay：任务列表/筛选/分页/权限；启动非阻塞（POST 响应时间短）；多设备并发任务；进度持续更新；
    取消；同步 run 回归；全局模型兜底（如有现成 mock）；relay 重启恢复（使用停启 relay 同库同端口）。
  - 长任务验证：fake CLI 延迟 >115s 或分段运行超过 115s 后仍成功（可作为单独慢用例手动执行记录）。
- 5.2 回归集合：`plugin_ide_api_test.py`、`plugin_ide_platform_e2e.py`、`agent_plugin_ai_e2e.py`、
  `plugin_platform_api_test.py`、`plugin_host_test`（如可跑）、`npm run check:ui`、`npm run build`、`npm run check:docs`。
- 5.3 修复回归与问题，更新测试结果。

## 阶段 6：构建、发布与真实环境升级

- 6.1 代码收尾检查（`git status`），`git add` → `git commit -m "<单行中文>"`（pre-commit 自动升版本）。
- 6.2 `rtunnel/deploy/build.sh --component all --arch x86_64 --build-type release --link static`；
  构建/收集插件（含 coding-agent 1.4.0），校验包与符号。
- 6.3 `publish.sh --component all --version <ver> --arch x86_64 --build-type release --link static --insecure`
  发布 relay/agent/client；发布插件 `coding-agent 1.4.0` 到 133 仓库。
- 6.4 133 relay 自更新（`POST /api/v1/relay/self-update` 或既有脚本），确认版本；设备 `d843aee615cd`
  OTA 到新版本（注意 relay 重启后等设备重新上报 caps/file_dir 再分发，避免 1.6.259 遇到的
  `path outside file_dir`）；部署 coding-agent 1.4.0 到设备并确认 loaded/enabled/版本。
- 6.5 验证设备 `probe`/插件版本及 job ops 可用。

## 阶段 7：真实环境端到端验证与截图审阅

- 7.1 用临时 manager 账号（创建→赋权限组→登录 Cookie，验证后删除）在 133 Playwright 实测：
  - 刷新/重进 IDE 页面能看到进行中任务列表并选择加载；
  - 启动一个真实智能开发任务（只填需求），POST 立即返回；页面显示排队/执行中、阶段进度、设备任务状态、
    耗时/输出字节/心跳；
  - 页面刷新后自动恢复任务列表与选中任务，继续实时更新直至完成（或失败），项目回写；
  - 取消正在运行的任务并确认状态为已取消；
  - 长耗时单任务不被固定超时打断：在真实设备上验证异步任务运行时间 >115s（例如临时 custom agent 包装
    脚本输出进展并 sleep 130s 后返回，或通过真实编程 Agent 触发长任务；验证后恢复设备配置），或结合本地
    fake CLI >115s 测试 + 真实任务异步完成证据；
  - 不同设备/多任务管理：如 133 授权设备中只有一台在线，至少用真实任务列表+UI 用例覆盖设备筛选，并用
    本地双 agent e2e 验证跨设备并发/筛选；若 133 有多台在线设备则用两台真机同时启动任务。
- 7.2 桌面（1440）与手机（390x844）逐张查看截图：任务列表、任务详情/实时进展、取消确认、刷新恢复；
  检查无页内滚动、无横向溢出、无错位/截断、无 JS/console 错误；发现问题修复后重新验证。
- 7.3 审计核对：`plugin.ide.pipeline`、`ai.agent.plugin`、`plugin.ide.pipeline.cancel`、
  `plugin.commit`、`plugin.deploy`；数据库任务/进度/runtime 状态符合预期。
- 7.4 清理：删除临时账号/权限组/测试项目/任务/构建产物/临时脚本/截图；确认 `git status` 仅含本任务改动。

## 阶段 8：最终收尾

- 8.1 如验证阶段有修复：重新 commit（版本递增）→ build → publish → self-update → 插件发布部署 → 关键回归。
- 8.2 更新本规划状态与设计文档“已完成/验证结果”；`git push github rtunnel`。
- 8.3 汇报：版本、133 relay 状态、设备版本/插件版本、关键验证结果。
