# rtunnel：A → B → C 远程 SSH 隧道

```
开发者 ssh ──本地 SOCKS5──> A ══TCP/TLS══> B ══TCP/TLS══> C ──> 127.0.0.1:22
```

| 程序 | 角色 |
|---|---|
| `rtunnel-relay` | B：接入、devid 注册表、权限组、c_sid 分配、帧转发、管理台 |
| `rtunnel-agent` | C：连 B、上报 devid、执行 OPEN、透传字节、可选本地页 |
| `rtunnel-client` | A：连 B、本地 SOCKS5 / 端口映射入口、按需拉起 agent |

三个组件只需要一个 `rtunnel-client` 就能自举安装和升级（含它自己），目标机不用装
curl/scp/ssh。

## 最短路径

构建、起 relay、一键安装 agent、client 接入的完整命令只在
[`docs/README.md`](docs/README.md#5-分钟跑通明文) 维护，这里不重复。三条要点：

- 只有 B（relay）需要可访问地址；A/C 都主动外连。
- agent 首次接入走管理台「部署 → 一键安装」，手工启动必须带 `--dtk-file`（准入只认 dtk + 指纹）。
- client 用 `rtk-` 令牌接入，令牌在「组织与权限 → 接入账号」签发，未分组的账号等于无权限。

## 文档

全部文档的入口是 [`docs/README.md`](docs/README.md)（带「先看什么」的文档地图）。
常改的几份：

- 协议、模块划分、超时与流控：[`docs/architecture.md`](docs/architecture.md)
- 管理台/设备页的设计与组件规约：[`docs/uiue.md`](docs/uiue.md)
- 构建、测试、打包发布：[`docs/dev.md`](docs/dev.md)
- 现场排查：[`docs/troubleshooting.md`](docs/troubleshooting.md)
- 反向通道的设计推演、帧表、状态机：[`docs/design/rtunnel.md`](docs/design/rtunnel.md)

测试环境的直推步骤在 [`deploy/DEPLOY.md`](deploy/DEPLOY.md)。
