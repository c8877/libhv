# 故障排查

先确认“在哪一段”：A→B 断、B→C 断、还是设备上服务没起来。relay 日志里每次认证失败、
每次 OPEN 拒绝都有一行原因码，比页面上的提示更具体。

## 日志级别

三端都支持 `--log-level debug|info|warn|error|off`，默认 `info`；`--verbose` 等价于
`--log-level debug`。也可以先用环境变量 `RTUNNEL_LOG=warn`（命令行优先）。每行带本地
时间戳和级别：

```
2026-11-29 18:51:51.650 [WARN ] [relay] no peer identity verification (--tls-ca off); ...
```

- 线上只看异常：`--log-level warn`（错误和告警，不含常规建连/认证信息）；
- 只看硬错误：`--log-level error`；
- 排查单条流：`--log-level debug`，再用输出里的 `sid=` 过滤。

管理面每个请求都有 `rid=`（响应头也会回 `X-Request-Id`）。前端把最近一次请求的 rid
放进 WebSocket 的 query，relay 校验后沿用，所以同一次页面操作的 `[http]` 访问日志、
WebSocket 建流、`[proxy]` 建流和 relay 的 `OPEN ... rid=` 是同一个 id；
`grep rid=1a227387efd-0002` 就能把整条链路串起来。接口报错时页面提示也会带上 rid。

日志默认写 stderr（systemd 走 journald）。现场需要留档时加
`--log-file /var/log/rtunnel --log-max-mb 32`：参数是**文件前缀**，实际按天写
`/var/log/rtunnel.20261129.log`，保留 7 天；stderr 仍然保留。单文件超过 32 MB 时
丢掉最早的九成内容（`--log-max-mb 0` 不限大小）。文件与轮转由 libhv 的 hlog 负责，
libhv 内部诊断（HttpClient 连接失败等）只进 stderr，不写文件。

接口派发超过 500ms 会额外打一条 `[slow] rid=... GET /api/... 1832ms`；线上可以把
`--log-level` 调到 `warn`，常规访问日志不刷屏，慢请求和错误仍然留着。

接采集时加 `--log-json`：每行变成 `{"ts":毫秒,"level":"INFO","msg":"..."}`，
stderr 和文件同一格式，按行 `json.loads` 即可。

## 连不上

| 现象 | 原因 / 处理 |
|---|---|
| A 端上线即断开 | `--token` 缺失或不是 `rtk-`；令牌停用/过期/超额；归属账号停用 |
| A 端报 `AUTH_FAIL` 但令牌看着没问题 | 令牌是另一个 relay 签发的。每台 relay 各自独立管理，r1 的 token 在 r2 无效 |
| `OPEN_FAIL: acl denied` | 接入账号未加入权限组，或组里没有该设备/端口。令牌只能收窄不能放大 |
| `OPEN_FAIL: shell disabled` | 目标 agent 没开 `--allow-shell` |
| C 端一直重连 | relay 地址/端口错（数据面端口，不是管理台 9443）；防火墙只放了管理端口 |
| C 端连上后 60s 被踢 | 心跳没通：中间设备掐长连接；查 `--stream-idle` 与 NAT 超时 |
| client 启动报 `bind: Address already in use` | 默认监听 1080；换 `--socks5 127.0.0.1:<port>`，或省略 `--socks5` 只做 forward |
| 多 relay 下设备“丢了” | 设备切到了另一个 relay，r1 管理台看不到它是预期行为；看它当前连的是哪台 |

## 握手/认证（管理台「测试连接」失败）

| 提示 | 含义 |
|---|---|
| `Connection refused/timeout` | 端口没开、防火墙、地址错 |
| `密码认证失败` | 账号或密码错；也可能是服务端禁用了密码登录 |
| `私钥认证失败` | 私钥格式/口令不对，或公钥没加到目标账号的 `authorized_keys` |
| `SSH 握手超时` | TCP 通但 SSH 没谈成：端口不是 SSH、被中间设备拦了、或算法不兼容。**扫描只看端口开着，扫到不等于能登录** |
| `主机密钥变了` | `known_hosts` 里记录的指纹和现在不一致。确认是重装/换机后，删掉 relay `<admin.db 同目录>/deploy/known_hosts` 里那一行再试 |
| `sudo: 需要密码` | 非 root 账号勾了 sudo 但走的是密钥登录，且该账号没有免密 sudo。改用密码登录，或给该账号配 `NOPASSWD` |

Dropbear 这类服务端连上后要等几百毫秒才发 banner，超时判断按**总时长**（20s）算，
不会因为 200ms 没数据就判死。如果仍然超时，用 `nc -v host 22` 看有没有 banner。

## 部署

| 现象 | 处理 |
|---|---|
| 预检报架构不匹配 | 包名里的架构必须等于目标 `uname -m`；aarch64 与 armv7l 不通用，换对应包 |
| 预检报不是 root 且没 sudo | 装到 `/opt/rtunnel/*` 并要接管 systemd 时必须 root 或勾 sudo；自定义前缀 + 只装文件可以不用 |
| 写 `/opt` 权限不足 | 目标机 `/opt` 只读，或用了只读文件系统；换前缀或 `--no-units` |
| `install.sh` 退出码 5 | 包校验失败（下载损坏/篡改），重新上传 |
| `install.sh` 退出码 6 | 版本降级被拒；确实要降级加 `--force` |
| 装完说「已启动」但 `systemctl status` 是 failed | 端口被别的进程占着（最常见是旧的 `/tmp` 部署还在跑）：`ss -ltnp \| grep -E ':18443\|:9443'` 看 pid，停掉占用者再 `sudo sh install.sh --restart`。`Type=simple` 下 `systemctl restart` 只要进程 fork 出来就返回 0，旧版安装器会误报成功，1.6.139 起改为「稳定 2s + MainPID 两次一致」 |
| 服务日志 `自签证书生成失败: mkdir admin-tls: Permission denied` | 服务以 `User=rtunnel` 运行，而 unit 的 `WorkingDirectory` 曾是 `@PREFIX@`（root 所有），默认的相对目录 `admin-tls` 建不出来。1.6.142 起：`WorkingDirectory` 改为 `@STATE_DIR@`，且未给 `--admin-tls-dir` 时证书落在库文件旁的 `admin-tls/`。重装即可；也可在 `RELAY_ARGS` 里显式写 `--admin-tls-dir /var/lib/rtunnel/relay/tls` |
| 服务日志只有 `Usage: rtunnel-relay ...` 就退出 1 | unit 的 `ExecStart` 把参数写成 `${RELAY_ARGS}`：systemd 只对 `$VAR` 按空格拆分，`${VAR}` 会整串当成一个 argv。改成 `$RELAY_ARGS` 后 `systemctl daemon-reload && systemctl restart rtunnel-relay`；1.6.140 起模板已改，重装即修 |
| 部署/OTA 报「设备还在跑旧版本」 | 包里的二进制没换上去：`ls -l /opt/rtunnel/agent/bin/rtunnel-agent` 看软链指向；只重启不换文件不会变版本 |
| 部署/OTA 报「root 辅助服务不可用」 | `systemctl status rtunnel-agent-root`；路径权限被改过就重装 agent。补插件不能修这条 |
| 部署/OTA 报「兼容标识不一致」 | 主程序与 root helper 不是同一次安装来的：用同一个包重装 agent；只换其中一个是无效的 |
| 安装后要单独复验 | `sudo sh /opt/rtunnel/agent/install.sh --check`：版本、两条 unit、运行身份、helper 握手一次查完（退出码 7 表示不通过） |
| 服务没起来（`SVC=inactive`） | 容器里没有 systemd：勾「只安装文件」；否则看 `journalctl -u rtunnel-*` |
| 上传失败 | 包超过 `file.max_upload_mb`（默认 32 MiB）或磁盘满；先清理或调大设置 |
| 扫不到主机 | 确认是私有网段、主机确实开着 SSH；没装 nmap 时用内置 TCP 扫描，被防火墙丢包的网段扫不出来；非 22 端口要在「端口」里改 |

## 设备局域网 / nmap / 一键安装

| 现象 | 处理 |
|---|---|
| 设备详情没有「局域网」页签 | 已经退役：局域网拆成 `lan-scan` / `lan-nmap` 两个插件，在「插件」页签里；需要 `device.plugin.read` |
| 「插件未加载（lan-scan）」 | 设备上还没装这两个插件（随包插件随 agent 升级带来，或从插件仓库部署）；装好后自动加载 |
| 扫描没有结果 | 先确认网段是私有 IPv4、端口确实开着；`lan-scan` 只探一个端口，要扫端口/服务用 `lan-nmap` |
| 「设备上没有可用的 nmap」 | 用 apt/opkg/apk 装 nmap 后直接重试，**不用重启 agent**。没 nmap 时 `lan-scan` 的内置 TCP 扫描仍可用 |
| nmap 系统识别失败 | `-O` 需要 root；非 root 会返回权限错误。换「端口/服务」场景，或用 root 跑 agent |
| nmap 超时 | 缩小网段/端口范围、降低 `version_intensity`、提高总超时（上限 300s）；脚本扫描最容易超时 |
| nmap 结果被截断 | 单次结果上限 2MB，改小端口范围或只看 open |
| 接入预检超时 / `peer gone` | 跳板端口没放行（agent 只允许 22 或 `--allow` 里的端口），或目标机 SSH 不可达；先在设备上 `nc host 22` 确认 |
| 一键安装命令 403 | 令牌过期/被停用/不是 `purpose=install`；回「部署 → 一键安装」重新生成 |
| 一键安装 404 取不到包 | 仓库里没有该架构/变体的 agent 包；先上传包，或确认 `uname -m` 归一化后是 `armv7l/aarch64/x86_64` |
| 一键安装跑完版本没变 | `install.sh --start` 只 enable，服务已在跑时不会换二进制；脚本末尾会 restart，若仍旧版看是不是自定义前缀/容器无 systemd |

### 设备一直连不上，日志是 `auth failed: device token required`

设备已经用一键安装登记过 dtk，但现在的启动参数没有 `--dtk-file`（常见于手工改过
`/opt/data/etc/rtunnel-agent.args`）。把 args 恢复成安装脚本写的内容，并确认
`/opt/data/etc/rtunnel-agent.token` 存在且是 0600。

### `device fingerprint mismatch`

设备硬件/系统标识变了（换网卡、重装系统导致 machine-id 变化、克隆镜像），或有人拿同一个
dtk 在另一台机器上冒用。确认是前者后，回管理台重新生成一键安装命令并执行一次（会重新登记
指纹）；后者说明 dtk 泄漏，先删掉「设备令牌」再重装。

### 设备被停用后一直连不上（`device disabled`）

权限页把设备「停用」会立刻踢掉在线连接并拒绝重连。重新启用后设备会按最长 30 秒的退避
自己回来，不用去现场重启；如果 30 秒后仍不在线，看是不是重连的是另一台 relay。

### `device token invalid / disabled`

dtk 被删除/停用，或设备的 `--dtk-file` 丢了。重新生成一键安装命令；已装设备重新执行新命令
即可，配置和文件不会被清掉。注意设备令牌停用后对应设备会立刻掉线，且重连会被拒。

## 管理台

| 现象 | 处理 |
|---|---|
| 打开是空白/404 | 没配 `--admin-docroot` 且二进制不是 embedded 版；用内嵌版或把 `web/dist` 部署过去 |
| 登录后立刻回登录页 | Cookie 被拒：管理台是 HTTPS 自签但浏览器没信任；或系统时间偏差过大 |
| 页面在但接口全 401 | 会话过期（默认 12h）或账号被停用；重新登录 |
| 菜单里没有某个功能 | 当前账号没有对应资源键。让管理员在「权限组」里加，不是页面 bug |
| 改了权限没生效 | 权限只影响新 OPEN，已建立的会话不动；断开重连再看 |
| 告警发了但页面没有 | 告警页读 `alert_events` 表，确认 relay 已升级；webhook 发送结果看 `/api/v1/alerts/status` |

## 设备本地页

| 现象 | 处理 |
|---|---|
| `http://设备:8080/` 打不开 | agent 没加 `--local-web`，或用的是 lite 包（noweb 构建不带页面） |
| 能打开但文件不能写 | `--file-rw` 没开，或配置里 `file_rw` 为 false；本地页只读是默认 |
| 对外打开后写操作失败 | 本地页写操作需要令牌：`/?token=<令牌>` 打开页面或请求带 `X-Rtunnel-Token`；令牌在 `rtunnel-agent.web-token` |
| 服务列表空白 | 设备没有 systemd（`/run/systemd/system` 不存在），或 `sysop-svc` 插件未加载；看插件页签的加载状态与原因 |
| 管理台打开设备页提示 `port not allowed`（403） | 你的账号没有把该端口放进端口范围：给权限组加上（设备页一般是 8080）；super 不受此限 |
| 管理台打开设备页提示 `open failed: port not allowed`（502） | relay 已经把流开到设备，被 agent 的 `--allow` 拒了。本地页自己的监听端口会自动放行，这条说明端口不是 `--local-web` 的那个；核对页面上用的端口和 `--local-web` 是否一致 |

## 其他

| 现象 | 处理 |
|---|---|
| 部署后 `undefined symbol: hv_version` | 用了共享库构建只拷了二进制；改静态构建，或一并部署 `libhv.so` |
| 客户端列表 Shell 没反应 | client 没开 `--allow-shell`，或 devid 不是 `a:<user>` |
| 设备 Web 代理 503 | 并发上限 32，等前一批结束；不支持设备侧 HTTPS |
| 设备时间不对导致证书/令牌异常 | 设备无 RTC 时先同步时间（`ntpd`/手动），证书有效期按设备时钟判断 |
| 插件特权操作报「root 辅助程序不兼容」 | 升级前安装的旧版 sysop 插件仍拿自己的构建期指纹比较 helper，换过 helper 就会这样。插件中心把该插件重新部署到新版（1.2.13+/1.3.8+/1.2.17+ 等会在初始化时从宿主取当前指纹，之后升级 agent/helper 不再需要重装插件） |
