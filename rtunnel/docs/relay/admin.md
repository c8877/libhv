# 管理台

relay 加 `--admin 127.0.0.1:9443` 后由 libhv HttpService 提供（独立 worker 线程）。
页面在 `relay/admin/web`（Vue 3 + Element Plus），接口在 `relay/admin/backend`。
页面设计规范见 [`../uiue.md`](../uiue.md)。

## 后端目录

按功能域分目录，一个模块的 handler、DB 访问、后台任务放在同一目录；新增文件按域放，
不要再堆到 `backend/` 根下。

| 目录 | 放什么 |
|---|---|
| `core/` | 服务生命周期（`admin_server`）、路由装饰器（`admin_routes`/`admin_deps`）、事件总线、设置、DB 连接与迁移、通用工具 |
| `web/` | TLS、内嵌前端资源、WS 基础设施与连接登记（`admin_console_ws`） |
| `auth/` | 账号、权限组与权限求值、API 令牌、租户、设备证书 |
| `device/` | 设备列表/详情/能力、设备 Web 代理、Web 终端、TTY 别名 |
| `deploy/` | 部署主机与作业、一键安装、分发包与调度 |
| `files/` | 文件仓库（上传/下载/列表） |
| `ops/` | 会话、审计、作业与巡检、指标序列 |
| `relay/` | 中继地址列表与同步任务 |
| `ai/` | AI 助手（配置、工具、会话）与 `prompt_library.md` |
| `billing/` | 计费与用量 |
| `alerts/` | 告警规则与通知 |

`admin_routes.cpp` 只做 pre/postprocessor 和 20 个 `registerXxxRoutes()` 调用，各域的
`register` 与 handler 同文件；`check:docs` 递归扫描 `backend/**/*.cpp`。

## 三条硬约定

**1. 管理面只依赖 `relay/relay_facade.hpp`，看不到数据面内部。**
`d.relay` 是 `RelayFacade*`，接口在 `relay/relay_facade.hpp`，只读快照类型在
`relay/relay_types.hpp`。`RelayConn`/`RelayStream`/`hio_t` 这些数据面类型不在管理面的
include 闭包里——写 `d.relay->` 能调的方法就是那 87 个，越界是编译错误。
要新增一个设备操作：先加 `RelayFacade` 声明 + `RelayServer` 实现，再在 handler 里用。
写单测时实现一个假 `RelayFacade` 即可，不用造真的 relay。

**2. 错误与成功响应只有一套写法。**
`core/api_reply.hpp`：`apiError(ctx, status, msg)`（响应体统一 `{"error":...}`，字段由
JSON 序列化转义）、`apiBad` / `apiNotFound` / `apiOk`；body 用 `reqObj(ctx, req)`，
字段用 `reqInt/reqBool/reqStr(req, "key", 默认值)`。
不要写 `ctx->response->status_code = X; ctx->send("{...}")`——手拼字符串在消息里带引号时
会产生非法 JSON。

分发的行级判定（离线跳过、OTA 的「同版本 / 已升级过 / 另一个 OTA 在跑」、
`force`、设备侧落盘路径）在 `deploy/dist_plan.{hpp,cpp}` 的 `distplan::plan()`：输入是
一台设备的事实，输出这一行插不插、什么状态、要不要带备注。handler 只负责查事实和落库，
所以这些规则有单测（`tests/dist_plan_test.cpp`）而不是只能起进程验证。

批量任务的参数用 `core/api_input.hpp`：`parseDevids`（去重保序、1..200 上限）、
`parseTimeWindow`（start 收敛到 now、deadline 跨度 ≤30 天、可选最小窗口）、
`parseRetries`（0..10），设备范围用 `ownsAllDevids`。这几个数字以前在分发和中继下发
各写一份，改一处漏一处；现在单测在 `tests/api_input_test.cpp`。

**3. body 与字段都用助手取，异常不许穿出 handler。**
`reqBodyObj(ctx)`（坏 JSON / 数组 / 字符串 / null 都当空对象）、`reqObj(ctx, j)`（要 400 就用它）；
字段用 `reqStr/reqInt/reqBool`。`json::parse(...).value("k", std::string())` 在 body 是数组、
或字段类型不对时会抛 `type_error`，异常从 libhv 的 HTTP 回调里逃出去就是 `std::terminate`——
`POST /api/v1/login` 带 `[]` 曾把整个 relay 打崩（所有隧道一起断）。
路由层 `guardHandler` 会兜住 500 并记日志，但那是最后一道网。

**4. 写接口必须写审计，路由层会兜底检查。**
`onRoute`/`onRoleRoute`/`onActorRoute`/`onActionRoute`（含 `*Async`）在写方法
（POST/PUT/DELETE/PATCH）返回 2xx 后检查本线程是否产生过审计条目；没有就按路由打一条
`[audit] ... 返回成功但没有写审计` 的 ERROR（同一路由每进程只报一次）。这只是兜底，
正确的做法是 handler 自己 `writeAudit` / `writeAuditEx` 带上具体 action 与 target。

## 页面清单

| 组 | 页面 | 做什么 |
|---|---|---|
| 工作台 | AI 助手（`/`） | 自然语言问平台、设备、告警；可提议作业与自愈规则 |
| 工作台 | 概览 | 待处理磁贴（告警/待审批/失败任务/证书到期）、KPI、事件流、AI 诊断 |
| 设备与链路 | 设备 | 在线设备列表、详情（概览/文件/能力/插件；监控在插件→监控，串口在插件→外设） |
| 设备与链路 | 客户端 | `a:<user>` 列表，Shell 按钮按需拉起 agent |
| 设备与链路 | 会话 | 实时会话、流量、踢会话 |
| 设备与链路 | 中继列表 | 地址字典 + 下发列表 + 同步任务（见 [`README.md`](README.md)） |
| 文件与升级 | 文件仓库 | 仓库文件管理、部署到设备、分发入口 |
| 文件与升级 | 分发 | 选文件 → 选设备/时间窗/重试 → 每设备一条任务 |
| 文件与升级 | 任务 | 分发与 OTA 任务列表（按 `kind` 过滤） |
| 文件与升级 | Agent 升级 | OTA 包选择、按架构过滤设备、灰度/重试 |
| 文件与升级 | 插件中心 | Agent / Relay / Client 插件的仓库、版本、部署与本机安装 |
| 接入与自动化 | 部署 | SSH 到内网主机装组件、扫网段、一键安装（见 [`deploy.md`](deploy.md)） |
| 接入与自动化 | 作业 | plan→apply→verify，待审批作业的批准/拒绝/执行 |
| 接入与自动化 | 自愈 | 告警→命令规则、触发流水、立即执行 |
| 组织与权限 | 租户 / 账号 / 接入账号 / 权限组 / 授权对象 / 字典库 | 见下节 |
| 用量与费用 | 用量 / 费用 | 日聚合用量、价目、结算单 |
| 开放接口 | API Token / 接口文档 / 使用指南 | atk 管理（含临时安装令牌）、按角色列接口、操作手册 |
| 系统 | 告警 / 安全 / 证书 / 审计 / 设置 | 告警确认、管理台 TLS 与插件签名公钥、CA 签发与吊销、审计检索、全局配置 |

菜单显示名只由 `router.js` 的 `meta.title` 决定；`shared/nav.js` 只管结构、图标、权限键。

## 账号与权限

管理台账号存 SQLite（`--admin-db`），需要 OpenSSL 构建（PBKDF2 口令哈希）。

- 口令策略：默认最短 8 位，连续 5 次失败锁定 5 分钟（可在设置调整）；改密/禁用会吊销全部会话。
- 会话：HttpOnly Cookie，默认 12h。
- 接口：`GET/POST /api/v1/users`、`PUT /api/v1/users/{id}/password|status`、
  `DELETE /api/v1/users/{id}`、`POST /api/v1/login|logout`、`GET /api/v1/me`。

### 权限只来自权限组

每个动作对应一个资源键（`perm_resources`）。权限按资源、设备、端口三元求值：

- 功能资源：`perm_resources`（代码登记）+ `perm_group_resources`（组勾选）。
- 设备资源：`res_devices`（agent 上线自动登记）+ `perm_group_devices`（组授权）。
- 权限组另有 `all_devices`（含以后新增）、`global_scope`（全局权限）、`ports`（组级端口范围）。
- 组成员 `subject_type` 四种：`user`（管理台账号）、`atk`（管理台 Token）、
  `client`（接入账号）、`rtk`（接入 Token）。
- 账号/接入账号的有效权限 = 所属组的资源并集、设备并集。
- **令牌只能收窄**：atk/rtk 有效权限 = 归属主体 ∩ 令牌所属组；没有组时完全继承归属，
  永远不能超过归属主体。
- **`users.role` 不直接授权**：它只是内置组的别名。新建账号自动加入同名内置组，
  组成员变化时把 `role` 同步成最高的内置组（没有内置组归 viewer）。移出全部组就是零权限，
  不存在“按角色回落”。
- 设备不能直接绑到账号：只能通过权限组的设备授权获得范围。
- 超级权限来自「超级管理员」组（`super=1`），没有 `role=admin` 的硬编码；超级组至少保留
  一个账号成员，内置角色组不能删除。
- 预置 4 组：超级管理员、管理员、操作员、观察者；首次启动写入一次，之后不被重启覆盖。

| 角色 | 初始内置组 | 预置资源 |
|---|---|---|
| admin | 超级管理员（super） | 全部资源 + 全部设备 |
| manager | 管理员 | 除系统设置写、关机、证书写、删账号、计费写外的全部资源（全局权限默认开） |
| operator | 操作员 | 设备查看/终端/端口转发/服务/串口读写/进程查看与信号/插件查看/远程执行/改名、文件读写、分发读、仓库读写、字典读、账号读、设置读、用量读、告警读 |
| viewer | 观察者 | 设备查看、串口读、进程查看、设置读、告警读 |

资源分「设备级」与「全局」两类：仓库 `repo.*`、中继 `relay.*`、字典/权限组/账号/令牌/
证书/审计/设置/告警属于全局资源，需要组开启「全局权限」（勾「全部设备」或 `super` 自动视为开启）。
这样受限设备的委派管理员也能管用户和仓库，但借全局键影响不到范围外的设备。

接口：

```
GET /api/v1/permission/resources            PUT /api/v1/permission/resources/{key}
GET /api/v1/permission/groups               GET /api/v1/permission/groups/{id}
POST /api/v1/permission/groups              PUT /api/v1/permission/groups/{id}
GET/PUT /api/v1/permission/groups/{id}/members
GET /api/v1/permission/subjects             GET/PUT /api/v1/permission/subjects/{type}/{id}/groups
GET /api/v1/permission/dicts?kind=resources|devices|ports|ttys
PUT /api/v1/permission/devices/{devid}      # 改名 / 临时停用
```

页面：「权限组」用成员/功能资源/设备资源三个 tab，成员与设备用穿梭框；「授权对象」按
账号/atk/接入账号/rtk 查看并分配组；「字典库」管四类字典。菜单与按钮按 `/api/v1/me`
返回的 `perms`/`super` 显示，**服务端始终二次校验**。

### atk 与 rtk

| | atk（管理台 API Token） | rtk（接入 Token） |
|---|---|---|
| 归属 | `users` 管理台账号 | `client_accounts` 接入账号 |
| 用途 | 管理台 HTTP `Authorization: Bearer atk-…` | relay 客户端；也可调管理台 HTTP |
| 权限公式 | 归属账号 ∩ 令牌组 | 接入账号 ∩ 令牌组 |
| 数据面 | 不参与 | 账号级规则 + 令牌级规则（配了组就只认令牌规则，空组 = 拒绝） |
| 管理入口 | 「API Token」页 | 「接入账号」详情页 |

一句话：**atk 是账号的管理台钥匙，rtk 是接入账号的设备钥匙**。

atk 细节：

- 格式 `atk-<64 位十六进制>`；库存 SHA-256 与前缀，明文只在创建/轮换时返回一次。
- 不加入任何组时完全继承归属账号；加入组后只能收窄。
- manager 只能管自己的 Token，admin 可管全部；只有 admin 能改分组绑定。
- Token 不能管理 Token（防凭据自我复制）；停用 Token/账号或到期后立即失效。
- `purpose=install` 的**临时安装令牌**只能取 `/install/:token`（脚本）与 `/install/:token/pkg`
  （安装包），不能调任何管理 API，到期自动失效；令牌页标「临时安装 / 仅安装包」，可照常停用、
  删除。签发入口在「部署 → 一键安装」。
- 接口：`GET/POST /api/v1/admin-tokens`、`PUT /api/v1/admin-tokens/{id}`、
  `POST /api/v1/admin-tokens/{id}/rotate`、`DELETE /api/v1/admin-tokens/{id}`。

```bash
TOKEN=atk-...
curl -H "Authorization: Bearer $TOKEN" https://relay:9443/api/v1/agents

# 直接上传到文件仓库（operator 及以上）
curl -H "Authorization: Bearer $TOKEN" --data-binary @app.tar.gz \
     "https://relay:9443/api/v1/files/app.tar.gz"
```

### 接入安全等级

agent 连 relay 的门槛在「设置 → 接入安全」配置，0–3 四级，保存后 0.5 秒内推给数据面，不用重启：

| 等级 | 要求 | 适用 |
|---|---|---|
| 0 | 不认证，devid 直接连 | 完全可信的内网/实验环境 |
| 1 | dtk 设备令牌 + 指纹（默认） | 常规部署 |
| 2 | TLS 连接 + dtk | 跨公网、链路可能被嗅探 |
| 3 | 双向证书（mTLS）+ dtk | 高安全场景，证书身份必须与 devid 一致 |

- 等级 2/3 依赖 relay 启动时就配好的数据面证书：2 需要 `--tls-cert/--tls-key`，3 还需要
  `--tls-ca`（校验客户端证书）。不满足时设置页直接拒绝保存，不会出现“设置成功、设备全被拒”。
- 数据面的 TLS 能力是启动参数，不能热改：配了 `--tls-ca` 后握手始终要求客户端证书，
  把等级降回 1 也不会取消这项要求；要回到纯 dtk 得去掉 `--tls-ca` 重启 relay。
- 停用设备在所有等级都会被拒（等级 0 只跳过令牌与指纹，不跳过停用检查）。
- 降低等级不会断开已在线设备；新连接按新等级校验。按需 agent（`a:<user>`）始终复用客户端证书。
- agent 侧等级 2/3 仍需自己带 `--tls-ca`（以及 3 的 `--tls-cert/--tls-key`）；一键安装目前只签发
  dtk，证书参数需要手工加到 `/opt/data/etc/rtunnel-agent.args`。

## 设备列表

列固定为「选择 / 命名 / 设备 ID / agent 版本 / IP / 资源 / 在线状态 / 操作」，其余信息进详情页：

- **设备 ID** 就是设备 MAC（新装设备由一键安装或部署作业自动取第一块有 MAC 的网卡，去掉冒号）；
  历史设备的 ID 可能是 `<arch><mac>` 或手工值，原样展示，不会因为改版而变化。
- **命名** 是显示名，留空时展示 MAC（`aa:bb:cc:dd:ee:ff`），点名称即可改；`device.rename`
  控制，命名只写 `res_devices.name`，不影响 `devid` 与授权，最多 64 字符、不能带控制字符。
- **agent 版本** 取设备 HELLO 上报的版本；离线设备显示最后一次上报的值。
- **IP** 是 relay 看到的对端地址（去掉端口）；离线设备为空。
- **资源** 显示在线设备的 CPU 使用率与内存已用/总量（来自最近一次 SYSINFO 的
  `cpu_usage` / `mem_total_kb` / `mem_available_kb`，已用 = 总量 - 可用）。列表只给当前页的
  在线设备发增量 `SYSINFO_REQ`，超过 4s 的采样会刷新，等回帧最多 800ms 且不阻塞 HTTP 线程；
  离线设备、老版本或尚未采到的显示「—」。
- **在线状态** 由 relay 的当前连接决定；曾经上线、现在掉线的设备仍会列出来（来自
  `res_devices`），标「离线」并保留最后活跃时间，便于直接点进去看历史。`enabled=0` 的设备
  额外标「已停用」：停用会立刻断开在线连接，之后的连接在 AUTH 阶段被拒（`device disabled`），
  列表里仍然保留，方便重新启用；重新启用后设备按最长 30 秒退避自动回来。
- 详情页「概览 → 系统信息」分「硬件」与「接入与身份」两组：指纹显示前 20 位（悬停看完整值，
  右上「复制」可把整卡信息连同完整指纹一次拷走）、绑定时间与签到令牌状态；mTLS 开启时附证书
  状态与颁发对象。闪存寿命任意一块 ≥75% 标黄、≥90% 标红，多块 eMMC/SD 取最差值并标出数量。
  指纹失配会在页头给出红色提示并累计次数。离线设备显示最后一次缓存快照，签到状态退回 agent
  自报值，不会把「查不到」显示成「未启用」。
- 一键安装生成的 dtk 在「API Token」里显示为「设备令牌 / 设备签到」。停用、删除或轮换它
  会立刻把绑定的设备踢下线，之后的重连也会被拒（设备需重新跑安装命令/部署作业）。
- 离线设备的详情页仍然能打开：头部标「离线」并按 `res_devices` 展示最后一次上报的版本与
  最近活跃时间，正文给一条「设备当前离线」的提示；已采集的曲线仍可查，实时 tab 等设备回来再看。
- 表头有「全部 / 在线 / 离线」筛选（带计数，默认全部）。离线设备的「离线」标签悬停显示最后
  活跃时间；从未上线过的（例如权限页手工登记）显示「从未上线」。
- 排序在整份列表上做（不是只排当前页）：默认在线优先、其次按命名；列头可切升降序。
  搜索同时匹配命名、设备 ID、MAC 与 IP。
- 页码、页大小（20/50/100）、搜索词、状态筛选、排序都同步到 URL query，刷新或把链接发给
  同事能回到同一屏。
- 勾选行后表格底部出现批量条：导出 CSV、分发、升级（跳转时带 `devids`，目标页自动预选）、
  下线（`POST /api/v1/agents/batch-kick`，逐台返回结果，离线或越权的设备单独标错）。
  跨页选择用 `row-key` + `reserve-selection` 保留；改筛选或排序会清空选择，避免操作到
  当前看不见的行。

## 设备详情页

- 单层 tab：概览 / 文件 / 能力 / 插件。监控（曲线与采样配置）在 `sysinfo-metrics` 插件，串口配置与控制台、网络连接与网卡都在插件里
  （`sysinfo-net` 连接表、`sysop-net` 网卡表），旧的「网络」页签已删除。
  非活动 tab 不挂载、不请求，首次进入才加载，之后保留状态；设备运维全部在「插件」里。
- 一级 tab 同步到 URL 的 `?tab=`，刷新后保持，前进/后退可切。
- 摘要条（设备名、agent 版本、连接信息、流量、采集时间）与 tab 一起吸顶。
- 概览：CPU/内存/负载/网络四个 KPI、CPU/内存趋势、存储用量、网卡、会话、系统信息与
  mTLS 证书状态。仓库里有匹配设备架构/变体的新 agent 包时，概览显示可更新提示条与
  「升级」入口（确认框列出当前→目标版本与影响，创建普通 OTA 任务，需要 `dist.write`）；
  能力页可开关「自动更新」（`device.ota.write`，agent 上报 `caps.auto_update` 后上线/定时
  发送 OTA_CHECK 自行请求升级）。接口：`GET /api/v1/agents/:devid/upgrade`（`device.view`）。
- 表格默认 10 行/页，可选 5/10/20/50；进程、服务、网络、分发/OTA 任务在服务端排序后分页，
  只回当前页；网卡/文件列表在浏览器端排序。数值列默认降序、文本列默认升序。
- 设备运维在「插件」页签，按任务分成 `sysop-host`（系统与时钟/资源限制/core/RTC）、
  `sysop-proc`（诊断命令与 strace）、`sysop-svc`（服务）、`sysop-sec`（防火墙与账号）、
  `sysop-net`（地址/路由/连通性/配置回滚）、`sysop-dev`（串口/GPIO/USB/4G/Wi-Fi/蓝牙/I2C/SPI），
  另有 `sysinfo-proc` / `sysinfo-net` / `sysinfo-storage` 提供只读快照，`sysinfo-metrics` 负责采样曲线与配置。分组、卡片与文案以
  `design/plugin-ia.md` 为准，页面只按 schema 渲染，不再有手写面板。
- 主机名、时间与时钟走 `sysop-host` 的 `host_set`/`time_set`/`rtc_sync`；服务、网络、账号、
  外设的写操作全部经 `plugin_call_write`，relay 校验 `device.plugin.write` 并写审计。
  控制项只在 `info.root` 为真（或 `info.priv=helper`）时可用，helper 不可用时直接给出原因。
- 诊断是 `sysop-proc` 的一个 `diag` op，`cmd` 只接受固定白名单：系统类 `uname/uptime/timedate/
  units_failed/units_running/modules/cmdline/kernel_taint`；日志 `dmesg/journal/interrupts/
  softirqs/thermal/sensors`；进程 `ps/top/vmstat`；存储 `df/df_inode/lsblk/mounts/iostat`；
  网络 `sockets/dns/traceroute/ethtool/iw`；硬件 `lspci/lsusb/cpuinfo/meminfo`；`sysinfo` 返回
  结构化概览。argv 由 agent 拼装，用户只给目标/接口/行数/关键字，输出按 14KB 截断。
- 网络写操作：`net_static` / `net_dhcp` 只持久化 systemd-networkd 与 NetworkManager，其它栈
  （netplan / ifupdown / ConnMan）明确提示不代写；**每次应用默认带 120 秒回滚窗口**，
  窗口内没点「保留此配置」就恢复原文件，防止把管理通道切断后回不去。地址只接受 CIDR，
  `lo` 不能停用、改名或删地址。`route_add/route_del` 是运行时配置，重启失效。
- 外设按 `sysop-dev` 的分组切换（串口/GPIO/USB/4G/Wi-Fi/蓝牙/I2C/SPI）；串口配置存设备插件目录、
  控制台支持读写/只读监听/强制接管；4G/Wi-Fi/蓝牙没接硬件时
  对应的表为空、配置表单仍在。GPIO 只对空闲引脚显示电平动作，被占用的引脚显示消费者名。
- 账号、防火墙、资源限制、core 配置的规则与旧面板一致：锁定只对已知状态账号显示，防火墙只
  结构化增删 nftables/iptables（ufw/firewalld 只读），rlimit 走 `prlimit64`，core_pattern 支持
  本地文件、/var/crash 与 systemd-coredump 三种模板。
- 插件条目的名称/备注（网口、GPIO、USB、账号等）存 relay 的 `plugin_meta` 表，不写设备；
  接口是 `GET/PUT /api/v1/agents/:devid/plugin-meta`，读需要 `device.plugin.read`，
  写需要 `device.plugin.write`。设备本地页没有元数据库，只显示原始标识。
- 「能力」tab 展示运行时能力（端口/Shell/SYSINFO/mTLS/OTA/自动更新/重启关机/文件/服务/串口白名单），
  `device.caps.write` 可在线编辑并落盘（OTA 与自动更新开关需要 `device.ota.write`）；设备本地页只读。
- 监控在插件「监控」内：「采样曲线」分组按单位分图，指标下拉多选只控制显示（按设备记在浏览器本地）；
  「采样配置」分组行内启停/删除、编辑采样间隔与保留点数；可添加指标/进程候选表默认折叠，展开后可搜索进程并加入 CPU/内存。
  采集与配置都保存在设备插件 `sysinfo-metrics`，写操作需要 `device.metrics.write`。
- 存储 tab：分区可折叠，展开只取一级子项，点目录按路径请求；右键「全展开」才拉整棵子树。
  目录按缩进 + 条形画成瀑布（条长按分区容量归一），<64KB 的文件按目录聚合成「小文件 N 项」。
  父项是 `du` 的整目录块数，会比子项之和多出各级目录自身占的块，这是块口径的结果，不做对齐。
  眼睛按钮切换隐藏项；节点缓存 5 分钟。
- 每个目录只渲染「一屏能放下的行数」（视口高度减 180px 再按 30px/行，6–50 行），其余折成
  「还有 N 项」；点它翻到下一页，上一页同时折成「前面 N 项（已折叠）」，再点回退。
  DOM 行数始终只有一屏，`/usr/bin` 这种 3000+ 条目的大目录也不会一次铺满页面。
- 统计口径是 **agent 运行用户能读到的占用**：无权限目录由 `du` 跳过，页面会在树上方列出
  「这些目录没有读取权限，未计入：…」。要覆盖它们只能给 agent 配 sudo 白名单，属于权限设计决定。
- 局域网拆成两个插件：`lan-scan`（发现）与 `lan-nmap`（单页作业台内切换七个 nmap 场景）。扫描由设备执行，
  结果按主机展开端口/服务/版本；22 端口开放的主机可以直接「接入」，凭据只提交给 relay，
  经该设备跳板安装。未装 nmap 时 `lan-nmap` 会说明原因，`lan-scan` 的内置 TCP 扫描不受影响。
  细节见 [`deploy.md`](deploy.md#设备局域网经-agent-扫描与接入)。
- 页面实现是 `components/DeviceView.vue`，与设备本地页共用；数据来源不同（relay 代理 vs
  agent 直连），渲染与交互只有一份。

设备侧采集能力、接口参数、线程模型见 [`../agent/README.md`](../agent/README.md)。

## 文件仓库与分发

「文件仓库」是 relay 本机的 `--admin-file-dir`；设备文件在设备详情的「文件」tab。
两处挂**同一个** `rtunnel/shared/web/fs-ui.js`：设备侧走 WebSocket，仓库侧传一个 HTTP 后端
（`shared/repo-backend.js`）；仓库是扁平目录，所以隐藏路径栏与新建/重命名/移动。编辑器、图片预览、
JSON 树和 HEX/文本/尾部查看器是 Vue + Element 弹层（`FsDialogs.vue` / `FileViewer.vue`），
fs-ui 只做树形/大目录表格与右键菜单渲染。

- 表格与设备管理器一致：勾选列、名称/大小/修改时间（可排序）、搜索、底部汇总与批量操作。
- 左键只导航：树形点目录名展开/收起，列表点目录名进入；选中只走行首复选框。选中目录会递归
  统计体积（仓库走 `/api/v1/files?action=size`，设备端走 WS `size`），子树里每个目录的合计
  一次返回；底栏按“选中根”汇总，父子不重复累加。
- 行操作通过 `⋯`、右键或触屏长按 500ms：文件是「打开 ›（编辑 / HEX / TXT / TAIL）」+ 下载，
  仓库里还有「部署到设备… / 分发到多台设备…」，以及属性/重命名/移动/删除；目录是「打开 +
  新建/上传 + 打包下载/属性/重命名/移动/删除」，设备管理器（树形）另有「全部展开/全部折叠」，
  仓库是扁平目录所以没有这两项。
- 批量动作只在有选中项时出现的底栏操作条：已选数量与体积、打包下载、删除、取消选择；无选中
  时只显示「N 项 · 体积」。空白右键只有新建/上传/刷新。
- 「部署」是行内表单：目标设备只列在线设备，默认沿用上次成功的设备；目标路径默认上次目录 +
  文件名，必须绝对路径；`push_open` 由 relay 单独开一条 `OPEN_FS` 流，浏览器只收进度，
  不中转文件内容；同名默认不覆盖并标冲突。
- 仓库文本编辑走 `PUT /api/v1/files/<name>`（manager+，原子写，默认上限
  `file.max_edit_mb = 4 MiB`）。
- 分发：文件页「分发」→ 选设备/时间窗/重试 → 每设备一条任务。
  `POST /api/v1/distributions` 创建，`GET /api/v1/distributions` 查询；任务页支持状态过滤、
  重试、取消、超时延长。同设备同哈希重复分发标「冲突」，可校验设备文件（相同则直接成功）
  或强制重发。
- 部署包也放在这里：`packages/<组件>/<版本>/<架构>/xxx.tar.gz`，OTA 与「部署」共用同一份。

## 用量与费用

用量本身由 relay 数据面按 5s 增量采集（见 [`README.md`](README.md#运维)），页面只做展示与计费：

- **用量**：按日或总计查 `GET /api/v1/usage`（`usage.read`）；页面上有合计/日均/峰值与按天柱状图，
  明细按「天 × 主体」列出，原始流水保留 180 天（`usage.raw_retention_days`），日聚合长期保留。
- **费用试算**：`price_rules` 存每个指标的计价单位与单价（金额以 1e-6 元存整数），
  `GET /api/v1/billing/summary` 把日聚合用量乘单价、按租户汇总；「用量与费用 → 费用」可改价目
  （`billing.write`，默认只有超管）。
- **结算单**：按账期把金额与明细冻结成 `billing_statements`（`draft → issued → paid`，可作废），
  出账后不随用量变化；可导出 CSV 交给财务。仍未接支付与发票。
- **租户**：设备与接入账号各属一个租户（默认 id=1），数据面按租户强制隔离；停用租户等于停用
  其下全部接入账号并断开在线连接。租户可设套餐：设备上限（分配时校验）、并发上限、月流量上限
  （超流量断开该租户全部令牌并拒绝新会话），0 表示不限。

## 访问设备 Web

### Web 终端（免密）

admin 作为 RTNP client 直连本机 relay，向目标 agent 发 `OPEN_SHELL`（flags=0x0001），
agent `forkpty` 起交互 shell，经 WebSocket 接到浏览器 xterm.js。不 fork ssh、不经手密码。

- 身份固定为管理台内部代理（relay 启动时生成的进程内密钥，不落盘、不配置），
  **不接受浏览器指定用户**；操作者权限与设备范围在管理台侧校验。
- 设备列表的 devid = 设备 ID（MAC）；客户端列表 devid = `a:<user>`（按需拉起）。
- 需要目标 agent 开 `--allow-shell`；终端尺寸经 `RESIZE`(0x17) 帧同步。
- 前端支持多 tab；切换页面只摘 DOM，不关闭 WebSocket 会话。

### 设备 Web 代理（路径式）

板子上的 Web 服务可通过管理台直接访问，不需要 A 端或本地代理：

```
http://B:9443/device/<devid>/<port>/<path>
例：http://192.168.1.133:9443/device/board01/8080/
```

- 认证：管理台 Cookie 会话；普通账号只能访问绑定到自己账号的设备。
- 端口必须在 agent 的 `--allow` 列表里；数据面是 admin 作为 RTNP client 连本机 relay。
- HTTP 响应流式转发（chunked），`Location` 与 HTML/CSS 绝对路径做前缀改写；同时支持 WS。
- 设备 Cookie 加 `d_<devid>_<port>_` 前缀，与管理台会话隔离。
- 限制：同时最多 32 条代理请求（超出 503）；不支持设备侧 HTTPS；relay 需明文部署。

## AI 助手

对话页在 `/assistant`（侧栏「工作台 → AI 助手」，参考 DeepSeek chat：居中对话、底部输入框、
历史会话抽屉）；登录后的首页是仪表盘 `/`。设计细节见 [`../uiue.md`](../uiue.md) 的「对话页」。

能力：

- 问平台总览、告警、设备与会话、升级任务、租户与费用、客户账号、权限组、证书、中继、
  文件仓库；也能问“谁改过权限”“哪些证书快过期”“这个月多少钱”。
- 说“重启一下 nginx”“清理 /tmp 旧包”会生成**作业确认卡**（完整命令 + 风险级别），
  **不会自己执行**：只读命令点「执行」，改状态/破坏性命令要先「批准」，照样走配额与变更窗口。
- 能把排障结论写成**自愈规则草稿**，创建出来默认停用。
- 19 个只读工具 + 2 个提议工具，**按账号权限裁剪**（没证书权限就看不到证书工具），
  工具内部再按资源权限与设备范围收窄。
- 没有 `device.view` 的账号也能用：只靠手册与实时上下文回答边界与步骤，不会 403。
- 工具轮次 24 轮 + 180s 预算；同名同参重复调用会被截断；无论怎么停下都会再要一次不带工具的
  收尾回答，收尾失败也会说明“查过什么”。
- **回答是流式的**：`POST /api/v1/ai/chat` 带 `stream: true` 时返回 SSE（`open` 建会话、
  `status` 说明正在查什么、`delta` 正文增量、`done` 收尾、`error` 失败），首字几百毫秒就能看到；
  模型调用本身也按流式解析（含 `tool_calls` 分片），工具轮次之间会推 `status`。
  前端用 `fetch` + `ReadableStream` 读，可随时「停止」（断开连接，服务端在下一个检查点收手，
  已收到的部分照原样落库）。不支持分块的环境（HTTP/2、旧客户端）自动退回一次性 JSON。

平台知识在 `relay/admin/backend/ai/prompt_library.md`（构建期嵌入）。**新增/修改平台能力必须
同步这份手册**，内容指纹会自动让预热备忘失效。回答规则不要写回 `ai/ai_chat.cpp` 的长字符串。

### 表单里的 ✦（`/api/v1/ai/assist`）

对话之外，具体操作上还有一层轻量入口：字段右侧的 ✦、弹窗底部的「帮我填完整张表」。

- **打开就有 10 条预设议题**：`ai_form_prompts.chips` 每张表预置 10 句（「同网段找个没被
  占用的地址」这种），点一条就直接带着这句话生成一份方案，不用自己组织语言；也可以自己在
  输入框里说。预设句子跟着内置条目升级，也能在「填表提示词」页改。
- 它把「页面、操作、字段定义、当前值、已取到的上下文、选中的那句话」发到
  `POST /api/v1/ai/assist`，模型回**一份**填写方案（`options` 里只有 1 条，`score` 固定 10），
  带值、依据、没填的字段（`missing`）和风险提示（`risk` 为 `normal/warn/high`）。
  「换一个」是重新生成一份，不是让模型一次列多份备选。
- **不漏字段**：提示词要求每个 key 都要处理；实在判断不了的写进 `missing`。
  模型没交代的字段由服务端补进 `missing`，页面显示「未填：…」。第一轮有遗漏时，
  服务端会带着字段名单让模型补一次，第二轮更差就用第一轮的方案兜底。
- **只生成草稿**：接口不落库、不改设备，也不执行任何操作；前端把值填进原有表单，
  提交仍走原有接口、原有校验和二次确认。
- 只能返回 `fields` 里声明过的 key；`focus` 非空时每个候选只含该字段（字段级 ✦ 不会顺手改整张表）。
- 上下文只接受页面已经取到的数据（如 `net_config` 的结果），超过 20KB 会被忽略；
  设备 id 会做归属校验。
- 入口在同一套组件里：`AiAssist.vue`（气泡 / 抽屉） + `AiAssistBody.vue`（预设议题 + 建议内容），
  页面只写一个 `form-key`，不写字段和提示词。设备本地页（`is-local`）不显示入口。

#### 提示词库：`form_key` = 页面 + 表单

提示词、字段标签、示例句子都存在 `ai_form_prompts` 表里，按 `form_key`（如
`sysop.network.net_static`）检索，「填表提示词」页面（`/#/ai-forms`）可查可改：

| 接口 | 权限 | 用途 |
|---|---|---|
| `GET /api/v1/ai/forms` | `ai.chat` | 列出全部表单（含字段与提示词） |
| `GET /api/v1/ai/forms/:key` | `ai.chat` | 组件挂载时取一份，同一张表一次会话只取一次 |
| `PUT /api/v1/ai/forms/:key` | `settings.write` | 新增/改提示词、字段、示例句子、字段级提示词、开关 |
| `DELETE /api/v1/ai/forms/:key` | `settings.write` | 恢复内置默认值（自定义 key 则删除） |

- 内置条目在 `ai/ai_forms.cpp` 的 `kFormSeeds`，启动时 `INSERT OR IGNORE` 补缺；
  用户没改过的行（`updated_ms=0`）跟着代码升级，**改过的不覆盖**；改坏了用「恢复内置」写回默认值。
- **字段级提示词单独存一份**：`ai_form_prompts.field_prompts` 是 `{字段: 要求}` 的对象，
  点单个 ✦ 时只用这一段，不再套整表提示词（两者关注点不同）。内置默认按字段类型生成，
  少数高风险字段在 `kFieldPromptOverrides` 里单独写死；「填表提示词」页可以逐字段改。
  请求里没带 `field_prompts` 且是内置表时，服务端按字段定义重新生成。
- **关联靠同名 key，不建字段表**：`fields[].key` == `field_prompts` 的键 == 页面 `v-model`
  的字段名 == 请求里的 `focus`。新增字段在 `fields` 和 `field_prompts` 各加一项即可；
  删字段时按 `fields` 过滤，孤儿提示词不会生效。版本表 `ai_form_versions` 用同一套 JSON 整行回滚，
  拆成字段表会让「保存/回滚」变成跨表事务，容易出现半新半旧。
- **字段级入口只挂在「值需要判断」的字段上**（75 个字段里 61 个）：地址、端口、路径、命令、
  名称、配额、时长、关键字这类；纯开关和固定枚举（`auto_apply`、`sudo`、`no_units`、`role`、
  `variant`、`key_type`、`key_bits`、`quota_period`、`ifname`/`chain`/`cmd` 这类选择）
  不挂，控件本身已经能表达。字段级气泡里不显示整表那 10 条预设议题。
  nmap 例外：那张表的字段全是扫描参数，"选哪个"本身就是要判断的事，所以除开关外
  （扫描方式、端口范围、脚本分类……）都挂。
- 页面接一张新表只要两步：在库里加一行（或直接点「新增」），在页面上写
  `<AiAssist form-key="…" :values="…" :context="…" @apply="…" />`。
  写回统一走 `shared/ai-assist.js` 的 `applyAssist(model, result, { ints, bools, clamp, map })`。
- 库里 `enabled=false` 时接口直接返回 403、页面上的 ✦ 不渲染；没有登记的 key
  仍可用（走通用提示词，字段由页面自带），所以自定义表单不必先登记。

已接入 25 张表：插件里的网络（静态地址 / DHCP / 添加地址 / 添加路由 / 接口改名）、
防火墙 › 添加规则、诊断 › 选命令、strace、崩溃转储、资源限制、
证书 › 手动签发 / CSR 签名（只定有效期，CSR 本身由设备生成）、
告警规则 › 新建编辑、局域网 › nmap 参数（字段按场景动态给）、部署 › 安装选项、
中继地址 › 新增、局域网 › 接入新主机、字典 › 端口 / 串口、账号 › 新建、租户 › 新建、
API Token › 新建、接入账号 › 新建、接入 Token › 新建、设备 › 命名。
新增表单时优先走这条链路，不要另写一套提示词；登录、改密码、批量粘贴导入、单价调整这几类
没有可推断内容或涉及金额，**不接**。

告警规则里的「命令」是例外：模型（deepseek-reasoner 实测）会给名称、事件、频率、备注，
但**不给要在设备上执行的命令**，这是对的——给一条看着合理的命令比留空更危险。所以命令字段由
用户自己填，校验层对「给出来的命令」仍然拦 shell/提权/删除/关机，并核对 --allow-exec 白名单。

#### 三道保险

1. **确定性校验**（`backend/ai/ai_form_rules.cpp`）：模型给的地址、网关、防火墙规则、
   rlimit、pid 先过代码里的规则（cidr 必须在接口网段内且不在邻居表/网关里、放行规则必须带来源、
   soft ≤ hard、cmd/pid 必须在给定列表里……）。不过就带着原因让模型改一次，还不过直接返回
   422「AI 给的值没通过校验：…」——**宁可不给，也不给一个像样的错值**。
2. **key 漂移检查**（`npm run check:ai-forms`，已并入 `check:ui`）：库里每张表的字段必须能在
   引用它的 `.vue` 里找到同名 `v-model`，页面改了字段名而库里没跟着改会直接构建失败。
   `applyAssist` 对没写进去的字段也会提示「表单上没有的字段：…」，不再静默跳过。
3. **改动历史与两个率**：每次保存提示词前把上一版记进 `ai_form_versions`（每张表留 10 版），
   「填表提示词」页可看历史并一键回滚。`POST /api/v1/ai/assist/adopt` 记「填入」，
   `POST /api/v1/ai/assist/edited` 在提交时回报与建议不同的字段（只记字段名），列表里显示近 30 天的：
   - **采纳率** `用/生成`：生成了却没人填，多半是提示词没说到点上；
   - **改后编辑率** `改/提交`：填进去又被改掉，说明提示词给的值不准，比“没人用”更值得查。
   两个都低的表自动成为下一轮评测和改提示词的对象。

质量评测在 `rtunnel/tests/ai/`：固定场景 + 通过率 + baseline，改提示词前后各跑一次
（`RT=… ATK=… node rtunnel/tests/ai/run-eval.mjs`）。详见该目录 README。

模型配置按账号隔离：在「AI 助手 → 更多 → 模型设置」选服务商（DeepSeek / Kimi / OpenAI /
通义 / GLM / 本地 Ollama / 自定义网关）、确认模型名、贴 API Key、点「测试连接」。
也可以用 CLI 提供方（`cli-codebuddy` / `cli-kimi` / `cli-deepseek` / `cli`）：不需要 API Key，
relay 起子进程执行本机 `codebuddy-code` / `kimi` / `deepseek-harness`（或自定义命令），
把提示词作为单次非交互请求传入并解析输出；可用「CLI 命令」覆盖可执行文件路径或命令名。
API Key 只写 relay 本机 `<admin.db 同目录>/ai/<账号>.key`（0600），不进数据库、不回显。
还有一种 **Agent 插件 provider**（`agent-plugin`，设置页叫「Agent 插件（设备端编程 CLI）」）：选目标设备、
插件 id（如 `coding-agent`）、操作（默认 `run`）和是否写操作，提示词经 `plugin_call[_write]` 下发到设备端
编程 Agent 插件执行；不需要 API Key，要求设备在授权范围内且有 `device.plugin.read`（写操作另需插件声明的写权限）。
超长提示词在 relay 侧自动 gzip 压缩后走 SYSOP 单帧（首字节 0x01），agent 解压后分发插件。

设备端 `coding-agent` 插件（1.1.0）可在管理台「插件中心 → 发布与部署」上传并批量部署到设备；
插件页签提供状态表、安装、更新、探测、配置与 `run` 表单。默认托管预设有三个：
`codebuddy`（`codebuddy-code` / `@tencent-ai/codebuddy-code`）、`kimi`（`kimi` / `@moonshot-ai/kimi-code`）与
`deepseek`（命令 `dsh`，包 `@deepseek-ai/dsh`，同时把 `deepseek-harness`/`dsh` 归一为别名），外加 `custom`；
ops 为 `about` / `probe` / `config_get` / `config_set` / `run` / `install` / `update`（后两者 write，超时 120s）。
`install`/`update` 在设备上以运行用户执行：优先用 `install_command`（`/bin/sh -c`，支持 `{prefix}`/`{version}`/`{package}`
占位），否则用 npm `install --prefix <插件数据目录>/agents/<agent>` 装到托管目录（无需 root）；
成功后定位托管 bin、执行 `--version` 并回写 `command/managed/installed_version/installed_path/installed_at`，
失败保留原配置并返回输出摘要。托管 bin 目录会自动 prepend 到该 Agent 子进程的 `PATH`；`config_set` 支持
`command/args/model_args/model/env/workdir/timeout_ms/max_output_bytes/npm_package/npm_bin/install_command/set_default`。
插件配置 `schema_version=2` 读写兼容旧的 schema 1。

### 插件 IDE：设备编程 Agent 与智能开发流水线

- 「插件中心 → 开发 → 插件 IDE」独立直出（不再套插件中心头部、一级页签和二级页签），顶部工具栏有
  「我的项目」「开发任务」和「更多工具」菜单（新建会话、规范与模板检查、三类宿主框架、提示词库）；
  会话卡片头部有「开发历史」和「放大会话」。会话输入区上方「配置编程 Agent」弹出抽屉选择目标设备
  （`GET /api/v1/plugin-ide/targets` 返回设备列表与各设备 coding-agent 的 probe/config_get 结果）、编程 Agent 类型
  （`codebuddy/kimi/deepseek/...`，不可用项禁用）与可选模型（按登录账号保存在 user_prefs，接口
  `GET/PUT /api/v1/plugin-ide/target`，多账号不共享，写审计 `plugin.ide.target`）。
  日常开发在智能编程会话输入需求或修改意见，点「发送并开发」；只填需求即可，元数据必填项未填完时不弹必填校验拦截，
  前端先创建占位草稿项目（`ide-draft-*` 合法 spec）再调 `POST /api/v1/plugin-ide/projects/:id/pipeline`，
  generate 阶段由设备编程 Agent 生成完整方案并将项目/表单回写为正式 spec；元数据完整时仍先静默保存草稿再启动。
  人工填表（5 步表单、生成预览、保存草稿、下载项目包）收在「更多工具 → 规范与模板检查」抽屉。
  `POST /api/v1/plugin-ide/ai`（含 `stage`）与提示词提炼会经所选设备上的编程 Agent 执行
  （不占 relay 本机），带设备但缺 `agent` 返回 400，未选设备时回退到当前账号的全局模型配置（未配置 503）。
- 提示词库（`plugin_ide_prompts` / `plugin_ide_prompt_runs`）：首次访问自动落库 6 个阶段（generate/develop/debug/
  compile_fix/verify/iterate）内置提示词；抽屉支持列表（阶段/状态过滤、10 行分页）、新建/编辑、激活（同阶段唯一 active，
  active 不可删除）、删除与运行记录；「AI 提炼」经设备 Agent 或全局模型生成新版本（草稿或立即激活），
  记录 `source=ai`、`parent_id` 与运行统计。接口：GET/POST `prompts`、PATCH/DELETE `prompts/:id`、
  POST `prompts/:id/activate`、GET `prompts/runs`、POST `prompts/iterate`。
- 静态验证与真实编译：`POST /api/v1/plugin-ide/verify` 先检查 spec/source（导出符号、无 TODO/未实现、include 白名单、
  README/插件元数据等），`compile:true` 时用内嵌 SDK 与 relay 本机 `g++` 真实编译 `.so` 并校验 ELF 架构/大小/SHA256。
- 一键智能开发流水线（`POST /api/v1/plugin-ide/projects/:id/pipeline`，后台执行，`GET .../pipeline/:job_id` 轮询）：
  阶段默认 `generate → skeleton → develop → verify → compile → package`，可加 `publish`/`deploy` 或通过 `stages` 裁剪；
  `compile` 失败会进入 `compile_fix` 循环（`max_fix` 0..5，修复后重新验证/编译）；`package` 产出
  `plugin.json schema=2 + README.md + lib<id>.so` 的 tar.gz；`publish` 复用仓库 commit 核心（需 `plugin.publish` 或
  `plugin.write`、开发者归属、SemVer 不可覆盖、changelog 变化与 Ed25519 签名），`deploy` 复用部署核心创建批量任务
  （仅 agent 插件、目标版本需已发布）。每阶段状态/耗时/详情写入 job（`stages` 顶层返回），同时写项目事件
  `pipeline.start/ai.generate/.../project.publish/project.deploy/pipeline.done`，审计 `plugin.ide.pipeline`、
  `plugin.commit`、`plugin.deploy`。流水线完成后自动刷新项目源码与产物。

历史会话每轮自动落库、**永久保留**（只有手动删除才消失），按账号隔离；「历史」列出最近
10 个，可往前翻、改名/删除，点开是完整对话（工具调用与确认卡都还原）。

## 开放接口（OpenAPI / MCP）

```bash
# OpenAPI：不需要令牌，和首页同级
curl -k -sS https://relay:9443/api/v1/openapi.json | jq '.info, (.paths|length)'

# 工具清单（默认只读）
python3 rtunnel/deploy/rt-mcp.py --rt https://relay:9443 \
  --atk-file /etc/rtunnel/atk --insecure --list-tools

# 作为 MCP server 挂在客户端下
python3 rtunnel/deploy/rt-mcp.py --rt https://relay:9443 \
  --atk-file /etc/rtunnel/atk --insecure
```

```json
{"mcpServers": {"rtunnel": {"command": "python3", "args": [
  "/opt/rtunnel/relay/deploy/rt-mcp.py",
  "--rt", "https://relay:9443",
  "--atk-file", "/etc/rtunnel/atk", "--insecure"]}}}
```

约定：

- **schema 单源**：`api-docs.js` →（构建期）`dist/openapi.json` →（运行期）MCP 工具，
  不手写第二份。`npm run check:docs` 会与 `admin_routes.cpp` 对表。
- **默认只读**：只有 GET 变成工具；`--allow-write` 才暴露写接口，`--allow-prefix` 可再收窄。
- **不绕过授权**：工具只是 API 包装，能不能调仍由令牌资源键与设备范围决定；写操作建议走
  `operations` 的 plan→apply→verify。
- **审计可区分**：MCP 请求自动带 `X-Actor: ai:rt-mcp`（`RT_ACTOR` 可覆盖），审计里显示成
  `ai:rt-mcp|账号#id/…`。
- 令牌只从文件/环境读：`--atk-file`（0600）或 `ATK`，不接受命令行明文。

## 告警、审计、证书

### 告警

设置页「告警」组配总开关 + webhook，支持 `generic` / 企业微信 / 钉钉（加签）/ 飞书；
事件为设备离线/恢复、证书到期（预警与紧急两级）、分发任务失败/超时；同类事件按冷却时间去重。
`GET /api/v1/alerts/status` 看发送结果，`POST /api/v1/alerts/test` 验证通道。
webhook URL 与签名密钥对非 admin 脱敏，审计不记明文密钥。

告警事件同时落 `alert_events`（保留最近 2000 条），在「系统 → 告警」里确认：

- `GET /api/v1/alerts?state=open|acked|all&limit=`（默认 100，上限 500），返回 `counts`。
- `POST /api/v1/alerts/:id/ack`、`POST /api/v1/alerts/ack-all`（`alert.write`）。
- 确认只是标记“人看过了”，不改变设备状态；概览的「待处理」磁贴统计的是未确认数。

### 审计

- 存储：`audit.log` + `audit.log.jsonl`，字段 `at/actor_type/actor/action/target/result/detail/op_id`；
  `actor_type` 含 user/client/token/ai。
- 页面按 `ok/denied/error` 分色，可按结果筛选、按时间/操作者/操作/对象/结果排序、导出 CSV，
  时间按本地时区显示；内存保留最近 1000 条（`GET /api/v1/audit?limit=` 最大 1000）。
- 越权请求（403）写一条 `perm.denied`，detail 带 `path/need/role`——能查到“谁试图做什么被拒”。
- 落盘的 `.jsonl` 目前没有查询接口，按时间范围查历史需要另外实现。

### 安全

「系统 → 安全」（需要 `cert.read`）展示：
- **管理台 HTTPS**：监听地址、是否启用 TLS、自签/外部证书、证书路径、Subject/Issuer/序列号、
  到期时间与剩余天数（按告警阈值标色）、SPKI 公钥固定串（一键安装命令 `--pinnedpubkey` 用它）、
  下载证书 PEM；明文监听会给出警告。
- **插件包签名**：Ed25519 公钥 PEM、SPKI SHA-256 指纹、relay 公钥文件路径与设备信任锚路径
  （`/opt/data/etc/rtunnel-agent.plugin-pub.pem`），可复制/下载公钥；换密钥会使指纹变化，需同步
  更新所有设备的信任锚。
- **接入安全等级**：当前 `security.profile` 等级与说明，带「去设置修改」入口（修改仍走系统设置权限）。
设备详情「能力」页额外显示该设备的**本地页令牌**：默认隐藏，可展开查看和复制，对应设备文件
`/opt/data/etc/rtunnel-agent.web-token`。

### 证书

`--admin-ca-cert/--admin-ca-key/--admin-cert-dir` 配 CA 与台账；台账 `index.txt`、黑名单
`revoked.txt`、审计 `audit.log` 都在目录下，启动自动加载黑名单。管理台可签发/吊销设备证书，
证书到期前由告警模块提醒。

「系统 → 证书」分三个页签：

- **自动**：只选设备（下拉可从在线设备里挑，也可直接输入 devid），固定 EC P-256 / clientAuth /
  90 天，CN 与 SAN 都用设备 ID。给 profile 3 的设备签证书用这个，签完直接下载 crt / key / CA。
- **手动**：用途（设备/用户/服务端）、CN、有效期滑块、EC 曲线或 RSA 位数、多个 DNS/IP SAN
  （最多 16 条）、keyUsage 与 extKeyUsage 复选框都可调；切换「服务端」会自动把用途改成
  serverAuth。第一个 DNS SAN（没有则 CN）作为台账身份和文件名。
- **CSR 签名**：私钥在设备侧生成，只回证书。

签发响应里带 `ca`（CA 证书 PEM），页面同时提供「下载 CA」和 agent 参数片段；私钥只在这次响应里
返回一次，不落浏览器存储。

## 前端构建

```bash
cd relay/admin/web
npm run build          # → dist/，配合 --admin-docroot
npm run check:ui       # 组件规约检查
npm run check:docs     # 接口文档对表
```

不带目录时用内嵌版：`cmake -DRTUNNEL_ADMIN_WEB=ON` 后构建
`rtunnel-relay-embedded`，二进制自带前端（构建期把 `web/dist` 预压缩体嵌入，约 +0.8 MB）。
指定 `--admin-docroot` 时仍以磁盘为准，磁盘缺文件再回退内嵌。
