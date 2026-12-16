# 部署手册（本机测试环境）

测试拓扑固定，按本文直接做，**不要用"需要你提供地址/令牌"结束任务**。

| 角色 | 主机 | 方式 |
|---|---|---|
| B：relay + 管理台 | 192.168.1.133 | `guest` 已配免密，`ssh`/`scp` 直连；程序、数据、日志全在 `/tmp/rtunnel`，没有 systemd |
| C：设备 mp135b | 192.168.1.135 | `root` 已配免密；第二台同型号设备 `192.168.1.87` 仍要密码 |

设备地址会变（DHCP）：连不上时先在 B 上查 `device_creds.last_ip`，不要照抄本文的 IP。

```bash
ssh guest@192.168.1.133 "sqlite3 /tmp/rtunnel/admin.db \
  'select devid,hostname,last_ip from device_creds;'"
```

`.87` 这类只开密码认证的设备，密码不在仓库里；先从本机 `/tmp` 的历史部署脚本取连接参数。

直推模式**不需要** `RT` / `ATK`。只有走「上传文件仓库 → 管理台 OTA 分发」时才需要
API Token，见 `../docs/agent/ota.md`。

## 发布规范（新版本只走这一条）

版本号就是 `hv_version()`（pre-commit 自增），三端必须同号。**先发布到仓库，再让目标机从仓库安装**；
顺序固定，不要跳步、不要换着来：

| 步骤 | 命令 |
|---|---|
| 1 提交 | `git commit`（钩子把 `HV_VERSION_PATCH` +1） |
| 2 宿主构建 | 改过 client 控制台先 `(cd rtunnel/relay/admin/web && npm run build:client)`；再 `cmake -S . -B build_static -DRTUNNEL_ADMIN_WEB=ON -DBUILD_SHARED=OFF` → `cmake --build build_static --target rtunnel-relay-embedded rtunnel-client` → `cmake --build build_static --target rtunnel-deploy`（这一步在 `BUILD_SHARED=ON` 的构建里会直接失败） |
| 3 交叉构建 | 改过设备页先 `(cd rtunnel/relay/admin/web && npm run build:local)`；再 `./build_mp135.sh` |
| 4 打包 | `./rtunnel/deploy/build_packages.sh <ver> --arch $(uname -m) --component all`；设备包：ARM 用 `SYSROOT=… RTUNNEL_ARCH=armv7l RTUNNEL_PKG_RUNNER="qemu-arm-static -L $SYSROOT" bash rtunnel/deploy/package_agent.sh <ver>`，本机架构见下方命令（必须指定静态主程序、root helper、client） |
| 5 发布 | `RT=… ATK_FILE=… ./rtunnel/deploy/publish.sh --component relay --version <ver> --arch $(uname -m)`；同法发 `--component agent --variant all --arch armv7l`（client 用 `--component client`） |
| 6 安装 | relay：`rt-bootstrap.sh --component relay --version <ver> --arch … --prefix … [--no-units]`；设备：仅主程序变化用管理台 OTA；helper/unit 有变化时以 root 运行部署页一键安装/SSH 部署重装 |
| 7 验证 | 版本/软链、主 unit 以 `rtunnel` 运行、辅助 unit 以 root 运行且可执行文件所在路径由 root 控制、`--check-helper` / `sysop info.priv=helper`、ESTAB/线程/RSS；relay 再走 `/device/<devid>/<port>/` |

**部署包只发静态单文件，不做动态链接。** 三类包都是这么发的：

| 包 | 形态 |
|---|---|
| relay | `rtunnel-relay-embedded`：前端内嵌，`build/deploy/relay/` 里只有 `bin/rtunnel-relay` 一个可执行文件 |
| agent | lite（不含本地页）/ web（页面内嵌）共用独立 root 辅助程序，均为静态：`build_static/bin/rtunnel-agent{,-noweb,-root}` |
| client | 静态单文件 `build_static/bin/rtunnel-client` |

`BUILD_SHARED=ON` 的产物 `NEEDED libhv.so`、`RUNPATH` 指向构建机，装到目标机上起不来；而且
`--version` 由动态库提供，构建机能过版本自检、设备上失败。所以三道闸门都拦：

1. `cmake --build <shared> --target rtunnel-deploy` 直接失败，并打印静态构建命令（不再「警告后照常生成」）；
2. `build_packages.sh` 对 relay/client 做 `readelf -d` 检查，见到 `libhv.so` 报「不可移植」；
3. `package_agent.sh` 对 agent/client 做同样的检查。

**包内二进制一律 `strip --strip-all`。** Release 构建没有 `-g`，但 `.symtab` 还留着，裸文件里占
10%~16%（relay 7.4 MB、agent 1.6 MB、client 702 KB 都是 strip 之后的）；压缩后只省 3%~4%，
真正在意的是设备上的安装体积。两条打包脚本都会 strip，并在 strip **之后**再跑一次
`--version` 自检（架构检查只看 ELF 头，改坏的头照样能过）。

- `RTUNNEL_PKG_STRIP=0` 保留符号（现场排查用，包会大一点）；
- 交叉编译用 `RTUNNEL_STRIP=<cross>strip`；交叉产物已经 strip 过时会自动跳过（用本机 `strip` 处理
  ARM 文件会报 `Unable to recognise the format`）；
- 回溯不要指望设备上这份：要用**同版本构建树**里带符号的产物来符号化，所以镜像/构建缓存里
  留着对应版本的 `build_static/bin/`。

**第 2、3 步谁先谁后都可以**，但两者写的是不同目录：`rtunnel-deploy` 只写 `relay/`（含它自己的
client），`build_mp135.sh` 只写 `agent/`、`agent-web/`。打包脚本会读 ELF 校验包内二进制架构，
对不上直接失败——以前两个构建共用 `build/deploy/agent`，包里的架构取决于最后跑的是哪一个。

例外只有一种：目标机没有 client、或发布机没有 atk。这时允许 `scp` 包 + `install.sh` 直推，
但同一轮必须补第 5 步，保证仓库里有这个版本，否则新设备和 OTA 拿不到。

## C：设备侧

### 1. 交叉编译 + 打包

```bash
cd <repo 根目录>
# 设备本地页与设备详情共用 DeviceView；改过前端后先生成单文件 HTML
(cd rtunnel/relay/admin/web && npm run build:local)
./build_mp135.sh                      # 产物 build/deploy/agent{,-web}/bin/rtunnel-agent
SYSROOT=/opt/st/myir-yf13x/4.0.4-snapshot/sysroots/cortexa7t2hf-neon-vfpv4-ostl-linux-gnueabi
RTUNNEL_ARCH=armv7l RTUNNEL_PKG_RUNNER="qemu-arm-static -L $SYSROOT" \
    bash rtunnel/deploy/package_agent.sh <版本>
```

`package_agent.sh` 用 qemu 跑目标二进制取 `--version` 自检，所以 `RTUNNEL_PKG_RUNNER`
必须给，否则版本对不上。产物：`build/deploy/packages/rtunnel-agent-{web,lite}-<版本>-armv7l.tar.gz`
（解压目录是 `rtunnel-agent-<版本>-armv7l/`，包内固定 `bin/rtunnel-agent`）。

#### 在宿主机上打本机架构的 agent 包

`build/deploy/agent{,-web}` 是**交叉编译专用暂存区**，宿主构建（`rtunnel-deploy`）不会往里写
agent —— 两边都写会互相覆盖，曾经打出「ARM 包却装着 x86_64 agent」。所以在本机打 x86_64 /
aarch64 包时要把产物显式指过去：

```bash
RTUNNEL_ARCH=$(uname -m) \
RTUNNEL_PKG_AGENT=$PWD/build_static/bin/rtunnel-agent-noweb \
RTUNNEL_PKG_AGENT_WEB=$PWD/build_static/bin/rtunnel-agent \
RTUNNEL_PKG_HELPER=$PWD/build_static/bin/rtunnel-agent-root \
RTUNNEL_PKG_CLIENT=$PWD/build_static/bin/rtunnel-client \
    bash rtunnel/deploy/package_agent.sh <版本>
```

不指的话脚本会明确报错（`架构不匹配: .../rtunnel-agent 是 armv7l，包声明的 RTUNNEL_ARCH 是 x86_64`），
不会静默打出错架构的包。包里的 `rtunnel-client` 会按目标架构在 `agent/bin` 和 `relay/bin`
里各找一次，所以宿主上也能带上同架构的 client；但这两处的 client 也是共享构建，要用
`RTUNNEL_PKG_CLIENT=$PWD/build_static/bin/rtunnel-client` 换成静态的。

**必须用 `build_static`，不能用 `build/bin`。** `build/bin` 是共享构建（`BUILD_SHARED=ON`），
产出的二进制 `NEEDED libhv.so` 且 RPATH 指向构建机的 `build/lib`：

- 设备上没有这个库，agent 直接起不来（`error while loading shared libraries: libhv.so`）；
- 更隐蔽的是 `--version` 由动态库里的 `hv_version()` 提供，在构建机上会打印**当前构建树的版本**，
  所以 `install.sh` 的版本自检在构建机能通过、到设备上就失败。历史上一批 x86_64 包
  （1.4.11–1.4.279）都是这么来的，已清掉。

`package_agent.sh` 现在会拦：发现 `libhv.so` 依赖直接报「不可移植」并给出静态构建命令。
本机没有 `build_static` 时先建一次：

```bash
cmake -S . -B build_static -DBUILD_SHARED=OFF
cmake --build build_static --target rtunnel-agent rtunnel-agent-noweb rtunnel-client -j"$(nproc)"
```

### 2. 推送安装

**首次接入不要用这一步**：设备准入只认 dtk + 指纹，身份参数必须由管理台写入。

- 有 SSH：管理台「部署 → 主机」登记后起作业，作业内部签发 dtk、登记指纹并写
  `/opt/data/etc/rtunnel-agent.{token,args}`（见 `../docs/relay/deploy.md`）。
- 没有 SSH：管理台「部署 → 一键安装」生成 `curl … | sh` 命令，在设备上执行。

这一步只用于**换二进制（升级）**，不改身份参数：

1. sftp 上传 tar.gz 到设备 `/tmp`，比对 sha256
2. 解到 `/tmp/rtunnel-pkg-<版本>`
3. 进解压目录执行 `sudo sh install.sh`（包目录/variant/version 自动识别；已接入设备会自己重启）
4. 需要确认时再 `systemctl restart rtunnel-agent`，一般第 3 步已经重启过

`install.sh` 只在配置不存在时写 `/opt/data/etc/rtunnel-agent.json`，升级不会覆盖现有能力配置；
新版本写入空闲的 A/B 槽（`bin/rtunnel-agent-a|b`），原子切换 `bin/rtunnel-agent` 软链，旧的
版本化二进制会被清理；`state/previous` 记录上一槽，`--rollback` 可退回。启动前它会检查 args 里有没有
`--server` 与 `--dtk-file`，缺了直接报错（不然会装成功但连不上）；全新设备可以用
`sudo sh install.sh --relay HOST:PORT --dtk-file FILE` 就地写入 args 并启动。

设备上已有 `rtunnel-client` 时也可以用它换包（同样是升级，不写身份）：

```bash
RT=https://192.168.1.133:9443 ATK_FILE=/etc/rtunnel/atk \
  ./rt-bootstrap.sh --component agent --variant web --version latest --arch armv7l --restart
```

#### 运行用户与特权（agent 不以 root 跑）

unit 里是 `User=rtunnel`，远程命令和终端就是这个用户的权限。安装时（root）会做四件事：

| 动作 | 为什么 |
|---|---|
| 建系统用户 `rtunnel` | 无登录 shell 的专用账号 |
| `/opt/rtunnel/agent` 归 rtunnel | OTA 要切软链、写 `state/` |
| `/opt/data` 0750 root:rtunnel，`etc/` 归 root 只读 | 运行用户能进、能读 `args`/指纹/令牌，但**不能改这些** |
| `etc/rtunnel-agent.json` 归运行用户 0640 | 唯一可写的一份：relay 下发的能力与 relay 地址要能落盘，否则重启即回退（ack 里 `persisted=false`） |
| `/etc/sudoers.d/rtunnel-agent` | 只放三条：重启自己（免密，OTA 用）、重启/关机（**要密码**） |
| `rtunnel-agent-root.service` | 以 root 常驻，只在 agent 不是 root 时安装；监听 `/run/rtunnel-agent/sysop.sock`（0660 root:rtunnel） |

「系统运维」里需要特权的操作（网口/地址、GPIO、账号锁定、rlimit、core_pattern、防火墙）
由主进程转发给 `rtunnel-agent-root` 执行，**远程命令和终端仍然是 `rtunnel`**。这个辅助进程
只认 sysop 的 op 白名单，不提供 shell/文件/终端；socket 在 agent 的组内可读，所以能拿到
`rtunnel` shell 的人也能调用它（这是有意的：同一台设备上的 shell 权限已高于 sysop）。
不想要这条通路时安装时设 `RTUNNEL_INSTALL_NO_ROOT_HELPER=1`。

`core_pattern` 经辅助进程写入时拒绝任意管道程序（只允许 root 拥有、组/其他不可写的可执行文件），
避免「改 core_pattern → 触发崩溃 → 以 root 执行任意程序」的提权链。

设备指纹在**安装期**由 root 采集一次写到 `/opt/data/etc/rtunnel-agent.fp`
（DMI 是 `0400 root`，降权后读不到；不落盘就会出现「装的时候有 DMI、跑的时候没有」，
AUTH 一直指纹不匹配）。运行时只读这个文件，`arch`/`hostname` 仍取实时值。

降权带来的能力变化：

| 能力 | 变化 |
|---|---|
| 执行命令 / Web 终端 | 以 `rtunnel` 身份执行，读不到仅 root 可读的文件 |
| 系统运维控制 | 经 `rtunnel-agent-root` 以 root 执行；`info.priv` 为 `helper`。辅助服务没装/没起时控制项返回「需要 root 权限」 |
| 服务管理（启停其它服务） | 需要被管服务自己的授权，缺省会失败（`systemctl` 要 root） |
| 电源（重启/关机） | 仍可用，但要输入**该账号的 sudo 密码**（不是 root 密码）；连续 5 次错误冷却 5 分钟 |
| nmap SYN 扫描 | 安装时给 nmap 加了 `cap_net_raw,cap_net_admin` |
| OTA | 只换二进制和软链；**unit 变更（比如加 `User=`）必须走部署页面重装**，OTA 不改 unit |

已按 root 部署过的设备要**用部署页面重装一次**才切换运行用户——OTA 到新版本不改 unit，
仍以 root 运行。

### 3. 验证（必须做，别只看 install 返回 ok）

```bash
readlink /opt/rtunnel/agent/bin/rtunnel-agent        # 指向当前槽位 rtunnel-agent-a|b
/opt/rtunnel/agent/bin/rtunnel-agent --version       # 版本号
systemctl is-active rtunnel-agent                    # active
cat /opt/rtunnel/agent/state/pending                 # 应为 cleared
pid=$(pidof rtunnel-agent); grep -E 'Threads|VmRSS' /proc/$pid/status
ss -tn | grep 18443                                  # 到 relay 的 ESTAB
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:10080/api/v1/health
```

### 4. 回滚

```bash
sh /opt/rtunnel/agent/install.sh --rollback && systemctl restart rtunnel-agent
```

## 容量与系统参数（上千台设备必看）

relay 一条设备一条连接，默认 `ulimit -n 1024` 在第 1025 台就 `accept` 失败。程序启动时会
把软上限抬到硬上限，并打印实际值：

```
[relay] fd limit raised 1024 -> 1048576
```

硬上限不够时（systemd 默认 `LimitNOFILE=1024`）必须显式放开，否则只能连到 1024 台：

```ini
# /etc/systemd/system/rtunnel-relay.service.d/limits.conf
[Service]
LimitNOFILE=262144
```

无 systemd（`/tmp` 手工部署）时写进 `restart.sh` 的启动环境或 `limits.conf`：

```bash
ulimit -n 262144   # 启动前；cron @reboot 那一行也要加
```

重连风暴还要看内核排队参数。relay 每次监听可读最多收 128 个连接（库里 `HIO_ACCEPT_BATCH`），
超过 `somaxconn` 的 SYN 会被内核丢掉，表现是设备侧「连接超时」：

```bash
sysctl -w net.core.somaxconn=65535
sysctl -w net.ipv4.tcp_max_syn_backlog=65535
```

实测（本机 loopback，假 agent 只做 HELLO/AUTH/PING）：

| 设备数 | 建连耗时 | relay RSS | 备注 |
|---|---|---|---|
| 1 万 | ~2s | ~40 MB | 单进程客户端即可压满 |
| 10 万 | ~15s | ~275 MB | 需 `--batch` 限制在途握手，否则 SYN 被丢 |

压测脚本：`python3 rtunnel/tests/load_agent.py --devices 100000 --db <admin.db> --port <relay> --batch 350 --hold 45`。
注意它要求 relay 用空库启动（脚本会自行登记设备凭据）。

**停服要留够时间**：连接是全量逐条收尾的（每条要结算用量、写审计、清缓存），10 万连接
实测 SIGTERM 到退出约 70s。`restart.sh` 默认只等 15s 就 `kill -9`，大规模下会把最后一段
用量截断，需要调大：

```bash
RTUNNEL_RELAY_STOP_WAIT=120 ./restart.sh --prefix ... --log ...
```

## B：relay 侧

二进制必须是**静态构建**（`build_static`）：共享库版本只拷二进制会报
`undefined symbol: hv_version`。

推荐用内嵌前端的单二进制（前端编进可执行文件，换 relay 不会再出现“页面还是旧的”）：

```bash
cd <repo 根目录>
cmake -S . -B build_static -DRTUNNEL_ADMIN_WEB=ON -DBUILD_SHARED=OFF
cmake --build build_static --target rtunnel-relay-embedded rtunnel-agent rtunnel-client -j8

# 只要数据面（压测/无管理台）：-DRTUNNEL_ADMIN=OFF 后编 rtunnel-relay，
# 产物不含管理面源码与 SQLite/HTTP 依赖，带 --admin* 启动会直接报错。
cmake --build build_static --target rtunnel-deploy -j8     # 组装 build/deploy
```

### 方式 A：部署包 + client 自举（推荐，可复现）

```bash
# 1) 打包：relay/client 统一入口；agent 要单独打，且必须指到宿主产物
#    （build/deploy/agent 是交叉专用暂存区，宿主构建不往里写 agent）
./rtunnel/deploy/build_packages.sh <版本> --arch $(uname -m)
RTUNNEL_ARCH=$(uname -m) \
RTUNNEL_PKG_AGENT=$PWD/build_static/bin/rtunnel-agent-noweb \
RTUNNEL_PKG_AGENT_WEB=$PWD/build_static/bin/rtunnel-agent \
    ./rtunnel/deploy/package_agent.sh <版本>

# 2) 发布到文件仓库（幂等，可重复执行）
RT=https://192.168.1.133:9443 ATK_FILE=/etc/rtunnel/atk \
  ./rtunnel/deploy/publish.sh --component all --version <版本> --arch $(uname -m)

# 3) 目标机自举（需要在机器上已有 rtunnel-client；首次 scp 这一个文件即可）
RT=https://192.168.1.133:9443 ATK_FILE=/etc/rtunnel/atk \
  ./rt-bootstrap.sh --component relay --version latest --arch $(uname -m) --start
```

`/etc/rtunnel/atk` 是发布/下载共用的 atk- 令牌文件（0600，第一行）。发布机需要 `repo.write`，
目标机只需要 `repo.read`。

拿到 tar.gz 也能直接装：拷到目标机解压，进目录 `sudo sh install.sh`（零参数，包目录/版本/架构
自己识别）。已有 `/etc/rtunnel/relay.env` 的机器装完会自动重启；首次安装只落文件，改完
`--admin-token` 后再 `sudo sh install.sh --start`。`client` 同理（没有常驻服务，装完就结束）。

仓库位置：

```
<admin-file-dir>/packages/relay/<ver>/<arch>/rtunnel-relay-<ver>-<arch>.tar.gz
<admin-file-dir>/packages/relay/latest/<arch>.json      # {"version","file","sha256"}
```

### 方式 B：无 systemd（容器 / `/tmp` 手工部署，B 机器就是这种）

没有 systemd 时 `install.sh --no-units` 只装文件，启动交给包内的 `restart.sh`。
以 B（`guest@192.168.1.133`，前缀 `/tmp/rtunnel/relay`）为例，完整可复现流程：

```bash
# 0) 本机构建 + 打包（内嵌前端版）
cmake -S . -B build_static -DRTUNNEL_ADMIN_WEB=ON -DBUILD_SHARED=OFF
cmake --build build_static --target rtunnel-relay-embedded rtunnel-client -j8
cmake --build build_static --target rtunnel-deploy -j8
./rtunnel/deploy/build_packages.sh <版本> --arch x86_64

# 1) 首次：只需要把一个 rtunnel-client 放进目标机
scp rtunnel-client-<版本>-x86_64.tar.gz guest@B:/tmp/
# 解出 bin/rtunnel-client，写 /tmp/rtpkg/tok2（atk-，0600）

# 2) 发布（在目标机本地执行，走 127.0.0.1，避免自签证书）
RT=https://127.0.0.1:9443 ATK_FILE=/tmp/rtpkg/tok2 \
  RTUNNEL_CLIENT=/tmp/rtpkg/bin/rtunnel-client \
  ./publish.sh --component relay --version <版本> --arch x86_64 --dir /tmp/rtpkg --insecure

# 3) 自举安装（无 systemd）
RTUNNEL_CLIENT=/tmp/rtpkg/bin/rtunnel-client ./rt-bootstrap.sh \
  --component relay --version latest --arch x86_64 \
  --prefix /tmp/rtunnel/relay --no-units \
  --rt https://127.0.0.1:9443 --atk-file /tmp/rtpkg/tok2 --insecure

# 4) 参数文件：$PREFIX/etc/relay.env（RELAY_ARGS="..."），内嵌版不要 --admin-docroot
cat > /tmp/rtunnel/relay/etc/relay.env <<'EOF'
RELAY_ARGS="--host 0.0.0.0 --port 18443 --admin 0.0.0.0:9443 \
--admin-token <token> --admin-db /tmp/rtunnel/admin.db \
--admin-ca-cert /tmp/rtunnel/admin/ca.crt --admin-ca-key /tmp/rtunnel/admin/ca.key \
--admin-cert-dir /tmp/rtunnel/admin/certs --admin-file-dir /tmp/rtunnel/admin/files \
--verbose --admin-tls-selfsigned"
EOF

# 5) 启动/重启（同一命令，可重复执行）
/tmp/rtunnel/relay/restart.sh --prefix /tmp/rtunnel/relay --log /tmp/rtunnel/relay.log

# 6) 开机自启 + 存活看护（无 systemd 时唯一可靠的方式）
/tmp/rtunnel/relay/install-boot.sh --prefix /tmp/rtunnel/relay --log /tmp/rtunnel/relay.log
```

`restart.sh` 的规则：`pidof rtunnel-relay` 找进程（不用路径匹配，兼容相对/绝对路径启动）→
SIGTERM 等最多 15s 让 drain 完成 → `nohup $PREFIX/bin/rtunnel-relay $RELAY_ARGS` →
等 2s 检查端口；启动前会把参数文件（含 `--admin-token`）改成 0600。
退出码 3 启动失败、4 端口未监听。

`install-boot.sh` 给**当前用户**装两条 crontab：`@reboot` 启动、`*/5` 分钟进程不在就拉起；
重复执行只替换自己的标记行。`--print` 只打印不落盘，`--remove` 移除。
`install.sh --boot` 会在安装时一并调用它（`rt-bootstrap.sh --boot` 可透传）。

验证：

```bash
/tmp/rtunnel/relay/bin/rtunnel-relay --version      # 与包版本一致
/tmp/rtunnel/relay/install.sh --status              # current / previous
curl -sk -o /dev/null -w '%{http_code}\n' https://127.0.0.1:9443/   # 内嵌前端 200
ss -ltn | grep -E ':18443|:9443'
curl -sk -H "Authorization: Bearer $ATK" https://127.0.0.1:9443/api/v1/agents
```

回滚：`/tmp/rtunnel/relay/install.sh --rollback --prefix /tmp/rtunnel/relay`，再跑一次
`restart.sh`（`--rollback` 只切软链，不启动进程）。

#### 机器重启后恢复

B 机器把**二进制、`admin.db`、CA、文件仓库、日志**全放在 `/tmp`，重启即全丢（crontab 还在，
但指向的文件没了，`*/5` 那行会一直失败）。设备侧不受影响：agent、令牌、插件都装在
`/opt/...`，重连即恢复在线，**不需要重装 agent**。

按上面 0–6 步重建 relay 后，`admin.db` 是新库，设备会报 `device not registered`。
设备上的 dtk 仍在 `/opt/data/etc/rtunnel-agent.token`，把它连同 `.fp` 重新登记进新库即可
（令牌不换，设备不用动）：

```bash
# 在设备上取（root）：dtk 与指纹分量
cat /opt/data/etc/rtunnel-agent.token       # dtk-...
cat /opt/data/etc/rtunnel-agent.fp          # {"machine_id":...,"mac":...,...}
```

指纹哈希就是 `sha256("fp1\nmachine_id=..\nproduct_uuid=..\nboard_serial=..\nproduct_serial=..\nmac=..\n")`，
各分量按 `device_fp.cpp` 的 `normalize`（保留 `alnum . _ : / -`、转小写）后再去掉 MAC 里的 `:`/`-`。
拿不到 `admin.db` 里的旧值时，用这段 Python 生成登记 SQL：

```python
import hashlib, json, time
fp = json.load(open('/tmp/rtunnel-agent.fp'))            # 设备上取回来
dtk = open('/tmp/rtunnel-agent.token').read().strip()
def norm(v):
    out = []
    for c in v:
        if c.isalnum() or c in '._:/-':
            out.append(c.lower())
            if len(out) >= 128: break
    return ''.join(out)
canon = "fp1\nmachine_id=%s\nproduct_uuid=%s\nboard_serial=%s\nproduct_serial=%s\nmac=%s\n" % (
    norm(fp.get('machine_id','')), norm(fp.get('product_uuid','')),
    norm(fp.get('board_serial','')), norm(fp.get('product_serial','')),
    norm(fp.get('mac','')).replace(':','').replace('-',''))
h, fph = hashlib.sha256(dtk.encode()).hexdigest(), hashlib.sha256(canon.encode()).hexdigest()
now = int(time.time()*1000)
print("INSERT INTO admin_tokens(user_id,username,name,token_hash,token_prefix,status,expires_at_ms,created_by,created_ms,purpose)"
      f" VALUES(1,'device','{fp.get('hostname','')}','{h}','{dtk[:12]}…','active',0,'recover',{now},'device');")
print("INSERT INTO device_creds(devid,dtk_id,fingerprint,arch,hostname,fp_source,registered_ms,bound_ms)"
      f" SELECT '{devid}',id,'{fph}','{fp.get('arch','')}','{fp.get('hostname','')}','machine-id+mac',{now},{now}"
      f" FROM admin_tokens WHERE token_hash='{h}';")
```

`devid` 取设备 `args` 里的 `--devid`；SQL 用 `sqlite3 /tmp/rtunnel/admin.db` 执行，然后
`systemctl restart rtunnel-agent`（设备侧）让它立刻重连，不必等退避。

一并丢失的还有**部署主机登记**（`deploy_hosts`）：需要重新登记后才能用 SSH 部署作业，
否则只能直推。

管理台前端不需要单独部署：内嵌版已经把 `web/dist` 编进二进制，误加 `--admin-docroot`
会以磁盘为准，反而可能盖掉新前端。

### 文件仓库（OTA 分发用）

统一用 `publish.sh`：它调用 `rtunnel-client repo` 直传，不依赖 curl，按 sha256 幂等跳过。

```bash
RT=https://192.168.1.133:9443 ATK_FILE=/etc/rtunnel/atk \
  ./rtunnel/deploy/publish.sh --component agent --variant web \
    --version <版本> --arch armv7l --insecure
```

上传单文件受 `file.max_upload_mb`（默认 32 MiB）限制；包更大时先在「系统设置」调大。

### 插件仓库（插件包发布）

插件和 agent/relay 一样走 ATK 一键发布，不需要管理台账号密码：

```bash
RT=https://192.168.1.133:9443 ATK_FILE=/etc/rtunnel/atk \
  ./rtunnel/deploy/publish_plugins.sh --arch x86_64

# 只发几个 / 覆盖版本 / 发完直接推到设备
RT=... ATK_FILE=... ./rtunnel/deploy/publish_plugins.sh --arch armv7l \
  --ids sysop-host,sysinfo-net --version 1.2.0 --deploy board01,board02

# 令牌也可以直接写进命令（和 rtunnel-client 一样）：
RT=... ./rtunnel/deploy/publish_plugins.sh --atk atk-xxxx --arch x86_64
```

脚本只是 `rtunnel-client plugin publish` 的薄壳：按架构默认取
`build/deploy/plugins-<arch>/plugins`（`build_plugins.sh` 的统一产物），分片上传 `.so`
到 `plugins/_incoming/`、再 `commit` 入库、可选 `deploy`；`plugin.json`、`README.md`
和 `<id>-<ver>-<arch>.tar.gz` 由 relay 生成，不要手工拼目录。ATK 只需要
`plugin.write`（上传/入库/部署统一走插件专用接口，不再需要 `repo.write`）。
同一套能力也可以直接用 client：

```bash
rtunnel-client plugin list --rt "$RT" --atk-file "$ATK_FILE"
rtunnel-client plugin publish --build-dir build/deploy/plugins-x86_64 --arch x86_64   --rt "$RT" --atk-file "$ATK_FILE" [--deploy devid1,devid2]
rtunnel-client plugin deploy --id sysinfo-metrics --devices devid --rt "$RT" --atk-file "$ATK_FILE"
rtunnel-client plugin jobs --rt "$RT" --atk-file "$ATK_FILE"
```

## 部署成功了但设备一直离线

管理台的「一键安装」在作业日志里已经确认过设备上线（`[验证] 设备已上线`），所以出现
「作业 success、设备列表离线」基本只有两种情况：设备之后自己掉了，或者用了旧版本 relay
（旧版只检查 `systemctl is-active`，AUTH 被拒也算成功）。

设备侧 AUTH 被拒时，relay 日志里是：

```
device auth rejected: <devid> (device fingerprint mismatch)
```

指纹在**安装期**由 root 采集一次写到 `/opt/data/etc/rtunnel-agent.fp`：DMI 三项是 `0400 root`，
agent 运行时以 `rtunnel` 身份读不到，所以运行期只读这个文件。换网卡、重装系统或克隆镜像会让
硬件分量变化，必须重跑一键安装刷新指纹；部署作业里的 `--print-fingerprint` 也走 sudo。

排查顺序：

1. `ssh <host> "systemctl status rtunnel-agent"` —— active 只说明进程在，不代表连上了；
2. relay 日志搜 `device auth rejected`，看具体原因（fingerprint mismatch / device disabled / invalid token）；
3. 指纹不一致就重跑一次一键安装（会用 root 重新登记）；
4. 设备被停用（`device disabled`）去「权限 → 设备」把它启用。

## 部署后怎么报

只报结论：版本、服务状态、隧道是否 ESTAB、线程/RSS。不要贴复述性的清单，
不要解释本来就在机器上的路径。没有实际执行就说没执行，不要用"需要你提供……"兜底。
