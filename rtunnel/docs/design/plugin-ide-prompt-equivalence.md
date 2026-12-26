# 插件 IDE 提示词等效评测

## 设计

以已有人工插件的可观察行为为标准，不以源码相似度、编译通过或已有 IDE 草稿为标准。基准版本固定人工插件版本、需求文本、运行环境、比较规则；更新任一项后重新跑现行版与候选版。第一条基准是只读的 `sysinfo-storage 1.3.18`，后续逐个增加只读采集基准；写操作另需隔离设备和可重置夹具。

- 开发端只收到同一份需求、IDE 宿主能力与本次生成的模型/骨架；不接收人工源码、基准输出、评测脚本或旧候选。评测须从新项目开始。
- 比较时只替换被评测阶段的提示词，其它阶段、设备、模型、工作模式、权限、修复预算保持一致。Relay 作业入队时固定提示词内容，不能用运行中编辑的版本替换。
- 生成流程复用 IDE 的异步流水线。候选不发布、不装到在线设备；评测器校验产物摘要后，将人工与候选二进制放在同一个无网络、无凭据、无宿主写入的隔离容器内，分别调用插件。
- 检查真实 ABI/操作描述、正常/异常返回、容量口径、界面 schema 及文件卡与选中挂载点联动配置。不比较展示文案和实现语言细节；运行期间可变容量只在夹逼或明确容差内比较。schema 对比不等于浏览器验收，范围须明确标注。
- 将差异按规格、实现或环境分类。只有规格/实现差异进入提示词提炼；凭据/设备不在线/通信失败不是模型质量证据。候选默认草稿，继续跑同题版本对照；硬项必须全通过且原通过项无回归才考虑激活。

## 执行规划

1. 给 IDE 流水线增加提示词快照与作业产物下载；验证越权、错误阶段、任务期间编辑、产物替换不会导致误评。
2. 加入存储基准：按正式插件版本对照操作、响应、容量口径、分页、刷新、列与宿主文件卡。用原版跑自对照、用故意缺失字段或 UI 能力的样本验证能检出差异。
3. 在真实 Relay/设备 Agent 上分别从零跑现行版与候选版，保留项目、任务、提示词版本、差异与产物摘要。按差异提炼候选，再用不变的基准重跑。未完成或有差异一律记为未通过，不切换线上版本。

## 已实现的本地基准工具

仓库内提供固定基准清单与系统调用夹具：

- `tests/sysinfo_storage_benchmark.json` 固定 `sysinfo-storage-1.3.18-v1` 的 ABI、`about/mounts`、返回字段、容量口径、表格分页/刷新/列和 `fs.path_from_sel`。
- `tests/sysinfo_storage_mounts.fixture` 与 `tests/sysinfo_storage_statvfs.fixture` 固定同一组挂载输入；`sysinfo_storage_fixture_preload.c` 只把插件读取的 `/proc/mounts` 和 `statvfs` 重定向到夹具，不向宿主写入。
- `tests/sysinfo_storage_abi_runner.cpp` 在独立进程中通过 ABI 3 的 `entry/init/invoke/free` 调用插件，只注入禁用 root 的最小 agent host API，并输出 JSON 描述和结果。
- `tests/sysinfo_storage_equivalence.py` 使用 Docker `--network none`、只读根文件系统、丢弃 capability、`no-new-privileges` 运行人工插件和候选插件，比较 ABI/操作/真实响应/UI schema，并能用 `--self-test` 验证故意删除 UI 能力会失败。

运行：

```sh
cmake -S . -B build_static
cmake --build build_static --target rtunnel-sysinfo-storage-abi-runner rtunnel-sysinfo-storage-fixture-preload -j2
python3 rtunnel/tests/sysinfo_storage_equivalence.py \
  --candidate build_static/plugins/agent/sysinfo-storage/libsysinfo-storage.so \
  --self-test
```

盲测需求明确列出基准要求的操作标题/超时、界面分组/顺序、页签、卡片与列布局，不提供人工源码。A/B 两组必须使用相同的入队 `intent_sha256`；补齐需求前的历史作业可用于诊断，不与补齐后的作业直接比较提示词优劣。

评测报告分别记录人工基准、候选和行为差异。人工插件的 ID/版本必须匹配基准清单，候选的 ID/版本必须匹配自己的包元数据；两者身份不同不算行为差异。报告只由 Relay 在盲测流水线的 `evaluation` 阶段入库，手工提交接口返回 HTTP 410；用 `GET /api/v1/plugin-ide/prompts/:id/evaluations` 查看提示词、作业和制品证据。非内置候选仅当内部报告关联成功作业、硬项全过、行为等效、无环境错误且正文 SHA-256 仍匹配入队快照时才可激活。

Relay 包自带评测脚本与夹具，安装到 `<prefix>/benchmarks/sysinfo-storage/`。默认优先 Podman，再选 Docker，也可用 `RT_STORAGE_RUNTIME` 显式指定。评测镜像（`RT_STORAGE_IMAGE`，默认 `everest-ocpp-dev:latest`）须在 **Relay 服务账号自己的**容器镜像库中可见；SSH 登录账号导入的 rootless 镜像不共享。评测期间不会自动拉镜像，不使用跨账号 socket，也不会降级为在宿主机直接加载候选插件。模拟 Agent 加固定夹具通过，只证明平台链路，不证明 AI 能从零开发。

等效比较报告逐字段定位差异：操作按宿主读取的权限、超时、读写语义及名称/标题比较，文档字段不当作运行时差异；当前宿主上表格/文件卡在兼容的 schema v3/v4 下按同一行为比较，显式的默认跨度和零刷新周期与省略相同。表格列宽、格式、排序、刷新、选中行为与文件联动不使用宽松匹配。挂载夹具同时覆盖 glibc 的 `fopen` 与 `fopen64`，避免把读取方式不同误判为容量契约不同。

负向样本 `tests/sysinfo_storage_bad_fixture.c` 故意缺少 `mounts` op、容量字段、完整列、10 行分页、15 秒刷新和 `fs.path_from_sel`；`--negative` 运行后必须报告这些差异，不能把“能加载/能编译”当成通过。
