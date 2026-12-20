# 从管理台部署到内网主机

「接入与自动化 → 部署」是设备接入前的入口：登记一台能 SSH 登录的主机，平台把 agent /
relay / client 装上去，不用先手工 scp。测试环境改用直推（不经管理台）见
[`../../deploy/DEPLOY.md`](../../deploy/DEPLOY.md)。

## 流程

```
扫描网段（可选）→ 登记主机 → 测试连接 → 选安装包 → 填参数 → 开始部署
      ↓                                         ↓
   nmap / TCP                          预检 → 传包 → 解包 → 写配置
                                                  → install.sh → 重启 → 验证 → 清理
```

## 一键安装（免 SSH）

「部署 → 一键安装」不需要登记主机和凭据：选 web/lite 变体、填 relay 地址（`host:port`）与端口
白名单、选令牌有效期，页面生成一条 `curl | sh` 命令。目标机只要有 `sh`、`curl`、`tar` 和 root
权限，就能自己下载安装：

```sh
curl -fsSL --pinnedpubkey 'sha256//…' 'https://relay:9443/install/atk-…?server=10.0.0.10:18443&allow=22' | sh
```

- 设备 ID 就是目标机的 MAC（去掉冒号，如 `aabbccddeeff`），同一条命令可以在多台机器上执行。
- 每生成一条命令会同时生成一个 `dtk-…` 设备令牌（`purpose='device'`）。安装脚本先采集
  machine-id / DMI / MAC，`POST /install/:token/register` 登记指纹，再把 dtk 写到
  `/opt/data/etc/rtunnel-agent.token`（0600），args 里只放 `--dtk-file`。设备 AUTH 时带
  dtk + 指纹分量，relay 核对通过才允许上线；指纹对不上会拒绝并留下失配记录。
- 安装 atk 到期不影响已装设备：dtk 长期有效，吊销/删除它会让所有用这个令牌的设备掉线。
- 安装令牌是 `purpose=install` 的临时 atk：只能取 `/install/:token`、`/install/:token/pkg` 和
  `/install/:token/register`，不能调管理 API，到期自动失效；在「API Token」里显示为「临时安装」。
  dtk 显示为「设备令牌」，停用/删除后对应设备无法再签到。
- 安装包按 `uname -m` 在 `packages/agent/` 里找该变体的最新版本；`armv6l/armv7l/armv8l/arm`
  统一按 `armv7l` 找，`arm64 → aarch64`、`amd64 → x86_64`。
- 脚本会写 `/opt/data/etc/rtunnel-agent.args`（devid / server / allow）后执行包内 `install.sh --start`，
  有 systemd 时再 `systemctl restart` 让新参数生效。

### 一次性下载链接

不想在目标机上执行安装脚本、只想先拿到安装包时，用「部署 → 一键安装 → 直接下载安装包」：

1. 选组件（agent / client）、版本（默认最新，也可以选仓库里的旧版本）、架构；
   版本和架构来自 `GET /api/v1/deploy/download-options?component=agent|client`；
2. 点「生成下载链接」，页面调用 `POST /api/v1/deploy/download {component,version,arch,variant}`，
   返回 `https://relay:9443/download/dl-…?e=<expires_ms>`，并给出一条可直接粘贴的命令
   `curl -k '<url>' -o '<filename>'`（自动复制，"只复制链接"可单独取 URL）；
   agent 的 `variant` 跟随上方「安装包」的 web/lite，client 没有变体；
3. URL 600 秒内有效，且只能成功下载一次；再次点按钮会生成新 URL，并立即作废上一条未使用的链接。

令牌只存在 `deploy_download_tokens` 表里（SHA-256，不存明文），绑定具体安装包路径；
服务端同时校验令牌、过期时间参数和是否已使用。过期令牌在下次签发时清理。

## 设备局域网（经 agent 扫描与接入）

设备详情 →「插件」→ `lan-scan`（局域网），让设备去扫它自己所在的子网，再把新主机装成
主 relay 的设备：

```
[*] 设备 A（agent）-- ICMP/TCP --> 同子网的 B/C/D
 |                                      ^
 | SSH 经 OPEN_LAN 跳到 B:22            | B 直连主 relay 数据面
 +--------------------------------------+
```

- 扫描由 agent 的 `lan-scan` 插件完成，relay 只转发：
  `plugin_call {id:"lan-scan", op:"scan", params:{cidr,port,engine}}`，`cidr` 留空时设备用自己
  第一个私有 IPv4 所在网段（最多 /24）。只允许私有网段、最多 1024 个地址；有 nmap 用 nmap，
  没有就用内置 TCP connect（128 并发）。结果表里的「接入」会打开部署对话框。
- 接入时凭据只保存在 relay：先 `POST /api/v1/deploy/hosts` 登记，再
  `POST /api/v1/deploy/hosts/:id/probe {via_devid}` 验证并取目标架构，然后选该架构的
  agent 包起作业，`options.via_devid` 指向跳板设备。
- 跳转用 `OPEN_LAN`（payload = `str host + u16 port`）：agent 只接受私有 IPv4，端口限 22
  或 `--allow` 里的端口，不跟随公网地址，避免设备被当成任意 TCP 出口。
- 目标机仍然要能直连主 relay 数据面；设备只提供「到子网的 SSH 通道」，不做数据面中继。
- `options.devid` 可以留空或写 `auto`：作业用目标机第一块有 MAC 的网卡现算 `<mac>`（去掉冒号），
  与「一键安装」一致。

### nmap 扫描（lan-nmap 插件）

设备详情 →「插件」→ `lan-nmap`，同一页作业台里选择七个场景（公共参数复用），全部由设备上的 nmap 执行：

| 场景 | 组合 | 用途 |
|---|---|---|
| 主机发现 | `-sn`，可选 `-PE/-PS/-PR` | 先摸清网段里有哪些主机 |
| 端口扫描 | `-sT/-sS` + `--top-ports` 或 `-p` | 找开放端口 |
| 服务识别 | `-sV --version-intensity` | 服务与版本 |
| 系统识别 | `-O [--osscan-guess]` | 猜操作系统，需 root |
| 脚本扫描 | `--script <分类/脚本名>` | NSE 细节，可带 `--script-args` |
| 综合扫描 | `-sV -O --traceroute --script default` | 信息最全，最慢 |
| 自定义 | 全部开关自由组合 | 排障/特殊目标 |

- 通用参数：`-T0~5`、`-Pn`、`-n`、`--open`、`--reason`、`--max-retries`、`--host-timeout`、
  `--exclude`、`--min-rate/--max-rate`、总超时（上限 300 秒）。
- 校验和 argv 拼装都在 `common/nmap_run.cpp`，不经过 shell；目标只允许私有 IPv4 网段、
  最多 1024 个地址，排除项允许 `/8~/32` 私有网段。
- 扫描是**作业**：`start` 起插件线程并马上返回作业号，前端每 1.5s `poll` 取进度，`cancel`
  杀掉 nmap 进程组。结果按主机聚合，展开是端口/服务/版本；22 端口开放的主机可以直接
  「接入」，复用上面的经设备跳板部署。原始输出在折叠区（8KB 截断），主机数按 28KB 上限裁剪。
- 设备没装 nmap 时 `start` 直接报「设备上没有可用的 nmap」，表单仍可编辑。

## 扫描网段

不知道要装哪台机器时，填一个私有网段（如 `192.168.1.0/24`，最多 1024 个地址）。

- relay 主机上有 nmap 时用 `nmap -Pn -n -p<port> --open -T4 --max-retries 1 --host-timeout 4s`。
  `-Pn` 让屏蔽 ICMP 的主机也不漏，`-n` 不反解 DNS。
- 没有 nmap 的精简/静态镜像退回内置非阻塞 TCP 连接扫描（128 并发，读 `SSH-` 横幅判服务）。
  两者结果结构一致，`engine` 字段标明用的哪条。
- 只接受私有网段（10/8、172.16/12、192.168/16、127/8、169.254/16、100.64/10），
  单次最多 1024 个地址；`engine=nmap` 时没装 nmap 直接报错，不悄悄换引擎。
- 结果与已登记的 `host:port` 比对，回 `known`/`host_id`；页面上已登记的直接「去部署」。
- **扫到不等于能登录**：扫描只探端口，SSH 协议能不能谈成要看「测试连接」。

接口：`POST /api/v1/deploy/scan`，`{cidr, port, timeout_ms, engine}`，权限 `deploy.read`。

## 主机与凭据

- 登记：地址 + 端口 + 登录用户 + 密码或私钥 + 是否 sudo（非 root 账号）。
- 凭据只存 relay 本机 `<admin.db 同目录>/deploy/<host_id>.secret|.key`（0600），
  库里只有 `secret_set` 标记，接口从不回显。
- 主机密钥 **accept-new**：首次连接把 `sha256:<base64>` 记进 `deploy/known_hosts`，
  之后指纹不一致直接拒绝（防中间人）。确认是重装/换机后，删掉对应行再试。
- 测试连接返回：架构、是否 root、有没有 systemd、`/tmp` 剩余空间、已装版本。

SSH/SFTP 由内置 libssh2 完成（`3rd/libssh2`，OpenSSL 后端，裁剪源码）：

- relay 主机不需要装 ssh 客户端、scp 或 sshpass；目标机不需要预装任何东西。
- 密码认证不走 tty 技巧；sudo 密码直接写进通道 stdin（`sudo -S`）。
- 私钥支持 RSA(PEM) 与 ed25519(openssh-key-v1)。
- 等待按**总超时**判断（握手/认证 20s），不会因为服务端慢几百毫秒发 banner 就失败。

## 安装包

直接用文件仓库 `packages/<组件>/<版本>/<架构>/` 下的包，和 OTA 分发同一份。

- 文件名约定 `rtunnel-<component>[-<variant>]-<version>-<arch>.tar.gz`，
  列表接口递归扫 `packages/` 并解析组件/版本/架构，返回 `path`。
- 创建作业时 `package` 传这个 `path`（也接受文件名）；只认列表里存在的包，
  仓库外路径和 `..` 一律拒绝。
- 页面上的「上传安装包」按包名自动建 `packages/<组件>/<版本>/<架构>/` 再落盘，
  上传后 OTA 立刻可见。

## 安装步骤

1. **预检**：连通性、`uname -m` 与包架构比对、是否 root、有没有 systemd、`/tmp` 空间。
   装到 `/opt/rtunnel/*` 并接管服务时必须 root 或勾 sudo；自定义前缀 + 只装文件可不用。
2. **上传**：SFTP 到 `/tmp/rtunnel-deploy-<id>`。
3. **解包**：`tar --strip-components=1`。
4. **写配置**（在 `install.sh --start` 之前）：
   - agent：先采集 machine-id / DMI / MAC，作业内部签发一个设备令牌并登记指纹，然后写
     `/opt/data/etc/rtunnel-agent.token`（0600，dtk）与 `/opt/data/etc/rtunnel-agent.args`
     （`--devid/--server/--allow/--dtk-file`）。设备与一键安装装出来的完全一致，同样要过
     dtk + 指纹签到；签发的 dtk 挂在作业创建人的账号下，失败会回滚删除。
   - relay：`/etc/rtunnel/relay.env`（`RELAY_ARGS`，含 `--admin` 与初始令牌）
   - client：`/etc/rtunnel/client.env`（relay 地址）
   - 自定义前缀时配置目录跟随为 `<prefix>/etc`
5. **执行**包内 `install.sh`（`--no-units` 时只装文件，不 enable/start）。
6. **重启**：有 systemd 时 `systemctl restart` 对应服务（`rtunnel-agent` / `rtunnel-relay` /
   `rtunnel-client-socks`）。`install.sh --start` 只做 `enable`，已在跑的服务不会自动换到新
   二进制/新 devid；`--no-units` 时跳过。
7. **验证**：版本、`systemctl is-active`、relay 额外探 `https://127.0.0.1:<admin>/`；
   只装文件时只比对版本。
8. **清理**临时目录。

## 参数与约束

| 组件 | 必填 | 说明 |
|---|---|---|
| agent | relay 地址 `host:port` | 设备 ID 留空/`auto` 时用目标机 MAC；地址是数据面端口，不是管理台；端口白名单留空表示不转发 |
| relay | 管理端口（默认 9443）、初始令牌 | 令牌留空自动生成并写进作业日志 |
| client | relay 地址 | 令牌在管理台签发后写到目标机 |

- 主机/用户名/设备 ID 限 `[A-Za-z0-9._-]`；安装目录必须绝对路径且不含 `..`；
  端口白名单只允许数字和逗号；远端 shell 串一律单引号包裹，避免命令注入。
- 一台主机同时只允许一个未结束作业；日志实时追加（尾部 128KB），可取消。
- 取消只置标志，SSH 读循环看到后断开通道。

接口：`/api/v1/deploy/hosts`（CRUD + `/probe`）、`/api/v1/deploy/packages`、
`/api/v1/deploy/jobs`（创建/列表/详情/取消），权限 `deploy.read` / `deploy.write`。

## relay 自更新

管理台「系统 → relay 升级」可以从本机文件仓库 `packages/relay/<版本>/<架构>/` 选包，
校验 sha256（有 `.sha256` 旁车时）、版本与架构，把新二进制写进空闲槽并原子切换软链，
然后 relay drain 连接并自行退出：service 的 `Restart=always` 重新拉起软链上的新版本，
不需要 SSH，也不需要重登。

安装布局是两个槽位 + 当前软链：

```
/opt/rtunnel/relay/bin/rtunnel-relay-a    槽 A
/opt/rtunnel/relay/bin/rtunnel-relay-b    槽 B
/opt/rtunnel/relay/bin/rtunnel-relay -> rtunnel-relay-a | rtunnel-relay-b
```

更新时看当前软链指向哪个槽（a→写 b，b/旧版本化实体→写 a），写临时文件后 rename
到空闲槽，再 rename 切换软链；`state/previous` 记录上一槽供 `install.sh --rollback`。

接口：`GET /api/v1/relay/self-update`（当前版本、架构、安装目录与仓库里的 relay 包）、
`POST /api/v1/relay/self-update {version, force?}`，权限都是 `system.update`（默认仅超级管理员）。

新版本发现：管理台布局在有 `system.update` 权限时每 60s 拉一次状态接口（标签页隐藏时暂停），
仓库里出现比当前版本新的同架构 relay 包后，顶栏显示「新版本 vX」、侧栏「relay 升级」带标记、
概览「待处理」出现 1 项，点击直接进入升级页；无需重启 relay 或改数据库。

前提与边界：

- relay 进程以 `rtunnel` 运行，因此 `<prefix>/bin` 必须对该用户可写。新版 `install.sh`
  以 root 安装时会自动 chown；旧安装若该目录不可写，状态接口会返回 `manageable=false`
  并说明原因，先用 root 重装一次即可。
- unit 为 `Restart=always` + `RestartPreventExitStatus=0`：自更新以退出码 75 退出，被
  无条件拉起；`/api/v1/shutdown` 正常退出 0，不会被拉起。改 unit 仍需要 root 重新安装。
- 非安装布局（直接从构建目录运行）没有 `install.sh`，无法自更新；旧版本的版本化实体
  在下一次 `install.sh` 安装时会迁移到 A/B 槽布局。

## 失败处理

见 [`../troubleshooting.md`](../troubleshooting.md#部署)。最常见的三类：架构不匹配、
非 root 且没 sudo、容器里没有 systemd（应勾「只装文件」）。
