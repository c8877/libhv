# rtunnel 部署包与自举

目标：relay / agent / client 三个组件用同一套包格式、同一套命令完成「打包 → 发布 → 下载 → 安装 → 回滚」，
目标机上只要有一个 `rtunnel-client`，后续升级不再依赖 curl、scp 或手工分发。

```
 构建机                                relay 管理面                       目标机
┌──────────────┐   atk + repo.write  ┌──────────────────┐   atk + repo.read  ┌────────────────────┐
│ build.sh      │ ─────────────────▶ │ <admin-file-dir>/ │ ◀──────────────── │ rtunnel-client     │
│ package_agent │    repo put        │   packages/...    │   repo get        │   repo get         │
│ publish.sh    │                    └──────────────────┘                   │     ↓ sha256 校验  │
└──────────────┘                                                           │   tar -xzf         │
                                                                           │   install.sh       │
                                                                           └─────────┬──────────┘
                                                                                     │ 包里自带
                                                                                     ▼ rtunnel-client
                                                                               下一跳仍可自举
```

## 1. 包结构

包名（也是解压后的顶层目录名）统一为：

```
rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz
```

`component` 为 `relay|agent|client`；agent 保留 `<variant>`=`lite|web`；`<arch>` 为
`x86_64|armv7l|...`；`<build>` 为 `release|debug`；只有动态链接包才追加 `-dynamic`
（`link_type=dynamic`，包内带 `lib/libhv.so`）。static 包把 `libhv.a` 链进可执行文件。

```
rtunnel-relay-<arch>-<build>[-dynamic]-<ver>/
├── install.sh                     唯一入口，幂等，支持 --status/--rollback
├── install_common.sh              三个 install.sh 共用的原语（manifest 解析/校验/切链/回滚/清理）
├── manifest.json                  name/version/arch/build_type/link_type/binary/commit/built_at
├── SHA256SUMS                     包内文件校验清单（install.sh 会核对）
├── bin/
│   ├── rtunnel-relay
│   ├── rtunnel-client             自举副本：下一版用它下载
│   ├── rt-bootstrap.sh            自举脚本副本（安装到 prefix）
│   ├── restart.sh                 无 systemd 环境的重启脚本（安装到 prefix）
│   └── install-boot.sh            无 systemd 的开机自启（crontab，--boot 时调用）
├── lib/libhv.so                   （仅 dynamic 包）可执行文件 RPATH=$ORIGIN/../lib 加载
├── etc/relay.args.example         → /etc/rtunnel/relay.env（不覆盖现网）
└── service/rtunnel-relay.service  @PREFIX@/@STATE_DIR@/@FRONTEND_ARGS@ 由 install.sh 渲染

rtunnel-client-<arch>-<build>[-dynamic]-<ver>/
├── install.sh
├── install_common.sh
├── bin/rtunnel-client
├── bin/rt-bootstrap.sh
├── lib/libhv.so                   （仅 dynamic 包）
├── etc/client.args.example        RT / ATK_FILE / SERVER / TOKEN
└── service/rtunnel-client-socks.service   可选常驻 SOCKS

rtunnel-agent-<lite|web>-<arch>-<build>[-dynamic]-<ver>/
├── install.sh
├── install_common.sh
├── bin/rtunnel-agent             统一入口名；variant 只写在 manifest
├── bin/agent-boot-check.sh
├── bin/rt-bootstrap.sh
├── bin/rtunnel-client
├── bin/rtunnel-agent-root        root 辅助可执行文件（仅 root 安装时落到 /opt/rtunnel/agent-root）
├── lib/libhv.so                  （仅 dynamic 包）
├── etc/rtunnel-agent.json
├── plugins/                      随包插件（<id>/lib<id>.so + plugin.json + README.md）
└── service/rtunnel-agent{,-root}.service
```

- 三个包都带 `install_common.sh`，`install.sh` 从脚本同目录引入它，安装后再复制到 prefix：
  设备上单独执行 `$PREFIX/install.sh --status/--rollback` 不依赖包目录。**不要单独拷贝
  `install.sh`**——缺了公共库会直接退出 2（这是有意的：宁可报错，也不要跑一份少了校验的旧脚本）。

- 压缩：`tar --format=ustar | gzip -9 -n`，同时产出 `<pkg>.tar.gz.sha256`
- agent 的文件名与解压目录都保留 `lite|web`；`manifest.json` 中 `binary` 固定为
  `bin/rtunnel-agent` / `bin/rtunnel-relay` / `bin/rtunnel-client`
- 包名从旧格式 `rtunnel-<component>[-<variant>]-<version>-<arch>.tar.gz` 迁移到新格式，
  管理面解析器（`deploy/pkg_name.hpp`）、OTA 页面、`rt-bootstrap.sh`、发布脚本都同时认新旧命名，
  同版本选包优先 `release` 再 `static`

## 2. 仓库布局

```
<admin-file-dir>/
└── packages/
    ├── relay/
    │   ├── 1.4.130/x86_64/rtunnel-relay-x86_64-release-1.4.130.tar.gz(+.sha256)
    │   ├── 1.4.130/x86_64/rtunnel-relay-x86_64-release-dynamic-1.4.130.tar.gz
    │   ├── 1.4.129/x86_64/…                       保留上一版，回滚不用找构建机
    │   ├── latest/x86_64-release-static.json      含 version/file/sha256/build_type/link_type
    │   ├── latest/x86_64-release-dynamic.json
    │   └── latest/x86_64.json                     release+static 兼容旧客户端
    ├── agent/
    │   ├── 1.4.130/armv7l/rtunnel-agent-{lite,web}-armv7l-release-1.4.130.tar.gz
    │   └── latest/armv7l-{lite,web}-release-static.json（+ 旧版 armv7l-{lite,web}.json）
    └── client/
        ├── 1.4.130/x86_64/…
        └── latest/x86_64-release-static.json（+ 旧版 x86_64.json）
```

`latest` 指针最后上传，避免指向半截文件；包与指针在同一仓库，下载时用指针里的 sha256 兜底。

## 3. 命令链路

构建 → 打包 → 发布 → 自举的具体命令只在 [`../../deploy/DEPLOY.md`](../../deploy/DEPLOY.md)
的「发布规范」维护，这里不重复。链路本身是：构建（统一 `build.sh`，架构/构建形态/链接类型三维，内嵌前端）→ 打包（三组件同构，agent 分 lite/web）
→ 发布到 `<admin-file-dir>/packages/`（同 sha256 幂等跳过）→ 目标机用 `rt-bootstrap.sh`
取 `latest` 指针、校验 sha256、解包、执行包内 `install.sh`。

## 4. 自举时序

```
目标机
  │ 第 0 跳：预置一个 rtunnel-client（镜像内置 / scp 一次）
  │ RT=https://relay:9443  ATK_FILE=/etc/rtunnel/atk
  ▼
rt-bootstrap.sh --component relay --version latest
  ├─ client repo get packages/relay/latest/<arch>-<build>-<link>.json → version/file/sha256
  ├─ client repo get packages/relay/<ver>/<arch>/<pkg>.tar.gz --resume
  ├─ sha256 与 latest 指针比对（失败退出 5）
  ├─ tar -xzf → rtunnel-relay-<arch>-<build>[-dynamic]-<ver>/
  └─ install.sh（零参数：包目录=解压目录）
       ├─ manifest 架构/版本自检 + SHA256SUMS 核对
       ├─ relay：写空闲 A/B 槽（bin/rtunnel-relay-a|b），原子切换 rtunnel-relay 软链
       │  agent：写空闲 A/B 槽（bin/rtunnel-agent-a|b），写槽位元数据/previous/pending 后切软链
       ├─ 自举副本 bin/rtunnel-client、install.sh 副本
       ├─ unit 渲染并 enable，--start/--restart 才动服务
       └─ 重启后健康检查失败 → 自动回滚一次（退出 7）
```

安装布局（三个组件一致）：

```
/opt/rtunnel/<component>/
├── bin/rtunnel-relay-a|b      relay 的两个槽位
├── bin/rtunnel-agent-a|b      agent 的两个槽位（variant 与版本记在 state/slot-a|b）
├── bin/<component>-<ver>      版本化实体（client 用）
├── bin/<component> -> …       当前版本/当前槽
├── bin/rtunnel-client         自举副本（relay/agent 包）
├── lib/libhv.so               动态链接包安装的共享库（RPATH=$ORIGIN/../lib）
├── state/previous             上一槽/上一版，供 --rollback
├── state/pending              agent OTA 待确认（boot-check 计数与自动回滚）
├── install.sh                 日常 --status/--rollback
└── service/<unit>
/etc/rtunnel/relay.env         只在新装时写示例
/etc/rtunnel/client.env
/opt/data/etc/rtunnel-agent.{json,args}   设备数据分区（不变）
```

## 5. install.sh 契约

三个组件的 `install.sh` 都是**零参数可用**：在解压出来的包目录里 `sudo sh install.sh` 即可。
包目录取脚本自身位置（有 `manifest.json` 就认），版本/架构读 `manifest.json`。参数只用于
覆盖默认行为（非默认路径、只装文件、强制降级）：

```
sudo sh install.sh                                     # 在包目录里：零参数
install.sh [--pkg-dir DIR] [--prefix P] [--start|--restart] [--no-units] [--boot] [--force]
install.sh --rollback [--prefix P] [--restart]
install.sh --status   [--prefix P]
install.sh --check    [--prefix P] [--version VER]     # agent：安装验收
```

启动策略（relay/agent 一致）：不给 `--start`/`--restart` 时，**已有配置/已接入的机器**
装完自动重启（否则装的是新二进制、跑的还是旧进程）；**首次安装**只落文件并提示下一步
（relay 先改 `--admin-token`，agent 等管理台接入）。

在已安装的机器上（prefix 里的副本，旁边没有包）直接跑 `install.sh` 不带参数：
打印当前 version/previous/服务状态 + 升级方式，退出码 2，不会误装。

| 退出码 | 含义 |
|---|---|
| 0 | 成功 |
| 2 | 参数错误 |
| 3 | 权限不足（标准路径需要 root） |
| 4 | 缺文件 / 无可回滚版本 / 包内缺少必需文件（如 helper）或与设备不兼容 |
| 5 | 包校验失败（架构 / 版本 / SHA256SUMS） |
| 6 | 降级且未加 `--force` |
| 7 | 健康检查失败 / 安装验收不通过（agent 的 `--check` 也用这个码） |

硬规则：

1. **只做文件操作，唯一的例外是旧 root helper**：主 agent unit 不主动 stop（`--start` 才
   `enable`/`restart`）；root helper 是 root 拥有且在跑的可执行文件，不先 `stop` 就无法替换，
   所以已安装时会先停它、装完由 `--start` 一起拉起（见 `deploy/agent/install.sh:410`）。
2. **先校验后落盘**：架构、`--version` 自检、`SHA256SUMS` 全过才切换软链
3. **原子切换**：先建 `.tmp` 软链再 `mv -f` 覆盖，失败保留旧链接
4. 只保留当前与上一版，回滚永远有目标
5. **验收只有一份判据**：agent 的 `install.sh --check` 检查「二进制可执行 + 版本 +
   两条 unit 在跑 + 运行身份 + helper 握手」，`--start` 装完也调它；部署作业与内嵌
   安装脚本调同一条命令，relay 侧的遥测验收共用 `deploy/install_acceptance.cpp`
   （`checkInstalled` / `acceptanceHint`）。新增验收项改这两处，别在页面或 handler 里另写。

## 6. 安全边界

- 发布令牌只需 `repo.write`，下载令牌只需 `repo.read`；建议单独建「发布机」账号
- atk 只从 `--atk-file`（0600）或 `ATK` 环境变量读取，不入包、不进脚本默认值
- 仓库是可变存储，sha256 只能防传输损坏，不能防仓库被改；需要防篡改时在 manifest 上加
  ed25519 签名（公钥编进 client，`install.sh --require-signature`），私钥留在发布机
- 上传单文件受 `file.max_upload_mb`（默认 32 MiB）限制；大包先在「系统设置」调大

## 7. 已知边界

- 不做 deb/rpm、不做跨架构自动编译（`RTUNNEL_ARCH` + `RTUNNEL_PKG_RUNNER` 手工交叉）
- 不做灰度编排：沿用管理台的「分发任务」按设备批次推送
- agent OTA 仍按文件名区分 lite/web；包内布局已统一，OTA 侧只校验 `binary` 字段
