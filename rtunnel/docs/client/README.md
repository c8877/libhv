# client（A）

开发者侧的进程。连 relay，用 `rtk-` 令牌认证，在本地提供 SOCKS5 或端口映射；
也可以直接开一个到设备的 shell，或读写管理台文件仓库。

## 运行

```bash
# SOCKS5（最常用）
build/bin/rtunnel-client --server 192.168.1.133 --port 18443 --token rtk-... \
    --socks5 127.0.0.1:1080

# 端口映射（不需要 SOCKS5 客户端）
build/bin/rtunnel-client --server 192.168.1.133 --port 18443 --token rtk-... \
    --forward 127.0.0.1:16022=board01:22

# 只开 shell，不占本地端口
build/bin/rtunnel-client --server 192.168.1.133 --port 18443 --token rtk-... \
    shell board01

# 读写文件仓库（HTTPS + atk-，不走隧道）
RT=https://relay:9443 ATK_FILE=/etc/rtunnel/atk \
    build/bin/rtunnel-client repo ls /packages/agent
```

`--socks5` **可以省略**：省略时只做 `--forward` / `shell`，不会再默认占用 1080。

端口别混：`18443` 是 relay 的**隧道端口**（部署包默认值），`9443` 是管理台的 **HTTPS 网页端口**。
客户端连 9443 会在握手阶段被断开。用本地控制台时「relay 地址」要填 `host:18443`，
比如 `192.168.1.133:18443`；留空不会退回本机，必须显式填写。

SOCKS5 的 host 就是 **devid**（不解析 DNS）：域名形式（ATYP=3）和 IPv4 字面量（ATYP=1）
都支持，所以 devid 直接写成 `192.168.1.64` 时 `curl --socks5 127.0.0.1:1080 http://192.168.1.64:8080`
也能用。devid 字符集 `A-Za-z0-9._-`，最长 64，不再要求字母开头。

SOCKS5 方式的 `~/.ssh/config`：

```sshconfig
Host PILE-000123
    HostName PILE-000123
    User root
    ProxyCommand nc -X 5 -x 127.0.0.1:1080 %h %p
    HostKeyAlias %h
```

端口映射方式：

```sshconfig
Host pile
    HostName 127.0.0.1
    Port 16022
    User root
    HostKeyAlias PILE-000123
```

## 参数

| 参数 | 说明 |
|---|---|
| `--server/--port --token` | relay 地址与 `rtk-` 令牌（身份由令牌决定）；`--server` 可重复或逗号分隔（最多 8 个，自动切换）；未显式传时读取配置库 |
| `--db PATH` | 配置库路径，默认 `~/.rtunnel/client.db` |
| `--socks5 HOST:PORT` / `unix:PATH` | 本地 SOCKS5 入口；可省略 |
| `--forward 127.0.0.1:16022=devid:22` | 本地端口映射，可多次 |
| `--tty devid:/dev/ttyUSB0@115200,8N1:/tmp/link` | 把设备串口映射成本地 PTY；最后一段是可选的软链路径 |
| `--web 127.0.0.1:8081` | 启动本地控制台；只写端口时监听 `127.0.0.1` |
| `--web-token TOKEN` | 控制台访问令牌；监听非回环地址时必填 |
| `--allow-shell` | 允许 relay 通知本机按需拉起 agent（默认关） |
| `--agent-path` / `--agent-idle` | agent 路径 / 空闲自退秒数（默认 15） |
| `--tls-ca/--tls-cert/--tls-key/--tls-sni` | TLS / mTLS |
| `shell <devid>` | 本机终端直连设备免密 shell |
| `repo <mkdir\|put\|get\|stat\|ls\|rm>` | 直接读写文件仓库（HTTPS + atk-）；`put/get` 支持断点续传，`get` 落盘后校验 sha256 |
| `--version` | 版本号（打包/自举/安装自检都用它） |

## 按需 shell（管理台「客户端」列表的 Shell 按钮）

client 加 `--allow-shell`（默认关）后：

1. 管理台「客户端」点 Shell，admin 对 `a:<user>` 发 `OPEN_SHELL`；
2. relay 发现 `a:<user>` 未注册且该 user 的 client 在线，下发 `SPAWN_AGENT`，挂起 OPEN（10s 超时）；
3. client 在本机 `fork/exec` 同目录的 `rtunnel-agent`（`--agent-path` 可指定），
   以 `a:<user>` 注册；relay 把挂起的 OPEN 转给这个 agent；
4. 无会话空闲 `--agent-idle` 秒（默认 15）后 agent 自退，client 退出时也会回收。

client 只做“拉起/回收”，shell 逻辑完全复用 agent；relay 只多一个挂起状态和新控制帧，
不在 A-B 连接上叠双角色。

## 本地控制台

安装包里带了一键启动脚本 `bin/rtunnel-client-web`（装完在 `/usr/local/bin/rtunnel-client-web`），
默认监听 `0.0.0.0:15111`，首次运行生成 32 位随机 `--web-token` 并写到 `<prefix>/etc/web-token`（0600），
重启复用同一个令牌：

```bash
rtunnel-client-web              # http://<本机IP>:15111/?token=<令牌>
rtunnel-client-web --log-level debug   # 其余参数原样传给 rtunnel-client
```

可覆盖的默认值：`RTUNNEL_WEB_ADDR`（监听地址）、`RTUNNEL_WEB_TOKEN`（指定令牌，不落盘）、
`RTUNNEL_WEB_TOKEN_FILE`（令牌文件路径）；自己传 `--web` / `--web-token` 时以传入的为准。
监听非回环地址时 client 强制要求令牌，脚本默认就补齐，不需要记参数。

也可以直接手起控制台：

```bash
# 首次没有令牌也可以先起控制台
build/bin/rtunnel-client --web 127.0.0.1:8081

# 浏览器打开 http://127.0.0.1:8081（页面名 rtunnel-client-admin），
# 在「连接与鉴权」里填 relay 与 rtk- 令牌
```

连接地址和令牌保存在 `~/.rtunnel/client.db`（SQLite，目录 0700、文件 0600），
之后可直接启动：

```bash
build/bin/rtunnel-client --web 127.0.0.1:8081
```

命令行显式传入的 `--token/--server/--port/--socks5/--forward/--tty` 只覆盖本次运行，
不会被写回配置库；界面里保存/增删的配置才落库。SOCKS5、端口映射、串口转发也会随界面操作
自动保存，重启后恢复。

配置库有三张表：`settings(key,value)`、`forwards(...)` 和 `devices(devid,name,note,last_seen,last_ip,prefs,saved_at)`。
`devices` 存收藏设备和每台设备上次用的参数（目标端口、本机端口、串口/波特率/本地链接等），
重新进入设备页会直接回填。令牌是明文存储，依赖目录/文件权限保护；多人共用的机器上不要把
配置库放到共享目录。`--db PATH` 可以换位置。

串口会话可以多路，每路一个本地 PTY：

- `GET /api/v1/status` 的 `ttys` 数组返回全部会话（sid、设备、路径、模式、本地链接、PTY、
  收发字节）；`tty` 字段保留第一条，兼容旧调用。
- 打开：`POST /api/v1/tty`，body 为 `devid/path/baud/data_bits/parity/stop_bits/link`，
  可选 `monitor`（只读监听）和 `takeover`（强制接管，需要 `device.tty.write`）。
- 同一路径同时只能有一个读写 owner：本机会先拦下重复普通打开；别的客户端占用时 agent 回
  `OPEN_FAIL(TARGET_REFUSED, "tty busy…")`，控制台把失败原因提示出来，不会出现「显示成功但没会话」。
- 只读监听挂到现有 owner 上收同一份数据，写方向丢弃；owner 关闭时监听会话一并结束。
  强制接管会先断开该路径上的读写会话（及其监听），再独占打开。
- 关闭：`POST /api/v1/tty?action=close`，body 传 `sid`，或 `devid/path/monitor`。
  关闭会删除本地链接；断线重连后按 `settings.tty` 里记录的会话列表自动恢复。

控制台前端与管理台、设备本地页共用 Vue 3 + Element Plus，源码在
`rtunnel/relay/admin/web/src/client`；构建成单文件后内嵌进客户端二进制：

```bash
cd rtunnel/relay/admin/web
npm run build:client   # → rtunnel/client/web/index.html（构建产物，不要手改）
```

改完控制台跑 `npm run check:ui`，再跑 `rtunnel/tests/ui/run-ui.sh client/web`。

页面由 client 内置，左侧导航是「设备 / 通道 / 设置」。核心模型是**通道**：
一条通道 = 本机端点 ↔ 设备资源，一个通道对应一条 RTNP 流。

- **设备**：从 relay 拉取当前接入账号权限组可见的在线设备（搜索、按在线/已收藏过滤），
  点进设备详情。收藏的设备会写入 `client.db`，离线后仍能在列表里看到并按上次参数预填。
- **设备详情**：展示 agent 上报的 sysinfo、能力位和这台设备上的权限；端口、串口、
  SOCKS5、设备本地页都绑定当前设备，目标端口/串口路径直接来自 relay 返回的能力与 ACL，
  不用手抄。添加映射或打开串口后会把参数记到 `client.db`，下次进入自动带出。
- **通道**：端口通道（本机 `127.0.0.1:PORT` → 设备某个 TCP 端口，设备本地页也是这种）、
  串口通道（本地 PTY ↔ 设备 `/dev/tty*`）、整机网络（SOCKS5，目标写成 `<devid>:<port>`）。
  端口通道表格显示资源、本机端点、活动连接数、收发与存活时间，可复制端点、直接开浏览器、关闭；
  「建立通道」按设备能力列出可用端口，自动挑一个没被占用的本地端口。
- **设置**：relay 地址/令牌、连接状态、SOCKS5 开关。

设备列表依赖 relay 的协议 v2（`DEVICE_LIST_REQ`）；旧 relay 会在页面提示升级 relay，
不会把连接打掉。改动只作用于当前进程，不写回命令行参数；重启 client 后恢复到启动时的配置。

- **监听范围**：默认只监听回环地址。显式监听 `0.0.0.0` 等非回环地址时必须设置
  `--web-token`，否则拒绝启动。设置令牌后访问 `http://HOST:8081/?token=TOKEN`，
  页面会把令牌存进 sessionStorage 并放进 `X-Rtunnel-Token` 请求头。
- **接口**：`GET /api/v1/status`、`GET /api/v1/devices`、`GET /api/v1/device?devid=...`、
  `POST /api/v1/devices`（`action=refresh|save|prefs|delete`）、`POST /api/v1/connection`、
  `POST /api/v1/socks`、`POST /api/v1/forward`、`POST /api/v1/tty?action=open|close`、
  `POST /api/v1/channel?action=close`（统一关闭：body 带 `kind` 与 `listen_port` / `sid`）、
  `POST /api/v1/child`、`GET /api/v1/health`。
  `GET /api/v1/status` 里的 `channels` 是页面用的统一通道列表（`kind=port|serial|net`）。
  写请求要求 `Content-Type: application/json`，浏览器跨站请求还会校验 `Origin` 与 `Host` 一致。
- **串口不是真 UART**：波特率等参数只在打开时传给 agent；本地工具修改 termios 不会同步到
  设备，调制解调器控制线、break、RS485 和硬件流控均不可用。断线重连后 PTY 会重建并更新软链，
  已经打开旧 fd 的工具需要重新打开路径。
- **端口映射删除**只关闭监听，不断开已经建立的连接。运行时最多 8 条，且监听端口不能重复。

## 多 relay

```bash
build/bin/rtunnel-client --server r1.example.com --server r2.example.com --port 18443 \
    --token rtk-... --socks5 127.0.0.1:1080
```

顺序即优先级，连上后保持（sticky）。按需 agent 继承完整地址列表；切到新 relay 时会停掉
旧 relay 上的随需 agent。详见 [`../relay/README.md`](../relay/README.md#多-relay-与故障切换)。

## 注意

- 令牌必须是 `rtk-`（`atk-` 不能用于数据面）；令牌停用/过期/归属账号停用都会拒绝上线。
- 权限来自权限组：没有该设备或该端口的授权会收到 `OPEN_FAIL: acl denied`。
- 本地 1080 被占时报 `bind: Address already in use`，换端口或省略 `--socks5`。
- 构建如果是共享库版本，部署时别忘了 `libhv.so`，否则报 `undefined symbol: hv_version`。
