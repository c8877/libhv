# 架构与实现

## 拓扑

```
开发者 ssh ──本地 SOCKS5/端口映射──> A ══TCP/TLS══> B ══TCP/TLS══> C ──> 127.0.0.1:22
                                    client            relay           agent
```

三段里只有 B 需要可访问地址。C 主动连 B 并注册 `devid`；A 主动连 B，用 `rtk-` 令牌
换到「能连哪些 `devid:port`」的授权；A 要连设备时向 B 发 OPEN，B 按 `c_sid` 找到 C 的
连接把帧转过去。整条链路上 B 不解析 SSH，只搬字节。

选择反向通道而不是端口映射/内网穿透的原因、被否掉的方案，见
[`design/rtunnel.md`](design/rtunnel.md)。

## 模块划分

```
rtunnel/
├── rtnp/       协议库：Frame / Decoder / Writer / Reader（纯 C++11，无依赖）
├── common/     共享组件：TunnelLink（长连接 HELLO/AUTH 状态机、心跳、退避重连）、
│               device_fp（设备指纹采集与摘要）、net_scan（子网扫描）、
│               nmap_run（nmap 参数校验与执行）、token_util（atk/dtk 生成与校验）
├── relay/      relay 主程序 + admin/（管理台：HTTP、SQLite、AI、部署）；
│               relay_acl（权限组规则求值）、relay_list（地址下发：规范化/rev/设备 ACK）、
│               relay_ota（OTA 安装跟踪：阶段/取消/掉线）各自一个单元，只处理数据不碰连接
├── agent/      agent 主程序 + web/（内嵌设备本地页，构建产物）
├── client/     client 主程序
├── shared/     两端共用的 C++ 小工具
├── deploy/     打包、发布、自举、MCP 桥、测试环境部署手册
├── tests/      e2e 脚本（Python/shell）与 tests/ui（Playwright）
└── docs/       本文档
```

约定：

- **不改 libhv**：所有能力都在 `rtunnel/` 内实现，只使用 libhv 的公开 API
  （`hloop_post_event`、`hio_get_ssl`、`hv::async` 等）。
- **对象化**：状态收进 `App`/`Server` 类成员，libhv 回调经 `hio_context` /
  `hevent_userdata` 取回对象；Buffer/Writer 等用 RAII 管理。
- **协议只有一份**：帧编解码在 `rtnp/`，任何一个端改字段都要同时改
  `tests/protocol_doc_test.py` 覆盖的协议文档。
- **libhv 已有的能力直接用**：日志（`hlog`：级别、格式、按天分文件、截断、保留天数）、
  JSON（`cpputil/json.hpp`）、base64、HTTP/WS 解析与分发、线程池与跨线程投递
  （`hv::async`、`hloop_post_event`）、字符串与时间工具（`hv::trim`/`hv::split`/
  `datetime_fmt`）。`common/logging.hpp` 只是 hlog 的适配层（级别名映射、stderr+文件双写、
  `--log-json` 外壳），不要再往里加格式化或轮转逻辑。
  只有 libhv 没有的部分才自己写：gzip（`common/gzip_util.cpp`）、url 编解码、
  设备指纹、子网扫描、RTNP 帧。

### 数据面与管理面是两块可分开的东西

- `relay/relay_server.cpp` 只做数据面：`start(RelayOptions)` 建事件循环/监听/定时器，
  `runLoop()` 阻塞跑，`releaseLoop()` 收尾。它不 include 管理面头文件，也不知道
  `--admin*` 参数。同目录按用途分文件：`relay_conn.cpp`（读循环）、`relay_frames.cpp`
  （帧分发）、`relay_auth.cpp`（AUTH）、`relay_stream_frames.cpp`（OPEN 与流帧）、
  `relay_token.cpp`（令牌/限速）、`relay_registry.cpp`（连接表与踢人）、
  `relay_file_push.cpp`（文件推送）、`relay_device_ops.cpp`（设备侧写操作）。
- 数据面里能把「状态」和「连接」分开的就分出去：`RelayList`（`relay/relay_list.*`）
  管地址列表的规范化、版本号和设备 ACK，`GroupAcl`（`relay/relay_acl.*`）管权限组规则的
  求值（设备级/能力级/租户归属），`OtaTracker`（`relay/relay_ota.*`）管安装阶段与结果，
  `RelayServer` 只管挑连接、组帧、发送。
  新增类似能力时按这个粒度拆，不要把新状态再塞回 `relay_server.cpp`。
- 命令行解析在 `relay/relay_options.cpp`（`RelayOptions` / `AdminOptions` 两份），进程组装与
  生命周期在 `relay/main.cpp`：先起数据面，再按需 `new AdminServer(&relay)`，退出时先
  `adm->stop()` 再释放事件循环（管理面的 worker 线程可能回调数据面）。
- CMake 里数据面源码是 `RTUNNEL_RELAY_SOURCES`，管理面后端是 `RTUNNEL_ADMIN_SOURCES`。
  `-DRTUNNEL_ADMIN=OFF` 构建出的 `rtunnel-relay` 只有数据面（0.7MB vs 6.1MB），
  可用于压测或不需要管理台的部署；此时带 `--admin*` 会直接报错退出。

### 管理面 ↔ 数据面的边界

- 管理台的 HTTP worker 不直接读数据面的连接表。设备状态统一走
  `deviceBriefs()` / `deviceStatesFor(devids)` / `deviceState()`：在 relay 线程内取纯数据快照，
  由 `device/agents.cpp` 的一处 `deviceStateJson()` 序列化，列表 / 详情 / AI 总览共用。
  全量遍历只取简报（`DeviceBrief`：devid/版本/地址/计数），要完整状态时按 devid 批量取——
  10 万在线时构造 10 万份 `DeviceState` 要几十毫秒，而这段时间 relay 线程不转发任何帧。
  新增设备字段只改 `DeviceState` 和这个序列化函数（`admin/devices` 有快照一致性断言）。
- 建设备流（终端、文件、服务、部署跳板）只传 `ProxyDeps{proxy_secret, shell_relay_port}`，
  `proxy_util` 因此不依赖 `AdminConfig`，也不 include 管理面头文件。
- 所有 `relay_` 状态访问必须在 `callRelay()` 的 lambda 内执行；不要在新 handler 里
  自己遍历 `relay_->conns`/`relay_->agents`（不在 relay 线程会读到正在被改的链表）。
- 数据面只暴露 4 类只读快照与一组控制方法（`kickStream`/`kickAgent`/`pushTtyCfg`/`sendSysinfoReq`…），
  管理面不再直读连接表、caps 缓存或 `hloop_t`：设备 `deviceBriefs()`/`deviceStatesFor()`、
  客户端 `clientStates()`、流 `streamStates(devid)`、汇总 `totals()`/`counters()`，
  跨线程统一 `postToLoop()`。
  这四个快照是唯一出口，新增字段只改 `relay_server.hpp` 的结构体与对应的 `snapshotX()`。
- 端点分两层：`admin_route` 是「哪个路径 + 需要什么资源」的登记，`handle*` 是「怎么处理」。
  handler 一律写成**自由函数** `void handleX(const AdminDeps& d, const HttpContextPtr&)`
  （`admin_types.hpp`），依赖只有 `AdminDeps`（cfg/db/settings/bus/relay/…）和
  `admin_deps.cpp` 里的鉴权/审计/投放辅助（`checkPerm` / `writeAudit` / `callRelayVia` /
  `myDevidsOf` / `ownsDevidIn` …）。handler 与 `registerXxxRoutes()` 同文件，声明不再进
  `admin_server.hpp`，改一个 handler 只重编它自己。
  - 已全部迁移（除 `admin_server.cpp` 自身的生命周期与 `admin_routes.cpp` 的前端/代理入口）：
    `api_certs`、`api_usage`、`api_tenant`、`api_billing`、`api_settings`、`api_upload`、
    `api_files`、`api_relay`、`api_dist`、`api_operations`、`api_permission`、`api_users`、
    `api_accounts`、`api_admin_tokens`、`api_alerts`/`alert_notifier`、`api_playbooks`、
    `api_streams`、`api_events`（SSE）、`api_ops`、`api_agents`、`api_deploy`、`api_ai`、
    `api_install`、`terminal`、`api_proxy`、
    `api_proxy_ws`、`api_fs_ws`。
  - 共享状态都抽成了对象，不再挂在 AdminServer 上（都经 `AdminDeps` 传入）：
    - `ConsoleWsRegistry`（`admin_console_ws.hpp`）：管理台 WS 会话登记。撤权后断开旧连接不必回到 AdminServer。
    - `TerminalHub`（`admin_ws.hpp`）：Web 终端/文件/端口 WS 会话表。
    - `AlertState` / `PlaybookState`（`admin_alerts.hpp`）：告警队列、发送统计、设备在线表、
      证书去重与自愈剧本队列。
    - `RequestStats`（`admin_metrics.hpp`）：请求数/耗时/状态码分桶，pre/postprocessor 只写它。
    - `StopFlag`（`admin_runtime.hpp`）：后台线程的停止信号，线程体只问「要停了吗」。
    - `AdminSettings`（`admin_settings.cpp`）：系统配置的进程内缓存。
    - `admin_authz.cpp`：授权边界与撤权联动（`grantDeniedIn` / `kickClientsIn` …）。
  - 路由登记只有一套写法，按「要不要角色 / 要不要操作者 / 要不要额外参数」分：
    `onRoute` / `onRoleRoute` / `onActorRoute`（分发这类要记 actor）/ `onActionRoute`
    （pause/resume 共用一个 handler），异步回包的用 `onRouteAsync` / `onRoleRouteAsync`，
    免鉴权的（login/setup/安装脚本）用 `onPublicRoute`——它在路由表里一眼可见「这里不校验」。
    只有 10 个端点保留手写 `service->Handle`：api_files 的 action 分支、api_permission 的
    字典批量操作（handler 需要额外字面量参数，闭包表达不了）、openapi.json 静态文件。
    这三条约定由 `npm run check:docs`（`scripts/check-api-docs.mjs`）强制：/api 路由必须经
    装饰器且资源键非空（只要求登录写 `auth`）、裸 `Handle` 只认白名单、`onPublicRoute`
    只认登录/初始化/安装脚本。装饰器之间的选择是编译期检查的——handler 签名不匹配就编不过，
    不存在「注册错变体悄悄丢 role」。
  - WebSocket 没有 `HttpContext`：`adminWsOpen/adminWsMessage/adminWsClose`（terminal.cpp）
    按路径分发到 `handleFsWsOpenIn` / `handlePluginWsOpenIn` / `handleDeviceWsOpenIn` 等，
    身份在 open 时用 `wsAuthorizeIn` 解析一次并存进会话。
  - 一次性后台作业（等设备回帧、等模型回包、推包、部署）统一用 `AdminDeps::spawn`
    提交到 `TaskGroup`：停机后提交被拒，`stop()` 里 join（上限 5s），超时的转 detach。
    作业回写响应走 `sendIfRunning()`，停机后不再写已关闭的连接。
    仍然 detach 的只剩「会话自有线程」：Web 终端/串口号、`/device` 代理（由
    `adminProxyShutdown()` 等）、`proxy_util` 的双向泵（随连接关闭退出）。
  - 共享状态的持有者是 `AdminCore`（`admin_types.hpp`），`AdminDeps` 里带一份
    `shared_ptr<AdminCore>` 做保活：作业/会话把 `AdminDeps` 拷贝出去跑过停机点也不会
    悬垂。`AdminDeps` 只有一个构造入口，指针全部从 core 派生，不存在「全 nullptr」的句柄。
  - `admin_server.hpp` 只剩生命周期：`start/stop`、worker 容器、`registerXxxRoutes()` 声明、
    设置缓存与 relay 线程投递（`callRelay`）。新增端点不需要改它。
- 管理台的端点按模块注册：`admin_routes.cpp` 只做请求计数、登录/首页/静态资源与设备代理，
  其余每个 `api_*.cpp` 在文件末尾实现自己的 `registerXxxRoutes()`，`onRoute(need, method, path, handler)`
  负责权限校验。新增端点写在对应模块里，不再往单个 900 行的路由表里塞。

## 协议要点

| 项 | 值 |
|---|---|
| 帧头 | 长度 + 类型 + sid + flags，帧类型见设计文档 §协议 |
| 握手 | `HELLO`（5s 超时）→ `AUTH`（10s）→ `AUTH_OK`；未认证连接 10s 断开 |
| 心跳 | 两端 15s 一次 `PING`，连续 3 个没有 `PONG` 判死重连 |
| 打洞 | `OPEN`（15s 超时）→ `OPEN_OK` / `OPEN_FAIL`（带原因码） |
| 关闭 | 半关闭后 60s 未对关发 `RESET(CLOSE_TIMEOUT)` |
| 空闲 | relay 每 5s 扫描，`--stream-idle` 秒内无帧则 `RESET(stream idle timeout)` |
| 局域网 | 不再有独立帧：扫描与 nmap 是 `lan-scan` / `lan-nmap` 两个插件，走 `SYSOP_REQ` 的 `plugin_call` |
| 子网跳板 | `OPEN_LAN(0x0080)`：B→C payload 为 `str host + u16 port`，只连私有 IPv4、端口限 22 或 `--allow` |
| 版本 | `HELLO` 带版本区间；低版本拒绝，高版本向前兼容（`compat_e2e.py`） |

流控：发送方受 credit 限制；接收方在本地写队列降到 `RTNP_LOW_WATER` 后才回 `WINDOW`，
避免慢端把快端的内存吃满。

设备局域网是数据面之上的管理能力，拆成两个插件：`lan-scan`（内置 TCP 快扫，零依赖）与
`lan-nmap`（场景化 nmap）。两者都在 agent 的插件线程里执行，nmap 用插件自己的作业线程
（`start` 返回作业号，`poll` 取结果，`cancel` 杀进程组），不占进程/网络/存储查询线程。
跳板连接由 relay 用 `socketpair` + 收发线程把 `OPEN_LAN` 的 DATA 流伪装成普通 fd 交给
libssh2，接收方向写完本地才回 `WINDOW`，形成端到端背压。relay 只转发字节，不解析子网流量。

## 认证与授权

- 数据面只认 `rtk-` 令牌，身份由令牌决定（`--user` 已移除）。`atk-` 是管理台 API Token，
  不能用于数据面。
- agent 准入分 0–3 四级（`security.profile`，管理台可改）：0 不认证直连、1 dtk + 指纹、
  2 再加数据面 TLS、3 再加 mTLS 证书身份。等级 2/3 要求 relay 启动时已配好
  `--tls-cert/--tls-key`（3 还要 `--tls-ca`），设置页保存前会校验，不满足直接拒绝。
- 令牌停用/过期/归属账号停用都会在下次认证时拒绝上线。
- 授权一律按权限组：资源键 + 设备范围 + 端口范围。`--allow-all` 只用于本地测试。
- mTLS 打开后身份以证书为准：C 侧校验证书 SAN 与 `AUTH.devid` 一致，A 侧校验 SAN 与
  `AUTH.user` 一致，不接受自报。

## 多 relay 的边界

A/C 支持最多 8 个 relay 地址，顺序即优先级，按序尝试并保持 sticky（不自动切回）。
连不上/握手超时的地址进 30s 冷却，退避 1s→30s 带 ±20% 抖动。

但**每个 relay 是独立管理域**：`--admin-db` 指向本机 SQLite，账号、权限组、Token、
审计、证书台账、文件仓库、分发/OTA 任务各存一份，互不同步。

| 数据 | 多 relay 之间 |
|---|---|
| 设备在线状态 / 隧道 | 不共享；设备同一时刻只连一个 relay |
| 管理台账号、会话、权限组 | 不共享；换 relay 要重新登录，账号可能不存在 |
| API Token、接入令牌 | 不共享；r1 签发的 token 在 r2 无效 |
| 审计、证书台账、分发/OTA 任务 | 不共享 |
| 设备监控采样配置（sysinfo-metrics 插件） | 跟设备走；relay 不再保存同步表与任务/权限记录 |

因此：设备切到 r2 后 r1 看不到它是预期行为；不要把两个 relay 指向同一个 SQLite 文件
（锁不跨主机，会损坏库）；负载均衡不要把管理请求轮询到多个 relay。需要单一入口时，
只让一个 relay 承担管理，其余做纯链路备份。

## 目录与部署形态

安装前缀、配置路径、数据与文件仓库位置只在 [`README.md`](README.md#默认端口与文件位置) 的
「默认端口与文件位置」维护；包内布局与 `install.sh` 契约见
[`design/deploy-packages.md`](design/deploy-packages.md) §1、§4、§5。

三个组件都是「实体二进制 + 当前软链」的布局（relay 与 agent 为 a/b 双槽互切，client 为版本化命名），只有 relay 主动监听；自举只需要
`rtunnel-client`：`rt-bootstrap.sh` 取 `packages/<组件>/latest/<arch>.json` → 下载 →
校验 sha256 → 解包 → `install.sh`。命令见 [`dev.md`](dev.md)。

## 已知限制

- libhv 在本地 socket 读到 EOF 时关闭 io，因此「SOCKS 客户端先 FIN、A 再回写剩余数据」
  不支持；SSH 正常关闭（设备端先关）不受影响。
- 设备 Web 代理不支持设备侧 HTTPS；路径式改写对部分 SPA 仍可能缺资源。
- 局域网能力只做「经设备跳到子网主机的 22 端口」：不转发子网流量，目标机装完 agent 后仍需
  能直连主 relay 数据面。扫描/跳板只接受私有 IPv4，单次≤1024 个地址。
- `lan-nmap` 依赖设备上装有 nmap；没有时只能用 `lan-scan` 的内置 TCP 扫描。同一设备同时只跑
  一个 nmap；结果走 `plugin_call`，单次 ≤30KB，插件会先裁剪文本与主机数。
- SQLite 单机，不支持共享库/主从；多 relay 不做管理高可用。
- 一个设备同一时刻只连一个 relay，切换期间会话会断。

## 容量基线、资源上限与压测

- **数据面模型**：单 relay 的数据面跑在单个 `hloop` 事件循环里，管理面跨线程访问数据面统一走
  `callRelayVia()`（最多等 5 秒）。因此单 relay 适合中等规模在线；更大规模应按地域/业务拆 relay。
- **流上限**：数据面强制全局活跃流上限 `8192`、单客户端连接上限 `128`（`relay_server.hpp` 的
  `kMaxActiveStreams` / `kMaxStreamsPerConn`）；令牌/租户的 `max_sessions` 仍可单独收窄。
  超限时 `OPEN` 返回 `SESSION_LIMIT`。
- **管理后台作业**：`TaskGroup` 固定 4 条 worker、最多 64 个排队任务，超限返回 503；AI 对话、
  部署、设备查询等不会再随请求数无限创建线程。
- **容量压测**：用 `tests/load_agent.py` 起假 agent 压建连/重连与认证（`RTUNNEL_BIN` 指到
  `rtunnel-agent` 可执行文件本体）。数据面不因 `SYN` 风暴做特殊处理，超出 `ulimit -n` 后
  新连接会被拒并记日志。2026-12-20 本机（x86_64 单 relay，空库，回环网卡，hold=0 连上即断）
  实测基线：2000 台 1.01s（1971 连接/s，中位 247ms，p95 291ms），5000 台 2.03s
  （2462 连接/s，中位 620ms，p95 1153ms，最慢 1168ms），relay RSS 12.6MB → 25.8MB、
  CPU 0.4s。以上是“建连/AUTH 路径”的吞吐，不代表长期在线时每条隧道转发流量的开销；
  生产单机推荐上限仍按目标硬件和实际流量压测后确定，规模化部署按地域/业务拆 relay。
