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
| 2 前端 | 改过管理台先 `(cd rtunnel/relay/admin/web && npm run build)`；改过 client 控制台跑 `npm run build:client`；改过设备本地页跑 `npm run build:local` |
| 3 构建+打包 | `./rtunnel/deploy/build.sh --component all --arch <x86_64|armv7l> --build-type <release|debug> --link <static|dynamic>`；默认 release+static 的 x86_64 沿用 `build_static`，armv7l 沿用 `build_mp135`，其他维度在 `build/rtunnel-<arch>-<build>-<link>`；`all`/`agent` 同时把 agent 插件暂存到 `build/deploy/plugins-agent-<arch>/`，只编插件用 `--component plugin --kind <agent|relay|client>` |
| 4 发布 | `RT=… ATK_FILE=… ./rtunnel/deploy/publish.sh --component all --version <ver> --arch <arch> --build-type <build> --link <link>`；`all` 同时发布已构建的插件（也可 `--component plugin` / `publish_plugins.sh` 单独发，插件版本取各 `plugin.json`） |
| 5 安装 | relay：`rt-bootstrap.sh --component relay --version latest --arch <arch> --build-type <build> --link <link> --prefix … [--no-units]`；设备：仅主程序变化用管理台 OTA；helper/unit 有变化时以 root 运行部署页一键安装/SSH 部署重装 |
| 6 验证 | 版本/软链、主 unit 以 `rtunnel` 运行、辅助 unit 以 root 运行且可执行文件所在路径由 root 控制、`--check-helper` / `sysop info.priv=helper`、ESTAB/线程/RSS；relay 再走 `/device/<devid>/<port>/` |

### 构建维度与包命名

统一入口 `rtunnel/deploy/build.sh` 覆盖三个维度：

| 维度 | 取值 | 说明 |
|---|---|---|
| 芯片架构 | `x86_64` / `armv7l` | armv7l 用 `cmake/mp135.toolchain.cmake` 交叉编译，打包自检用 qemu |
| 构建形态 | `debug` / `release` | release 默认开 section GC |
| 链接类型 | `static` / `dynamic` | static：`libhv.a` 链进可执行文件，单文件运行<br>dynamic：可执行文件 `NEEDED libhv.so`，包内带 `lib/libhv.so`，RPATH=`$ORIGIN/../lib` |
| agent 变体 | `lite` / `web` | lite 不含本地页，web 内嵌本地页；共用日志与 root helper |
| 插件（component=plugin） | 独立分发 | `build.sh --component plugin --kind <agent|relay|client> --arch <arch>` 编译 `rtunnel-plugins-<kind>` 并校验/暂存到 `build/deploy/plugins-<kind>-<arch>/`（含 `manifest.json`，包装 `plugins/<kind>/<id>/`）；版本取各 `plugin.json`，不随 rtunnel 版本号，也没有 debug/release、static/dynamic 维度（插件禁止依赖 `libhv.so`） |

包名（也是解压后的顶层目录名）：

```
rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz
例：rtunnel-relay-x86_64-release-1.6.210.tar.gz
    rtunnel-agent-web-x86_64-release-1.6.210.tar.gz
    rtunnel-agent-lite-armv7l-release-dynamic-1.6.210.tar.gz
    rtunnel-client-x86_64-debug-1.6.210.tar.gz
```

静态是默认形态，不追加链接标记；动态追加 `-dynamic` 避免同名覆盖。`manifest.json` 记录
`build_type` / `link_type` / `variant` / `arch` / `version`，`install.sh` 零参数安装时会安装
包内 `lib/libhv.so` 到 `<prefix>/lib/`（静态包无 `lib/`，该步为空操作），relay 自更新也会原子更新该库。
管理面选包在同版本下优先 `release` 再 `static`。

| 包 | 内容 |
|---|---|
| relay | `rtunnel-relay-embedded`（前端内嵌）+ 自举 client；dynamic 带 `lib/libhv.so` |
| agent | lite/web 两包，带 `rtunnel-agent-root`、随包插件；dynamic 带 `lib/libhv.so`（**不带** `rtunnel-client`/`rt-bootstrap.sh`：升级走 agent 自升级，首次接入走一键安装脚本） |
| client | `rtunnel-client` + Web 启动脚本；dynamic 带 `lib/libhv.so` |

**打包前的硬检查**（`deploy/lib/package_common.sh` 的 `pkg_check_link`）：static 包内可执行文件
不得 `NEEDED libhv.so`；dynamic 必须 `NEEDED libhv.so` 且 RPATH/RUNPATH 包含 `$ORIGIN/../lib`，
并核对随包 `libhv.so` 架构与目标一致；root helper 与插件不链接 libhv，只校验架构/导出符号。
架构不匹配、版本自检不一致、file strip 失败都直接退出 1，不产出半截包。

**包内二进制一律 `strip --strip-all`。** Release 构建没有 `-g`，但 `.symtab` 还留着，裸文件里占
10%~16%（relay 7.4 MB、agent 1.6 MB、client 702 KB 都是 strip 之后的）；压缩后只省 3%~4%，
真正在意的是设备上的安装体积。打包脚本 strip 后会再跑一次 `--version` 自检（架构检查只看 ELF 头，
改坏的头照样能过）。

- `RTUNNEL_PKG_STRIP=0` 保留符号（现场排查用，包会大一点）；dynamic 的 `libhv.so` 用 `--strip-unneeded`；
- 交叉编译用工具链自带的 strip（`build.sh --arch armv7l` 会自动设置）；已 strip 过会自动跳过；
- 回溯不要指望设备上这份：要用**同版本构建树**里带符号的产物来符号化（release+static 是
  `build_static/bin/`，其他维度在各自构建目录下）。

跨架构/跨链接形态的构建目录互相独立；`build.sh` 只写当前维度的构建目录和 `build/deploy/packages`，
不会把另一个架构的产物覆盖进包里。`build_mp135.sh` 是 `build.sh --component all --arch armv7l
--build-type release --link static` 的兼容快捷方式。

例外只有一种：目标机没有 client、或发布机没有 atk。这时允许 `scp` 包 + `install.sh` 直推，
但同一轮必须补第 4 步，保证仓库里有这个版本，否则新设备和 OTA 拿不到。

## C：设备侧

### 1. 交叉编译 + 打包

```bash
cd <repo 根目录>
# 设备本地页与设备详情共用 DeviceView；改过前端后先生成单文件 HTML
(cd rtunnel/relay/admin/web && npm run build:local)
# 统一入口：交叉编译 + 插件 + 打包 + qemu 版本自检一步完成
./rtunnel/deploy/build.sh --component agent --arch armv7l --build-type release --link static
```

`build.sh` 会按 `mp135.toolchain.cmake` 交叉编译，自动设置 qemu 自检（`qemu-arm-static -L <sysroot>`）
和工具链 strip，产物：`build/deploy/packages/rtunnel-agent-{lite,web}-armv7l-release-<版本>.tar.gz`
（dynamic 追加 `-dynamic`，包内 `lib/libhv.so`；解压目录与包名一致，包内固定 `bin/rtunnel-agent`）。
只编不打包加 `--no-package`；`build_mp135.sh` 等价于 `--component all --arch armv7l
--build-type release --link static`。

#### 在宿主机上打本机架构的 agent 包

统一用 `build.sh --component agent --arch $(uname -m) --build-type release --link static`
（或 `--link dynamic`），默认产物在 `build_static/bin/`，不再依赖 `build/deploy/agent` 这个
交叉专用暂存区。如果已有产物单独打包（`build_packages.sh --component agent` 或兼容入口
`package_agent.sh`），用 `RTUNNEL_PKG_AGENT` / `RTUNNEL_PKG_AGENT_WEB` / `RTUNNEL_PKG_HELPER` /
`RTUNNEL_PKG_PLUGINS` 指向对应构建目录的 `bin/`；默认 static 包仍会拒绝依赖 `libhv.so` 的二进制，
dynamic 包则要求该二进制依赖 `libhv.so`，两者不能混用（例如不能拿 `build_static` 里的静态二进制
按 `--link dynamic` 打包）。

`build.sh` 会按链接类型自动做 ELF 动态段检查：static 发现 `libhv.so` 直接报「不可移植」，
dynamic 发现没有 `libhv.so` 或 RPATH 不含 `$ORIGIN/../lib` 直接失败。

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

agent 包里**没有** `rtunnel-client`：升级由 agent 自己完成（管理台 OTA / 部署页重装），首次接入用
一键安装脚本（`sh + curl + tar`）。设备上要手工拉仓库包时得先自备一个 `rtunnel-client`，或直接 scp 包 +
`sudo sh install.sh`。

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

推荐用内嵌前端的单二进制（前端编进可执行文件，换 relay 不会再出现“页面还是旧的”）。
发布用 static（默认）或 dynamic 都可以，统一走 `build.sh`：

```bash
cd <repo 根目录>
# static：单文件，x86_64 release 沿用 build_static；dynamic 在独立构建目录并打包 lib/libhv.so
./rtunnel/deploy/build.sh --component all --arch $(uname -m) --build-type release --link static
# 只要数据面（压测/无管理台）：先 cmake -DRTUNNEL_ADMIN=OFF 单独构建 rtunnel-relay，
# 产物不含管理面源码与 SQLite/HTTP 依赖，带 --admin* 启动会直接报错。
```

### 方式 A：部署包 + client 自举（推荐，可复现）

```bash
# 1) 构建 + 打包三端（多架构/形态/链接类型用同一入口重复执行）
./rtunnel/deploy/build.sh --component all --arch $(uname -m) --build-type release --link static

# 2) 发布到文件仓库（幂等，可重复执行；维度参数必须与打包一致）
RT=https://192.168.1.133:9443 ATK_FILE=/etc/rtunnel/atk \
  ./rtunnel/deploy/publish.sh --component all --version <版本> --arch $(uname -m) \
  --build-type release --link static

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
<admin-file-dir>/packages/relay/<ver>/<arch>/rtunnel-relay-<arch>-<build>[-dynamic]-<ver>.tar.gz
<admin-file-dir>/packages/relay/latest/<arch>-<build>-<link>.json   # {"version","file","sha256",...}
<admin-file-dir>/packages/relay/latest/<arch>.json                  # release+static 兼容旧客户端
```

### 方式 B：无 systemd（容器 / `/tmp` 手工部署，B 机器就是这种）

没有 systemd 时 `install.sh --no-units` 只装文件，启动交给包内的 `restart.sh`。
以 B（`guest@192.168.1.133`，前缀 `/tmp/rtunnel/relay`）为例，完整可复现流程：

```bash
# 0) 本机构建 + 打包（内嵌前端版）
./rtunnel/deploy/build.sh --component all --arch x86_64 --build-type release --link static

# 1) 首次：只需要把一个 rtunnel-client 放进目标机
scp build/deploy/packages/rtunnel-client-x86_64-release-<版本>.tar.gz guest@B:/tmp/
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

插件和 agent/relay 一样走 ATK 一键发布，不需要管理台账号密码。构建/发布都在统一入口里：

```bash
# 1) 构建 + 校验 + strip，产物 build/deploy/plugins-<kind>-<arch>/（all/agent 构建时也会顺带做 agent）
./rtunnel/deploy/build.sh --component plugin --kind agent --arch x86_64
./rtunnel/deploy/build.sh --component plugin --kind relay   --arch x86_64
./rtunnel/deploy/build.sh --component plugin --kind client  --arch x86_64

# 2) 发布到插件仓库（--component plugin 不需要 --version，版本来自各 plugin.json）
RT=https://192.168.1.133:9443 ATK_FILE=/etc/rtunnel/atk \
  ./rtunnel/deploy/publish.sh --component plugin --kind relay --arch x86_64 --insecure
# 等价于 publish_plugins.sh（参数更全：--kind / --ids / --deploy / --dry / --allow-unstripped）
RT=https://192.168.1.133:9443 ATK_FILE=/etc/rtunnel/atk \
  ./rtunnel/deploy/publish_plugins.sh --kind agent --arch x86_64 --insecure

# 只发几个 / 覆盖版本 / 发完直接推到设备
RT=... ATK_FILE=... ./rtunnel/deploy/publish_plugins.sh --kind agent --arch armv7l \
  --ids sysop-host,sysinfo-net --version 1.2.0 --deploy board01,board02

# 令牌也可以直接写进命令（和 rtunnel-client 一样）：
RT=... ./rtunnel/deploy/publish_plugins.sh --kind client --atk atk-xxxx --arch x86_64

# 上传前本地校验 plugin.json v2 / 产物 / 架构（不需要 RT/ATK）：
rtunnel-client plugin lint --build-dir build/deploy/plugins-agent-x86_64 --arch x86_64
rtunnel-client plugin lint --kind agent --dir rtunnel/plugins/agent/sysinfo-net
```

**插件开放平台（v2 元数据、开发者、审核、评分/榜单/推荐）**：

- `plugin.json` 必填 v2 字段：`schema:2`、`publisher`（开发者 devkey）、`type`/`category`（取自启用字典）、
  `tags`/`keywords`、`license`、`changelog`；`version` 用 SemVer，已发布版本不可覆盖、
  `changelog` 不得与上一已发布版相同。`plugin lint` 会按平台字典校验。
- 开发者/成员在管理台「插件中心 → 开发者」维护；普通账号角色为 `developer`（只能 `plugin.read/publish`，
  看不到设备页）时，用 `POST /api/v1/users {username,password,role:"developer"}` 建号，再在开发者详情里「加成员」。
  非 `plugin.write` 账号需要发布令牌（`POST /api/v1/plugin-developers/<id>/tokens`，明文 `atk-` 只返回一次，
  存 0600 文件）：
  ```bash
  rtunnel-client plugin publish --kind agent --build-dir build/deploy/plugins-agent-x86_64 \
    --arch x86_64 --developer <devkey> --rt "$RT" --atk-file /path/to/plugin-atk
  ./rtunnel/deploy/publish_plugins.sh --kind agent --arch x86_64 \
    --developer <devkey> --rt "$RT" --atk-file /path/to/plugin-atk
  ```
  成员提交的版本进入 `pending` 待审核（`publisher` 需是所属开发者成员）；`plugin.write`/`plugin.review`
  或 `review_mode=trusted` + 开发者 `auto_publish` 时直发 `published`。
- 审核接口：`GET /api/v1/plugins/review/queue`（`mine=1` 只看自己所属开发者）、
  `POST /api/v1/plugins/review/<kind>/<id>/<version>/approve`、
  `POST .../reject {reason}`（原因 1–500 字，非 `plugin.write` 的开发者成员不能审自己的提交）。
  管理台「插件中心 → 审核」页面可直接预览 README/操作并逐条/批量通过或驳回。
- 评分/评论：登录后在插件详情提交 1–5 星（`POST /api/v1/plugins/<kind>/<id>/reviews`），
  `DELETE .../reviews/mine` 删除自己的；管理员 `PATCH .../reviews/<id> {status:visible|hidden}`。
- 榜单/推荐位/词典：`GET/PATCH /api/v1/plugins/rank-config`（`weights`、`fallback`、`review_mode`）、
  `GET /api/v1/plugins/rankings`（`q/type/category/tag/kind/dimension/window`）、
  推荐位 `GET/POST /api/v1/plugins/recommendations`（slot ∈ featured/banner/kind_top/category_top）、
  类型/分类/标签别名在「插件中心 → 字典」。改配置后管理台「插件中心 → 市场/推荐」即时生效。
- 接口回归：`python3 rtunnel/tests/plugin_platform_api_test.py`；UI 回归：
  `bash rtunnel/tests/ui/run-ui.sh admin/plugin-platform-open` 等（见 `tests/ui/run-ui.sh` SUITES）。

`publish.sh --component all` 在发布 relay/agent/client 包之后也会按 `agent/relay/client` 三类
依次发布已构建插件产物；某类没有 `build/deploy/plugins-<kind>-<arch>/plugins` 时打印提示并
跳过，显式 `--component plugin` 缺产物则直接失败。脚本只是 `rtunnel-client plugin publish`
的薄壳：按架构与 kind 默认取 `build/deploy/plugins-<kind>-<arch>/plugins`（`build_plugins.sh`
的统一产物），分片上传 `.so` 到 `plugins/_incoming/<kind>/…`、再带 `kind` 的 `commit` 入库
到 `plugins/<kind>/<id>/<ver>/<arch>/`、可选 `deploy`；`plugin.json`、`README.md`
和 `<id>-<ver>-<arch>.tar.gz` 由 relay 生成，不要手工拼目录。ATK 只需要
`plugin.write`（上传/入库/部署统一走插件专用接口，不再需要 `repo.write`）。
同一套能力也可以直接用 client：

```bash
rtunnel-client plugin list --rt "$RT" --atk-file "$ATK_FILE"
rtunnel-client plugin publish --kind agent --build-dir build/deploy/plugins-agent-x86_64 --arch x86_64   --rt "$RT" --atk-file "$ATK_FILE" [--deploy devid1,devid2]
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