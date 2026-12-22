# AGENTS.md

This file provides guidance to agents when working with code in this repository.

## Project Overview

libhv is a cross-platform C/C++ network library providing event-loop with non-blocking IO and timer. Core is C99, high-level wrappers are C++11. Compatible with gcc4.8+, MSVC2015+, clang. Supports Linux, Windows, macOS, Android, iOS, BSD, Solaris.

## Build Commands

### Makefile (primary, Unix)
```bash
./configure --with-openssl --with-http --with-mqtt --with-kcp  # configure options
make libhv          # build library only (shared + static)
make                # build library + examples
make examples       # build all example programs
make unittest       # compile unit tests
make evpp           # build C++ evpp tests (requires libhv built first)
make clean          # clean build artifacts
sudo make install   # install to /usr/local/include/hv and /usr/local/lib
```

### CMake (cross-platform)
```bash
mkdir build && cd build
cmake .. -DWITH_OPENSSL=ON -DWITH_HTTP=ON -DBUILD_EXAMPLES=ON
cmake --build .
# Windows: cmake .. -G "Visual Studio 17 2022" -A x64
```

### Bazel
```bash
bazel build libhv
```

### Package Managers
```bash
vcpkg install libhv    # vcpkg
xrepo install libhv    # xmake
```

## Testing

```bash
make unittest                 # compile all unit tests
make run-unittest             # compile and run unit tests (calls scripts/unittest.sh)
bash scripts/unittest.sh      # run pre-built unit tests
make check                    # integration test: builds httpd, runs HTTP checks (scripts/check.sh)
```

Run a single unit test directly:
```bash
bin/rbtree_test    # or any test binary in bin/
```

Run evpp C++ tests (link against libhv):
```bash
make evpp
bin/TcpServer_test
bin/EventLoop_test
```

## Key Configuration Options

Build flags via `./configure` or CMake `-D` options (see `config.ini` for defaults):

| Makefile flag | CMake flag | Purpose |
|---|---|---|
| `--with-openssl` | `-DWITH_OPENSSL=ON` | SSL/TLS via OpenSSL |
| `--with-gnutls` | `-DWITH_GNUTLS=ON` | SSL/TLS via GnuTLS |
| `--with-mbedtls` | `-DWITH_MBEDTLS=ON` | SSL/TLS via mbedTLS |
| `--with-nghttp2` | `-DWITH_NGHTTP2=ON` | HTTP/2 support |
| `--with-kcp` | `-DWITH_KCP=ON` | KCP reliable UDP |
| `--with-mqtt` | `-DWITH_MQTT=ON` | MQTT client |
| `--with-protocol` | `-DWITH_PROTOCOL=ON` | ICMP, DNS, FTP, SMTP |
| `--with-evpp` | `-DWITH_EVPP=ON` | C++ wrappers (default: yes) |
| `--without-evpp` | `-DWITH_EVPP=OFF` | Pure C build, no C++ |
| `--enable-uds` | `-DENABLE_UDS=ON` | Unix Domain Socket |
| `--with-io-uring` | `-DWITH_IO_URING=ON` | io_uring event backend (Linux 5.1+) |

## Architecture

```
Application / Examples
    │
    ├── http/server, http/client   HTTP/WebSocket/gRPC (C++)
    ├── mqtt/                      MQTT client (C)
    ├── protocol/                  ICMP, DNS, FTP, SMTP (C)
    │
    ├── evpp/                      C++ wrappers: TcpServer, TcpClient, UdpServer, EventLoop
    │
    ├── event/                     Core event loop: hloop, hio, htimer
    │   └── backends: epoll (Linux), kqueue (macOS/BSD), iocp/wepoll (Windows), io_uring (Linux 5.1+), select (fallback)
    │   └── kcp/                   KCP reliable UDP transport
    │
    ├── ssl/                       Unified SSL interface (OpenSSL / GnuTLS / mbedTLS / platform)
    │
    ├── base/                      Platform abstraction, sockets, threads, logging, data structures
    ├── util/                      C utilities (base64, md5, sha1)
    └── cpputil/                   C++ utilities (string, path, file, json, threadpool, ini parser)
```

**Layering rules**: `base/` has no dependencies on other modules. `event/` depends on `base/` and `ssl/`. `evpp/` wraps `event/`. `http/` depends on `evpp/`. Higher layers are optional and controlled by build flags.

**Public API entry point**: `hv.h` includes all base headers. Module-specific headers (e.g., `HttpServer.h`, `TcpServer.h`, `mqtt_client.h`) are the primary include for each feature. Installed headers go to `include/hv/`.

**Key types**: `hloop_t` (event loop), `hio_t` (IO handle), `htimer_t` (timer) in the C API. `EventLoop`, `TcpServer`, `TcpClient`, `Channel` in the C++ API. `HttpRequest`, `HttpResponse`, `HttpService` for HTTP.

## Code Style

- **Formatting**: `.clang-format` — LLVM-based, 4-space indent, 160 column limit, pointer right-aligned, `catch`/`else` on new line (custom brace wrapping), no include sorting.
- **C API naming**: `h` prefix for functions (`hloop_new`, `hio_read`), `_t` suffix for types (`hloop_t`, `hio_t`), UPPERCASE macros (`HV_EXPORT`).
- **C++ API naming**: PascalCase classes (`EventLoop`, `TcpServer`), `hv` namespace.
- **File naming**: lowercase with underscores (`.c` for C, `.cpp` for C++).
- **Platform-specific code**: isolated via `hplatform.h` and `#ifdef` conditional compilation.

## CI

GitHub Actions (`.github/workflows/CI.yml`): builds and tests on Linux (with OpenSSL+nghttp2+KCP+MQTT), Windows (CMake + VS2022), macOS, Android (NDK cross-compile), iOS (Xcode cross-compile). Benchmark workflow runs echo-server throughput and HTTP performance comparisons.

## rtunnel 部署

部署步骤、目标机、验证与回滚写在 `rtunnel/deploy/DEPLOY.md`，动手前先读，不要凭记忆重编。

- 其它文档在 `rtunnel/docs/`：索引 `README.md`，架构 `architecture.md`，**页面改动先看 `uiue.md`**，
  组件细节看 `relay/`、`client/`、`agent/`。`rtunnel/README.md` 只是入口页，不要再往里堆细节。
  重构/收敛代码前先看 `consistency.md`：重复实现与临时方案清单，附优先级和验收方式。

- 测试环境用直推：板子跑 `install.sh`，relay 换静态二进制 + `admin/web` 目录。**直推不需要 `RT` / `ATK`**；只有「上传文件仓库 → OTA 分发」才需要令牌，别把直推当成缺凭据。
- **三个 `install.sh` 都必须零参数可用**：在解压目录里 `sudo sh install.sh` 就装完，包目录取脚本位置、
  版本/架构读 `manifest.json`；`--pkg-dir` 等参数只留给部署作业覆盖默认行为。新增组件时保持同一条，
  这是终端用户拿到的唯一入口（在已安装副本上跑则打印状态 + 升级方式，不要退回 usage）。
- **构建/打包/发布统一走 `rtunnel/deploy/build.sh`**：
  `--component all|relay|agent|client`、`--arch x86_64|armv7l`、`--build-type debug|release`、
  `--link static|dynamic`。包名统一为
  `rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz`（`-dynamic` 仅动态链接追加；
  agent 保留 `lite|web`）。`static` 把 `libhv.a` 编进可执行文件单文件运行；`dynamic` 链接
  `libhv.so` 并在包内带 `lib/libhv.so`，可执行文件 RPATH 为 `$ORIGIN/../lib`。默认
  x86_64/armv7l 的 release+static 分别沿用 `build_static` / `build_mp135`，其他维度独立目录。
  打包会按链接类型校验 ELF 动态段（static 不得 `NEEDED libhv.so`；dynamic 必须有且 RPATH 正确，
  root helper 与插件不依赖 libhv 不参与此校验）。
- **包内二进制都 strip**（`--strip-all`）：打包脚本默认 strip，`RTUNNEL_PKG_STRIP=0` 才保留符号；
  交叉编译已 strip 过会自动跳过。回溯用同版本 `build_static/bin/`（或该维度构建目录 `bin/`）
  里的产物，不是设备上那份。
- **agent 以 `rtunnel` 运行，不以 root**：unit 里的 `User=` 决定远程命令的权限；指纹由安装期
  落盘（`/opt/data/etc/rtunnel-agent.fp`），因为 DMI 是 0400 root。OTA 只换二进制，**改 unit 必须
  走部署页面重装**。新增需要特权的设备能力时，先想清楚是走 sudoers 白名单还是干脆不做。
- 部署前先找本机已有的脚本和通道（`/tmp/*.py`、免密 SSH、`relay.opts`），找不到再问；不要用"需要你提供……"收尾。
- systemd unit 里的 `ExecStart` 要用 `$VAR` 展开参数表，**不能写 `${VAR}`**：systemd 只对 `$VAR`
  按空格拆分，`${VAR}` 会把整串参数当成一个 argv，进程解析失败只打 Usage 就退出 1。
  改 unit 后用 `systemd-analyze`/实际重启验证，别只看 `systemctl is-active`（崩溃重启循环里有 active 的瞬间）。
- 上传文件仓库用 `deploy/publish.sh`（rtunnel-client + atk）；令牌放 `ATK_FILE`（0600），不要写进脚本或仓库，需要新的就直接开口要。
- 汇报只说结果：版本、服务状态、隧道是否 ESTAB、线程/RSS。不要复述步骤清单。

## 插件框架（rtunnel/plugin + rtunnel/plugins/<kind>/<id>）

- 统一插件框架 ABI 3：头文件 `rtunnel/plugin/rt_plugin.h`，通用运行时
  `rtunnel/plugin/plugin_host.cpp`（命名空间 `rtplug`，`kind` ∈ `agent`/`relay`/`client`）。
  三个宿主都是同一份生命周期/安装/加载/空闲回收代码，只注入不同的 `rt_host_api` 能力：
  agent 薄壳在 `agent/plugin/plugin_manager.cpp`（`rtplug::initAgent` 注入 root_call/stream/helper_id），
  relay 在 `relay/plugin_host.*`，client 在 `client/client_plugin_host.*`。
  插件源码统一放 `rtunnel/plugins/<kind>/<id>/`，不再新建 `agent/plugins`。
- 插件只依赖 libc，导出 `rt_plugin_entry/invoke/free`；
  不链接 libhv、不共享 C++ 类型，跨边界只传 JSON 字符串；op 一律返回 `{ok, data}` 信封
  （schema 卡片按 `r.data` 取数）。改 ABI 只增字段，按 `size` 兼容。
- 插件的 `rt_plugin_invoke` 一律用 `rtunnel/plugin/rt_plugin_json.hpp` 的
  `RT_PLUGIN_INVOKE(runFn, err_text)` 生成：参数解析、`malloc` 应答、异常兜底只有这一份，
  插件里只写 `runPlugin(op, params)` 分派。不要再写 `dupStr`/`dupJson` 之类的应答函数。
- 插件用 `-fvisibility=hidden` + `-static-libstdc++` 构建，只导出三个 C 符号；否则插件里的
  `rtsysop::run` 会被 agent 的同名桥接符号抢占（表现为无限递归）。
- 插件接入统一在 `rtunnel/CMakeLists.txt` 调一次 `rtunnel_add_plugin(<kind> <id> [额外源文件] [LIBS ...])`：
  它收集 `rtunnel/plugins/<kind>/<id>/*.cpp`、固定 `-Os`（非 Debug）+ `-Wl,--gc-sections`、
  `-fvisibility=hidden`、复制 `plugin.json/README.md` 并登记聚合目标 `rtunnel-plugins`；
  漏调用会在配置期报错。`plugin.json` 是元数据唯一来源（id/name/version/description/arch），
  配置期生成 `plugin_meta_generated.h`，插件 `kDesc` 引用 `rt_plugin_meta_<id>` 里的字段，
  不要再手写第二份字符串；`build_mp135.sh` 也只构建 `rtunnel-plugins`。
- 插件产物统一走 `rtunnel/deploy/build.sh --component plugin --kind <agent|relay|client> --arch <x86_64|armv7l>`
  （底层调 `build_plugins.sh` 做 strip + 校验导出符号/架构/libhv 依赖），产物在
  `build/deploy/plugins-<kind>-<arch>/`（包内 `plugins/<kind>/<id>/` + `manifest.json`）；
  `build.sh --component all/agent` 也会顺带收集；`package_agent.sh` 按架构自动选
  `plugins-agent-<arch>/plugins`（`RTUNNEL_PKG_PLUGINS` 仅用于覆盖），agent 包内布局
  `plugins/agent/<id>/`，装到 `$PREFIX/plugins/agent/`，`agent_main.cpp` 同时兜底旧 `plugins/<id>`。
  发布统一用 `rtunnel-client plugin <publish|list|get|doc|download|delete|deploy|jobs|cancel>`
  （`deploy/publish.sh --component plugin --kind <kind> --arch <arch>` 与 `deploy/publish_plugins.sh` 是参数薄壳，
  `publish.sh --component all` 也顺带发布已构建的三类插件；插件版本取 `plugin.json`，不带 `--version`）：`plugin publish` 走 `/api/v1/plugins/upload/:name`
  + `upload-status` 分片续传并 `commit`，只要求 `plugin.write`，不再需要 `repo.write`；
  别在脚本/页面里另写裸 curl，也不要再走 `repo put` 上传插件。
- 系统运维拆成 6 个功能插件（sysop-host/proc/svc/sec/net/dev），op→分组的唯一映射在
  `agent/sysop_route.cpp`；核心桥接 `agent/sysop_bridge.cpp` 按归属转给
  `sysop-<group>`，helper 仍静态链接合并后的 `sysop_service.cpp`。新增 op 先改映射表。
- 只读采集是 `sysinfo-proc` / `sysinfo-net` / `sysinfo-storage`：进程/网络/目录统计的
  采样、后台线程与缓存都在插件里，核心 `agent/sysinfo_bridge.cpp` 只做透传；
  `/api/v1/{procs,net,storage}` 与 PROC_REQ/NET_REQ/STORAGE_REQ 共用这条桥。
  推送快照由插件返回**明文**，gzip 与分片在核心做（ABI 不传二进制）。
- 局域网是两个独立插件：`lan-scan`（内置 TCP / nmap 快扫，零依赖）与 `lan-nmap`
  （七个 nmap 场景，作业式长任务）。扫描在设备上执行、走 `plugin_call`，没有独立的
  `SCAN_REQ`/`NMAP_REQ` 帧；「接入」是管理台的 client 动作（打开部署对话框），
  已登记状态由结果表 `result_table.known` 在管理台标注。
  进程信号仍走 `sysop-proc` 的 `proc_signal`。
- 生命周期在 `rtunnel/plugin/plugin_host.cpp`（agent 薄壳 `agent/plugin/plugin_manager.cpp` 委托它）：版本目录
  `<primary>/<id>/versions/<ver>/`、`current` 软链、状态文件记 enabled/active/previous；
  现场版本只保留最新 3 个（当前/上一个始终保留），安装与启动扫描自动删旧目录；
  支持 install(tar.gz/so)、enable/unload/reload/activate/rollback/delete_version/delete。
  `invoke` 用引用计数保护卸载，**必须先 freefn 再减 inflight**，否则 free 会落到已卸载的代码上。
  安装是串行的（同一把 `install_mu`），暂存目录每次安装唯一（`.staging.<pid>.<seq>`）：
  批量部署会把多个插件的安装并发丢进同一进程，共用暂存目录时后一个安装会删掉前一个的
  `probe.so`，报「dlopen 失败: probe.so 不存在」或「plugin.json 的 id 与 .so 不一致」。
  回归用例见 `tests/plugin_host_test.cpp` 的「多线程并发安装全部成功」。
- **插件按需加载 + 空闲回收**：启动只扫描元数据（`probeFile`，不 `dlopen`、不调
  `rt_plugin_init`）；`call()`/`streamSpec()` 里 `ensureLoaded` 后**在同一把锁里**取函数指针
  并 `++inflight`（中间不能有窗口，否则空闲回收会 dlclose 掉正在调用的代码）。
  每 30s `reapIdle()` 卸载「已加载 && `inflight==0` && `pins==0` && 租约到期 && 空闲超
  `idle_ttl_ms`（默认 5 分钟）&& `rt_plugin_busy()` 为 0」的插件，只 `doUnload`、**不动
  enabled 与状态文件**。`doUnload` 在放掉 `e->mu` 之后调 `malloc_trim(0)`（glibc）：
  dlclose 后堆空闲页不会自动还给系统，不 trim 的话卸载后 RSS 不降。relay 用 `PLUGIN_LEASE`(0x54) 按 plugin-rpc 订阅续租；插件流
  （cmd/tty/monitor）打开期间 `pin` 住。`RTUNNEL_PLUGIN_EAGER=1` / `RTUNNEL_PLUGIN_IDLE_TTL_MS`
  可回退/调参。插件内存状态跨卸载就没了（metrics 环形缓冲在 `shutdown` 落盘、重载读回），
  有长任务的插件必须导出 `rt_plugin_busy`（如 `lan-nmap`）。前端按 `enabled` 判断可用性，
  `loaded` 只是「此刻在内存里」，「已加载 / 空闲待命 / 已停用」三态别再显示成「未加载」。
- 宿主 API（`rt_host_api`）必须是进程级静态对象：插件会在 init 里存下指针，
  之后在后台线程/定时器里继续用 `log` / `data_dir`。返回栈上的局部变量会让插件
  跳到栈上（ASan: PC in stack），`plugin_host.cpp` 的 `hostApi()` 就是为此。
  插件状态保存也要逐条持锁读 `info`/`versions`，否则 reload 与页面取信息并发时是数据竞争。
- 插件界面用 JSON schema（`table/form/kv/text/actions/stream/tree`），前端由
  `components/PluginView.vue` + `components/plugin/PluginCards.vue` 渲染；不要为单个插件
  写页面，也不要在页面里手拼表格/表单。规则详见 `rtunnel/docs/design/agent-plugins.md`。
- 卡片数据走 `/ws/plugin-rpc/<devid>` 一条 WS：前端 `sub/trigger/call`，服务端按
  `(plugin, op, params)` 合并采集后推送，内容没变只发 `same:true`。**不要给卡片加
  `setInterval` + HTTP 轮询**——刷新节奏由 `refresh_ms` 声明，推送合并与退避在
  `device/api_plugin_rpc_ws.cpp`；界面规范与协议见 `rtunnel/docs/design/plugin-ui.md`。
- 插件管理走 `plugin_list/schema/doc/versions/call/call_write/install/load/enable/unload/
  uninstall/reload/rollback/activate/delete_version/delete/batch`；安装只接受 `file_dir`
  或 `/tmp` 下的本地文件，先上传再安装。管理台权限 `device.plugin.read/write`，写动作必须审计。
- 插件中心（管理台 `/#/plugins`，页签 Agent/Relay/Client）统一管理三类插件仓库与版本：接口
  `/api/v1/plugins?kind=&/api/v1/plugins/<kind>/:id...`（仓库 `plugins/<kind>/<id>/<ver>/<arch>/`），
  `/api/v1/relay-plugins`（本 relay 已装/加载状态、schema/doc、call、install、action），
  client 本地控制台 `/api/v1/plugins*` 与 CLI `rtunnel-client client-plugin ...`。
  relay 插件平台在 `relay/admin/backend/plugins/`：仓库 `plugins/<kind>/<id>/<ver>/<arch>/`，
  入库时生成 `plugin.json`/`README.md`/tar.gz；批量部署写 `tasks(kind='plugin')`，
  调度器推 tar.gz 到设备 `plugins/stage/` 再调 `plugin_install`。权限 `plugin.read/write`。
  上传只能用 `plugins/_incoming/`（`.` 开头的目录会被仓库路径校验拒绝）。
- 插件开放平台（v2 元数据/开发者/发布审核/评分/排行/推荐/字典）：规范与接口见
  `rtunnel/docs/design/plugin-platform.md`，后端在 `relay/admin/backend/plugins/`：
  `plugin_meta.cpp`（元数据 v2/README/标签归一化/公式入口）、`plugin_service.cpp`（Catalog/stats/
  settings）、`api_plugin_{developers,review,reviews,rank,taxonomy}.cpp`；`plugin.json` 必填
  `schema=2/publisher/type/category/tags/keywords/license/changelog`，类型分类来自启用字典；
  发布状态 `pending/published/rejected/unlisted/deprecated`，已发布版本不可覆盖、SemVer 递增、
  `changelog` 不得与上一已发布版相同；自审被拒（非 `plugin.write/review` 且为开发者成员）。
  权限 `plugin.publish/review/developer/moderate`，内置角色 `developer` 只有 `plugin.read+publish`；
  发布令牌 `admin_tokens(purpose='plugin_publish')` 明文只返回一次。管理台 `/#/plugins` 一级视图
  `market/developers/review/recommendations/taxonomy`，无权限视图深链回退 `permNotice`；
  写接口审计、`api-reply` 契约与 `api-docs.js` 对表由 `check:docs` 校验。改榜单/补位配置时注意
  `fallback` 键（featured/banner/kind_top/category_top）与维度取值（hot/rating/downloads/installs/new/trending）
  是两套集合（2026-12-22 曾因混用导致 PATCH 400）。验收脚本：
  `python3 rtunnel/tests/plugin_platform_api_test.py`、`rtunnel/tests/ui/run-ui.sh admin/plugin-platform-open`。
- 插件包签名是 Ed25519：relay 在 admin sqlite 同目录自动生成 `plugin-signing.key/.pub`，
  部署任务带 `signature` 下发；设备端信任公钥在 `<配置目录>/rtunnel-agent.plugin-pub.pem`
  （一键安装脚本写入），有公钥时 `plugin_install` 缺签名/验签失败直接拒绝。改签名链路时
  同步 `common/plugin_sign.cpp`、`plugins/plugin_signer.cpp` 和安装脚本模板。
- 安装脚本要建好两个可写目录并交给运行用户：`/opt/data/plugins`（插件版本目录）与
  `/opt/data/files`（含 `files/plugins/stage`，relay 推包落脚点）。`/opt/data` 是
  `root:rtunnel 0750`，agent 自己建不了；缺 `files` 时批量部署只会报一句「无法创建暂存目录」。
- 插件版本独立于 agent 版本、随内容递增（各插件版本见 `plugin.json`，描述符已引用生成头文件）：
  改插件实现就改 `plugins/<id>/plugin.json` 的 version，否则仓库里永远只有 1.0.0，设备也永远显示「随包」。
- 插件包与随包插件都带 `plugin.json`/`README.md`：CMake 构建后复制到
  `<build>/plugins/<id>/`，打包统一用 `deploy/build_plugins.sh` 收集（校验+strip），缺文档时设备端没有说明。

## 管理面后端约定（rtunnel/relay/admin/backend）

- **只依赖 `relay/relay_facade.hpp`**：`d.relay` 是 `RelayFacade*`，快照类型在
  `relay/relay_types.hpp`。管理面看不到 `RelayConn`/`RelayStream`/`hio_t`；新增设备操作要先
  加 `RelayFacade` 声明再实现，不能让 handler 直接摸数据面内部。
- **响应只用 `core/api_reply.hpp`**：`apiError/apiBad/apiNotFound/apiOk`、`apiJson`（带数据的成功
  响应）、`reqObj`、`reqBodyObj`、`reqInt/reqBool/reqStr`。禁止 `status_code = X; ctx->send("{...}")`
  手拼 JSON，也不要再写 `ctx->send(j.dump())`——成功响应只有 `apiJson` 一种写法。
- **body 一律用 `reqBodyObj`/`reqObj`，字段一律用 `reqStr/reqInt/reqBool`**：
  `json::parse(...).value("k", std::string())` 在 body 是数组或字段类型不对时抛 type_error，
  异常穿出 HTTP 回调会 `std::terminate`（一条畸形请求把整个 relay 带走）。路由层虽有兜底 500，
  但那是最后一道网，不是写法许可。
- **写接口必须写审计**：`onRoute*` 在写方法返回 2xx 后会检查本线程是否产生审计，没有就报
  `[audit] ... 没有写审计`。handler 自己 `writeAudit`/`writeAuditEx` 带上 action 与 target。
- **批量任务参数走 `core/api_input.hpp`**：`parseDevids` / `parseTimeWindow` / `parseRetries`
  + `ownsAllDevids`。设备上限、时间窗、重试次数只在这里定义，别在 handler 里再写一遍数字。

## 前端（管理台、设备本地页与 client 控制台）组件规则

管理台在 `rtunnel/relay/admin/web`（Vue 3 + Element Plus 2.x）。设备本地页与管理台共用
`src/components/DeviceView.vue`，由 `src/local` 入口构建成单文件 HTML 内置到 agent，
不再单独维护一套页面。client 本地控制台同样用 Vue 3 + Element Plus，源码在 `src/client`，
`npm run build:client` 生成单文件 `rtunnel/client/web/index.html` 内嵌进客户端二进制；
不要再写独立的原生 JS 页面。**Element 已有的能力必须直接用，禁止再实现一份**；框架不满足时，用它的扩展点（插槽、`sortable="custom"` + `@sort-change`、`el-table` 的 `#empty` 等）扩展，不要另写一套替换。

| 需求 | 必须用 | 禁止 |
|---|---|---|
| 数据表 | `el-table` / `el-table-column` | 手写 `<table>`、表头点击自排序、自绘排序箭头 |
| 服务端分页/排序 | `sortable="custom"` + `@sort-change` | 前端只排当前页、自己维护排序状态 |
| 表单校验 | `el-form` + `rules` + `validate()` | 提交前手写 `if (!x) ElMessage.warning()` |
| 输入 / 下拉 / 开关 | `el-input` / `el-select` / `el-switch` / `el-date-picker` | 原生 `<input>` / `<select>` |
| 按钮 / 选择 | `el-button` / `el-checkbox` / `el-radio-group` | 原生 `<button>`、`div role="button"`、伪 checkbox |
| 弹层 | `el-dialog` / `el-drawer` / `el-popover` / `ElMessageBox` | 手写遮罩、`position: fixed` 弹层 |
| 分页 | `el-pagination` | 自绘页码 |
| 进度 / 标签页 / 分段 | `el-progress` / `el-tabs` / `el-segmented` | 自绘进度条、tab 按钮、切换按钮组 |
| 菜单 | `el-menu` / `el-dropdown` + `el-dropdown-menu` | 手写列表菜单；光标定位的右键菜单 Element 无原生支持，自建需标注 |
| Markdown / 文档 | `components/MarkdownView.vue`（内核 `shared/markdown.js`） | 自己写 `v-html` 转义、引入第三方 markdown 库、在页面里拼文档 HTML |
| DOM | 模板 + 响应式状态 | `document.createElement` / `innerHTML` / `insertAdjacentHTML` |

- **体积不是复制实现的理由**。需要更小的部署包时发 lite 变体（`rtunnel-agent-noweb`，不含本地页），不要为体积另写一套页面、表格或组件，也不要靠构建裁剪维护第二份源码。功能差异只放在构建入口、路由和权限层。
- 改完管理台、设备页或 client 控制台必须跑 `cd rtunnel/relay/admin/web && npm run check:ui`；`npm run build`、`npm run dev`、`npm run build:local`、`npm run build:client` 已内置，违反会直接失败。
- Markdown 文档放 `rtunnel/relay/admin/web/src/docs/*.md`，用 `import doc from '@/docs/x.md?raw'` 交给 `MarkdownView`；不要写进 `.vue` 的字符串数组。文档里的站内链接写 `[权限组](#/groups)`，组件会走路由跳转。
- 改管理台/设备页/client 控制台的行为要跑 `rtunnel/tests/ui/run-ui.sh`（Playwright，直连本机 relay + agent + client）。
  新增用例放 `rtunnel/tests/ui/{admin,local}/`，用 `lib/harness.js` 的 `check()`，
  再登记到 `run-ui.sh` 的 `SUITES`；不要再把 UI 测试写到 `/tmp`。
- Element 确实没有对应能力时才允许自建，并写清原因，否则检查失败：
  `<!-- ui-allow: 原因 -->`（单行，可写在标签上一行）或 `<!-- ui-allow-begin: 原因 --> … <!-- ui-allow-end -->`（成块）；脚本区用 `// ui-allow: 原因`。
- 表格排序、表单校验、弹层、tab、分页不属于可放行范围。
- 设备本地页不要另写页面：管理台与本地页共用 `components/DeviceView.vue`，差异只通过 `mode`、API 适配（`src/local/api.js`）和资源权限处理。`npm run build:local` 生成 `rtunnel/agent/web/index.html`，这是构建产物，不要手改。
- `shared/web/*.js`（`fs-ui` / `table-ui` / `cm-editor.bundle`）只作为渲染内核（树形/大目录/右键菜单/排序/编辑器 bundle）；查看器、编辑器、图片预览、JSON 树与提示/确认弹层由 `components/FileViewer.vue`、`components/FsDialogs.vue`（`shared/fs-ui-bridge.js`）用 Element 渲染，不要再塞回 fs-ui 的 Shadow DOM 或另起独立脚本。`check-ui-rules` 已覆盖 `shared/web`，内核文件在脚本里白名单登记。服务、存储、进程等界面由插件 schema 渲染。
- AI 对话只有一份实现 `components/AiChat.vue`，**登录后的首页 `/` 是仪表盘**（`pages/overview.vue`），AI 助手在 `/assistant`（`pages/home.vue` 只包一层 `AiChat`），`/overview` 旧书签重定向到 `/`；不要再把助手塞回仪表盘。侧栏「AI 助手」是 flat 顶级项。不要另写聊天界面，对话逻辑、模型设置弹窗都留在该组件里。
- 对话消息用普通 `v-for` 追加节点、滚主区 `.page`，不要再套 `el-scrollbar` 做内部滚动；头部和输入框都随页面滚，不许 `position: sticky/fixed`。离开底部时显示右下角「回到底端」浮动按钮（`scrollBottom(true)`），不要用吸底输入框。
- AI 的平台知识写在 `rtunnel/relay/admin/backend/ai/prompt_library.md`（构建期嵌入）：**新增/修改平台能力时必须同步这份手册**，并保持 `## id | 关键词` 结构；内容指纹会自动让预热备忘失效。回答规则不要写回 `ai/ai_chat.cpp` 的大段字符串。
- 设备详情的页签、系统运维分组、外设分组在 `src/shared/device-nav.js` 里只有一份：页面渲染与命令面板（`components/CommandPalette.vue`）都读它，加页签/分组时改这一处，别再在模板里手写列表。深链约定 `?tab=sysop&cat=dev&peri=i2c`。
- 卡片内的加载/空/失败三态用 `components/AsyncState.vue`，不要各写 `el-skeleton` + `el-empty` + 灰字三套。
- 插件 schema 原语也必须用 Element Plus 现成组件，不要自绘等价控件：卡片 `el-card`、信息展示 `el-descriptions`（`kv`）、进度/占比 `el-progress`（不确定进度用 `indeterminate`，文字用 `format`/`text-inside`）、回执与提示条 `el-alert`、底部倒计时条 `el-affix + el-alert`、分组切换 `el-segmented`、工具条 `el-form inline`、详情/表单 `el-drawer + el-descriptions/el-form`、折叠动效 `el-collapse-transition`。Element 确实没有的（chart.js 曲线、等宽输出 `pre`、自定义右键菜单）才在 `PluginCards.vue` 里保留最小封装并写明原因。
- **禁止页内二次滚动**：页面/卡片的滚动容器只有 `.page`，`el-table` 不写 `max-height`，输出/日志 `pre` 不设 `max-height + overflow:auto`；表格统一用 `el-pagination` 每页 20 行（审计 50、用量 30），本地切片用 `shared/usePaged.js`，`npm run check:ui` 会拦截 `<el-table max-height>` 和有 `el-table` 却无 `el-pagination` 的列表页。
- **页面轮询不用自写定时器**：页面/客户端脚本禁止直接 `setInterval`，统一用 `shared/useVisiblePoll.js`（可见才跑、卸载停止，可 `{ autoStart: false }` 手动 `start/stop/refresh`）或 `shared/usePolling.js`；`npm run check:ui` 会拦截 `pages/` 与 `client/` 下的 `setInterval`。
- agent 的阻塞任务线程池（`agent_workers.cpp`）分三组：query×1（进程/网络快照）、plugin×4（插件/运维慢操作）、exec×1（受控命令执行）。服务动作一律 `--no-block`，enable/disable/mask 加 `--no-reload` 后后台补 daemon-reload，动作成功后就地 patch 列表缓存。
  三组池都在首次提交时按需启动，空闲超过 `kPoolIdle`（120s）自行退出并在下次提交时 join 旧线程后重建：提交必须是**先入队、再按存活计数决定拉起**，线程退出时在队列锁里 `--alive`，否则会丢唤醒（线程刚退出、任务刚入队没人处理）；不要直接检查 `thread.joinable()` 判断是否在跑。

- 设备页的页签栏与面板必须是同一套权限判断（`DeviceView` 的 `TAB_PERM` / `tabAllowed`）：
  只给面板加 `v-if` 会出现「页签在、点进去空白」，用户会当成功能缺失。深链到没权限的页签
  要落到概览并说明缺哪个资源。插件中心部署任务的成功行提供「查看界面」直达
  `?tab=plugins&plugin=<id>`。

- 设备详情的页签内容按目录拆：监控已迁到 `sysinfo-metrics` 插件（曲线/采样配置/进程指标都在插件 schema 里，`PluginCards` 的 `chart` 卡片与表格 `row_edit`），旧的 `MonitorTab` 和监控专用 REST/帧已删除；`shared/metrics.js` 只做插件调用 `series_points` 的共享点位缓存，概览的迷你曲线与最近值读同一份，不要再各拉一次。运维（服务/进程/网络/外设/监控）全部并入插件页签，由插件 schema 渲染，不再有 ProcTab/NetTab/MonitorTab/PeripheralsGroup 这类专用面板；新增页签照这个边界写，别再把逻辑塞回 `DeviceView.vue`。行操作类表格按 `table-wrap` + `tabindex=0` 的键盘约定实现（↑↓ 选行、Enter 主操作、Shift+F10 菜单）。
- 概览「需要注意」的阈值在 `src/shared/health.js`，有 `npm run check:health` 单测；改阈值要同时改用例。

- 表单里的 ✦ 只写 `form-key`：字段、提示词、示例句子都在 `ai_form_prompts`（页面 `/#/ai-forms` 可改），写回用 `shared/ai-assist.js` 的 `applyAssist`。**改提示词或加表单后跑 `npm run check:ui`（内含 check:ai-forms）**，再按 `rtunnel/tests/ai/README.md` 跑一次评测；高风险表单的值由 `backend/ai/ai_form_rules.cpp` 兜底校验，别只靠提示词。
- 助手不允许“问死”：没有查询工具也要能回答能力问题；工具轮次不是固定 4 轮（24 轮 + 180s 预算），无论怎么截断都要有收尾回答，且不能让用户自己拆问题。
- 顶部品牌区（侧栏 logo、手机页头 `brand-mini`）都要能点回首页，新增布局时别把这条去掉。
