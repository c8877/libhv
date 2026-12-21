# Agent OTA 升级

OTA 不另建传输通道：部署包走「文件上传 + 文件分发」落到设备 `--file-dir`，分发完成后
relay 下发安装指令，统一记录在 `tasks`（`kind: "ota"`）。任务在管理台
「文件与升级 → Agent 升级」和「任务」页查看。

## 流程

1. **打包**：`deploy/build.sh --component agent --arch <arch> --build-type <debug|release>
   --link <static|dynamic>`（或对已有产物用 `build_packages.sh --component agent` / 兼容入口
   `package_agent.sh`）生成 `rtunnel-agent-lite-<arch>-<build>[-dynamic]-<ver>.tar.gz` 与
   `rtunnel-agent-web-<arch>-<build>[-dynamic]-<ver>.tar.gz`，解压目录与包名（去掉 `.tar.gz`）一致。
   包里固定 `bin/rtunnel-agent`、`bin/rtunnel-agent-root`、`bin/agent-boot-check.sh`、
   `etc/rtunnel-agent.json`、两条 unit（`rtunnel-agent.service` / `rtunnel-agent-root.service`）、
   含 `helper_id`/`build_type`/`link_type` 的 `manifest.json`、`SHA256SUMS`；dynamic 包另带
   `lib/libhv.so`。`bin/rtunnel-client` 是设备侧自举/排障用的附赠品，**只有架构与目标一致时才带**
   （`RTUNNEL_PKG_CLIENT` 可指定路径，设 `0` 则完全不带）。variant/构建形态/链接类型都记录在
   文件名、目录名与 manifest；版本取二进制 `--version`。
2. **发布**：`deploy/publish.sh --component agent --variant web` 用 `rtunnel-client repo`
   上传到 `packages/agent/<版本>/<架构>/`（需要 atk）。`/ota` 页按文件名递归搜索该目录，
   解析 variant/版本/架构，并按架构过滤设备。
3. **传输**：复用 `FILE_BEGIN/DATA/END`（0x1D-0x1F），落盘设备侧
   `packages/agent/<版本>/<架构>/xxx.tar.gz`。
4. **校验**：relay 发 `OTA_APPLY`（0x30，JSON：path/version/size/sha256）；agent 校验大小与
   sha256 → 解压 → 解包到 `.ota/`（拒绝 `..`、绝对路径、符号链接）→ manifest（版本/架构）与
   `--version` 自检（`verifying`）→ ACK `verified`（`installing`）。
5. **安装**：非 root agent 先检查 root helper/unit 的可信路径、兼容指纹和健康状态；若需要更新
   helper 或 unit，则不切换主程序、返回「请通过部署页以 root 重装」。兼容时仅安装主程序与
   boot-check：按当前软链指向选择空闲槽，写入 `bin/rtunnel-agent-a|b`，把版本/变体/helper_id
   记入 `state/slot-a|b`，写 `state/previous` 和 `state/pending`，最后原子切软链；不修改 root
   程序或 unit。
6. **重启**：ACK `installed` 写出后主进程退出，由主 unit 的 `Restart=always` 重启，
   无须 sudo 或开放服务重启权限（`confirming`）。
7. **确认**：新 agent 启动时 `ExecStartPre=agent-boot-check.sh` 计数；AUTH_OK 后校验 root helper
   的兼容指纹与健康状态，通过后上报 SYSINFO（版本、helper_id、helper_ok、caps.arch）并清 pending。
   pending 里的目标就是槽位名，`clearOtaPending` 通过 `/proc/self/exe` 的文件名确认当前确实是
   新槽；relay 必须同时看到目标版本和本次上线的 helper_ok 才能标记 `success`。

状态：`scheduled → queued → running → success`；OTA 的阶段记在 `progress.phase`：
`verifying`（版本校验）→ `installing`（安装）→ `confirming`（等待重启确认），
`status` 在三个阶段里始终是 `running`。失败分支 `failed / timeout / conflict / unsupported / canceled`。
重试沿用分发任务的退避与截止时间。

## 设备详情升级与自更新

- **设备详情查看可更新信息**：`GET /api/v1/agents/:devid/upgrade`（`device.view`）返回当前版本、
  架构、`lite/web` 变体、设备 OTA 开关、仓库中匹配架构/变体的包列表、可更新版本与最近一次
  OTA 任务；概览与能力页显示「可更新」标签和升级按钮。确认后走现有
  `POST /api/v1/distributions`（`kind: "ota"`）创建任务，需要 `dist.write`。
- **Agent 自更新**：agent 配置 `"auto_update": true`（同时保持 `"ota": true`）后，上线时立即、
  之后每 10 分钟向 relay 发 `OTA_CHECK`（0x52，空载荷）；relay 只把设备检查请求入队，
  管理面任务线程按设备版本/架构/变体匹配 `packages/agent/` 中更新的包并自动创建普通 OTA
  任务（actor=`agent-auto`），之后仍走同一套传输、校验、安装、确认与失败回滚流程。
  管理台「能力」页的「自动更新」开关（`device.ota.write`）通过 CONFIG_SET 写入该字段；
  按需 agent（`a:<user>`）不参与自更新。

## 失败与回滚

| 情况 | 结果 |
|---|---|
| 包校验/解包/`--version` 自检失败 | 不动现场，旧版继续跑 |
| `install.sh` 失败 | 软链还没切换（切换是最后一步），旧版继续跑 |
| root helper/unit 需要升级、路径可被 `rtunnel` 改写或服务不健康 | 安装前拒绝且不切主程序，必须从部署页以 root 重装 |
| 新版本连续 3 次没起来、连不上 relay 或 root helper 确认失败 | `agent-boot-check.sh` 把主程序软链切回 pending 记录的上一槽（`state/previous` 同值），任务显示确认失败；不会改动 root helper |
| 手动回滚 | `/opt/rtunnel/agent/install.sh --rollback`，然后重启服务 |

主程序固定两个槽位 `bin/rtunnel-agent-a|b`，软链 `bin/rtunnel-agent` 指向当前槽；
`state/slot-a|b` 分别记录槽内二进制的 version/variant/helper_id，`state/previous` 记录上一槽。
查看当前/上一版本：`/opt/rtunnel/agent/install.sh --status`。

## 前置条件与限制

- 配置里 `"ota": true`（部署包自带 `/opt/data/etc/rtunnel-agent.json` 默认开启）。
- 只对常驻 agent 生效；按需 agent（`a:<user>`）拒绝。
- `/opt/rtunnel/agent` 必须由运行用户 `rtunnel` 可写，`/opt/data/etc` 只给配置读取和能力 JSON 写回。
  `/opt/rtunnel/agent-root` 及以下必须由 root 拥有且组/其他不可写；`/opt`、`/opt/rtunnel` 只要
  `rtunnel` 写不了即可（允许管理员拥有，安装器会实测），root unit 固定从该独立目录启动。
  旧版 root unit 仍从可写主程序目录启动时，先走 root 部署重装迁移。
- root helper/unit 有变化时不能通过非 root OTA 更新，需以 root 执行部署安装（`--start`）。
  OTA 的自动回滚只针对主进程；root 重装失败需按设备的系统服务恢复流程处理。
- 升级会重启 agent，隧道与 shell 会断。
- 版本确认超时 `ota.apply_timeout_s`（默认 180s）；失败时查看 root unit 状态及主程序 `state/ota.log`。
- 只接受部署包（`.tar.gz`）。开发阶段不提供旧二进制/旧目录布局的自动迁移：
  统一按下面的布局安装，旧开发机直接重装。

## 首次安装

推荐直接用管理台「部署 → 一键安装」生成的一条命令，下载、登记、安装、启动一次完成。
已经拿到安装包时，解包后在包目录里执行即可，不需要任何打包参数：

```bash
tar -xzf rtunnel-agent-lite-<arch>-<build>[-dynamic]-<ver>.tar.gz
cd rtunnel-agent-lite-<arch>-<build>[-dynamic]-<ver>

# 已接入过的设备：升级 + 重启（args 已存在，自动识别包目录/variant/version）
sudo sh install.sh

# 全新设备：就地接入（devid 省略时用网卡 MAC），装完自动启动
sudo sh install.sh --relay 10.0.0.10:18443 --dtk-file ./dtk
```

`--pkg-dir/--variant/--version/--start` 仍可用，但只在包目录不在手边或要强制行为时才有必要。

设备布局固定为 `/opt/rtunnel/agent`，unit 不解析额外参数：
`/opt/data/etc/rtunnel-agent.args` 只提供 `AGENT_ARGS`，能力开关在
`/opt/data/etc/rtunnel-agent.json`。

## 打包命令

```bash
# 构建 + 打包（lite + web；架构/形态/链接类型统一参数）
./rtunnel/deploy/build.sh --component agent --arch x86_64 --build-type release --link static
./rtunnel/deploy/build.sh --component agent --arch armv7l --build-type release --link dynamic

# 上传（维度参数要与打包时一致）
RT=https://relay:9443 ATK_FILE=/etc/rtunnel/atk \
  ./deploy/publish.sh --component agent --variant web --version <版本> --arch armv7l \
  --build-type release --link dynamic
```

容器或临时目录试装时加 `RTUNNEL_INSTALL_NO_UNITS=1`（或 `--no-units`），
`install.sh` 完全不碰 `/etc/systemd/system` 和 `systemctl`。

## API

`POST /api/v1/distributions` 增加 `kind: "ota"` 与 `version`、`force` 字段；
查询复用 `GET /api/v1/distributions?kind=ota` 与 `.../summary`；
重试/取消复用 `POST /api/v1/distributions/:id/retry|cancel`。
设备详情升级信息用 `GET /api/v1/agents/:devid/upgrade`（`device.view`）；前端确认后复用同一个
`POST /api/v1/distributions` 创建任务（`dist.write`）。agent 主动自更新走 `OTA_CHECK`（0x52）
帧，relay 回 `OTA_CHECK_ACK`（0x53）表示已入队。
