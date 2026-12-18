# agent（C）

设备侧常驻进程。只做出站连接（能过 NAT），连上 relay 后上报 `devid`，接受 `OPEN`
并透传字节；另外负责采集系统信息、执行受控命令、管理文件与服务，可选带一个本地设备页。

## 运行

首次接入由管理台「部署 → 一键安装」完成：脚本采集指纹、登记并写好 dtk 与 args。
手工启动时 `--dtk-file` 必须有，否则 agent 直接退出（准入只认 dtk + 指纹）：

```bash
build/bin/rtunnel-agent --server 192.168.1.133 --port 8443 --devid board01 \
    --dtk-file /opt/data/etc/rtunnel-agent.token --allow 22

# 带本地页（局域网可访问）
build/bin/rtunnel-agent --server 192.168.1.133 --port 18443 --devid board01 \
    --dtk-file /opt/data/etc/rtunnel-agent.token \
    --allow 22 --local-web 0.0.0.0:8080 --file-rw --file-token <token>
```

唯一例外是 relay 拉起的按需 agent（`--devid a:<user>`），它复用客户端证书、不需要 dtk。

## 参数

| 参数 | 说明 |
|---|---|
| `--server/--port --devid` | relay 地址与设备 ID；`--server` 可重复或逗号分隔（最多 8 个）；`--devid` 省略时用本机第一块网卡 MAC（去掉冒号），部署页也按这个规则自动取 |
| `--allow 22,80` / `--allow-all` | 目标端口白名单（不配则不能转发）；本地页自己的监听端口不用写，自动放行 |
| `--allow-shell` / `--max-idle` | 允许 `OPEN_SHELL` / 空闲自退秒数 |
| `--allow-exec "cmd a *;cmd b"` | 受控执行白名单（分号分隔的 argv 模板，逐段通配）；不配则 `EXEC` 不可用 |
| `--exec-timeout` / `--exec-max-bytes` | 单次执行超时（默认 30000ms）与输出上限（默认 256 KiB） |
| `--allow-ota` | 允许 relay 通知安装新版本（命令行默认关；部署包自带配置为开） |
| `--local-web [ADDR:]PORT` | 本地设备页，默认 `127.0.0.1:8080` |
| `--file-root DIR` | 文件管理根目录，默认同 `--file-dir`（`/opt/data/files`） |
| `--file-rw` / `--file-ro` | 允许/禁止写操作；二进制默认只读，部署服务默认开读写 |
| `--file-max-mb N` | 单文件上传上限，默认 512 |
| `--file-token T` | 本地页写操作令牌（relay 代理路径由 relay 认证，不需要） |
| `--dtk TOKEN` / `--dtk-file FILE` | 设备连接令牌；一键安装写入 0600 文件，args 只放 `--dtk-file` |
| `--print-fingerprint` | 打印本机指纹摘要、来源与分量后退出（排障/登记用） |
| `--tls-ca/--tls-cert/--tls-key/--tls-sni` | TLS / mTLS |

## 配置落盘

能力配置加载顺序：`--config-file`（默认 `/opt/data/etc/rtunnel-agent.json`）→ 文件不存在时
用命令行参数；文件中未出现的字段沿用命令行值，文件值优先。首次在线修改能力时创建该文件；监控采样配置已迁到 `sysinfo-metrics` 插件数据目录 `series.json`（旧配置里的 `metrics.series` 在首次加载时一次性迁移）。

```json
{
  "devid": "board01",
  "relay_servers": ["r1.example.com:8443", "r2.example.com:8443"],
  "relay_servers_rev": 7,
  "allow": [22],
  "allow_shell": true,
  "allow_exec": ["systemctl restart {svc}"],
  "ota": true,
  "file_root": "/opt/data/files",
  "file_rw": true,
  "local_web": "127.0.0.1:8080",
  "metrics": { "cpu": {"enabled": true}, "proc:1234:cpu": {"enabled": true} }
}
```

身份参数（`AGENT_ARGS`）在 `/opt/data/etc/rtunnel-agent.args`，unit 只读这一行：

```
AGENT_ARGS=--devid board01 --server 10.0.0.10:18443 --allow 22
```

设备侧可变文件统一放 `/opt/data`：能力配置、身份参数、文件服务目录 `/opt/data/files`。
这是数据分区，重启/升级后保留。

## 系统信息与受控能力

relay 通过 `SYSINFO_REQ(0x19)` / `SYSINFO(0x1A)` 采集：设备上线时报一次全量（只更新 relay 内存里的实时状态，不落库），之后打开设备详情等实时值按需请求同一对帧。管理面不再定时采样落库；「采样曲线」由设备插件 `sysinfo-metrics` 的环形缓冲保存（默认 cpu/mem/load，5s 一点、720 点），经 `plugin_call` → `series_points` 查询。
`CONFIG_SET(0x1B)` / `CONFIG_ACK(0x1C)` 在线改能力，agent 原子生效并写配置文件。

- `GET /api/v1/agents/{devid}/sysinfo?mode=full|inc`：CPU/内存/负载/网卡/存储/温度/eMMC 寿命/
  系统信息/证书状态。挂载百分比按 已用/总量；同一文件系统 bind mount 只报最短路径；
  离线或回帧超时返回带 `cached:true` 的缓存快照，后台线程等回帧，不阻塞其它请求。
- `GET /api/v1/agents/{devid}/net?scope=tcp|udp|unix|ipc|all&proc=1&page=&page_size=`：
  读 `/proc/net/*` 与 `lsipc`（缺失回退 `/proc/sysvipc`；额外扫 `/dev/shm` 上报 POSIX
  共享内存）。过滤与分页在 agent 完成，relay 缓存 3s，`refresh=1` 绕过。
- `GET /api/v1/agents/{devid}/procs?sort=&q=&page=&page_size=`、`.../procs/{pid}`、
  `POST .../procs/signal {pid,signal}`：扫 `/proc/<pid>/*`，CPU 首次 300ms 双采样，
  之后用累计 CPU 时间差。PID 1 与 agent 自身拒绝发信号。查看要 `device.proc.read`，
  信号要 `device.proc.signal`。
- `GET /api/v1/agents/{devid}/storage?mount=/&path=&depth=`：只回 `path` 下 `depth` 层内节点，
  展开再按路径请求。node = `{p,b,n,d,m,t,c}`（路径/字节/文件数/子目录数/修改时间/类型/还有子项）；
  `t` 为 `d`/`f`/`o`（小文件聚合）。文件只回 ≥64KB 的，其余按目录聚合。
  **数字直接取自 `du`**（`du -skx`，`depth=1` 时等价于 `du -sh <path>/*`）：按块计、
  不跨分区、硬链接只算一次，和设备上跑 du 的结果一致；`depth>1` 用
  `du --max-depth` 取目录、`find -size +64k` 取大文件，所以父项会比子项之和多出
  各级目录自身占的块。跳过无权限目录并回报给页面，权限复用 `device.view`。
  大分区不再「限时 20s 扫一小段」：请求只触发/读取后台任务并立即返回当前快照
  （`state=starting|queued|running|done`），du 在 `rtagent-scan` 线程里继续，
  agent 通过 `STORAGE_SNAP` 每 1.2s 把进度推给 relay，页面轮询拿进度。单次上限
  600s；扫完的结果写 `<prefix>/state/storage/*.json`，重启后直接复用。
  同一 `mount/path/depth` 只跑一个任务，结果超过 5 分钟自动重扫（`force=1` 立即重扫）；
  超过 2 分钟没人再请求则取消，避免关掉页面后空转。
- `GET /api/v1/agents/{devid}/diag`：返回 `application/gzip` 诊断包（sysinfo、dmesg、
  journal 500 行、`ip addr/route`、`ss -s`、服务列表、前 30 进程、网络快照、本机配置），
  上限 8MB，权限 `device.diag`。
- `POST /api/v1/agents/{devid}/power {action,delay_ms,password}`：必须带设备 root 密码，
  agent 用 `/etc/shadow` 哈希校验，连续 5 次失败冷却 5 分钟；ACK 先回，到点再执行。
  `reboot` / `poweroff` 是两个独立开关（能力页分别开启），资源 `device.power`，默认关闭。
- 设备指纹：启动时采集 `/etc/machine-id`、DMI `product_uuid/board_serial/product_serial`
  与第一块物理网卡 MAC，按固定规则算 SHA-256（`common/device_fp.cpp`）。`SYSINFO` 里回
  `fingerprint` / `fingerprint_source` / `fingerprint_bound`；AUTH 尾部把分量一起发给 relay。
  普通设备必须带 `--dtk/--dtk-file`，relay 会强制核对 dtk 与指纹；只有 devid 为
  `a:<user>` 的按需 agent（relay 拉起、复用客户端证书）可以不带。
- 子网扫描（`lan-scan` 插件）：`scan` / `local` / `about` 三个 op，经 `plugin_call` 调用。
  只允许私有 IPv4、单端口、最多 1024 个地址；有 nmap 用 nmap，没有就用内置非阻塞 TCP
  扫描（128 并发）。
- 场景化 nmap（`lan-nmap` 插件）：`start` / `poll` / `cancel` / `info`。参数在
  `common/nmap_run.cpp` 校验后直接 `execv`（不经 shell），支持主机发现/端口/服务/系统/
  脚本/综合/自定义；扫描在插件自己的线程里跑，`start` 立刻返回作业号，结果走 `plugin_call`
  （单次 ≤30KB，插件先裁剪）。
- 子网跳板：`OPEN_LAN(0x0080)` 让设备连它子网里的主机（B→C payload `str host + u16 port`），
  只接受私有 IPv4，端口限 22 或 `--allow`，供「部署」经设备跳板装 agent 用。
- 受控执行：`POST /api/v1/agents/{devid}/exec` 执行 `--allow-exec` 白名单里的 argv
  （不经 shell），stdout/stderr 分流、超时强杀、超字节截断，写审计 `device.exec`。

## 本地设备页

带 `RTUNNEL_AGENT_WEB=ON`（默认）编译的 agent 内置设备页，不依赖 relay 管理台；
隧道断开时页面仍能打开（能否写由 `--file-rw` 决定）。

```bash
./rtunnel-agent --server 192.168.1.133 --port 18443 --devid board01 \
    --dtk-file /opt/data/etc/rtunnel-agent.token \
    --allow 22 --local-web 0.0.0.0:8080
```

- `--local-web`：`8080` / `127.0.0.1:8080` 只监听本机；`:8080` / `0.0.0.0:8080` 监听所有网卡。
  页面包含文件、服务等**可写**操作，同源检查只防浏览器跨站，**不能代替鉴权**：
  对外监听时必须同时配 `--file-token`，否则同网段可直接读写文件。
- 页面与管理台设备详情是同一份 Vue 源码（`components/DeviceView.vue`），本地入口在
  `src/local`，通过 API 适配直连 agent；`npm run build:local` 打成单个 HTML 写入
  `agent/web/index.html`，由 CMake 内嵌，不加载外部资源。
- 单层 tab（概览/文件/能力/插件）；监控在 `sysinfo-metrics` 插件，串口配置与控制台、网络连接与网卡都在插件里。
  本地页没有 relay 会话，概览不显示「会话」卡，能力和监控采样配置只读；其他插件写操作按本地页规则可用。
  非活动 tab 不请求，首次进入才加载。
- 本地页与 relay 详情共用预热：agent 启动和页面打开时刷新进程/服务缓存，页面打开期间由
  详情页轮询（默认 10s，可调到 5s）时续期；relay 对同一设备最多 15s 发一次 `WARM_REQ`，
  TTL 120s，关掉页面约 2 分钟后停止预热，服务列表不用等 `systemctl` 首次全量扫描
  （单核设备约 4s）。
- HTTP：`GET /`、`/api/v1/sysinfo`、`/api/v1/procs`、`/api/v1/net`、`/api/v1/metrics`、
  `/api/v1/storage/tree`、`/api/v1/plugin`（插件 op）、`/api/v1/health`；文件走
  `GET /ws/fs`。旧的 `/api/v1/sysop` 已删除，服务、网络、账号、外设等运维能力只有插件一条路
  （`/api/v1/plugin?op=plugin_call[_write]`）。
- 可能阻塞的接口（进程/网络/存储/诊断）用异步 handler 交给 `hv::async`，采集在共享 worker
  串行执行，不占 HTTP IO 线程。
- 页面与 `fs-ui.js`/`table-ui.js`/`cm-editor.bundle.js` 构建时压成 gzip
  以字节数组嵌入，运行时直接发压缩体；响应支持 `Accept-Encoding` 协商并带
  `Vary: Accept-Encoding`。存储、进程、网络、服务等界面由插件 schema 描述，不再单独打包页面脚本。
- sysinfo 快照在 loop 线程生成：页面打开（15s 内有请求）时 2s 一次，无人访问降到 10s 一次；
  页面请求时会立即补一次，首屏不等定时器。
- 两个构建变体：`rtunnel-agent`（带 Web）与 `rtunnel-agent-noweb`（纯隧道，体积更小）。
  体积敏感选 lite 包，**不要为了减体积再写一套精简页面**。两者共用一个
  `rtunnel-agent.service`，变体只由 `bin/rtunnel-agent` 软链指向哪个版本决定。
  `"local_web": false` 可关闭本地页，关闭后不预热，空闲 RSS 与 noweb 基本一致。

### 线程与内存

线程只在用到对应功能时创建，不随连接数增长。`ps -L` 或 `/proc/<pid>/task/*/comm` 可看到名字：

| 线程 | 创建时机 | 作用 |
|---|---|---|
| 主事件循环 | 启动 | 隧道帧、定时器、所有 agent 状态 |
| 查询 worker（`rtagent-query`） | 首次进程/网络/诊断请求；web 版本地页预热 | 进程双采样、网络/IPC 快照、诊断包 |
| 阻塞 worker（`rtagent-work`） | 首次服务列表 | systemctl/journalctl 与文件仓库收尾共用一个线程，服务优先 |
| 扫描 worker（`rtagent-scan`） | 首次请求分区目录统计 | 跑 `du` 统计整盘，单独一条线程；同一时间只跑一个任务，其余排队，进度每 1.2s 推 relay |
| nmap worker（`rtagent-nmap`） | 首次 nmap 场景扫描 | 一次扫描可能几分钟，单独一条线程、队列深度 2，不与进程/网络/存储/exec 排队 |
| HTTP IO | 启用 `--local-web` | 本地页与 WebSocket |
| `hv::async` | 首个异步接口请求 | 进程/网络/存储接口，上限 4、空闲 15s 退出 |

纯隧道且没人打开详情页时只有主线程；打开页面后按用到的功能增加，停止轮询 15s 后退出。
扫描不并进查询 worker 是有意的：一次分区遍历可能几十秒到几分钟，`systemctl restart`
也可能几秒，而进程/网络页每 2s 刷新，共用一条队列会互相等。

RSS 里约 5–6 MB 是可回收文件页（二进制、libc/libstdc++/libcrypto/libssl），匿名内存主要来自
本地页的进程预热缓存。

## 文件管理

设备详情页的「文件」tab 提供浏览、上传、下载、新建/重命名/移动/删除、文本编辑、图片预览。
本地页与管理台共用同一个 WebSocket 协议和同一份前端（`rtunnel/shared/web/fs-ui.js`），relay 只转发，
不解析文件协议：

```
本地页面  ws://device:8080/ws/fs
管理台    wss://relay/ws/fs/<devid>
              → RTNP OPEN_FS + DATA(u8 kind + ws message) → agent FsSession → --file-root
```

- 文本帧是 JSON 控制消息（`hello/list/download_open/upload_open/...`），二进制帧是
  16 字节头（`id/kind/offset`）+ 数据；单帧 ≤30 KiB。
- 上传分片写 `.rtunnel-upload/<id>.part`，完成 `fsync + rename` 原子落盘；刷新/断线后可用
  `upload_id` 续传。
- 下载按 30 KiB 分块、客户端逐块 `download_ack` 流控；文件夹走 `archive_open`，
  agent 边遍历边打 tar+gzip 流式输出（保留符号链接、空目录、长文件名）。
- 路径栏是可点击面包屑，可切手动输入；双击文件行展开详情卡片，双击目录进入目录。
- 重命名/移动在列表内展开表单（回车确认、Esc 取消），不弹浏览器对话框。
- 文本编辑用 CodeMirror 6（shell/json 高亮，Ctrl+S 保存、Esc 关闭）；JSON 可切树形查看。
- 路径隔离：`--file-root` 是唯一根，拒绝 `..`、绝对路径和逃出根的符号链接
  （Linux 5.6+ 用 `openat2(RESOLVE_BENEATH)`）。
- 权限：管理台 `file.read` / `file.write`；agent 侧再按 `--file-ro/--file-rw` 与
  `--file-token` 校验一次。
- 管理台「能力配置」可启停文件服务并改根目录、读写模式、单文件上限，热生效并落盘。

## 服务管理

插件 `sysop-svc` 的「服务」分组：读 systemd 服务列表，支持启动/停止/重启/启用/禁用/屏蔽，
并查看最近 200 行 journal。管理台与设备本地页渲染同一份插件卡片，op 是
`svc_list` / `svc_action` / `svc_logs`（写操作走 `plugin_call_write`，需要
`device.plugin.write`，agent 侧再经 root 辅助服务执行 systemctl）。

- 开机状态不跑 `systemctl list-unit-files`（单核设备要 3–4 秒）：读
  `/etc/systemd/system/*.wants|*.requires` 与 mask 链接判定，语义对齐 `systemctl is-enabled`，
  毫秒级完成；动作后本地失效重算。
- 列表同时包含已加载单元与磁盘上的单元文件，停止且未启用的服务也能列出并重新启用。
  排序：失败 → 启动/停止中 → 运行中 → 已停止。
- 分页与排序在设备侧完成，只回当前页（默认 15，可选 5/10/15/20/50）；搜索按名称/描述，
  「全部/运行中/失败/已停止」带计数；列表 `refresh_ms` 5 秒，日志 `result_refresh_ms` 2 秒，
  页面不可见时前端暂停订阅。
- 停/重启/禁用/屏蔽在行内确认（确认文案点名 unit），`systemctl --no-block` 排队；
  enable/disable/mask 先 `--no-reload` 返回，再由后台补 `daemon-reload`。
- 所有 `systemctl`/`journalctl` 在插件的工作线程执行，不阻塞隧道与本地 Web 循环；
  journal 输出限 256 KiB，前台可暂停跟随（暂停即退订采集，画面保留）。
- 非 systemd 设备（无 `/run/systemd/system`）的服务表为空并说明原因，不给出会失败的按钮。

## 插件

设备运维按功能拆成 6 个插件：`sysop-host`、`sysop-proc`、`sysop-svc`、`sysop-sec`、
`sysop-net`、`sysop-dev`；只读采集拆成 `sysinfo-proc`（进程）、`sysinfo-net`
（网络）、`sysinfo-storage`（存储）以及 `sysinfo-metrics`（监控）。插件版本独立于 agent，随内容变化递增
（当前 1.2.x），仓库可保留旧版本做回滚；写插件的完整流程见
[`../design/plugin-dev.md`](../design/plugin-dev.md)。agent 启动时从 `<二进制目录>/../plugins` 与 `/opt/data/plugins` 加载；
核心不再链接这些实现，`rtsysop::run` 按 op 归属转发，`/api/v1/procs`、`/api/v1/net`、
`/api/v1/storage/tree` 与 PROC_REQ/NET_REQ/STORAGE_REQ 经 `sysinfo_bridge.cpp` 走插件。ABI、版本目录、生命周期与界面 schema 见
[`../design/agent-plugins.md`](../design/agent-plugins.md)。

- 版本目录：`/opt/data/plugins/<id>/versions/<ver>/`，`current` 指向激活版本；
  随包版本在 `<bin>/../plugins/<id>/`，删除现场版本后自动回落。
- 安装包支持 `.so` 与 tar.gz（`plugin.json` + `.so` + `README.md`）；tar.gz 里的
  `plugin.json` 决定版本与架构，设备上装出来的版本与仓库一致。
- 插件列表/schema/文档/版本与调用走 `plugin_*` 系列 sysop op；管理台需要
  `device.plugin.read`，写动作用 `device.plugin.write`，本地页只允许只读调用。
- 插件内部符号用 hidden 可见性，只导出 `rt_plugin_entry/invoke/free`；本机构建静态
  链接 C++ 运行时，交叉构建用设备自带 `libstdc++.so.6`。
- 卸载/删除时若有调用未返回会等 5 秒后报 `busy`，不会把正在执行的插件代码从地址空间抽走。
- 批量安装/回滚由 relay 插件平台完成（`POST /api/v1/plugins/deploy`）：先推送
  tar.gz 到设备 `plugins/stage/<id>/<version>/`，再调用 `plugin_install`（装完即删暂存包），逐设备记录结果。
  推送依赖设备的文件写入能力（`--file-rw`）；没有开启时任务会明确报错，
  这类设备仍可通过 agent 安装包随包更新插件。
- 可写目录 `/opt/data/plugins`、`/opt/data/files`（含 `files/plugins/stage`）由安装脚本
  创建并交给 rtunnel；relay 推插件包就是先落到 `files/plugins/stage`。插件状态文件
  `plugins.json` 就放在这个目录里（`/opt/data/etc` 通常对 rtunnel 不可写）。

## 共享前端

文件与表格的内核在 `rtunnel/shared/web/`，由管理台与设备本地页共用：

| 文件 | 作用 | 使用方 |
|---|---|---|
| `fs-ui.js` | 文件管理渲染内核（WS 会话、上传下载、树形/表格、右键菜单） | `FileManagerCard.vue`，本地页打包内嵌 |
| `table-ui.js` | 表格/卡片渲染内核（排序、分页、状态标签） | 插件卡片与本地页共用 |
| `cm-editor.bundle.js` | CodeMirror 6 打包（`npm run build:editor` 生成） | 文件编辑器 |

查看器与弹层不在 `shared/web/`：
- `components/FileViewer.vue`（入口 `src/shared/file-viewer.js`）提供 Hex / 尾部 / 文本查看，
  以 `window.RtunnelFileView` 提供给 `fs-ui.js`；
- `components/FsDialogs.vue`（编辑器 / 图片预览 / JSON 树，入口 `src/shared/fs-ui-bridge.js`）
  以 `window.RtunnelFsUi` 提供给 `fs-ui.js`，Toast/输入框/确认也走 Element
  （ElMessage / ElMessageBox）。`fs-ui.js` 只保留树形/大目录/右键菜单渲染内核。

服务、存储、进程、网络等界面不再有独立脚本：形态由插件 schema 的卡片类型决定，页面只做渲染
（`components/plugin/PluginCards.vue`）。要给某类数据加新交互，优先加卡片能力而不是再写一套
页面脚本。

## 升级

OTA 流程与回滚见 [`ota.md`](ota.md)。
