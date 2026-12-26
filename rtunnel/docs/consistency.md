# 一致性与标准化审计（relay / agent / client）

审计范围：`rtunnel/` 下 267 个 C/C++ 源文件、20 个 shell 脚本、23 篇文档、99 个前端文件、
12 个插件、28 个 Python e2e 与 6 个 shell e2e（数量与版本以实际仓库为准）。日期 2026-12-14。

结论先说：**代码里几乎没有 `TODO/FIXME`，问题不在“没做完”，而在“同一件事做了两遍，且第二遍只在注释里说明”**。
共整理出 12 组重复实现、5 项未固化的手工约定、4 处文档与实现不一致。已按“会不会导致设备装错/排障判错”
排了优先级，见 §5。

> **2026-12-14 更新：21 条已全部处理**（P0–P3，见 §5 状态列）。每条的“已处理”都写了做法与回归方式；
> 少数只做到“可追溯/有归属”而不是彻底消灭（B2 的三端同号、C1 的正文级合并），原因写在各条目下。
> 后续再发现重复实现，按同样格式登记到这里，不要只留在提交说明里。
>
> **2026-12-15 第二轮复查**：用同一套 8 行窗口扫描（这次覆盖 .vue/.js/.py/.sh）又找出 12 组跨文件重复，
> 收进 §1 的 A13–A24，全部做了复用封装并跑过受影响用例；其余命中判定为“有意样板”，列在 A25。

判定口径：

- **重复实现**：同一语义的能力在两处以上各自维护，改一处不会自动改另一处；
- **临时方案**：能工作，但依赖人记住步骤、或依赖注释而不是检查；
- **不算问题**：看起来像重复，但服务不同对象（例如 relay / agent / client 的三个 `install.sh` 主体，
  共享的是库，不是脚本）。

---

## 1. 同一能力多套实现

### A1. RTNP 帧编解码有两套，其中一套把协议常量写死在代码里（已处理）

- 正式实现：`rtnp/codec.cpp`（`Buffer/Decoder/Writer/Reader`），agent、client、relay 的
  `terminal.cpp` 都用它，帧头常量在 `rtnp/frame.hpp`。
- 第二套：`relay/admin/backend/device/proxy_util.cpp:74` 的 `sendFrame` / `recvFrame`，
  手写大端字段，magic 和版本号直接写成 `"RTNP"`、`1`（`proxy_util.cpp:80-81`）。
- 分叉点：`recvFrame` 只校验前 4 个字节，不校验版本；分帧上限用的是 `rtnp::MAX_PAYLOAD`，
  但 `HEADER_SIZE`、`VERSION` 是字面量。协议升级时这里不会被编译器提醒。
- 建议：`proxy_util` 改用 `rtnp::Writer` / `rtnp::Decoder`；最低限度也把 `"RTNP"`、`1`、`16`
  换成 `rtnp` 的常量。这一组改动面小，收益是“协议只有一处定义”。

- **已处理**：帧头编解码收进 `rtnp/frame.hpp` 的 `encodeHeader` / `decodeHeader`
  （magic/version/reserved/长度上限一处校验），`codec.cpp` 的 `send` 与 `Decoder::next`、
  `proxy_util.cpp` 的 `sendFrame` / `recvFrame` 都改用它；代理里的 `0x10…0x16` 换成
  `rtnp::OPEN/OPEN_OK/OPEN_FAIL/DATA/WINDOW/CLOSE/RESET`。
- 顺带发现第三份解析：`relay/admin/backend/device/api_proxy_ws.cpp:47` 内联的
  “读 16 字节 + 比较 RTNP” 也改成 `decodeHeader`（它还多了一层 payload 上限校验）。
- 回归：`tests/codec_test.cpp` 增加帧头往返与 magic/版本/超长拒绝用例，`rtnp-codec-test` 全过；
  `admin/terminal`、`permission_e2e.py`（含 `/device/<devid>/<port>/` 代理）通过。

### A2. “单个 HTML + gzip + ETag”的静态站点托管有三份（协商已合并）

| 位置 | gzip 协商 | 其他 |
|---|---|---|
| `relay/admin/.../admin_server.cpp:52` `adminAcceptsEncoding` | 完整解析 q 值，支持 `br` | 内嵌/磁盘两种来源、ETag、precompress |
| `agent/agent_web.cpp:139` `acceptsGzip` | 与 admin 几乎逐行相同（改名 + `hv::tolower`） | 自带 `WebAsset`、`assetEtag`、`serveAsset` |
| `client/client_web.cpp:90` `acceptsGzip` | 只做 `ae.find("gzip")` | 没有 q 值处理 |

- 分叉点：`Accept-Encoding: gzip;q=0` 在 admin 与 agent 上不压缩，在 client 上仍返回 gzip。
  三处各有一份 `parseListen`、`sameOrigin`，同源检查的边界条件也各写一遍。
- 建议：抽 `common/local_web.{hpp,cpp}`：`acceptsEncoding()`、`parseListen()`、`sameOrigin()`、
  `serveAsset(etag/gzip)`。admin 的版本作为基准，client 直接复用，`client_web` 能少 40 行。

- **已处理（协商部分）**：`common/http_encoding.hpp` 的 `hvAcceptsEncoding(ae, want)` 是唯一实现
  （显式项优先于 `*`、尊重 `q=0`），三处都调它，client 的 `q=0` 行为随之修正；client 补
  `Vary: Accept-Encoding`，三处 `Cache-Control` 统一 `no-store`。
- **保留差异**：三处的存储形态不同（磁盘 + 预压缩 / 内嵌 blob / 单文件），抽一个“静态站点类”
  会把磁盘、内嵌、ETag 策略全塞进去，反而更难读。会分叉的是协议协商，已经合并。
  `parseListen`/`sameOrigin` 仍各一份：前者绑定各端 CLI 语义（agent 有 `--allow` 端口表，
  client 只有 SOCKS 端口），后者 admin 与 agent 是不同来源校验（host 头 vs Origin 头）。

### A3. “安装成功”的判据有四处，且失败归因不一致（已处理）

同一个验收标准（版本对上 + `priv=helper`）出现在：

| 位置 | 判据 | 失败提示 |
|---|---|---|
| `deploy/agent/install.sh:652` | `systemctl is-active` 两个 unit + `User=` + `--check-helper` | 具体服务名 |
| `relay/admin/backend/deploy/api_install.cpp:324` | 同上的内嵌副本 | `install.sh 失败` |
| `relay/admin/backend/deploy/api_deploy_jobs.cpp:627` | 轮询设备 `SYSINFO` 的 `helper_ok` + `version` | “以 root 重装 agent” |
| `relay/admin/backend/deploy/dist_scheduler.cpp:127` | `helper_ok` + `helper_id` 长度 64 + 版本相等 | `version not confirmed` |

- 分叉点：版本比较三处是字符串相等，`api_install.cpp:64` 的 `versionCmp` 又是另一套语义（用于选“最新包”）。
  失败归因统一写着“重装 agent”，而现场更常见的是 helper 与插件兼容标识不一致（本次 1.6.110 之前
  `.56` 就是这种情况），按提示重装解决不了。
- 建议：把“安装成功”定义成一条协议：agent 的 `--check-helper` 输出 JSON
  `{ok,version,helper_id,priv}`，脚本、部署作业、OTA 调度都只解析这一份；relay 侧抽一个
  `installAcceptance()`，四处共用同一段判定与同一段修法提示。

- **已处理**：判据收成两层，每层只有一份。
  - **设备侧**：`install.sh --check`（`deploy/agent/install.sh` 的 `accept_check`）检查
    二进制可执行 + 版本 + 两条 unit 在跑 + 运行身份 + 以 rtunnel 身份 `--check-helper`；
    `--start` 装完调同一函数，内嵌安装脚本（`api_install.cpp`）也是 `install.sh --check`，
    不再自己拼 systemctl 判断。
  - **遥测侧**：`deploy/install_acceptance.{hpp,cpp}` 的 `checkInstalled()` 判
    版本 / 快照时间 / `helper_ok` / `helper_id` 长度，`api_deploy_jobs.cpp` 与
    `dist_scheduler.cpp` 共用；失败文案来自 `acceptanceHint()`，区分“版本没换”“helper 没起”
    “helper 标识不一致”“快照过期”，不再一律让人重装 agent。
  版本号比较仍用字符串相等（OTA 只推精确版本）；`versionCmp` 只用于“选最新包”，语义不同、各自保留。

### A4. 两个打包脚本的公共部分逐字重复（已处理）

`deploy/build_packages.sh` 与 `deploy/package_agent.sh`：

- `finish()`（`build_packages.sh:156`）与 `package_agent.sh:262-265` 的内联块：SHA256SUMS + ustar + `gzip -9 -n`；
- `strip_pkg_bin()`（`build_packages.sh:115` / `package_agent.sh:140`）：交叉 strip 探测逐字相同；
- `check_portable()`（`:98` / `:75`）：`libhv.so` 依赖检查，只差在报错文案；
- `bin_arch()`（`:75` / `:46`）：ELF `e_machine` 映射完全相同。
- 另外 `package_agent.sh` 内部自己就有四套架构判断：`bin_arch`（`:46`，ELF 头）、`case`（`:92`）、
  `norm_arch`（`:103`）、`elf_arch`（`:116`，用 `file -b`），语义还不一致（有的返回 `armv7l`，有的返回 `arm`）。

- 建议：抽 `deploy/lib/package.sh`（`arch_of_elf` / `norm_arch` / `strip_pkg_bin` / `check_portable` /
  `finish_pkg`），两个脚本 `source`。架构表与 `api_install.cpp:52` 的 `archCandidates` 保持同一张，
  必要时由同一份数据生成，避免“relay 认 armv8l、打包脚本不认”这类问题。

- **已处理**：公共段抽到 `deploy/lib/package_common.sh`（`pkg_norm_arch` / `pkg_elf_arch` /
  `pkg_check_arch` / `pkg_check_portable` / `pkg_strip_bin` / `pkg_run_bin` / `pkg_version_of` /
  `pkg_check_version` / `pkg_finish`），`build_packages.sh`、`package_agent.sh`、`build_plugins.sh`、
  `publish_plugins.sh` 全部 source 它；`package_agent.sh` 原来的四套架构判断收成一套
  （`pkg_norm_arch` 认 `arm/armv6l/armv7l/armv8l/armhf`，`pkg_elf_arch` 直接读 `e_machine`，
  不再用 `file -b` 的本地化输出）。`api_install.cpp` 的 `archCandidates` 仍在 relay 侧（要按
  设备实际上是哪个名字挑包），暂未合并，避免为了统一而把包目录约定绑死在 C++ 里。

### A5. relay / client 的 `install.sh` 是近亲复制，原子软链切换有 11 份（已处理）

- `relay/install.sh:121` 与 `client/install.sh:86` 的 `do_rollback()` 除了链接名完全一致；
- manifest 解析 `json_str()`、`M_NAME/M_VERSION/M_ARCH` 校验、版本自检、架构校验（`relay:166` / `client:119`）
  也是复制；
- `tmp=$BIN/.rtunnel-*.$$; ln -s; mv -f` 这套原子切换在
  `agent/install.sh:168,375,624`、`client/install.sh:95,153,202,208,213`、`relay/install.sh:130,201,280`、
  `agent/agent-boot-check.sh:45` 共 11 处。
- 建议：`deploy/lib/install_common.sh`：`manifest_field()`、`verify_pkg()`、`switch_link()`、`rollback()`。
  三个 `install.sh` 保留各自的主体（unit、路径、权限确实不同），只共享这四件事。

- **已处理**：公共段落到 `deploy/lib/install_common.sh`（`inst_manifest_field` / `inst_verify_sums` /
  `inst_current_target` / `inst_version_of` / `inst_refuse_downgrade` / `inst_switch_link` /
  `inst_rollback` / `inst_prune`），三个 `install.sh` 都从脚本同目录引入，打包时随包复制，
  安装后复制到 prefix（`--status/--rollback` 用 prefix 那份）。install.sh 主体（unit、路径、
  权限、插件、helper）保持各自一份——这三件事确实不同，合成一个脚本只会更难读。
  `agent-boot-check.sh:45` 的切链没并入：它在开机自检里用 `set -e` 直切，依赖 lib 会让
  自检脚本多一个必须先有文件的前提，收益不值。

### A6. 服务管理有两条通道，一条已无页面使用（已删除原生通道）

- 插件通道：`sysop-svc` 的 `svc_list/svc_logs/svc_control…`，管理台与设备页都用这条。
- 原生通道：RTNP `OPEN_SVC` + `/ws/svc/<devid>`（`api_fs_ws.cpp` 的 `tag=svc`、`agent/svc_session.*`）。
- 证据：前端 grep `/ws/svc` 只剩 `ApiDocPanel.vue:220` 的说明文字；`docs/design/rtunnel.md:673,733`
  仍把它写成服务管理通道。
- 建议：二选一。保留则写明“内部/调试通道，管理台不再使用”，并从 API 文档页撤下；
  删除则同时清理 `OPEN_SVC`、`svc_session` 与文档。不要让它停在“能连但没人用”的状态。

- **已处理（删除）**：原生服务通道整套移除——agent 的 `svc_session.*` / `svc_service.*`（约 1000 行）、
  `/ws/svc` 入口（本地页与管理台）、`openSvcStream`、relay 的 OPEN_SVC 路由与 ACL `svc` 位、
  `device.svc` 权限资源、`/caps` 的 `svc/svc_rw` 字段、设备页的能力开关、client 的权限位与标签。
  `rtnp` 的 `0x0020` 标注为已退役且不复用（老客户端发来会得到 `OPEN_FAIL`）。
  `shared/web/svc-ui.js` 更早就不存在了，CMake 一直在生成空资源——这条通道其实只剩后端在自说自话。
- 回归：`admin/device-mgmt`、`admin/a11y`、`local/page`、`client/web`、`permission_e2e.py`、
  `deploy_e2e.py` 全过；服务卡片仍由 `sysop-svc` 插件提供（`admin/plugin-svc` 通过）。

### A7. 插件卡片有两条 WebSocket 通道，规范只写了其中一条（已补文档）

- `/ws/plugin-rpc/<devid>`：`plugin-bus.js:32`，`plugin-ui.md` §7 定义为“每设备一条、所有卡片共用”；
- `/ws/plugin/<devid>/<plugin>/<op>`：`PluginCards.vue:1958`，串口/日志这类 `stream` 卡片使用。
- 现状：两条都在用，但规范只描述 rpc；stream 通道的存在理由只在
  `PluginCards.vue:1940` 的注释里（单向高频、HEX 视图）。
- 建议：在 `plugin-ui.md` §7 增加“流式通道”小节：适用卡片类型、与 rpc 的权限/审计同规则、
  为什么不能共用一条（背压与二进制载荷），以及断开后的重连策略。

- **已处理**：`plugin-ui.md` §7.6 加“流式通道”对照表（用途/载荷/连接数/背压/生命周期），
  写明鉴权与 rpc 同规则、写帧是 base64、以及**故意不自动重连**的理由（串口断开后静默重连
  会让连续输出其实来自不同会话）。`§7.7 设备本地页` 顺延。
- 顺带：`api_plugin_ws.cpp` 里的 `0x13/0x15/0x16` 也换成 `rtnp::DATA/CLOSE/RESET`（A1 的漏项）。

### A8. 11 个插件的入口样板逐份复制

`agent/plugins/*/plugin_*.cpp` 每个都有约 25 行完全相同的 `rt_plugin_invoke`：
解析 JSON → 校验是对象 → `runGroupX` → 兜底错误 → `dump` → `malloc/memcpy`；
只有 `runGroupX` 与错误文案不同。`lan-scan` / `lan-nmap` 还各自复制了 `dupStr`
与“JSON 转 int”的小函数（`plugin_lan_scan.cpp:194,224` / `plugin_lan_nmap.cpp:477,628`）。

- 建议：在 `agent/plugin/rt_plugin.h`（只依赖 libc + JSON 头）里加
  `RT_PLUGIN_IMPL(run_expr, err_text)` 宏，或提供
  `rt_plugin_reply(const json&)` / `rt_plugin_args(const char*)` 两个内联函数。
  插件数量还会涨，这是收益最直接的一处。

- **已处理**：新增 `agent/plugin/rt_plugin_json.hpp`，`RT_PLUGIN_INVOKE(runFn, err_text)`
  展开出 `rt_plugin_invoke`（参数兜底、`malloc` 应答、异常转 `{ok:false}`）。11 个插件都改成
  只写 `runPlugin(op, params)`；`dupStr`（lan-scan/lan-nmap）、`dupJson`（sysinfo-proc/storage）、
  `jsonToMalloc`（sysop-dev）全部删除，`sysop-host` 的 `limits` 补 pid 逻辑进 `runPlugin`。
- 验证：ctypes 直接 dlopen 11 个 `.so`，按 `ops_json` 逐个调用只读 op，全部返回带 `ok` 的对象；
  未声明 op 一律 `{ok:false,error}`；`admin/plugin-{host,svc,proc,sec,net-variant,storage,lan-plugins}`
  七套 UI 用例全过。
- 版本：11 个插件各 +1 patch（内容变了但行为不变，只为让设备端能区分构建），
  `plugin.json.version` 与 `kDesc` 同步。

### A9. shell e2e 六份 harness，Python 已统一

- `tests/{proc,net,storage,sysinfo,dist_scope,ota}_e2e.sh` 各自有 `cleanup`、`free_port`、
  启 relay、启 agent、等上线、`api()` 封装，重复 40–60 行；
- Python 侧 28 个脚本里只有 18 个 `import e2e`（共用 `free_port`/`Server`/`api`/`run`），
  `permission_e2e.py`、`relay_sync_e2e.py`、`compat_e2e.py` 等仍自己搭环境。
- 建议：先抽 `tests/lib/e2e.sh` 与 `e2e.py` 对齐；再把剩下的 Python 用例并入 `e2e.py`。
  最终目标是“搭环境只有一份”，不是“只有一种语言”。

- **已处理**：新增 `tests/lib/e2e.sh`（`e2e_init`/`e2e_start_relay`/`e2e_start_agent`/`e2e_login`/
  `e2e_track`/`e2e_cleanup_hook`），6 个 shell 用例改用它；`e2e.py` 补齐
  `Relay`/`start_relay`/`start_agent`/`stop`/`Admin`，6 个 Python 用例改为 import。
  顺带修好两处真问题：`e2e.wait_log` 不认 `--log-file` 的日期切片（`<name>.YYYYMMDD.log`），
  以及 `start_relay` 没有默认 `--admin-file-dir`（权限用例往 `<db 目录>/files` 丢文件却读不到）。
- 回归：6 个 shell + 6 个 Python 用例逐个跑过（8/11/20/11/16/18 与各 shell PASS）。
  `proc_e2e` 的信号投递依赖 root helper，非 root 机器改为显式 SKIP 而不是失败。

### A10. 前端格式化函数四份起

| 函数 | 位置 | 差异 |
|---|---|---|
| `bytes` | `shared/utils.js:3`、`PluginCards.vue:628`、`TtyManager.vue:188`、`ChannelsPage.vue:270` | 精度与上限不同；TtyManager 只到 MB，PluginCards 到 GB |
| `ago` | `shared/utils.js:52`、`ChannelsPage.vue:278`、`DeviceView.vue:591`（`agoText`） | 文案不同 |
| `fmtTime` | `PluginView.vue:517`、`pages/plugin-detail.vue:299`、`pages/plugins.vue:346` | 三份同义 |

- 说明：`src/client` 与 `src` 是同一个 Vite 工程的两个入口，可以 `import '@/shared/utils.js'`，
  “入口不同”不构成复制理由。
- 建议：统一到 `shared/utils.js`；`bytes` 增加 `iec` 参数（已有），卡片里按需调用。

- **已处理**：`shared/utils.js` 新增 `timeShort()`（到分钟）与 `agoText(ms, never)`（补「前」，
  「从未发生」按调用方给的占位）；七处本地 `bytes`、三处 `fmtTime`、两处 `ago` 全部改成 import
  （插件页用 `bytesIec as bytes` 保住 KiB/MiB 口径，分发页传 `iec=true`）。
- 回归：`admin/{plugins,plugin-detail,plugin-center-ui,devices,device-mgmt}`、`local/page`、
  `client/web`、`npm run check:ui` 全过。

### A11. 管理 API 的工具契约有两套来源

- AI 助手：`ai_tools.cpp:15` 手写 21 个工具的 name/description/properties；
- MCP：`deploy/rt-mcp.py` 从 `openapi.json` 生成，`openapi.json` 由 `api-docs.js` 在构建期产出。
- 风险：新增管理接口时 OpenAPI/MCP 自动有了，AI 不会；两个工具的描述各写一遍。
- 建议：短期加一个检查脚本（类似 `check:ui`）比对 `ai_tools.cpp` 的 operationId 集合与
  `openapi.json` 的差集，缺了就报错；长期让 AI 工具也由 OpenAPI 生成，模型侧描述放 `prompt_library.md`。

- **已处理（短期的可判定部分）**：`web/scripts/check-ai-tools.mjs` 已接入 `npm run check:ui`。
  它不比对 OpenAPI——两边是语义映射（`list_devices` ↔ `GET /api/v1/agents`），按名字求差集
  只能制造噪音；改为钉住 `ai_tools.cpp` 内部的「声明 ↔ 分派」一致性：
  每个 `fn("x", "说明", ...)` 必须非空说明、必须出现 `name == "x"` 分派，反过来也不许有孤儿分派；
  工具总数（21）写死，新增工具时强制改一次这个数字。
- 实测能抓到漂移：把 `list_relays` 的分派改名后立即 `FAIL 有分派但没有声明: list_relays_x`。
- 剩余：让 AI 工具由 OpenAPI 生成仍是长期项，需要先决定两者字段怎么映射。

### A12. 成功响应没有统一 helper

`api_reply.hpp` 提供 `apiError/apiBad/apiNotFound/apiOk`，但 `apiOk` 只覆盖 `{"ok":true}`。
带数据的成功响应没有 helper：后台共有 254 处 `ctx->send(...)`（含流式与异步 writer），
而 `apiOk` 只有 5 处调用。错误响应已统一（594 处），成功响应没有。

- 建议：加 `apiJson(ctx, j)`（或 `apiData(ctx, data)`），新代码只允许用它；存量按文件顺手替换，
  不做一次性大改。这条不涉及行为，只是让“怎么回包”只有一个答案。

- **已处理**：`api_reply.hpp` 加 `apiJson(ctx, j)` 与 `apiOkJson(ctx, extra)`；27 个文件里
  单行的 `ctx->send(x.dump())` 与裸 `{"ok":true}` 全部换成这两个（共 84 处）。
  三处 `ctx->send(cond ? cached_text : j.dump())` 保留原样——它返回的是预序列化字符串，
  转成 json 再序列化是净损失。
- 回归：`permission_e2e` 18/18、`deploy_e2e` 46/46；`admin/{smoke,tenants,audit,billing,certs,
  files,deploy,tasks,operations,playbooks,alerts,settings,relay-list,usage,events,forms}` 全过。
- 顺带修了 `admin/smoke` 的一处过期断言：手机上「插件」已是平铺页签（不再在「更多」里），
  用例还在下拉里找它，从重新生成 `dist` 起必失败。现在改成断言平铺顺序与「更多」内容。

### A13. 本地 Web 工具与内嵌资源托管有多份（已处理）

- `agent/agent_web.cpp` 与 `client/client_web.cpp` 各有一份 `parseListen`、`sameOrigin`、
  `WebAsset`（gzip 协商/懒解压/ETag）；`relay/admin/backend/core/admin_deps.cpp` 的 WS 同源
  检查又是第三份，大小写与路径处理还不一致。
- **已处理**：新增 header-only `common/local_web.hpp`（`rtweb::loopbackHost` / `parseListen` /
  `originMatchesHost` / `WebAsset` / `serveAsset`）。agent 默认端口 8080、client 8081 作为参数传入；
  三端同源判断统一为“比较 scheme://authority 的 authority，大小写不敏感，空 Origin 放行”。
  admin 的 `wsAuthorizeIn` 也改用 `originMatchesHost`。
- 回归：`cmake --build` 三端通过；`client/web` 35/35、`local/page` 35/35；`stream_idle/kick` 通过。

### A14. agent 抓命令输出/写文件有三份（已处理）

- `agent_post.cpp` 的 `diagRun`/`diagWrite`、`agent_power.cpp` 里同名的 static 副本、
  `net_service.cpp` 的 `runCmd` 都是 `popen` + `fread` 截断；参数是 cap 还是固定 `kMaxFile` 不同。
- **已处理**：`agent/agent_util.{hpp,cpp}` 提供 `agentRunCmd(cmd, cap)` 与 `agentWriteFile(path,data)`；
  三处改为调用（`net_service` 传 `kMaxFile`，仍会读完丢弃超出部分避免子进程写满管道阻塞）。
- 回归：`agent`/`relay` 构建通过；`exec_e2e` 42/42、`playbook_e2e` 26/26。

### A15. AI 文本截断与字段名校验各两份（已处理）

- `ai_assist.cpp` 与 `ai_forms.cpp` 各有一份逐字相同的 `clampText`（UTF-8 边界截断）和 `fieldKeyOk`
  （允许驼峰，长度 ≤40）。
- **已处理**：声明收到 `ai/ai_internal.hpp`，实现放 `ai/ai_common.cpp`；两个文件只引用。
- 回归：`npm run check:ui` 的 ai-forms/ai-tools 检查通过；`relay` 构建通过。

### A16. 设备代理的 Cookie 命名空间过滤有两份（已处理）

- `device/api_proxy.cpp` 与 `device/api_proxy_ws.cpp` 都内联同一段“只转发 `d_<devid>_<port>_` 前缀
  Cookie，去掉前缀”。WS 文件里还留着一组无用变量。
- **已处理**：`device/proxy_util.{hpp,cpp}` 新增 `scopedForwardCookie(cookie, devid, port_s)`，两处调用。
- 回归：`permission_e2e` 18/18（含 Web 代理路径）；`relay` 构建通过。

### A17. 前端文本/时长/版本比较散落多份（已处理）

- `text()` 在 client 的 `ClientApp/SettingsPage/TtyManager/DevicePage/ChannelsPage` 共 5 份；
  `fmtUptime()` 在 `ClientApp/SettingsPage` 2 份；`cmpVer()` 在 `PluginView.vue/plugin-detail.vue` 2 份。
- **已处理**：收进 `shared/utils.js`：`text`、`fmtUptime`、`cmpVersion`；5+2+2 个文件改为 import 引用。
- 回归：`npm run check:ui`、三入口构建、`client/web` 35/35、admin UI 套件全过。

### A18. Token 状态/到期文案两份（已处理）

- `pages/tokens.vue` 与 `pages/access/[id].vue` 各定义 `statusText/statusType/expiryText`。
- **已处理**：新增 `shared/token-status.js` 导出 `tokenStatusText/tokenStatusType/tokenExpiryText`；
  两个页面用别名 import（模板无需大改）。
- 回归：`admin/access`/`admin/tokens` 相关 UI 套件（`admin/smoke`、`admin/dashboard` 等）通过；
  `npm run check:ui` 通过。

### A19. 安装包/插件包分片上传两份（已处理）

- `pages/deploy.vue` 与 `pages/plugins.vue` 逐行复制 `putChunk` + 8 MiB 分片循环；唯一差别是
  插件 URL 已经带 `?dir=`，追加参数用 `&`。
- **已处理**：新增 `shared/upload.js`：`postChunk` + `uploadFileChunked({url, sep, file, onProgress})`；
  deploy 用 `sep='?'`、plugins 用 `sep='&'`。`repo-backend.js` 的上传带断点续传/取消语义，保留不动。
- 回归：`npm run build`、`build:local`、`build:client` 通过；`admin/deploy-quick` 与 UI 套件通过。

### A20. 窄屏断点与可见轮询各有多份（已处理）

- admin client 的 `TtyManager/DevicePage/DevicesPage/ChannelsPage` 各写一份 `narrow` +
  `window.resize` 监听（阈值 760）；`DevicePage/DevicesPage` 再各写一份 3s `setInterval` +
  `document.hidden`；admin `pages/clients.vue`/`streams.vue` 又各一份 5s 版本。
- **已处理**：`shared/useBreakpoint.js` 增加 `isNarrow`（≤760）；新增 `shared/useVisiblePoll.js`
  （挂载即拉一次、可见才定时调用、卸载清理），client 两页与 admin 两页都用它；
  删除 4 处手写 resize 监听与 4 处 timer 样板。
- 回归：`client/web` 35/35、`admin/smoke` 21/21、`admin/devices` 19/19、`admin/dashboard` 17/17；
  三入口构建通过。

### A21. 串口候选（ttyOptions）两份，且 MonitorTab 引用了未定义变量（已处理）

- `components/DeviceView.vue` 与 `components/tabs/MonitorTab.vue` 各有一份 `ttyOptions` 计算：
  字典串口 + 上报串口 + 自动发现 + `sysinfo.serial` 按路径去重。
- 拆分后 `MonitorTab.vue` 里仍在读 `dictTtys.value`，但该文件没有 `dictTtys` 定义（原变量留在
  `DeviceView`），是实际运行时会 `ReferenceError` 的 bug；另外 `DeviceView` 还留着已经迁到
  `MonitorTab` 的 `.chart-box/.series-bar` 死样式。
- **已处理**：新增 `shared/tty-options.js` 的 `buildTtyOptions(dictTtys, ttys, discovered, serial)`；
  `MonitorTab` 增加 `ttyDict` prop，由 `DeviceView` 传 `:tty-dict="dictTtys"`；两处都调用共享函数；
  删除 `DeviceView` 里已失效的 chart 样式。
- 回归：`local/page` 35/35、`admin/devices` 19/19、`client/web` 35/35；三入口构建通过。

### A22. 设备表格多选/预选打勾两份（已处理）

- `pages/distribute.vue` 与 `pages/ota.vue` 各有一份跨页多选合并（本页取消删、本页选中加）与
  `applyPreset`（路由带的 devids 只勾当前页可选行）。
- **已处理**：新增 `shared/device-select.js`：`selectPageRows(selected, pageRows, pickedRows)` 与
  `checkPresetRows(table, pageRows, preset, ok)`；ota 传 `selectable` 过滤架构不匹配，distribute
  传 `row.online` 过滤离线。
- 回归：`admin/deploy-quick` 35/35（含分发/OTA 相关）与三入口构建通过。

### A23. 三个 Vite 入口配置重复（已处理）

- `vite.config.js` / `vite.local.config.js` / `vite.client.config.js` 各自重复 Vue + Element Plus
  的插件数组与 `@ -> ./src` 别名。
- **已处理**：新增 `vite.shared.js` 导出 `vueElementPlugins()` 与 `srcAlias()`，三个配置只保留
  各自的 base/outDir/rollup input 等差异。
- 回归：`npm run build`、`npm run build:local`、`npm run build:client` 通过（产物大小一致）。

### A24. e2e 测试启动/收尾与裸 RTNP Peer 多份（已处理）

- `tests/` 下 5 个较新的 Python e2e（bandwidth/billing/usage/tenant/events）和 exec/playbook
  各自重写清库、建 files 目录、free_port、LD_LIBRARY_PATH、relay/agent/client 的 `Popen` 与
  收尾 kill；`events_e2e`/`exec_e2e`/`playbook_e2e` 还各自再起第二/重启 agent。
- `stream_idle_e2e.py` 与 `stream_kick_e2e.py` 各自定义了几乎相同的 RTNP 帧收发与 `Peer` 类。
- **已处理**：`tests/e2e.py` 增加 `prepare_dir`、`make_env`、`start_client`、`spawn_agent`
  （`start_agent` 改为调用 `spawn_agent` 后再等认证，供预期被拒的用例用 `spawn_agent`）；
  `stream_idle`/`stream_kick` 也改用 `e2e.start_relay`/`relay.stop`。新增 `tests/rtnp_peer.py`
  统一 `hdr/rstr/recv_frame/Peer`，两个流测试只保留场景断言。
- 回归：`bandwidth_e2e` 6/6、`billing_e2e` 27/27、`usage_e2e` 13/13、`tenant_e2e` 26/26、
  `events_e2e` 24/24、`exec_e2e` 42/42、`playbook_e2e` 26/26、`stream_idle_e2e`、
  `stream_kick_e2e` 全部通过。

### A25. 复查中判定为“有意重复/结构相似”的部分（不再强行合并）

- `admin_db_accounts.cpp` × `admin_db_admin_tokens.cpp`：`prepare/bind/step` 的 SQL 样板与
  “按 id 查回整行 JSON”的片段相似，但表结构、列与 `tokenJson` 字段不同，合并要先抽象列绑定层，
  收益低于风险；保留并在此登记。
- `api_fs_ws.cpp` × `api_plugin_ws.cpp`：会话结构体与线程循环相似，但一条是文件通道（含部署直推），
  一条是插件通道（只读写字节）；共享的只有 10 行关闭 fd，不抽公共基类。
- 各 e2e 文件顶部的 import/ROOT 定位与 `main()` 开头三行端口/echo 准备仍重复；已共享的是
  “启动与收尾”这类容易漏杀进程的部分，剩余属于可读性样板。
- `agent/plugins/*` 的 C ABI 导出签名是 A8 已确认必须重复的部分，不算重复实现。

### A26. 设备串口配置/控制台在旧页面与 `sysop-dev` 插件里两套并存（已处理）

- **证据**：旧链路是 `relay/admin/backend/device/api_tty.cpp`、`api_tty_ws.cpp`、
  `admin_db_tty.cpp`（`tty_config` 表）+ `agent/agent_streams.cpp` 的 `OPEN_TTY`/TTY 配置推送 +
  `MonitorTab.vue` 的「串口配置」页签 + `pages/tty/console.vue`；插件侧已有
  `agent/plugins/sysop-dev/plugin_dev.cpp` 的 `serial` / `serial_open`，但只支持波特率与 8N1。
- **分叉点**：别名、启用状态、数据位/校验/停止位、只读监听、强制接管只在旧链路可用，
  插件控制台不读配置；两个入口的权限和页面分散。
- **建议与验收**：把配置与完整串口参数迁进插件，删除旧页签与旧接口/WS/表；配置落插件
  `data_dir/serial.json`，`serial_open` 支持 `mode=normal|monitor|takeover` 与完整 termios。
- **已处理**：
  - `sysop-dev` 新增 `serial_config_save` / `serial_config_delete`，`serial` 返回端口+配置+RX/TX；
    UI 增加串口配置表、配置表单，控制台支持模式/串口参数/只读与接管确认。
  - `agent_streams.cpp` 插件 tty 流支持完整 termios、只读监听（挂到现有 owner）与强制接管；
    `api_plugin_ws.cpp` 按设备返回的只读标记同步会话权限。
  - 删除旧串口页签、`pages/tty/console.vue`、`/ws/tty`、`/ttys` API、`tty_config` 表同步、
    `TTY_LIST_REQ/TTY_CFG_SET` 帧；客户端直连串口仍保留 `OPEN_TTY` + `allow_tty` 白名单。
  - 回归：`tests/ui/admin/plugin-serial.js` 覆盖配置保存/删除、只读监听扇出、强制接管替换与
    确认；`admin/smoke`、`admin/mobile`、`local/page`、`admin/device-mgmt`、`admin/plugin-*`、
    `client/web` 全部通过。顺带修复插件 RPC 合并订阅对新页面不补发已有数据的问题。

---

## 2. 临时方案与未固化的手工步骤

### B1. 内嵌前端产物入库，但 CI 不校验是否过期（已处理）

- `rtunnel/agent/web/index.html`（1.3 MB）与 `rtunnel/client/web/index.html`（676 KB）是
  `npm run build:local` / `build:client` 的产物，被 git 跟踪；
- CI（`.github/workflows/rtunnel.yml:101`）只跑 `npm run build`，而 `package.json` 里
  `build` 不包含 `build:local` / `build:client`。
- 后果：改了 `DeviceView` 或 client 页面但忘记重新生成，包里带的是旧页面，CI 全绿。
- 建议：CI 增加一步 `npm run build:local && npm run build:client && git diff --exit-code`；
  或者改成构建期生成、不再入库（需要调整 CMake 的 blob 依赖）。

- **已处理**：CI 增加“单文件页面与源码一致”一步，重跑两个构建后 `git diff --exit-code`。
  两个产物的构建是确定性的（连跑两次 sha256 不变），所以不会误报。加检查时正好抓到一个真实的
  过期产物：`client/web/index.html` 缺 `sysop-card` 样式，说明上次改完页面没重新生成。

### B2. 版本号是“提交序号”，三端共号（已补构建来源）

`.githooks/pre-commit` 每次提交把 `base/hversion.c` 的 PATCH +1，relay/agent/client 的
`--version` 都取这个值。文档提交也会让设备版本号变化。

- 风险：分两次构建（中间夹了别组件的提交）再用同一个 `--version` 发布，会出现
  “同版本号、不同代码”的 relay 与 agent 包；事后只能靠构建时间猜。
- 建议：发布流程固定为“同一 commit 一次构建三端”（`build_packages.sh --component all`
  已在同一次调用里做，但 agent 走 `build_mp135.sh`，需要串在同一个脚本步骤里）；
  发布记录里写明 commit。

- **已处理（2026-12-21）**：三个组件的 `manifest.json` 都写入 `commit` 与 `built_at`
  （`deploy/lib/package_common.sh` 的 `pkg_commit`/`pkg_built_at`）；新增统一入口
  `deploy/build.sh`，一次 `--component all` 调用内完成三端编译与打包（agent 不再单独走
  `build_mp135.sh`），`DEPLOY.md` 发布规范已按该入口重写。

### B3. 安装路径散落在 3 个后端文件与多个脚本（后端已收）

`/opt/rtunnel/agent`、`/opt/rtunnel/agent-root`、`/opt/data/etc` 在
`api_deploy_jobs.cpp:77,281,410`、`api_install.cpp:304,319`、`api_deploy_hosts.cpp:173` 各写一遍，
agent 侧另有 `agent_main.cpp:42,89`、`agent_app.hpp:78`。

- 风险：改安装布局（例如 root helper 换目录）要同时改 C++、shell、文档，漏一处就是
  “服务起不来但部署页显示成功”。
- 建议：relay 侧收一个 `deploy/install_layout.hpp`（prefix、conf、unit 名），shell 侧用
  `install.sh --print-layout` 输出同一张表给部署作业解析；至少让 C++ 不再手写字符串。

- **已处理（后端侧）**：新增 `deploy/install_layout.hpp`（四个 prefix、两个 conf 目录、
  `prefixOf`/`isSystemPrefix`），`api_deploy_jobs`、`api_deploy_hosts`、`install_acceptance`
  全部改用它；`api_install.cpp` 的内嵌脚本在开头定义 `PREFIX`，内部只引用变量。
- 未做：`install.sh --print-layout`。部署作业已经用 `--prefix` 显式传目录，加这个接口属于
  “为假设的未来需求设计”，等真有第二个消费者再说。

### B4. 发布/部署步骤有三份“都能用”的说明（已收敛）

`deploy/DEPLOY.md`（直推 + 部署页 + 发布）、`docs/dev.md:137-203`（打包/发布）、
`docs/design/deploy-packages.md`（包格式 + 自举时序）都各写了一遍命令与顺序。

- 建议：`DEPLOY.md` 作为唯一操作手册；`dev.md` 只留“构建与测试”，发布段改成链接；
  `deploy-packages.md` 只讲包结构与契约，不重复命令。

- **已处理**：`dev.md` 的「发布与自举」只留仓库布局与两条约束，命令全部指向 `DEPLOY.md`；
  `deploy-packages.md` §3 原来指向 `dev.md`（现在也指 `DEPLOY.md`），不再有第三条链路。

### B5. 开发期兼容分支还在跑（已写明移除条件）

约定是“开发阶段不写兼容层”，实际仍有：

- `api_plugins.cpp:284`：仓库目录只有 `.so`、没有 tar.gz 时回退；
- `tasks/task_store.cpp:42`：`devid` 与 `target` 双字段输出；
- `ai/ai_assist.cpp:96`：老页面不带 `fields` 时的覆盖逻辑。

- 建议：给每条写明“删除条件”（例如“仓库里没有 1.2.0 以前的目录后删”），
  或提供一次性迁移/清理脚本，不要让兼容分支无限期存在。

- **已处理（标注）**：三条都在代码原位写了「兼容什么、满足什么条件可以删」。
  保留而不是立即删除，因为它们的移除条件都依赖存量数据/旧页面，现在删会打断已部署版本。


---

## 3. 文档与实现不一致、规范互相覆盖

### C1. 五篇 UI 规范都在定规则（已定职责）

`uiue.md`、`design/plugin-design-system.md`、`design/plugin-ia.md`、`design/plugin-ui.md`、
`design/plugin-ixd.md` 都包含信息架构、交互、状态、验收中的两项以上：

| 文档 | 独有内容 | 与其他文档重叠 |
|---|---|---|
| `uiue.md` | 通用页面骨架、组件规约、移动端 | 信息架构、状态与反馈、文案 |
| `plugin-design-system.md` | 术语表、视觉 token、历史决策 | 信息架构、页面规格、交互模式库、状态矩阵、验收 |
| `plugin-ia.md` | 11 个插件逐页规格 | 页面模型、交互模式、文案与状态、验收 |
| `plugin-ui.md` | 卡片类型、WS 数据通道 | 信息架构、交互规范、状态模型、验收 |
| `plugin-ixd.md` | 任务流、键盘焦点、微交互 | 状态迁移、验收清单 |

- 后果：同一个问题（例如“空态怎么写”“动作后怎么反馈”）有 2–3 个“权威”位置，改一处就漂。
- 建议：明确分工并写进 `docs/README.md`：`uiue.md` 定通用骨架与组件；`plugin-ui.md` 定卡片与通道；
  `plugin-ia.md` 只放逐插件分组；`plugin-ixd.md` 只放任务流/键盘；`plugin-design-system.md`
  收敛为“术语 + 视觉 token + 决策记录”，页面规格章节改为链接，不再复述。

- **已处理（职责层面）**：`docs/README.md` 新增「同类内容只在一处维护」职责表，五篇文档开头
  各加一行“本文负责 / 其它见哪里”。正文里重复的段落没有一次性删完——那些是内容级合并，
  逐节做比一次性重写安全；先让“改哪一篇”有唯一答案。

### C2. `deploy-packages.md` §5 的 install.sh 契约已过期（已更正）

- §5（`:118`）写 `install.sh --pkg-dir DIR [--prefix P] [--start|--restart] …`，
  实际必需 `--variant` 与 `--version`（`deploy/agent/install.sh:198,205`）；
- 文档写“只做文件操作，装完不隐式 stop/start”，实际会停旧 root helper（`:362`），
  `--start` 在已接入设备上会重启；
- 退出码语义不一致：文档说包校验失败是 5，脚本里版本自检失败返回 4（`:217`），
  helper/unit 不安全返回 5（`:227,232`）。
- 建议：按“零参数安装”改造后的实际行为重写 §5，并把退出码做成脚本里的常量表 + 文档引用同一张。

- **已处理**：§5 已按零参数安装的实际行为重写——参数表补 `--check`，硬规则第 1 条改写为
  “只做文件操作，唯一例外是旧 root helper（root 拥有且在跑，不先 stop 无法替换）”，
  退出码表与脚本对齐（版本自检从 4 改成 5，4 补充“缺必需文件/与设备不兼容”）。
  退出码仍是**脚本里的字面量**，没有做成常量表：shell 里加常量不会自动被文档引用，
  真正防漂要靠部署作业按码分类（`api_install.cpp` 只看非零），所以没做形式化改造。

### C3. `plugin-design-system.md` §11 是已完成事项的路线图（已改为历史记录）

§11 以 P0–P4 的“待办”形式存在，但所有条目都已 ✅；P3 没有划掉却在正文写“整理完毕”。
新读者会误以为还有活没干。

- 建议：把 §11 移到 CHANGELOG 或删掉，只保留“设计与现状的差距”这类仍成立的结论。

### C4. `design/rtunnel.md` 仍把 `/ws/svc` 列为服务管理通道（已处理）

随 A6 一起改：flags 表把 `0x0020` 标为退役，WebSocket 清单换成 `/ws/plugin-rpc`，
“设备文件与服务管理复用同一条通道”的表只剩文件管理，旧的“服务协议 JSON hello/list/logs/action”
段落删除，`device.svc` 权限描述改成 `device.plugin.read/write`。

---

## 4. 已经统一、不要回退的部分

这些是本次审计里的正例，改相关代码时保持现状：

1. **设备指纹只有一份**：`common/device_fp.cpp`。部署作业与一键安装都调包内二进制的
   `--print-fingerprint`，注释明确写了“避免在 relay 侧再抄一份取网卡/读 machine-id 的逻辑”。
2. **任务模型已收成一张表**：`tasks/task_batches/task_events`，`TaskEngine` 一条调度循环，
   分发与插件部署只注册 stage（`dist_scheduler` / `plugin_scheduler`），没有各自的重试循环。
3. **上传写入只有一个入口**：仓库上传与插件上传共用 `adminFileUpload`
   （`api_plugins.cpp:85` 校验目录后直接转过去）。发布侧 `publish.sh` 走
   `rtunnel-client repo put`；插件发布走 `rtunnel-client plugin publish`
   （同一套分片协议，经 `/api/v1/plugins/upload` 只要求 `plugin.write`，见第 10 节）。
4. **长连接只有一份**：`common/tunnel_link.*`，agent 与 client 都继承 `TunnelLink`；
   半关闭与补窗口在 `common/stream_util.hpp`。
5. **只读采集已插件化**：`sysinfo-proc/net/storage/metrics` 四个插件，核心 `sysinfo_bridge.cpp` 只做参数透传与错误整形，
   `PROC_REQ`/`NET_REQ`/`STORAGE_REQ` 与 HTTP 共用同一条桥。

---

## 5. 优先级与验收方式

排序依据：会不会导致设备装错、升级失败、排障判错；纯可维护性排在后面。

| 优先级 | 条目 | 状态 | 原因 |
|---|---|---|---|
| P0 | A3 安装验收判据、A5 install.sh 公共段、A4 打包脚本公共段、B1 前端产物 | 全部已处理 | 直接决定“装没装上”和“包里是不是新页面” |
| P1 | A1 RTNP 编解码、A2 静态站点、A6 服务管理通道、A7 卡片 stream 通道 | 全部已处理 | 协议与通道分叉，改动时容易只改一半 |
| P2 | A8 插件样板、A9 e2e harness、A10 前端格式化、A11 AI/MCP 工具、A12 成功响应 | 全部已处理 | 纯可维护性，改动面大但风险低 |
| P2 | A27 编程 Agent 权限枚举 | 已处理 | 下拉、探测与执行校验共用设备字典 |
| P3 | 第 2、3 节其余条目；A26 串口旧实现合并；第 8 节文档漂移与旧兼容分支 | B2/B3/B4/B5/C1/C2/C3/A26 已处理；第 8 节 G1–G7 已全部处理 | 文档与流程、功能入口收敛，随手可做 |

验收方式（建议固化成脚本或 CI 步骤）：

- **第二轮实际回归**：`cmake --build build --target rtunnel-relay rtunnel-agent rtunnel-client`；
  `npm run check:ui`；`npm run build` / `build:local` / `build:client`；
  Python e2e：`deploy_e2e` 54/54、`permission_e2e` 18/18、`stream_idle/stream_kick`、
  `bandwidth` 6/6、`billing` 27/27、`usage` 13/13、`tenant` 26/26、`events` 24/24、`exec` 42/42、
  `playbook` 26/26；UI 套件：`admin/deploy-quick`、`admin/smoke`、`admin/devices`、`admin/dashboard`、
  `local/page`、`client/web` 全部通过。

- **重复块**：以 8 行窗口、去空白后跨文件比对，`agent_web.cpp` × `client_web.cpp` 这类
  大于 5 块的组合应逐条消失或登记为“有意保留”；
- **单一定义**：`grep -rn 'RTNP' relay/admin` 不应再出现字面量帧头；
  `grep -rn 'acceptsGzip\|acceptsEncoding'` 应只在一个文件里命中；
- **安装判据**：`grep -rn 'helper_ok' relay/` 只应出现在一处判定函数里；
- **前端产物**：CI 的重建 + `git diff --exit-code`；
- **文档**：`npm run check:docs` 继续覆盖路由↔文档，C 类条目逐条改完后在本文件勾掉。

---

## 6. 复查方法

本次用的是“标记搜索 + 跨文件重复块检测 + 调用点核对”三步，可重复执行（在仓库根目录）：

```bash
# 1) 有没有显式标记的临时实现
grep -rn 'TODO\|FIXME\|HACK' rtunnel --include='*.cpp' --include='*.sh' --include='*.md'

# 2) 同一函数名在多处定义（工具函数重复的第一信号）
for fn in urlEncode urlDecode shellQuote mkdirP readFile writeText; do
  grep -rn "\b$fn(" rtunnel --include='*.cpp' --include='*.hpp'
done

# 3) 跨文件重复块：8 行窗口、去空白后跨文件比对
python3 - <<'PY'
import os, re, collections
W, seen = 8, collections.defaultdict(set)
for root, _, fs in os.walk("rtunnel"):
    if any(x in root for x in ("node_modules", "/3rd", "/build", "dist")): continue
    for f in fs:
        if not f.endswith((".cpp", ".hpp", ".c", ".h", ".sh")): continue
        p = os.path.join(root, f)
        lines = [re.sub(r"\s+", " ", l).strip() for l in open(p, errors="ignore")]
        for i in range(len(lines) - W):
            win = lines[i:i + W]
            if sum(1 for x in win if x and not x.startswith(("//", "#", "*"))) < 6: continue
            seen["\n".join(win)].add(p)
for k, files in seen.items():
    if len(files) > 1: print(len(files), sorted(files))
PY
```

第 3 步会命中两类“假阳性”，需要人眼过一遍：SQL 的 `prepare/bind/step` 样板、
以及 C ABI 插件必须重复的导出函数签名。前者是正常样板，后者应通过 A8 的宏消除。

---

## 7. 未使用现成框架的独立实现评估（2026-12-15）

按“有没有现成库/框架可用、为什么自己写”逐项核对。结论分三类：**已用框架**（只是封装）、
**自研合理**（平台/协议/安全约束导致现成库不合适）、**自研可收敛**（有框架可用但另写了一套）。

### 7.1 已使用框架/库（不算独立实现）

| 能力 | 用的什么 | 证据 |
|---|---|---|
| 事件循环 / HTTP 服务端与客户端 / WebSocket / TLS / 日志 | libhv | `common/logging.hpp:1-4`（hlog）、`ai/ai_chat.cpp:55` 与 `alerts/alert_notifier.cpp:349`（hv::HttpClient） |
| JSON | nlohmann json（`cpputil/json.hpp`） | 各后端/插件统一引用 |
| 哈希 / 随机数 / 口令 PBKDF2 / 证书签发 | OpenSSL（EVP / RAND / X509 / PKCS5_PBKDF2_HMAC） | `common/sha256.cpp:1-8`、`core/admin_db.cpp:131-155`、`web/admin_tls.cpp:197-242` |
| gzip 压缩/解压 | zlib | `common/gzip_util.cpp:1-25` |
| 数据库 | SQLite（`3rd/sqlite3`） | `CMakeLists.txt:27` |
| 部署用 SSH/SFTP | libssh2（裁剪源码） | `CMakeLists.txt:31-33` |
| 前端 UI / 终端 / 图表 / 编辑器 | Vue 3 + Element Plus、xterm.js、chart.js、CodeMirror 6 | `shared/term.js:1-3`、`editor/cm-editor.js:1`、`components/tabs/MonitorTab.vue:587-595` |
| 接口文档 / OpenAPI | 单一数据源 `api-docs.js`，构建期生成 OpenAPI 3.1 | `scripts/gen-openapi.mjs:1-4` |

### 7.2 自研合理（保留，不强行换框架）

| 能力 | 自研内容 | 不换框架的原因 / 证据 |
|---|---|---|
| RTNP 隧道协议 | `rtnp/frame.hpp` + `codec.*`，16 B 帧头、多路复用、逐跳 credit | 需要多路复用、逐跳流控与半关闭；WebSocket 只有单字节流、无窗口；protobuf/gRPC 体积与依赖不可接受（`docs/design/rtunnel.md:99,103,105` 的 D3/D7/D9） |
| `TunnelLink` 状态机 | HELLO/AUTH、心跳、指数退避、多地址优先级与失败冷却 | libhv 没有重连/多端点状态机；I/O 仍用 libhv `hio/htimer`（`common/tunnel_link.hpp:1-5`） |
| PTY 终端 / 插件命令流 | `forkpty`/`pipe` 后把 fd 挂成 libhv `hio` | libhv 无 pty/进程抽象；只是 I/O 接入框架（`common/shell_spawn.cpp:13,23`） |
| 受控命令执行 | `posix_spawn` + 双管道 `poll` + 超时杀进程组 + 逐段通配白名单 | 需在阻塞 worker 里同步执行并限制输出/超时；白名单只支持 `*`/`?`、逐段匹配，刻意不引 `fnmatch` 的 `[]`/转义扩展（`agent/exec_service.hpp:4-13`、`exec_service.cpp:77`） |
| tar 读写（归档下载 / OTA 解包） | `agent/fs_archive.cpp` 写 ustar+gzip 流；`agent/ota_pkg.cpp` 读 ustar | 归档下载要边遍历边流出、不落临时文件；OTA 解包要拒绝绝对路径/`..`/符号链接并限制总量；设备侧静态单文件不引 libarchive，zlib 已链（`fs_archive.hpp:1-4`、`ota_pkg.hpp:1-4`、`ota_pkg.cpp:62,126,158`） |
| 子网扫描 / nmap 场景封装 | `common/net_scan.cpp` 内置 TCP connect 扫描；`common/nmap_run.cpp` 参数校验+argv 拼装+grepable 解析 | 插件只允许链接 libc/dl、不能链 libhv（`CMakeLists.txt:380-400`），所以必须自带扫描与子进程；无 nmap 的精简镜像退回内置扫描（`net_scan.hpp:1-8`、`nmap_run.hpp:1-8`） |
| 设备指纹 | `common/device_fp.cpp` 定义 `fp1` 规范化摘要 | 两端（设备/relay）按同一协议各自计算、只传分量不传哈希，属协议约定（`device_fp.hpp:1-10`） |
| 多地址解析 | `common/endpoint.cpp` 支持逗号列表、IPv6、优先级与冷却挑选 | libhv 没有对应格式；是产品级地址语义（`endpoint.hpp:1-4`） |
| 一键安装脚本 | `api_install.cpp` 内嵌 sh 脚本（`kInstallScript`） | 目标机是最小 rootfs，不保证有包管理器/客户端，只需 sh+curl+tar；脚本签名、登记、安装、验收一体（`api_install.cpp:250-251`） |
| 管理台自签证书 | OpenSSL X509 API 直接生成、自动采集 SAN、到期续签 | 不依赖外部 `openssl` CLI/mkcert（静态单文件、设备可能无 CLI），框架本身是 OpenSSL（`web/admin_tls.cpp:1-2,197-242,282`） |
| AI 对话流式解析 | `AiChat.vue` 用 `fetch` + `getReader` 解析 SSE | EventSource 不支持 POST body、自定义头和 AbortController；解析约 40 行（`components/AiChat.vue:711-760`） |
| 插件 schema 渲染 | `PluginCards.vue` 按 JSON schema 渲染 table/form/kv/stream/tree | Element 无这类业务 schema 渲染器（含流式/树/动作卡片），通用 JSON Form 库覆盖不了 stream/tree；属产品界面协议 |
| 任务引擎 | `task_engine.hpp` 单线程分阶段推进 | 需要 DB 持久化重试与阶段顺序；libhv `hthreadpool` 无持久化（`task_engine.hpp:1-10`） |

### 7.3 自研但值得收敛 / 需要决策

| 编号 | 发现 | 证据 | 评估与建议 |
|---|---|---|---|
| F1 | **文件管理 UI 整块未用 Element**：`fs-ui.js` 3215 行全部手写 DOM（`createElement` 80 处、自定义 `<table>`、弹层、输入框、下拉、按钮、皮肤），0 处 `el-*`；`table-ui.js` 自带排序 | `shared/web/fs-ui.js:1-10,434,446-458`；`FileManagerCard.vue` 与 `pages/files.vue` 引入；`check-ui-rules.mjs` 只扫 `src/`，`shared/web` 不在检查范围 | **阶段一已完成**：只读查看器（Hex/尾部/文本）从 409 行 Shadow DOM 脚本改为 `components/FileViewer.vue`（`el-dialog`/`el-input`/`el-button`/`el-select`/`el-switch`），入口 `shared/file-viewer.js` 继续提供 `window.RtunnelFileView` 给 `fs-ui.js`；删除 `shared/web/file-view.js` 与 `/assets/file-view.js` 路由/嵌资源；HEX 格式化收进 `shared/utils.js:hexDump` 与 `PluginCards.vue` 共用；`admin/files` 用例新增弹层/Hex/文本断言。**阶段二已完成**：编辑器/图片预览/JSON 树从 fs-ui Shadow DOM 迁到 Vue + Element（`FsDialogs.vue` + `FsEditorDialog.vue`/`FsPreviewDialog.vue`/`FsJsonDialog.vue` + 递归 `FsJsonNode.vue`），入口 `shared/fs-ui-bridge.js` 暴露 `window.RtunnelFsUi`；fs-ui 的 `global.prompt` 与自绘 toast 改为 `ElMessageBox.prompt` / `ElMessage`，并删除对应的旧 DOM/CSS/事件绑定；`check-ui-rules.mjs` 已把 `shared/web` 纳入扫描，只白名单放行 `fs-ui.js`（树形/大目录/右键菜单渲染内核）与 `table-ui.js`（排序工具），新增违规文件会报错；`admin/files` 补编辑器/JSON 树/源码切回断言、`local/page` 补编辑器 el-dialog 断言。**阶段三已完成**：重命名/移动的输入框（原 `inlineForm`）与删除/批量删除的确认条（原 `confirmRow`）也改走 `ElMessageBox.prompt`（带 `inputValidator`）与 `ElMessageBox.confirm`，删除旧 `inlineForm` 与 `.iconf` 样式；`admin/files` 补非法名称拦截、重命名后列表更新与删除确认断言。**剩余**：fs-ui 树形/列表表格、右键菜单与行内属性卡片（`showInfo`/`inlinePanel`）仍是 Shadow DOM 渲染内核，保留。 |
| F2 | **自写 Markdown 渲染器**（265 行）而非 `marked`/`markdown-it` + DOMPurify | `shared/markdown.js:1-10`（显式“无第三方依赖”，先转义再白名单，只做常用子集）；`scripts/check-markdown.mjs` 有 XSS 回归 | 当前可保留：运维文档与对话回复所需子集固定，安全模型简单且有测试，省两个依赖与包体。若后续要完整 GFM（嵌套列表、表格内围栏、脚注等），再换 `marked`+DOMPurify，并保留自定义锚点/TOC 扩展；届时补一组合规用例。 |
| F3 | **tar 解包缺少专门安全单测**（已处理） | `agent/ota_pkg.cpp:62,126,158` 有路径/符号链接拒绝逻辑，但 `tests/` 没有 `rtopkg` 单测，只被 `ota_e2e` 间接覆盖 | **已处理**：新增 `tests/ota_pkg_test.cpp`（`rtunnel-ota-pkg-test`），覆盖正常包解包/权限/`resolveRoot`/`readManifest` 回环、`../`/绝对路径/`.`/空段/prefix 越界、符号/硬链接/设备/fifo/pax 类型、magic 与校验和、截断、声明超大不落盘、条目数上限、缺结束块、多根目录、manifest 各字段非法；`tests/fs_archive_test.cpp`（`rtunnel-fs-archive-test`）覆盖目录归档写 → gzip 解压 → 解包往返、小分块读取一致、空目录与不存在目录。 |
| F4 | **`exec_service` 的 PATH 查找与通配** | `matchSegment` 只支持 `*`/`?`（libc 有 `fnmatch`）；`resolveExe` 手写 PATH 查找（libc `posix_spawnp`/`execvp` 已做） | 可保留：白名单刻意只支持最小通配，避免 `[]`/转义扩大语义；`resolveExe` 是为了返回“找不到可执行文件”的明确错误。若想减代码，可用 `posix_spawnp`+errno 映射替换 PATH 搜索，收益很小。 |
| F5 | **libhv 已有能力被绕开的小处**（已处理） | `admin_util.cpp` 先调 `GetCookie` 再手写 Cookie 解析兜底；旧 `file-view.js` 的 hex 渲染与 `PluginCards.vue` 的 `hexDump` 各一份 | **已处理**：HEX 格式化统一到 `shared/utils.js:hexDump(bytes, baseOffset)`（`PluginCards.vue` 与新 `FileViewer.vue` 共用）；Cookie 兜底抽成纯函数 `core/cookie_util.hpp:adminCookieFromHeader`（名字/值空白与重复项规则有单测 `tests/cookie_util_test.cpp`）。核对 libhv 当前 `HttpCookie::parse` + `GetCookie` 已支持多 Cookie 查找，兜底只对 `cookies` 未填充的请求生效，保留为防御。 |

### 7.4 附带发现（已处理）

- `shared/web/storage-ui.js` 已不存在，但 `CMakeLists.txt` 与 `agent/agent_web.cpp` 仍在嵌入并暴露 `/assets/storage-ui.js`（缺失时生成空资源，运行返回空）。**已删除**这两处引用（CMake 配置、`g_storage` 与路由）。

### 7.5 第三轮小收敛（重复块复查后）

- **子进程捕获**：`common/net_scan.cpp` 的 `runCapture`（shell 命令）与 `common/nmap_run.cpp` 的 `runArgv`（argv）各有一份 `fork` + 管道 + `poll` + 超时/取消杀进程组；抽成 header-only `common/child_capture.hpp`（`rtchild::runShell`/`runArgv`，统一输出上限、超时与 cancel 语义），两个模块都改用；新增 `tests/child_capture_test.cpp`（`rtunnel-child-capture-test`，覆盖输出/上限/退出码/超时/取消/启动失败）并接入 CI 与 `dev.md`。插件只链接 libc，头文件保持零依赖。
- **agent 重复小件**：`agentSplitList()` 收进 `agent_util`（替代 `agent_config`/`agent_monitor`/`agent_streams` 四处逗号/分号切分循环）；`AgentApp::submitAndWait()` 统一 `querySync` / `storageSync` 的 `mutex+cv` 等待。（原 `seriesCfgJson()` 已随监控迁移到 `sysinfo-metrics` 插件后删除）
- **文件管理器输入/确认**：重命名、移动走 `ElMessageBox.prompt`（校验非空/绝对路径/不含 `/`），删除与批量删除走 `ElMessageBox.confirm`；移除 `inlineForm`/`confirmRow` 手写 DOM 与 `.iconf` 样式。
- **插件符号边界**：`agent/net_service.cpp` 同时被 `sysinfo-net` 插件编译（插件不能链接 libhv/agent_util），其中的 `lsipc` 捕获改用 `rtchild::runShell`，`agent` 侧继续共用 `agentRunCmd`；避免 dlopen 时 `undefined symbol: agentRunCmd`（回归时 `local/page` 的 `sysinfo-net` 卡会直接报这个）。
- **仍判定为有意保留的重复**：`admin_db_accounts.cpp` × `admin_db_admin_tokens.cpp` 的 SQL `prepare/bind/step` 样板与 `api_fs_ws.cpp` × `api_plugin_ws.cpp` 的会话骨架（字段与生命周期不同，抽象收益低）；各 e2e 文件顶部的 import/路径样板；C ABI 插件导出签名（A8 已说明）。

### 7.6 第四轮：公共文件系统 / 引号 / URL 工具

- **递归建目录与删除**：`api_plugins.cpp` 的 `mkdirPRec`、`plugin_repo.cpp` 的 `mkdirP`/`rmTree`、`admin_tls.cpp` 的 `mkdirP`、`ota_pkg.cpp`/`plugin_manager.cpp` 的 `mkdirs`、`agent_files.cpp` 的 `mkdirP`、`api_files.cpp` 的 `removeTree` 共 8 份各自实现 `fork` 之外的递归建目录/递归删除；抽成 header-only `common/fs_util.hpp`（`rtfs::mkdirs(path, mode, err*)`、`rtfs::removeTree(path)`，不跟随符号链接），各处按原权限位调用（relay 数据 0700、agent/ota 0755）。`ota_pkg::removeTree` 保留公开签名作转发，测试与 `ota_install` 无需改动。
- **Shell 单引号转义**：`api_install.cpp` 的 `shellQuote` 与 `deploy_util.cpp` 的 `dQuote` 逐字相同，`common/nmap_run.cpp` 还有一份带“安全参数不加引号”的变体；抽成 header-only `common/shell_quote.hpp`（`rtshell::quote`、`rtshell::quoteIfNeeded`），`dQuote` 保留为一行转发，nmap 的 argv 拼装保持原输出。
- **URL 百分号编码/解码**：`client/client_repo.cpp` 与 `alerts/alert_notifier.cpp` 的 `urlEncode` 相同，`api_install.cpp` 的 `queryEncode` 只多放行 `:`/`,`；`device/proxy_util.cpp` 的 `urlDecode` 是唯一解码实现。收进 header-only `common/url_encoding.hpp`（`rturl::encode(in, extra_safe)`、`rturl::decode`），`proxy_util.hpp` 的 `urlDecode` 改为内联转发保持调用点不变。
- **单测**：新增 `tests/common_util_test.cpp`（`rtunnel-common-util-test`，接入 CMake/CI/`dev.md`）覆盖引号转义、安全参数判定、URL 编解码往返与非法 `%`、递归建目录（已存在/遇到普通文件失败/错误文案）、递归删除不跟随符号链接。
- **插件打包入口收成一份**：`build_mp135.sh` 原来直接调 `deploy/stage_plugins.sh` 收集插件（不校验导出符号/架构/libhv 依赖，且与 `build_plugins.sh` 的 `plugins/<id>` 布局不一致），改成调用 `deploy/build_plugins.sh --arch armv7l`，删除 `stage_plugins.sh`；`AGENTS.md` 与 `plugin-dev.md` 同步。（后续 2026-12-17 又把输出改为 `build/deploy/plugins-<arch>` 并由 `package_agent.sh` 自动选择，见第 10 节）
- **保留项**：各文件的 `nowMs()` 语义不同（`api_plugin_rpc_ws` 用 `steady_clock` 单调时间、`plugin_meta` 秒精度、`event_bus`/`plugin_manager` 系统时钟），合并会改语义，保留；`deploy_util.cpp:dEnsureDir` 是“单层目录 + stat 校验”、`client_store.cpp:ensureDir` 带 chmod 0700 递归，语义与通用 `mkdirs` 不同，也保留。

## 8. 2026-12-16 全盘复查：文档漂移与旧兼容分支

### 8.1 已直接更正的文档漂移

- **G1 AGENTS.md 的首页说明与实现相反**（已更正）：`AGENTS.md:254` 写“登录后的首页 `/` 就是对话页、仪表盘在 `/overview`、`/assistant` 只是重定向”，实际 `router.js:9-10,23` 是 `/` 仪表盘、`/overview` 重定向到 `/`、`/assistant` 渲染 `pages/home.vue`；`tests/ui/admin/dashboard.js:9-15`、`home.js:76-80` 也在断言首页是仪表盘且不嵌 AI 对话。已改成实际路由。
- **G2 `docs/design/rtunnel.md` 的旧对话页布局**（已更正）：`:777` 路由示例仍写 `#/overview`；`:1491` 仍写“紧凑模式只渲染最近 4 条……避免仪表盘被聊天记录顶长”，但 `AiChat.vue` 已无 compact 模式，助手也不再嵌在仪表盘；`:1517` “历史抽屉在首页和旧 `/assistant` 书签下”改成只在 `/assistant` 使用。
- **G3 `deploy/DEPLOY.md` agent 升级布局**（已更正）：`:140` 还写“旧版本目录保留，软链切到新版本”，与现在的 A/B 槽（`deploy/agent/install.sh:298-303,720-722` 写空闲槽并清理旧版本化二进制）不符，已按 A/B 槽更新。
- **G4 `docs/uiue.md:347`**（已更正）：“AI 首页的建议问题”改成“助手页的建议问题”，与首页为仪表盘一致。

### 8.2 待决策的遗留兼容 / 命名问题（未改代码）

| 编号 | 发现 | 证据 | 建议与验收 |
|---|---|---|---|
| G5 | **client 仍保留旧串口字段与旧配置格式兼容** | `client/client_app.cpp:1271` status 里保留 `tty` 作为第一条（注释“兼容旧页面”），新页面 `TtyManager.vue:170` 只用 `ttys`；`:922` 与 `:1781-1794` 还兼容 `settings.tty` 的旧单条字符串格式 | **已处理（2026-12-20）**：status 只返回 `ttys` 数组，删除 `tty` 字段与 `settings.tty` 旧单条字符串解析（`settings.tty` 只认 `[{"spec","monitor"}]` 数组）。验收：`grep -rn '兼容旧页面' client` 为空，`client/web` UI 用例通过 |
| G6 | **B5 三条开发期兼容分支仍在** | 插件仓库 `.so` 回退 `api_plugins.cpp:275-281`；任务行 `devid`/`target` 双字段 `task_store.cpp:42-43`；AI assist 请求字段补充 `ai_assist.cpp:112-117` | **已处理（2026-12-20）**：删除插件仓库缺 tar.gz 时回退 `.so` 的逻辑（缺包直接拒绝并给出错误）；任务行 `devid` 字段此前已删，清掉残留注释；AI assist 的 `fields` 仍被 `AiAssist.vue`/动态场景发送，保留。验收：`api_plugins.cpp` 不再把 `pkg.so_rel` 当作安装文件，`task_store.cpp` 无 `devid` 兼容注释 |
| G7 | **随包插件布局的命名误导**：`plugin_manager.cpp:6,570-574` 把 `<bundled>/<id>/lib<id>.so` 叫“旧布局”，但这正是现行随包分布布局（`docs/design/agent-plugins.md:46-48`、`build_plugins.sh` 产物仍是 `<id>/lib<id>.so + plugin.json + README.md`） | `agent/plugin/plugin_manager.cpp:6,570-574`；`build/deploy/plugins-x86_64/plugins/sysop-dev/` 目录 | **已处理（2026-12-20）**：注释与变量名改为“随包单文件布局 / bundled_so”，保留扫描分支（删掉会导致随包插件加载失败） |

### 8.3 本轮核对后判定不需要改的部分

- 管理台路由与页面一一对应：`relay/admin/web/src/pages` 下所有页面都被 `router.js` 注册（无孤立页面）。
- 已删除的 `storage-ui.js`、`svc-ui.js`、`file-view.js`、`OPEN_SVC`、`/ws/svc`、`stage_plugins.sh`、`upload_agent.sh` 在源码/脚本/文档中已无活引用（仅 `consistency.md` 记录历史）。
- 任务模型迁移只在有旧表时执行并以 `settings.task_migrated` 防重复（`ops/task_migrate.cpp`），旧接口 `/api/v1/distributions`、`/api/v1/deploy/jobs` 是适配层保留的页面入口，不属于死接口。
- `A2` 保留的静态站点存储差异（磁盘+预压缩 / 内嵌 blob / 单文件）与 `parseListen`/`sameOrigin` 分叉已注明理由；`git commit` 前可用 `npm run check:docs` 与 `npm run check:ui` 回归文档与前端约束。


## 9. 2026-12-17 监控迁到 sysinfo-metrics 插件

### 9.1 已处理的双实现/旧实现

- **监控采样与配置**：原来分散在 agent 核心（`AgentApp::seriesTick/series_rings`、`METRICS_CFG/STATUS/QUERY/DATA` 四帧、`/api/v1/metrics`、`caps.metrics.series`）、relay 管理面（`metric_series_config` 表、同步任务、`/api/v1/agents/:devid/metrics/series*`、`pushMetricCfg`/`startMetricQuery`/`takeMetricData`）、前端手写页（`components/tabs/MonitorTab.vue`）。已整体收敛为采集插件 `agent/plugins/sysinfo-metrics`：采样线程、环形缓冲、`series.json`、全量读写 op 与进程候选都在插件；agent 核心仅保留一次性迁移旧 `metrics.series`；relay 侧专用帧/表/同步/路由与 `api_metric_series.cpp`/`admin_db_metric_series.cpp` 全部删除；AI 工具 `device_metrics` 改走通用 `plugin_call`。验收：`grep -rn 'METRICS_\|metric_series\|metrics/series\|MonitorTab' rtunnel/agent rtunnel/relay rtunnel/rtnp rtunnel/relay/admin/web/src` 无活引用（仅插件注释/文档/迁移说明保留）。
- **监控界面**：`MonitorTab.vue` 删除，曲线与采样配置改为插件 schema 的 `chart` 卡片 + 表格 `row_edit`；`shared/metrics.js` 只保留插件 `series_points` 的共享点位缓存；设备页 `monitor` 顶级页签删除，旧 `?tab=monitor&sub=metric` 在 `device-nav.js` 重定向到 `?tab=plugins&plugin=sysinfo-metrics&group=config`；概览「查看监控」改为打开插件页。
- **权限**：监控写 op 声明 `perm:"device.metrics.write"`（`plugin_metrics.cpp` 的 kOps），relay 在 `device/plugin_perm.hpp` 对 `plugin_call_write` 校验专用权限并审计，本地页对 `sysinfo-metrics` 写调用直接拒绝；`readonly_local` 卡片在本地页隐藏/禁用写动作。
- **schema 版本**：新增 `chart` 卡片与 `table.row_edit` 属 schema 语义扩展，`RT_UI_SCHEMA_VERSION` 与前端 `UI_SCHEMA_VERSION` 同步升到 2，并更新 `docs/design/plugin-ui.md`。

### 9.2 待决策 / 注意

| 编号 | 发现 | 证据 | 建议与验收 |
|---|---|---|---|
| M1 | **relay 侧写权限映射需与插件声明保持一致** | `relay/admin/backend/device/plugin_perm.hpp` 直接列出 `sysinfo-metrics` 的 5 个写 op → `device.metrics.write`；插件 `ops_json` 也声明同一 `perm`，agent `agent_plugin_api.cpp` 输出 ops[].perm | **已处理（2026-12-20）**：relay 在 `forwardSysop` 拿到 `plugin_list` 响应后把每个插件 `ops[].perm` 缓存到 `pluginperm::cachePluginList`（按 devid 维度，`device/plugin_perm.hpp`）；HTTP 与 WebSocket 写校验都改用 `pluginWritePerm(devid, plugin, op)`，优先用设备实际声明的 perm，未命中才回退内置映射。WebSocket 会话改为保存 `AdminActor` 快照并用 `actorPermAllowed` 逐次判断，支持任意 `perm` 键（错误提示“需要 <perm>”）。回归：`permission_e2e` 新增 4 条（metrics 写权限可调监控写 op、缺 plugin.write 拒绝其它插件、只有 plugin.write 仍拒绝监控写 op）通过，23/23 |
| M2 | **监控写配置改为设备插件唯一来源**：relay 不再保留 `metric_series_config` 期望配置表与离线编辑/同步队列 | 迁移前该表负责离线编辑与 revision/ACK；现在插件在线 `series_set/update/add/remove` 立即生效并写 `series.json` | 设备离线时不能在管理台预先改采样配置（页面离线会报设备离线）；若以后需要离线排程，应重新引入「期望配置 + 下发任务」，不要再加回专用协议帧 |
| M3 | **曲线选择不再联动启停进程采样**：`chart` 多选只保存到本地并控制显示，启停/删除只在「采样配置」操作 | `PluginCards.vue` 的 `onChartPick`/`saveChartSelection`；`plugin_metrics.cpp` 的 `applyConfigLocked` 在 disabled/remove 时清 ring | 这是本轮确认的行为（纯视图选择，避免误点隐藏曲线导致停采）；旧用户若想恢复旧行为需重新评估 |


## 10. 2026-12-17 插件开发/构建/打包/发布规范化

### 10.1 已收口的内容

- **client 新增 `plugin` 子命令组**：`client/client_plugin.cpp` 承载
  `publish/list/get/doc/download/delete/deploy/jobs/cancel`，复用新抽的
  `client/client_http.hpp`（ATK/TLS/HttpClient；`client_repo.cpp` 也改为共用它）。
  `publish` 使用插件专用上传通道 `POST /api/v1/plugins/upload/:name` +
  `GET /api/v1/plugins/upload-status/:name`（断点续传）→ `commit` → 可选 `deploy`，
  只要求 `plugin.write`；`deploy/publish_plugins.sh` 退化为参数薄壳，不再用 curl/python3，
  不再走 `repo put`（也就去掉了 `repo.write` 依赖）。
- **服务端补上传进度接口**：`plugins/api_plugins.cpp` 新增
  `GET /api/v1/plugins/upload-status/:name`（校验 `plugins/_incoming/` 前缀后转
  `adminUploadStatus`），`api-docs.js` 与 `agent-plugins.md` 已登记。
- **CMake 插件接入统一**：`rtunnel/CMakeLists.txt` 用 `rtunnel_add_plugin(id ...)` 取代逐插件
  `add_library`/属性/元数据复制；`plugin.json` 为唯一元数据来源，配置期生成
  `generated/plugin_meta_generated.h`，各插件 `kDesc` 引用 `rt_plugin_meta_<id>::*`；
  `rtunnel-plugins` 是聚合目标，`build_plugins.sh` 与 `build_mp135.sh` 都构建它，
  不再维护 target 清单，有 `plugin.json` 却没接入的目录配置期直接报错。
- **打包默认目录统一**：`package_agent.sh` 按架构自动选
  `build/deploy/plugins-<arch>/plugins`，并校验插件 ELF 架构与目标一致；
  `build_plugins.sh` 仍可用 `--out` 覆盖。
- 文档同步更新：`docs/design/plugin-dev.md` §3/§5/§7/§8、`docs/design/agent-plugins.md`、
  `deploy/DEPLOY.md` 插件仓库段、`AGENTS.md` 插件约定。

### 10.2 验收与注意

- 回归：本地起 relay，`rtunnel-client plugin publish --ids sysinfo-metrics` 上传/入库/list/get
  成功，重复发布按 sha256 跳过，`plugin delete` 正常；`publish_plugins.sh --dry` 列出 12 个插件；
  `rtunnel-client` 目标与 `rtunnel-plugins` 聚合目标编译通过；`packages_e2e.py` 全过。
- 新增插件步骤只剩：建 `agent/plugins/<id>/{plugin.json,README.md,*.cpp}`，在
  `CMakeLists.txt` 调一次 `rtunnel_add_plugin(<id>)`，按需改 `agent/sysop_route.cpp`。
- 注意：仓库里旧的 `plugins/<id>/<ver>/<arch>/*.so` 兼容回退（G6）已于 2026-12-20 删除，安装只认 tar.gz 包。


## 11. 2026-12-17 插件 IA/UI/UX 按功能重设计（P0 + P1）

### 11.1 已处理

- **schema v3 渲染原语**（`PluginCards.vue`）：`stats` 指标条、`console` 工具台（提交/订阅两种模式，
  等宽输出/复制/清空/暂停跟随）、`table.row_detail` 抽屉、`table.select:"single"` + `$sel.*`
  选择联动与 `sel_filter`、`form.display:"drawer"` 抽屉表单（`default_from_sel`、失败回执留在抽屉）、
  `form.rollback` 底部固定倒计时回滚条、`format:"progress"` 用量条、`region: top|main|side|bar`
  主从布局。`RT_UI_SCHEMA_VERSION` / `UI_SCHEMA_VERSION` 升到 3，`plugin-ui.md` §3.1 已补文档。
- **P1 四个插件重排**：
  - `sysinfo-proc`：顶部 stats + 进程表行点击详情抽屉 + 选中进程后自定义信号抽屉（删除手输 PID 的详情表单）。
  - `sysop-svc`：服务表（`select` + `auto_select`）与右侧日志控制台主从布局，切换行日志跟随；删除「查看」表单。
  - `sysop-host`：单页「系统概览 stats + 抽屉式修改入口（主机名/时间/rlimit/core）」，RTC/资源限制/转储表保留。
  - `sysop-net`：网卡表选中过滤地址/路由/邻居、添加/路由/改名/静态/DHCP 全改抽屉、静态/DHCP 提交后底部回滚条、Ping 控制台。
  - `sysop-proc`：诊断与 strace 改为控制台卡片（常用预设胶囊 + 参数条 + 等宽输出），`check-ai-forms` 允许 console 卡声明 `ai_form`。
- 5 个插件版本递增（sysinfo-proc 1.2.10、sysop-svc 1.2.15、sysop-host 1.2.10、sysop-proc 1.3.7、sysop-net 1.2.14）。

### 11.2 验收

- UI 用例：`admin/plugin-proc`(12)、`admin/plugin-svc`(11)、`admin/plugin-host`(12)、
  `admin/plugin-ixd`(13)、`admin/plugin-interact`(15)、`admin/plugins-cards`(118)、
  `admin/ai-assist`(47)、`admin/plugin-grid-check`(19)、`admin/plugins`(34)、`admin/plugin-proc-snapshot`(9)、
  `admin/device-mgmt`(18)、`admin/device-nav`(24)、`admin/smoke`(34)、`admin/mobile`(30)、
  `admin/plugin-bus`(8)、`admin/a11y`(26)、`local/page`(33) 均通过；`npm run check:ui` 通过。
- 仍待做：P2（外设/监控/存储/安全/诊断可继续按 `plugin-redesign.md` §4.4-4.10）与 P3
  （网络快照 stats 化、局域网结果 tiles、nmap 场景页内化）；`tiles` 卡片原语尚未实现。

## 12. 2026-12-17 插件 IA/UI/UX 重设计（P2 + P3）

### 12.1 已处理

- **schema v3 补充原语**（`PluginCards.vue`）：卡片 `collapsible`/`default_collapsed` 折叠（标题栏展开/收起）；
  `show_if` 支持 `in/not_equals/all/any` 组合条件；`tree.mount_from_sel` 由列表选中行联动树挂载点；
  抽屉表单支持 `show_result`（结果留在抽屉，`resultText`/复制）。
- **P2 插件**：
  - `sysop-sec`：防火墙概览改 `stats`，添加规则改抽屉（`ai_form` 保留），原始规则改只读控制台；
    账号页说明压到表 `sub`（`users-note` 只在读不到 shadow 时出现），登录会话改控制台。
  - `sysop-dev`：USB 补行详情抽屉；GPIO 引脚表 `select` + 自定义/读取抽屉（选中预填编号）；
    Wi-Fi 接口/热点选中后连接抽屉预填 SSID；4G 模块选中后 APN 抽屉预填；串口控制台提前，
    配置表单改抽屉，选中配置行预填路径；I2C 总线表选中后 `$sel.bus` 触发扫描（不再自动/筛选下拉）。
  - `sysinfo-storage`：挂载点表默认选中首项并补使用率进度条（>80 黄 >90 红），目录树用
    `mount_from_sel` 联动选中的挂载点（保留下拉兜底）。
  - `sysinfo-metrics`：采样配置页把「可添加指标」「添加进程指标」收成默认折叠卡片，首屏只留采样配置表。
- **P3 插件**：
  - `sysinfo-net`：连接统计改 `stats` 指标条，连接表补行详情抽屉（本地/远端/状态/进程/PID/inode/路径）。
  - `lan-scan`：移除独立「说明」卡，说明收进扫描卡副标题与插件说明；表单/结果表保留。
  - `lan-nmap`：七个场景分组合并为单页作业台（`scenario` 单选 + 字段 `show_if` 组合显隐，公共参数复用、
    `$form.scenario` 作为 `profile`），结果仍走 `poll`/`cancel` 与主机展开表；旧 `?sub=ports` 深链不再落到分组。
- 7 个插件版本递增：sysop-sec 1.2.9、sysop-dev 1.5.1、sysinfo-storage 1.2.11、
  sysinfo-metrics 1.0.2、sysinfo-net 1.2.12、lan-scan 1.0.5、lan-nmap 1.0.5。
- 文档同步：`plugin-redesign.md` 标记 P0–P3 已落地并记录落地差异，`plugin-ui.md` 补折叠/条件字段/
  挂载点联动/抽屉结果；`prompt_library.md`、`guide.md`、`relay/deploy.md`、`relay/admin.md` 更新 nmap 作业台与监控折叠描述。

### 12.2 验收

- 受影响 UI 用例全部通过：`admin/plugin-sec`、`admin/plugin-dev`、`admin/plugin-storage`、
  `admin/plugin-serial`、`admin/metrics`、`admin/plugin-net-variant`、`admin/lan-plugins`、
  `admin/plugins-cards`、`admin/plugin-grid-check`、`admin/device-nav`、`admin/plugins`、
  `admin/smoke`、`admin/mobile`、`admin/a11y`、`local/metrics`、`local/page`、`admin/plugin-host`、
  `admin/plugin-proc`、`admin/plugin-svc`、`admin/plugin-ixd`、`admin/plugin-interact`、`admin/ai-assist`；
  `npm run check:ui` 通过。
- 未做：`tiles` 卡片（结果/对象列表继续用表格与 `row_detail` / `result_table.expand`）。


## 13. 2026-12-17 插件渲染器收敛到 Element Plus 现成组件

- **原则**：插件 IA/UI/UX 需要的通用控件必须优先用 Element Plus（`el-card` / `el-statistic` /
  `el-progress` / `el-alert` / `el-affix` / `el-segmented` / `el-form inline` / `el-drawer` /
  `el-descriptions` / `el-collapse-transition`），不得绕开框架自造等价控件；Element 确实没有的
  才保留最小实现并写明原因（chart.js 时间曲线、等宽输出 `pre`、结果里的管理台动作桥接）。
- **已替换**：
  - 指标条：手写 `.plg-stat-l/.plg-stat-v` 等 → `el-row + el-col + el-card + el-statistic + el-progress + el-text`。
  - 表格用量条：自绘条+百分比文本 → `el-progress`（自带 `format` 文本）。
  - 动作回执：自绘 `.plg-receipt` 色块 → `el-alert`（保留 `.plg-receipt` 类与 `.is-ok/.is-err` 状态类）。
  - 网络配置回滚条：自绘 fixed 条 → `el-affix position="bottom" + el-alert`。
  - 插件卡片容器：手写 `<section class="plg-card">` → `el-card`（`shadow="never"`，header slot 放原来的标题栏）。
  - 控制台工具条：手写 flex 条 → `el-form inline`；预设按钮组 → `el-space`；输出标题栏 → `el-row`。
  - 折叠正文：`v-show` 直接切换 → `el-collapse-transition`。
  - 插件分组切换：`el-check-tag` 拼单选按钮组 → `el-segmented`。
  - 插件页可更新提示条：自绘 `.plg-update-bar` → `el-alert`；行内升级进度：自绘 `.plg-bar-fill` → `el-progress`（`indeterminate` + `text-inside`）。
- **防回归**：`relay/admin/web/scripts/check-ui-rules.mjs` 新增 `handrolled-progress`、
  `handrolled-stat`、`handrolled-segmented` 三条规则；`AGENTS.md` 组件规则与 `plugin-ui.md` §3.1
  同步写清可用的 Element 组件。
- **顺带修复**：`lan-nmap` 综合场景的 `traceroute` 默认值是 true，合并成单页后自定义场景也继承为 true，
  而 `--traceroute` 需要 root，非 root 的 agent 一跑就退出（`QUITTING`）。已把默认值改为 false
  并在提示里写明需要 root，`lan-nmap` 升到 1.0.6。
- **验收**：`npm run check:ui` 通过；受影响的 UI 用例（`plugin-host/proc/svc/ixd/interact/upgrade`、
  `plugins-cards`、`plugin-grid-check`、`plugin-dev/sec/storage/serial`、`metrics`、`plugins`、
  `device-nav/ui-nav/device-mgmt/smoke`、`lan-plugins`、`local/metrics`、`local/page` 等）通过。

### 13.1 2026-12-17 第二轮：设备页 / 仪表盘 / 用量 / 插件工具条

- **设备页（`DeviceView.vue`）**：概览 4 个 KPI 由手写 `.ov-kpi/.ov-k-val` → `el-row + el-col + el-card + el-statistic + el-progress`；
  概览/资源/存储/网卡/会话/系统/常用操作卡片 → `el-card`；「需要注意」与 Agent 可更新提示条 → `el-alert`；
  系统信息与证书键值 → `el-descriptions`；能力页版本/参数/能力摘要 → `el-descriptions`。
- **仪表盘（`overview.vue`）**：待处理 `.tile` 与统计 `.stat` 数值 → `el-card + el-statistic`（保留原类名供入口点击与测试）。
- **用量（`usage.vue`）**：三张汇总卡 → `el-row/el-col + el-card + el-statistic`；日用量柱状图保留（Element 无图表组件）。
- **设置（`settings.vue`）**：告警测试/入口条 → `el-alert`。
- **插件渲染器**：图表/串口/目录树工具条 → `el-form inline`（保留 `.plg-chart-bar/.plg-stream-bar/.plg-tree-bar` 类）；
  串口输入 → `el-input` 的 `#append` 发送按钮；`smoke` 用例的系统信息标签选择器随 `el-descriptions` 更新。
- **验收**：`npm run check:ui` 通过；`admin/smoke`(34)、`local/page`(33)、`admin/agent-upgrade`(11)、
  `admin/device-mgmt`(18)、`admin/settings`(15)、`admin/ui-nav`(14)、`admin/dashboard`(14)、
  `admin/home`(24)、`admin/usage`(8)、`admin/metrics`(27)、`local/metrics`(10)、`admin/plugin-serial`(19)、
  `admin/plugin-interact`(15)、`admin/plugin-storage`(13)、`admin/mobile`(30)、`admin/a11y`(26) 均通过。


## 14. 2026-12-17 存储插件文件管理（`filetree` 卡片）与旧设备「文件」页

- **需求**：存储插件支持创建文件/目录、递归删除目录、打开（目录进入/文件 hex|txt|tail）、
  stat 属性信息卡、层级树展开/全部展开收起、批量删除/移动与右键菜单。
- **实现**：`agent/plugins/sysinfo-storage/storage_file_ops.{hpp,cpp}` 提供 POSIX 文件 op
  （`file_list/file_stat/file_read/file_create/file_mkdir/file_delete/file_move`），
  `storage_plugin.cpp` 增加 `文件` 分组 schema v4 + `ops` 映射；渲染器新增 `filetree` 卡片类型
  `relay/admin/web/src/components/plugin/PluginFileTree.vue`（Element `el-table` 树形表格含表头排序/多选列/操作列、`el-dropdown`/`el-drawer`/`el-descriptions`/`el-segmented`）；`RT_UI_SCHEMA_VERSION` 与前端
  `UI_SCHEMA_VERSION` 升到 4；`tests/storage_file_test.cpp` 覆盖边界与递归删除。
- **分叉点（未处理，需后续收敛）**：设备详情仍有旧一级页签「文件」（`DeviceView.vue:347`
  `FileManagerCard` + `shared/web/fs-ui.js`，走 agent `OPEN_FS` WS 通道，支持上传/下载/打包/重命名/搜索），
  与插件「存储 → 文件」是同一需求的两套实现：权限模型不同（`file.read/write` vs
  `device.plugin.write`）、交互不同（旧页左键目录导航/树表切换；插件页双击进入/Element 树）、
  数据通道不同（fs WS vs plugin_call）。本次未删除旧页签以免丢掉上传/下载/打包能力与现有用例；
  后续应二选一收敛（把上传/下载/打包迁到存储插件后删除「文件」页签，或旧页签整体改为入口跳转
  `?tab=plugins&plugin=sysinfo-storage`）。
- **已处理（2026-12-18）**：不再维护两套文件前端。删除存储插件侧的完整重复实现
  （`storage_file_ops.{hpp,cpp}`、`tests/storage_file_test.cpp` 及 `rtunnel-storage-file-test`、
  `PluginFileTree.vue`），`storage_plugin.cpp` 去掉 `file_*` op 与 `filetree` 卡片。
  存储插件的「文件」分组改为 `{"type":"fs"}` 卡片，由宿主 `PluginCards.vue` 直接渲染设备详情
  「文件」页签同一个 `FileManagerCard`（`sys`/`canFileEdit`/本地页 WS 地址从 DeviceView→PluginView→
  PluginCards 透传），组件与 `fs-ui` 只有一份；`sysinfo-storage` 升到 1.3.12。
  （2026-12-19 续）目录占用统计的页面已删，后端链路一并清掉：插件去掉 `tree/cancel/push` op 与
  `storage_jobs`/`storage_service`、agent 去掉 `STORAGE_REQ`/`STORAGE_SNAP` 与 `/api/v1/storage/tree`、
  relay 去掉 `/api/v1/agents/:devid/storage` 与 `storage_cache`；`sysinfo-storage` 1.3.15。
  同时修复 `fs-ui` 嵌入模式固定高度导致的页内二次滚动：inline 窗口高度自适应、`.tablewrap`
  不再内部滚动（全屏模式仍保留视口填满滚动）。
  回归：`admin/plugin-storage` 验证插件页嵌入同一个文件管理器（出现 `#viewToggle` 与 `/a.txt`，
  无 `.ft-root`、`.tablewrap` 不内部滚动）；`admin/files` 覆盖设备「文件」页签；`local/page` 覆盖本地页；
  `npm run check:ui` 通过。
- **已处理（2026-12-18 续）**：存储插件「统计」页签与文件管理的目录占用能力重叠，删除 `stats`
  分组（`schema_version` 仍为 3，导航只剩「文件」分组：挂载点表 + `fs` 卡片）；`storage_plugin.cpp`
  的 `tree/cancel/push` op 保留给接口调用。`sysinfo-storage` 升到 1.3.14。同步给 `fs-ui` 增加
  Shift 点击复选框范围选中（按当前可见行顺序，支持选中/取消范围），用于两处文件管理入口。
- **验收**：`npm run check:ui` 通过；`admin/plugin-storage`、`admin/files`、`admin/smoke`、
  `admin/device-nav`、`admin/mobile`、`local/page` 通过；真机/133 relay 上验证插件只有「文件」一组
  （挂载点 + 文件管理），文件管理 Shift 范围选中生效。

## 2026-12-20 全盘评估加固

- **安装链路**：一键安装命令与脚本固定 relay 证书 SPKI（`curl --pinnedpubkey`，不再默认 `-k`）；
  安装包响应头下发 `X-Package-SHA256`，脚本下载后强制校验 sha256 一致。
- **本地页鉴权**：agent 自动生成 `rtunnel-agent.web-token`（0600），`procs/signal`、
  `plugin_call_write` 与 `/ws/fs` 必须携带令牌（`X-Rtunnel-Token`/`?token=`/Cookie）；
  非回环监听无令牌拒绝启动；管理台打开本地页自动带令牌。
- **后台作业有界**：`TaskGroup` 改为 4 worker + 64 排队上限，超限返回 503。
- **插件超时与并发**：插件调用按声明 `timeout_ms` 返回超时（inflight 保护直到后台结束），
  agent 插件 worker 4 条并发，避免单个慢插件堵住其它插件/运维请求。
- **资源上限**：relay 增加全局活跃流 8192 与单连接 128 上限，`max_sessions=0` 也有兜底。
- **管理面**：写接口校验 Origin/Sec-Fetch-Site；非回环明文监听默认拒绝（显式
  `--admin-allow-plaintext` 才放行）；relay 自更新必须带 `.sha256` 并校验。
- **管理页面**：新增「系统 → 安全」页（管理台 HTTPS 证书状态/SPKI pin/下载、插件签名公钥与 SHA-256
  指纹、接入安全等级）与设备能力页本地页令牌显示/复制；后端 `GET /api/v1/security/overview`。
- **CI/文档**：CI 增加 `rtunnel-plugin-test`、`deploy_e2e`、`packages_e2e`、`self_update_e2e`、`task_migrate_e2e`、`compat_e2e`、`events_e2e`、`exec_e2e`、`playbook_e2e`（改为 `BUILD_SHARED=OFF` 以覆盖打包链路）；修正 `events_e2e` 依赖时序的偶发失败（先取 cursor 再回放）；文档插件数量修正为 12。
- **插件写权限动态化（M1）**：relay 缓存 `plugin_list` 里 `ops[].perm`，写操作不再只按插件名硬编码
  metrics；WS 会话按 `AdminActor` 快照逐次判权；`permission_e2e` 补 4 条回归（23/23）。
- **CI / 容量基线**：新增 `rtunnel-ui.yml`（nightly + `ui` 标签）跑核心 UI 冒烟
  （smoke/devices/files/plugin-storage/plugin-center-ui/security/local/page）；
  `architecture.md` 记录本机 2000/5000 假 agent 建连基线（1971/2462 连接每秒、RSS 25.8MB）。
- **插件签名**：新增 Ed25519 插件包签名链路——relay 生成并保存 `plugin-signing.key/.pub`
  （admin sqlite 同目录），部署调度器把签名随 `plugin_install` 下发，设备端从安装期写入的
  `rtunnel-agent.plugin-pub.pem` 取信任公钥验签（`common/plugin_sign.cpp`）；
  一键安装脚本内嵌公钥，`GET /api/v1/plugins/signing-key` 供排障/手动登记。

## 2026-12-21 管理台 UI 一致性与轮询收敛

- **P0 组件对齐**：权限组页成员/设备选择改用 `el-transfer`（右列保留已选项、搜索/类型筛选走 `filter-method`），标签与提示统一 `el-tag`/`el-alert`；接口文档接口清单改用嵌套 `el-collapse` 与 `el-empty`（筛选空态可一键清除）；设备能力配置抽屉改为 `el-form + rules + validate()`，能力卡片支持键盘 Enter/Space，移除了仅 caps 使用的 `vform-*` 全局样式；操作作业页补 `el-pagination`，`tab/devid/page` 写入 URL。
- **P1 表单与轮询**：AiChat 模型设置、自愈规则、client 令牌页/本机端口、中继地址批量导入、网段扫描统一改为 `el-form + rules + validate()`；`useVisiblePoll` 支持手动 start/stop/refresh 与动态间隔，作业、OTA、中继列表、部署、自愈、插件部署、分发任务、client 控制台、设备详情自动刷新、部署主机对话框全部迁移，页面内不再直接写 `setInterval`。
- **P1 列表**：新增 `shared/usePaged.js`；接入账号、证书、会话、授权对象、自愈规则/触发记录、客户端、租户、relay 升级包、接入账号详情 Token、AI 表单、插件详情版本/部署记录、费用/结算单、插件仓库以及 client 设备/映射/通道统一分页；接入账号与审计日志的 `q/state/page` 写入 URL。
- **护栏与文档**：`check-ui-rules` 新增 `page-setinterval` 与 `list-page-pagination` 规则；`AGENTS.md` / `uiue.md` 同步每页条数与强化规则说明。回归：`npm run check:ui`、`npm run check:docs`、`build/build:local/build:client`、`admin/smoke`、`admin/agent-upgrade`、`admin/forms`、`admin/operations`、`admin/tables`、`admin/a11y`、`local/page`、`client/web`。
- **图表与空态收敛**：设备概览迷你趋势抽为 `components/MiniSpark.vue`；监控图表的数据组装/时间轴对齐/速率折算/统一 options 抽到 `shared/chart-data.js`（`PluginCards` 只负责 canvas 与订阅），新增 `scripts/check-chart-data.mjs` 接入 `check:ui`（9 条用例）；`dicts`/`perm-groups`/`access/[id]`/`ai-forms`/client `DevicePage` 剩余自绘空态改 `el-empty`。
- **fs-ui 内核收敛**：从 `shared/web/fs-ui.js` 抽出无 DOM 纯逻辑到 `shared/web/fs-core.js`（路径 join/parentOf/baseName、展开路径排序、目录排序、selectedRoots/partialDirs、rangeBounds）；`fs-ui.js` 只保留渲染/事件/协议并显式依赖 fs-core（漏引会抛错），查看器/编辑器/JSON/预览继续由 Vue + `fs-ui-bridge.js` 提供；新增 `scripts/check-fs-core.mjs` 接入 `check:ui`（17 条用例）；`admin/files`、`admin/plugin-storage`、`local/page` 通过。

## 2026-12-21 编译/打包/部署统一构建维度

- **统一入口 `rtunnel/deploy/build.sh`**：组件（relay/agent/client/all）、架构（x86_64/armv7l）、
  构建形态（debug/release）、链接类型（static/dynamic）四个维度收口到一份脚本；`build_mp135.sh`
  与 `package_agent.sh` 变成薄兼容入口，`build_packages.sh` 成为三端共用打包实现（agent 打包不再
  是第二套脚本）。默认构建目录按维度隔离：`x86_64 release static`→`build_static`，
  `armv7l release static`→`build_mp135`，其余→`build/rtunnel-<arch>-<build>-<link>`。
- **包名与包内容规范**：`rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz`
  （`pkg_package_name` 唯一实现，顶层目录同名）。static 把 `libhv.a` 链进可执行文件、包内无 `lib/`；
  dynamic 可执行文件 `NEEDED libhv.so`、RPATH=`$ORIGIN/../lib`、包内带 `lib/libhv.so`。
  打包校验 `pkg_check_link` 检查 ELF 动态段（static 禁止依赖，dynamic 必须依赖且 RPATH 正确），
  root helper 与插件不链接 libhv 只校验架构。
- **安装与自更新支持动态库**：三个 `install.sh` 通过 `inst_install_lib` 把 `lib/libhv.so` 安装到
  `<prefix>/lib/`（static 包为空操作）；relay 自更新在切槽前原子替换 `prefix/lib/libhv.so`；
  agent root helper 的 `lib/` 路径纳入 root 属主/不可写安全检查。
- **发布与自举**：`publish.sh` / `rt-bootstrap.sh` 支持 `--build-type` / `--link`；latest 指针按
  `<arch>[-<variant>]-<build>-<link>.json` 上传，release+static 额外写旧版 `<arch>.json` 兼容；
  显式版本下载在缺失新命名时回退旧包名。
- **管理面兼容新旧包名**：新增 `deploy/pkg_name.hpp` 统一解析新旧文件名（带 `build_type`/`link_type`），
  `deploy_util.cpp` / `api_install.cpp` / `agent_upgrade.cpp` / `api_self_update.cpp` 共用；
  同版本选包优先级 `release > debug`、`static > dynamic`；OTA 页面显示 debug/dynamic 标签并兼容旧命名；
  `manifest.json` 解析新增 `build_type`/`link_type` 校验（agent OTA）。
- **顺带修复**：`agent_web.cpp` 删除已删资源 `file_view_js.hpp` 的残留 include（此前靠旧构建目录残留
  头文件才编过，干净构建会失败）；`pkg_depends_libhv` 只解析 ELF 动态段，不再对整文件 grep
  `libhv.so` 导致静态二进制被误判。
- **验收**：`build.sh` 已实测 x86_64 release static、x86_64 release dynamic、x86_64 debug static、
  armv7l release static、armv7l release dynamic（全部产出包；动态包解包后可脱离构建目录运行，
  `readelf -d` 核验 NEEDED/RUNPATH，armv7l 用 qemu 跑 `--version`；动态 relay/client/agent 装到临时
   prefix 后带 `lib/libhv.so` 可运行）；`rtunnel/tests/packages_e2e.py` 49/49 通过；`build_mp135.sh`
  与 `package_agent.sh` 兼容入口保留可用。
- **插件纳入统一构建/发布入口**：`build.sh` 新增 `--component plugin`（`plugins` 别名）只构建并校验
  `rtunnel-plugins`，产物仍由 `build_plugins.sh` 校验后暂存到 `build/deploy/plugins-<arch>/`；
  `all`/`agent` 继续顺带收集插件进 agent 包。`publish.sh` 新增 `--component plugin`（薄壳转
  `publish_plugins.sh`，不需要 `--version`，版本取各插件 `plugin.json`）；`--component all`
  在发布主程序包后对已存在的 `build/deploy/plugins-<arch>/plugins` 一并发布，缺产物时提示跳过。
  插件无 debug/release、static/dynamic 维度且禁止依赖 `libhv.so`，保持独立分发。验收：实测
  `build.sh --component plugin` x86_64 / armv7l 均产出 12 个已 strip 且架构匹配的插件。
- **agent 包不再带 client 与 rt-bootstrap.sh**：agent 自升级（`agent/ota_install.cpp`）与一键安装
  （`deploy/api_install.cpp`，只依赖 `sh+curl+tar`）都不需要 `rtunnel-client`，部署作业校验也只跑
  `bin/rtunnel-agent --version`；设备侧那份 `rt-bootstrap.sh` 从来没有调用方，还要求机器上先有 client。
  因此删除 `build_packages.sh` 的 agent client 分支与 `RTUNNEL_PKG_CLIENT` 开关、`agent/install.sh`
  的两段自举副本拷贝、`build.sh` 的 `RTUNNEL_PKG_CLIENT`，并同步包结构文档与 `packages_e2e.py`
  断言（改为断言不带）。armv7l lite 包因此少 1.5 MB（比 agent 本体还大）。

## 2026-12-22 统一插件框架与插件中心三类插件

- **统一插件框架（ABI 3）**：此前插件运行时只在 `agent/plugin/plugin_manager.cpp`，ABI 与宿主能力
  绑定 agent，relay/client 没有插件宿主。收敛为 `rtunnel/plugin/plugin_host.cpp`（`rtplug::PluginHost`）
  一份安装/加载/空闲回收/生命周期实现，`rt_plugin_desc` 追加 `kind`/`host_min`、`rt_host_api` 追加
  `host_kind`/`host_version`/`helper_id`；agent 保留薄壳 `agent/plugin/plugin_manager.cpp`，
  relay/client 分别由 `relay/plugin_host.*`、`client/client_plugin_host.*` 注入各自能力。
- **插件源码与产物按 kind 分目录**：源码从 `rtunnel/agent/plugins/<id>/` 迁到
  `rtunnel/plugins/<kind>/<id>/`（agent 12 个 + relay/client netprobe），CMake 统一
  `rtunnel_add_plugin(<kind> <id>)`；`build_plugins.sh` 输出 `build/deploy/plugins-<kind>-<arch>/plugins/<kind>/<id>/`，
  agent 包内布局 `plugins/agent/<id>/` 并保留旧 `plugins/<id>` 扫描兜底；`build.sh`/`publish.sh`/
  `publish_plugins.sh` 增加 `--kind`，`rtunnel-client plugin --kind` 与 `client-plugin` CLI 同步。
- **插件仓库与插件中心**：仓库路径改为 `plugins/<kind>/<id>/<ver>/<arch>/`，接口
  `GET /api/v1/plugins?kind=`、`GET/DELETE /api/v1/plugins/<kind>/<id>[/doc|/download]`、
  `POST /commit` 带 `kind`、上传暂存 `plugins/_incoming/<kind>/`；新增
  `/api/v1/relay-plugins`（列表/schema/doc/call/install/action）与 client 本地
  `/api/v1/plugins*`；管理台 `/#/plugins` 改「插件中心」三页签（`PluginRepoPane`），详情页
  `/#/plugins/<kind>/<id>` 按 kind 展示部署/安装到本 relay/复制安装命令及专属页签，
  client 控制台新增插件页。
- **共享实现**：插件元数据 JSON 统一 `rtunnel/plugin/plugin_json.hpp`（`versionJson/infoJson`），
  宿主运行时统一 `rtunnel/plugin/rt_plugin_json.hpp` 的 `RT_PLUGIN_INVOKE`，接口文档
  `api-docs.js` 补 `/api/v1/relay-plugins*`（裸 `Handle` 在 `check-api-docs.mjs` 的 `RAW_ALLOW` 登记）。
- **验收**：`plugin_host_test`、`npm run check:ui/check:docs/build/build:local/build:client`；
  UI 套件 `admin/plugin-center-kinds`（16 用例，含 relay 安装/调用与 client 安装说明）、
  `admin/plugin-center-ui`、`admin/plugin-detail`、`admin/plugin-platform`、`admin/plugin-upgrade`、
  `admin/plugin-bus`、`admin/plugins`、`client/web`；文档同步 `AGENTS.md`、`deploy/DEPLOY.md`、
  `design/{plugin-center,agent-plugins,plugin-dev}.md`、`docs/{README,dev,uiue}.md` 与
  `prompt_library.md`。

## 2026-12-22 插件开放平台（P0–P4）

- **新增能力未复制实现**：开放平台（开发者/发布审核/评分/排行/推荐/字典）复用既有插件仓库、
  统一插件框架与 Element Plus 组件，未新增第二套表格/弹层/轮询：列表统一 `el-pagination`（20/页）+
  `shared/usePaged.js`，加载/空/失败统一 `AsyncState.vue`，刷新走 `useVisiblePoll`，页面没有
  `setInterval` 或 `max-height`；类型/分类字典只有 `shared/plugin-taxonomy.js` 一份前端缓存，
  归一化/校验只在后端 `pluginplatform::normalizeTag`（`plugin_meta.cpp`）一份；榜单/相似度/
  补位公式只在 `plugin_rank.{hpp,cpp}` 一份，单测与接口共用。
- **修复：榜单配置 PATCH 的补位键校验用错集合**（`relay/admin/backend/plugins/api_plugin_rank.cpp`
  `handleRankConfigPatch`）：`fallback` 分支误用维度集合 `dim_ok` 校验推荐位键名，导致保存
  任意 `featured/banner/kind_top/category_top` 都报 `未知的推荐位补位键`。现拆为 `slot_ok`
  （推荐位键）与 `dim_ok`（补位维度取值）。验收：新增接口脚本断言 `PATCH /api/v1/plugins/rank-config`
  `fallback+review_mode` 与还原；UI 用例 `admin/plugin-platform-open` 保存 trusted 后核对。
- **验收入口固化**：接口脚本 `rtunnel/tests/plugin_platform_api_test.py`（本地 relay + 真实 HTTP +
  CLI publish，含 `rankings?q`、补位/审核模式、标签合并、审核/权限/审计断言）；UI 套件
  `rtunnel/tests/ui/admin/plugin-platform-open.js`（60 用例：开发者/成员/令牌一次性明文、无
  `plugin.review` 深链回退与我的发布、审核预览/驳回必填/批量通过、发现页榜单与搜索、仓库筛选分页、
  详情评分提交/更新/删除与相似推荐、推荐位增删、权重/审核配置保存、类型/分类/别名/合并、手机端
  无横向溢出），已登记 `run-ui.sh` 的 `SUITES`。

- **修复：老库内置组新增预置资源未迁移**（`relay/admin/backend/auth/perm_resources.cpp`、
  `core/db_schema.cpp`）：P1 把 `plugin.read` 加进 `viewer` 的预设集合，但 `permSeed()` 只在
  资源键本身是首次插入时补组；老库的 `viewer` 组（如 133 的 group 4）已有记录且 `seeded=1`，
  导致观察者账号评分返回 `403 需要 plugin.read 权限`。现给 `perm_groups` 增 `preset_rev`，
  按 `kPermPresetChanges` 版本增量 `INSERT OR IGNORE` 新归属（已有 `allowed=0` 的显式拒绝保留），
  新库/新建组直接写当前版本。验收：本地 `plugin_platform_api_test.py` 的 viewer 登录评分/隐藏断言；
  真机 133 升级后用观察者账号 `/api/v1/me` 可见 `plugin.read` 并可评分。
- **修复：插件文档/包下载 Content-Type 被默认 JSON 覆盖**（`relay/admin/backend/plugins/api_plugins.cpp`）：
  `HttpContext::send(str)` 默认参数 `APPLICATION_JSON` 会覆盖之前设置的 `response->content_type`，
  使 `/plugins/:kind/:id/doc` 与 `/download` 实际响应为 `application/json`。改为显式
  `ctx->send(body, TEXT_MARKDOWN / APPLICATION_OCTET_STREAM / APPLICATION_GZIP)`。验收：
  `plugin_platform_api_test.py` 校验 `.so`、`?pkg=1` tar.gz 与 README 三个接口的 Content-Type；
  真实 133 下载插件包同样核对。
- **修复：删除最后一个插件版本后残留空档案**（`plugins/admin_db_plugin_platform.cpp`
  `pluginVersionDelete` / `pluginPlatformSeed`）：删完所有版本只重算 profile，仍保留 `plugin_profiles`
  空壳（详情 200、`latest_version=""`、开发者 `plugin_count` 虚增）。现最后一个版本删除时同步清
  profile/stats/reviews/recommendations/metric_daily；启动种子顺带清理历史空档案（无版本行）。
  验收：`plugin_platform_api_test.py` 断言删唯一版本后详情 404、多版本删一个仍保留；真实环境清理
  测试插件后开发者 `plugin_count` 归零。

## 2026-12-22 插件开发文档/指南与账号 developer 角色

- **插件开发文档与指南只有一份仓库源**：此前插件规范散在 `docs/design/plugin-dev.md`、`plugin-platform.md`、
  `plugin-ui.md`，没有面向开发者的完整上手文档，管理台插件中心也没有入口。现新增
  `rtunnel/docs/plugin-guide.md`（账号/令牌→脚手架→构建 lint→发布审核→部署调用→升级回滚→评分排行→排障）
  与 `rtunnel/docs/plugin-dev.md`（ABI 3 / plugin.json v2 / ops / UI schema / 构建签名 / 仓库与接口速查），
  管理台 `components/plugin/PluginDocPane.vue` 用 Vite `?raw` 直接导入这两份文档渲染，插件中心新增
  「开发指南 / 开发文档」页签（`#/plugins?view=guide|dev`，`VIEWS` 已登记），不再在 Vue 里另复制正文。
- **账号页可选角色缺 `developer`**：后端 `relay/admin/backend/users/api_users.cpp` 的
  `roleKnown/canManage/canCreateRole` 已支持 `developer`（manager/super 可创建），但
  `relay/admin/web/src/pages/accounts.vue` 的 `roleChoices`/`roleType`/`canManageTarget` 漏掉该角色，
  导致 UI 无法创建指南第 2 节要求的插件开发者账号；已补 `developer`（创建/徽标/管理范围一致）。
  验收：`npm run check:ui`、`npm run check:docs`、`npm run build`，UI 套件
  `admin/plugin-docs`（记录为 `rtunnel/tests/ui/admin/plugin-docs.js`，登记 `run-ui.sh`）。

## 2026-12-22 插件 IDE（在线开发插件）

- **模型/生成/文档单点维护**：宿主目录、spec 规范化校验、分析警告、需求/功能模型/设计/验证文档、
  C++ 骨架与脚本只在 `relay/admin/backend/plugins/plugin_ide.{hpp,cpp}`（`normalizeSpec` /
  `buildAnalysis` / `generateFiles` / `packageProject`），HTTP 只做请求解析、权限、审计与下载响应
  （`api_plugin_ide.cpp`）；草稿表 `plugin_ide_projects` 只存 `spec_json`，读取时重算分析与文件，
  不存第二份文件树。前端 `PluginIdePane.vue` 只渲染表单/预览/项目抽屉，不在前端复制校验或模板。
- **复用既有能力不另造实现**：元数据校验复用 `pluginplatform::prepareMeta`（启用字典/版本/发布者/
  README 规则），id/kind/arch 校验与 tar.gz 打包复用 `pluginrepo::validId/validKind/validArch` 与
  抽出的 `pluginrepo::tarGz`（支持 ustar 长路径），生成代码统一用 `RT_PLUGIN_INVOKE` 且 meta 来自
  `plugin_meta_generated.h`；路由沿用 `onRoute` 权限串与 `writeAudit`，响应只用 `apiReply`；
  前端沿用 Element Plus 组件与 `AsyncState`（无自写表格/弹层/内部滚动/轮询定时器）。
- **实现期修正**：`scripts/apply-to-libhv.sh` 模板里的 Python 注册行原写成 `$s` 占位（ASP/模板串误写），
  生成的接入脚本执行必报语法错误；改为 `% (kind, pid)`。生成模板按 C++11 写（不使用结构化绑定与
  带默认成员初始化的聚合初始化），否则 libhv 默认构建失败。
- **验收**：`python3 rtunnel/tests/plugin_ide_api_test.py`（100 项断言：三宿主目录与能力差异、analyze
  文件 12 个与脚本 0755、校验失败/警告、项目分页/owner 隔离/角色权限、下载响应头与 SHA256 与 tar 解包、
  审计、畸形 JSON 不崩溃）；UI 套件 `admin/plugin-ide`（64 项，记录 `rtunnel/tests/ui/admin/plugin-ide.js`，
  登记 `run-ui.sh`）；生成 `demo-hello` 项目包后执行 `scripts/apply-to-libhv.sh` + `scripts/verify.sh x86_64`
  实测构建并 lint 通过（验证后已移除临时插件源与产物）；`npm run check:docs/check:ui/build` 通过。

## 2026-12-23 插件 IDE AI 辅助开发

- **A27 编程 Agent 权限枚举重复**：`plugins/agent/coding-agent/plugin_coding_agent.cpp:276`
  的高级配置、`:445` 的会话下拉、`:1356` 的执行校验以及本次新增的 `:2187` 探测各自维护
  枚举，增删模式时可能出现界面可选而执行拒绝。三处界面/探测与校验应共用设备侧字典；
  以 `plugin_ide_platform_e2e.py` 的模式下拉、拒绝非法值和 CLI 实参断言验收。
  **已处理**：高级配置、会话、probe 和执行校验均复用 `permissionOptions`；回归覆盖三种 Agent 实参。
  （2026-12-26 起工作模式单独用 `modeOptions`，与 `permissionOptions` 两个维度，见文末对应章节。）

- **复用现有 AI 能力，不另建模型客户端**：`api_plugin_ide.cpp` 的 `POST /api/v1/plugin-ide/ai`
  复用 `ai/ai_internal.hpp` 的 `loadAiProfile`（按账号模型配置与密钥隔离）、`aiModelJson`
  （OpenAI 兼容调用）、`clampText` 与 `aiAudit`，路由沿用 `onRouteAsync` 异步作业与
  `sendIfRunning` 回写；需要 `plugin.read` + `ai.chat`，未配置模型 503、上游错误 502。
- **方案校验单点仍在 `plugin_ide.cpp`**：模型返回的 `spec` 先过 `normalizeSpec`，失败把具体
  校验原因回传模型重试一次（截断提高预算并要求精简完整 JSON），仍不通过 422；成功返回规范化
  `spec/analysis/summary/notes/mode`，写审计 `plugin.ide.ai`。前端 `PluginIdePane.vue` 只提供
  AI 需求输入/示例/生成与完善按钮/覆盖确认/结果提示并调用 `applySpec` 回填，不复制校验规则，
  不自动保存草稿。
- **验收**：`plugin_ide_api_test.py`（121 项，含 AI 403/503/400/generate/refine/校验重试/两次
  非法 422/上游 502/审计 `plugin.ide.ai`）；UI 套件 `admin/plugin-ide`（85 项，mock
  `/api/v1/plugin-ide/ai` 覆盖失败提示、生成回填、预览直达、完善草稿携带当前 spec、覆盖确认、
  新建清空、手机端 AI 卡片不溢出）；桌面与手机端截图逐张审阅并修正输入框字数统计与占位文案重叠；
  `npm run check:ui`、`npm run check:docs`（路由/文档 254 条对齐）、`npm run build` 通过。

## 2026-12-23 插件 IDE 等效开发（dogfood：sysinfo-storage）

- **起因**：要求用插件 IDE 界面参照现有 Agent 插件开发等效插件，检验界面能否交付可运行插件。
  参照 `rtunnel/plugins/agent/sysinfo-storage/storage_plugin.cpp`（`nav.files` 中的挂载点表格 +
  `type:"fs"` 文件管理卡片，`select single/select_key mount/auto_select`，列 `width/min_width/
  warn_at/danger_at` 与 `format:progress`）。
- **基线缺口（可复核）**：① `normalizeCard` 原只认 `kv/form/table/text/actions`，提交 `fs` 返回
  「类型不支持: fs（支持 kv/form/table/text/actions）」；② 卡片模型缺 `fs`/`console` 及表格行选择
  `select/select_key/auto_select/hide_empty_columns/empty`、列 `width/min_width/warn_at/danger_at`
  等运行时已支持字段；③ `normalizeCards` 固定单页签 `main/功能`，无法表达 `ui.nav`；④
  `generateFiles` 生成的 `<id>.cpp` 只有每个 op 的 TODO 占位，界面无法交付可运行实现。
- **已处理**：
  - `relay/admin/backend/plugins/plugin_ide.cpp`：`normalizeCard` 支持 `fs`（`path_from_sel` 字符串或
    `{field}`，不绑 op）、`console`（`load`/`submit` 至少一个、`fields`/`presets`/`result_path` 等）、
    表格行选择与列扩展、form `display/trigger/disabled_without_sel/default_from_sel`、kv `label_width`、
    actions `success`、卡片通用 `region/no_refresh/load_params/params`；`normalizeCards` 支持
    `ui.nav`（≤8 页签、卡片总数 ≤20）并兼容旧 `ui.cards`（规范化成单页签，`nav_id/nav_label` 默认
    `main/功能`），新增 `cardsOf()` 汇总各页签卡片给分析与绑定检查；`cardCatalog()` 增 `fs/console`；
    `normalizeSpec` 接受 `source`（≤256KB，必须含 `rt_plugin_entry` 与 `RT_PLUGIN_INVOKE`/
    `rt_plugin_invoke`），`generateFiles` 用它覆盖 `<id>.cpp`。
  - `api_plugin_ide.cpp`：AI 系统提示补 `fs`/`console` 与表格扩展字段说明；`mode=refine` 时模型
    未返回 `source` 则保留 `current.source`。
  - `PluginIdePane.vue`：步骤 4 增加页签 ID/名称、表格空数据/行选择/select_key/自动选行、列宽/
    阈值（`el-input` 前置可见标签）、`fs`/`console` 卡片编辑、`region/no_refresh`、form
    `display/trigger`；步骤 5 增「实现源码（可选）」textarea 与「载入当前骨架」；载入多页签项目
    时合并卡片并提示只编辑单页签；手机端步骤用短标题避免逐字折行。
  - **可验证闭环**：用 Playwright 仅通过界面创建 `storage-ide 1.3.18`（12 文件项目包，包内
    `<id>.cpp` 与填入实现 diff=0、`ui.nav`/`fs` 卡片规范化正确），`apply-to-libhv.sh` 注册后
    `verify.sh x86_64` 构建并 lint 通过；在 UI 测试设备加载后 `plugin_call` `about` 与 `mounts`
    返回与 `sysinfo-storage` 逐字段一致，设备插件页显示同样的挂载点表 + `FileManagerCard`。
    临时插件源、构建产物与临时用例验证后已移除，避免与 `sysinfo-storage` 重复维护。
  - **测试与文档**：`plugin_ide_api_test.py` 139 项（新增扩展卡片/多页签/source 覆盖与校验/AI 提示
    与 refine 保留 source）、`admin/plugin-ide` 100 项（新增 fs/console/表格扩展/源码编辑/多页签
    载入提示/手机端步骤与溢出截图审阅）；同步 `plugin-dev.md` §11、`plugin-guide.md` 3.3、
    `design/plugin-center.md`、`design/plugin-platform.md` §9、`design/plugin-ide-plan.md` 与
    `ai/prompt_library.md`。

## 2026-12-26 工作模式与执行权限分离（coding-agent 配置修正）

- **问题**：`coding-agent` 1.4.1 / Relay 1.6.270 把「工作模式」和「执行权限」混成同一个 `mode`（界面
  「模式（权限）」）；Agent 预设（DeepSeek standard/ptc/chat/minimal/cordis，CodeBuddy --tool-mode
  cli/ptc/minimal/create）与沙箱/审批（DSH read-only/workspace-write/danger-full-access，CodeBuddy
  --permission-mode/-y，Kimi -y/--auto/--plan）实为两个独立维度。
- **已处理**：
  - `plugins/agent/coding-agent/plugin_coding_agent.cpp`：新增 `mode`（工作模式）/`modeOptions`/`defaultModeFor`
    与已有 `permission_mode` 独立解析、持久化、probe 下发（`modes`/`permissions`）、config_get/config_set、
    run/job_start 校验与执行。DeepSeek 默认 `--profile headless` 改走 `--profile sdk-preset --patch` 每次运行
    独立补丁（`agent-preset-registry.default` + `agent-default-model`），stdio JSON-RPC
    `initialize → (session/resume) → session/query → events → session.status idle → shutdown`，权限仍走
    `DSH_PERMISSION_MODE` 与 resume `permissionMode`；CodeBuddy 工作模式映射 `--tool-mode`（ptc/minimal 设
    `CODEBUDDY_CODE_MODE_ENABLED=1`），权限仍 `--permission-mode`/`-y`；Kimi 无工作模式字段。
  - `relay/admin/backend/plugins/plugin_ide_mode.hpp`：旧账号偏好/流水线 options 里把权限值误存进 `mode`
    的迁移字典与 `split/migrate` 单点；`api_plugin_ide.cpp`、`plugin_ide_ai.cpp`、`plugin_ide_pipeline.cpp`
    共用，`AiProfile.agent_mode/agent_permission_mode` 与 `target.mode/target.permission_mode` 各自传递，
    replay detail 同时记录两者；`ai/prompt_library.md`、`api-docs.js` 与设计文档同步。
  - `PluginIdePane.vue` / `PluginCards.vue`：抽屉、会话输入条、任务详情和历史详情分别显示「工作模式」与
    「编程权限」，账号偏好保存/恢复两者，切换 Agent 清空无效选项。
- **验收**：`agent_plugin_ai_e2e.py` 83/83（DSH SDK 每运行独立补丁、模式与权限独立 patch/env、旧会话续聊
  resume；codebuddy/kimi 参数）；`plugin_ide_platform_e2e.py` 117/117（targets `modes` 下发、旧 `mode`
  权限迁移、/ai/提示词提炼/流水线/异步任务/replay 双字段、拒绝非法 mode、CodeBuddy/DeepSeek 独立组合）；
  `plugin_ide_api_test.py` 通过；`admin/plugin-ide` UI 135/135（工作模式/编程权限分别选择与持久化、kimi 无
  工作模式字段、任务详情与手机端历史详情标签）；`npm run check:ui`、`build` 通过。本机以假 CLI/本地
  JSON-RPC 假 dsh 覆盖，设备真实 CodeBuddy/Kimi 仍需实机凭据验证。

### 盲测对比：IDE 描述符默认值不等于行为差异

- **证据**：`plugin_ide.cpp:516` 为卡片补 `span=2` 和 `refresh_ms=0`，`plugin_ide.cpp:1818` 生成 schema v4，`plugin_host.cpp:215` 识别操作标题、读写性、超时、权限而不读取说明字段。真实作业 #43 的挂载读取链接到 glibc `fopen64`，旧夹具只拦 `fopen`。
- **已处理**：`tests/sysinfo_storage_equivalence.py` 按宿主解释比较等效默认值，并逐字段报告真正差异；`tests/sysinfo_storage_fixture_preload.c` 覆盖两种入口。待测候选仍须匹配实际超时、布局和响应，不把编译成功算等效。
- **验收**：`plugin_ide_platform_e2e.py` 的正向夹具使用 `fopen64`，负向占位制品仍失败；真实 #43 使用新夹具回放时容量输出与基准一致，但超时与界面仍有差异。
