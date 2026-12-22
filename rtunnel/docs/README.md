# rtunnel 文档

一台设备在 NAT 后面、没有公网 IP、也不允许装 SSH 服务端时，怎么让开发者直接 `ssh` 上去。
rtunnel 用 A（开发者机）→ B（有公网的 relay）→ C（设备）三段反向隧道解决这件事，
并且在 B 上带一个完整的管理台。

## 文档地图

| 文档 | 内容 | 谁看 |
|---|---|---|
| [`architecture.md`](architecture.md) | 拓扑、协议帧、模块划分、超时/流控、实现约束 | 要改代码的人 |
| [`uiue.md`](uiue.md) | 管理台与设备页的布局、页面范式、组件规约、移动端、文案 | 要改页面的人 |
| [`dev.md`](dev.md) | 构建、测试、打包、发布、自举 | 开发/发版 |
| [`troubleshooting.md`](troubleshooting.md) | 连不上、打不开、权限拒绝的排查表 | 现场 |
| [`consistency.md`](consistency.md) | 重复实现、临时方案与文档漂移的审计清单（含优先级与验收方式） | 要重构/收敛代码的人 |
| [`relay/README.md`](relay/README.md) | relay 运行、TLS/mTLS、多 relay、下发列表、运维 | 部署 B 的人 |
| [`relay/admin.md`](relay/admin.md) | 管理台：权限、Token、设备页、文件/分发/OTA、局域网/nmap、AI、Web 终端 | 用管理台的人 |
| [`relay/deploy.md`](relay/deploy.md) | SSH 到内网主机装组件、扫网段、一键安装、经设备接入子网主机 | 运维 |
| [`client/README.md`](client/README.md) | A 端：SOCKS5、端口映射、按需 shell、repo 子命令 | 开发者 |
| [`agent/README.md`](agent/README.md) | C 端：能力开关、系统信息、本地页、文件/服务管理、子网扫描/nmap | 设备侧 |
| [`design/agent-plugins.md`](design/agent-plugins.md) | 设备侧插件 ABI、安装/加载/卸载、JSON 界面 schema、sysop 迁移 | 开发/发版 |
| [`design/plugin-dev.md`](design/plugin-dev.md) | 从源码到设备：目录、ABI、schema、CMake、打包发布、验收清单 | 写插件的人 |
| [`design/plugin-design-system.md`](design/plugin-design-system.md) | 插件中心的信息架构、页面规格、术语、状态矩阵与历史决策 | 改管理面的人 |
| [`design/plugin-center.md`](design/plugin-center.md) | 插件中心三类页签（Agent/Relay/Client）与统一插件框架（ABI 3，P0–P5 已落地） | 改插件中心/框架的人 |
| [`design/plugin-platform.md`](design/plugin-platform.md) | 插件开放平台：开发/发布标准、开发者账号、类型/功能/标签、评分排行、推荐机制与分阶段验收（P0–P5 已落地） | 改插件平台/中心的人 |
| [`plugin-guide.md`](plugin-guide.md) | 插件开发指南：从账号/令牌到创建（含插件 IDE 表单生成与项目包）、构建、发布、审核、部署、调用、升级、回滚的完整上手步骤 | 写插件/发布插件的人 |
| [`plugin-dev.md`](plugin-dev.md) | 插件开发文档：ABI 3 / plugin.json v2 / ops / UI schema / 构建签名 / 插件 IDE 项目包 / 仓库与接口速查 | 写插件的人 |
| [`design/plugin-ia.md`](design/plugin-ia.md) | 单插件页面的组织方式与 12 个插件的逐页规格 | 改插件界面的人 |
| [`design/plugin-redesign.md`](design/plugin-redesign.md) | 12 个插件 IA/UI/UX 普查与重设计（P0/P1 已落地，P2/P3 已完成/历史记录）：按功能分 6 类页面形态与 schema v3 原语 | 改插件界面的人 |
| [`design/plugin-ui.md`](design/plugin-ui.md) | 插件界面规范（卡片/状态/交互）与 WS 数据通道协议 | 改插件界面或通道的人 |
| [`design/plugin-ixd.md`](design/plugin-ixd.md) | 任务流、反馈时序、键盘与焦点、可恢复性、微交互 | 改交互或验收的人 |
| [`agent/ota.md`](agent/ota.md) | OTA 流程、状态机、失败回滚 | 发版/现场 |
| [`design/rtunnel.md`](design/rtunnel.md) | 反向通道的取舍、协议表、状态机、管理面设计推演 | 要追根因的人 |
| [`design/tasks.md`](design/tasks.md) | 任务模型：分发 / OTA / 中继下发 / 部署作业 | 改任务或调度的人 |
| [`design/rtunnel-diagrams.md`](design/rtunnel-diagrams.md) | 拓扑、流程、时序、状态图（Mermaid + ASCII） | 汇报 / 理解链路 |
| [`design/account-token.md`](design/account-token.md) | 接入账号与 Token 的身份模型、限速限额 | 改接入或权限 |
| [`design/account-detail.md`](design/account-detail.md) | 账号详情页与 Token 管理的交互设计 | 改账号页的人 |
| [`design/deploy-packages.md`](design/deploy-packages.md) | 包格式、仓库布局、自举链路 | 改打包/发布的人 |

`design/` 保存的是「为什么这样做」和协议细节；行为以代码和 `architecture.md` 为准，
发现两处不一致时先改代码再回填文档。测试环境直推在
[`../deploy/DEPLOY.md`](../deploy/DEPLOY.md)。

### 同类内容只在一处维护

这几篇以前互相覆盖（信息架构、空态、反馈、验收各写 2–3 遍），改一处就漂。现在按下面分工，
**其它文章遇到同一话题只链接，不复述**：

| 话题 | 唯一维护位置 |
|---|---|
| 构建 / 测试命令 | [`dev.md`](dev.md) |
| 发布、打包顺序、安装与验证步骤 | [`../deploy/DEPLOY.md`](../deploy/DEPLOY.md) |
| 包格式、仓库布局、`install.sh` 契约 | [`design/deploy-packages.md`](design/deploy-packages.md)（只讲结构与契约，不列命令） |
| 通用页面骨架、组件规约、移动端、文案口径 | [`uiue.md`](uiue.md) |
| 插件卡片类型、状态与反馈、WS 数据通道 | [`design/plugin-ui.md`](design/plugin-ui.md) |
| 12 个插件各自的页面分组与字段 | [`design/plugin-ia.md`](design/plugin-ia.md) |
| 任务流、键盘焦点、微交互、可恢复性 | [`design/plugin-ixd.md`](design/plugin-ixd.md) |
| 术语、视觉 token、决策记录 | [`design/plugin-design-system.md`](design/plugin-design-system.md) |
| 面向插件开发者的上手步骤与规范（管理台插件中心「开发指南/开发文档」同源渲染） | [`plugin-guide.md`](plugin-guide.md)（步骤）、[`plugin-dev.md`](plugin-dev.md)（规范）；源码构建细节仍归 `design/plugin-dev.md` |

新增规范前先在这张表里找归属；找不到再开新文档，并补一行到这里。

## 5 分钟跑通（明文）

```bash
# 仓库根目录构建；要 TLS 加 --with-openssl
./enp_build.sh --static --shared

# B：192.168.1.133
./build/bin/rtunnel-relay --host 0.0.0.0 --port 18443 \
    --admin 0.0.0.0:9443 --admin-token <admin-token> \
    --admin-ca-cert ca.crt --admin-ca-key ca.key --admin-cert-dir certs \
    --admin-file-dir files

# C：板子 192.168.1.55（首次接入用管理台「部署 → 一键安装」生成的命令；
#    手工启动必须带 --dtk-file，准入只认 dtk + 设备指纹）
./build/bin/rtunnel-agent --server 192.168.1.133 --port 18443 --devid board01 \
    --dtk-file /opt/data/etc/rtunnel-agent.token --allow 22 --allow-shell

# A：开发机（rtk- 令牌来自管理台「组织与权限 → 接入账号」）
./build/bin/rtunnel-client --server 192.168.1.133 --port 18443 --token rtk-... \
    --socks5 127.0.0.1:11080 --forward 127.0.0.1:16022=board01:22 \
    --allow-shell --agent-idle 120
```

```bash
ssh -p 16022 root@127.0.0.1
```

管理台：`http://B:9443/`，首次用 `--admin-token` 初始化管理员，之后是账号密码登录。
没有 `rtk-` 令牌时 A 会在认证阶段断开，这是预期行为（身份由令牌决定，不看 `--user`）。

也可以走 SOCKS5（不需要端口映射）：

```sshconfig
Host PILE-000123
    HostName PILE-000123
    User root
    ProxyCommand nc -X 5 -x 127.0.0.1:1080 %h %p
    HostKeyAlias %h
```

## 默认端口与文件位置

| 项 | 默认 | 备注 |
|---|---|---|
| relay 数据面 | `0.0.0.0:8443` | 部署包里常用 18443 |
| 管理台 | 不开，需 `--admin ADDR` | 常用 `:9443`，可自签 HTTPS |
| A 端 SOCKS5 | `127.0.0.1:1080` | `--socks5` 可省略，省略后不再占 1080 |
| agent 本地页 | `127.0.0.1:8080` | `--local-web [ADDR]` 开启；配置里 `local_web:false` 关闭 |
| relay 安装前缀 | `/opt/rtunnel/relay` | 配置 `/etc/rtunnel/relay.env`（无 systemd 用 `PREFIX/etc/relay.env`） |
| agent 安装前缀 | `/opt/rtunnel/agent` | 配置 `/opt/data/etc/rtunnel-agent.{args,json}` |
| client 安装前缀 | `/opt/rtunnel/client` | 配置 `/etc/rtunnel/client.env`（无 systemd 用 `PREFIX/etc/client.env`） |
| 管理数据 | `--admin-db`（SQLite） | systemd 下 `STATE_DIR/admin.db`（默认 `/var/lib/rtunnel/relay`），无 systemd 用 `PREFIX/var` |
| 文件仓库 | `--admin-file-dir` | 同上，`STATE_DIR/files` |

设备侧一切可变文件都在 `/opt/data`（数据分区，重启/升级保留）；
relay 自己的配置在 `/etc/rtunnel/relay.env`。

## 术语

- **relay / B**：公网入口，负责注册、鉴权、配额、转发。
- **agent / C**：设备侧常驻进程，只做出站连接，不需要公网 IP。
- **client / A**：开发者侧进程，提供本地 SOCKS5 或端口映射。
- **devid**：设备 ID，agent 启动参数；也是 SSH 里的主机别名。
- **`a:<user>`**：client 按需拉起的临时 agent 的身份，用于「客户端列表 → Shell」。
- **rtk-**：接入令牌，给 A/设备用，身份由令牌决定。
- **atk-**：管理台 API Token，给脚本/CI 用；不能用于数据面。
- **c_sid / a_sid**：relay 分配的会话 ID（设备侧 / 客户端侧），只在日志与协议里出现，
  界面不展示这两个字母。

## 约定

- 组件之间只有 relay 主动监听；agent 和 client 都是出站连接，能过绝大多数 NAT/防火墙。
- 权限一律由权限组求值：资源 + 设备范围 + 端口。未分组等于无权限，没有“按角色回落”。
- 管理台页面只调 `/api/v1/*`，数据面（隧道）走 RTNP 帧，两者不复用端口。
- 开发阶段不写兼容层：旧目录布局、旧配置格式直接重装，不做自动迁移。