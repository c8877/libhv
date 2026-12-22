# 构建、测试与发布

## 构建

```bash
# 仓库根目录（libhv/）；产物在 build/bin/rtunnel-*
./enp_build.sh --static --shared

# TLS / mTLS（relay 账号库也需要 OpenSSL）
./enp_build.sh --static --shared --with-openssl

# 只改后端时
cmake --build build --target rtunnel-relay -j8

# 内嵌前端的单文件 relay（构建期把 web/dist 压进二进制，约 +0.8 MB）
cmake .. -DRTUNNEL_ADMIN_WEB=ON
cmake --build build_static --target rtunnel-relay-embedded -j8

# 设备离线的交叉编译
./build_mp135.sh
```

管理台、设备本地页和 client 控制台（`relay/admin/web`）：

```bash
cd rtunnel/relay/admin/web
npm install
npm run check:ui      # 组件规约 + Markdown + AI 表单 + 概览阈值（check:health）
npm run check:docs    # 接口文档与 admin_routes.cpp 对表
npm run dev           # 本地开发，代理到 relay 管理端口
npm run build         # → dist/，配合 --admin-docroot
npm run build:local   # → rtunnel/agent/web/index.html（设备本地页，构建产物不要手改）
npm run build:client  # → rtunnel/client/web/index.html（client 控制台，构建产物不要手改）
```

改页面必跑 `check:ui` + `build`；`build:local` / `build:client` 已内置 `check:ui`，不用手抄步骤。

`agent/web/index.html` 与 `client/web/index.html` 虽然也是构建产物，但**要提交**：CMake 直接把
它们嵌进二进制，提交后新克隆的机器不装 Node 也能构建 agent/client（只有改前端的人需要 npm）。
改动前先跑对应的 `build:local` / `build:client` 重新生成，不要手改这两个文件。

## 测试

### 数据面与端到端

```bash
make rtunnel_test                        # 明文
RTUNNEL_TLS=1 make rtunnel_test          # TLS
RTUNNEL_MTLS=1 make rtunnel_test         # mTLS（证书 SAN 必须等于 devid，含负向用例）
RTUNNEL_UDS=1 make rtunnel_test          # 本地入口走 UDS（需 -DENABLE_UDS=ON）
```

**搭环境用 `tests/lib/e2e.sh` 与 `tests/e2e.py`**：起 relay/agent、分配端口、初始化管理员、
等日志就绪都在这两份里（`e2e_init/e2e_start_relay/e2e_start_agent` 与
`start_relay/start_agent/Admin/wait_log`）。新增用例不要自己再写一份 `free_port`/`cleanup`；
与用例特有的步骤（装包、造目录树、TLS 证书）留在脚本里。

```bash
python3 rtunnel/tests/e2e_failover.py      # 双 relay 故障切换
python3 rtunnel/tests/e2e_alerts.py        # 告警（本地 webhook sink）
bash    rtunnel/tests/ota_e2e.sh           # OTA 安装/重启/版本确认 + 错误架构拒绝
bash    rtunnel/tests/dist_scope_e2e.sh    # 分发/OTA 的设备范围授权
bash    rtunnel/tests/sysinfo_e2e.sh       # 挂载字段全量/增量 + 离线缓存
bash    rtunnel/tests/net_e2e.sh           # 网络/IPC 快照、进程归属、缓存与回退
bash    rtunnel/tests/proc_e2e.sh          # 进程列表/详情/信号与 device.proc 权限
python3 rtunnel/tests/stream_idle_e2e.py   # 流空闲回收：闲置 RESET、活跃流保留
python3 rtunnel/tests/stream_kick_e2e.py   # 踢流：新连接抢占旧连接、旧连接收到 RESET
python3 rtunnel/tests/rid_e2e.py           # 请求 id：响应头 → 访问日志 → 内部代理 → OPEN
python3 rtunnel/tests/permission_e2e.py    # 权限：混合组端口范围、WS 按会话判定身份
python3 rtunnel/tests/security_profile_e2e.py # 准入等级 0–3：dtk/TLS/mTLS 与设置页校验
python3 rtunnel/tests/usage_e2e.py         # 用量：流量/会话/在线计量、日聚合
python3 rtunnel/tests/tenant_e2e.py        # 多租户：隔离、停用、用量归集、套餐
python3 rtunnel/tests/bandwidth_e2e.py     # 带宽整形：限速生效、不丢数据
python3 rtunnel/tests/billing_e2e.py       # 费用：价目、金额、结算单状态机
python3 rtunnel/tests/admin_embedded_e2e.py # 内嵌前端：gzip、回退与优先级
python3 rtunnel/tests/packages_e2e.py      # 部署包：打包→发布→自举→篡改拒绝→回滚
python3 rtunnel/tests/self_update_e2e.py   # relay 自更新：A/B 槽切链→退出→service 拉起
python3 rtunnel/tests/exec_e2e.py          # 受控执行：白名单、分流、超时、plan/apply/verify
python3 rtunnel/tests/events_e2e.py        # 事件流 SSE：续传、隔离
python3 rtunnel/tests/playbook_e2e.py      # 自愈：自动执行/超限转审批/冷却/越权
python3 rtunnel/tests/ai_e2e.py            # AI 助手：配置、问答、提议作业、越权、上游报错
python3 rtunnel/tests/ai_session_e2e.py    # 会话落库、翻页、改名删除、重启后仍在
python3 rtunnel/tests/mcp_e2e.py           # OpenAPI 与 MCP：工具清单、只读默认、审计标记
python3 rtunnel/tests/compat_e2e.py        # HELLO 版本区间、低版本拒绝、高版本兼容
python3 rtunnel/tests/protocol_doc_test.py # 协议文档覆盖率（帧类型/常量）
python3 rtunnel/tests/deploy_e2e.py        # 管理台部署：私有 sshd 上真实 SSH/SFTP/install.sh
python3 rtunnel/tests/relay_sync_e2e.py    # 中继列表下发：once/波次、暂停继续取消、统一任务视图
python3 rtunnel/tests/task_migrate_e2e.py   # 旧任务表迁移：三类行映射、旧表删除、二次启动幂等
python3 rtunnel/tests/load_agent.py --devices 10000 --db <admin.db> --port <relay> --batch 1000  # 假 agent 建连压测
build/bin/rtnp-codec-test                  # 帧编解码往返与边界
build/bin/rtunnel-endpoint-test            # --server 地址解析单测
build/bin/rtunnel-ota-test                 # OTA 安装跟踪状态机（开始/重复/取消/掉线/坏 ACK）
build/bin/rtunnel-ota-pkg-test             # OTA 包解包安全：越界/链接/设备/截断/超大/manifest
build/bin/rtunnel-fs-archive-test          # 目录归档流往返：写 → gzip 解压 → 解包，内容与权限一致
build/bin/rtunnel-child-capture-test       # 子进程捕获：输出上限、超时杀组、取消、启动失败
build/bin/rtunnel-cookie-util-test         # Cookie 请求头兜底解析规则
build/bin/rtunnel-common-util-test         # shell 引号 / URL 编解码 / 递归建目录与删除
build/bin/rtunnel-api-input-test           # 管理面请求参数：devids 上限/去重、时间窗、重试次数
build/bin/rtunnel-dist-plan-test           # 分发行级规划：离线跳过、OTA 三种冲突、force、目标路径
build/bin/rtunnel-acl-test                 # 权限组求值：可见性/显式拒绝/令牌级规则/租户隔离
```

### CI

`.github/workflows/rtunnel.yml` 在 `rtunnel/**` 等路径变更时跑两个 job：

- **backend**：CMake（`-DWITH_OPENSSL=ON`）编 `rtunnel-relay/agent/client`，跑九个 C++ 单测
  （`rtunnel-ota-test` / `rtunnel-ota-pkg-test` / `rtunnel-fs-archive-test` / `rtunnel-child-capture-test` /
  `rtunnel-cookie-util-test` / `rtunnel-common-util-test` / `rtunnel-api-input-test` / `rtunnel-dist-plan-test` / `rtunnel-acl-test`），再跑
  `protocol_doc_test.py`、`e2e.py`、`rid_e2e.py`、`permission_e2e.py`（合计约 1 分钟）。
  失败时打印 `/tmp/rtunnel-e2e/*.log`。
- **frontend**：`npm ci && npm run build`，也就是 `check:ui`（组件规约）+ `check:docs`
  （路由↔文档、权限约定）+ `vite build` + openapi + precompress。

本地等价命令：

```bash
cmake -S . -B build -DWITH_OPENSSL=ON -DBUILD_EXAMPLES=OFF && \
  cmake --build build --target rtunnel-relay rtunnel-agent rtunnel-client -j"$(nproc)"
python3 rtunnel/tests/e2e.py && python3 rtunnel/tests/rid_e2e.py && python3 rtunnel/tests/permission_e2e.py
(cd rtunnel/relay/admin/web && npm ci && npm run build)
```

`deploy_e2e.py` 会在随机端口起一个只认 `/tmp` 下 `authorized_keys` 的私有 sshd，
不碰 `~/.ssh`，也不需要 root；覆盖 RSA/ed25519 私钥、密码错、主机密钥变化、
服务端慢发 banner、扫描双引擎、包路径越界。

e2e 里起 agent 的用例都要先登记设备凭据（准入只认 dtk + 指纹）：直接
`dev_cred.ensure(db, devid)`（Python）或 `tests/dev_cred.py <db> <devid>`（shell）拿一个 dtk
传给 `--dtk`，脚本会往测试库里写设备令牌与指纹。新增用例照这个模式写，不要绕过登记。

### UI（Playwright）

```bash
rtunnel/tests/ui/run-ui.sh                 # 全量（管理台 + 设备本地页）
rtunnel/tests/ui/run-ui.sh admin/deploy    # 单套
rtunnel/tests/ui/run-ui.sh list            # 列出全部套件
```

用例放 `rtunnel/tests/ui/{admin,local}/`，用 `lib/harness.js` 的 `check()`，
新增后登记到 `run-ui.sh` 的 `SUITES`。不要再把 UI 测试写到 `/tmp`——那里不会被回归。

覆盖：登录/权限、导航与侧栏排版、设备列表与详情、文件/服务/存储、部署与一键安装、
设备局域网（扫描与 nmap 场景）、告警、审计、设置页锚点、助手、表格排序分页、表单校验、
内嵌页与本地页。

## 打包

统一构建/打包入口是 `rtunnel/deploy/build.sh`，覆盖三个维度：

```bash
./rtunnel/deploy/build.sh --component all|relay|agent|client|plugin \
  --arch x86_64|armv7l --build-type release|debug --link static|dynamic \
  [--variant all|lite|web] [--version VER] [--out DIR] [--no-package]
```

- `static`（默认）：把 `libhv.a` 链接进可执行文件，单文件运行；
- `dynamic`：可执行文件链接 `libhv.so`（RPATH=`$ORIGIN/../lib`），包内带 `lib/libhv.so`，
  `install.sh` / relay 自更新安装到 `<prefix>/lib/`。
- 默认构建目录：`x86_64 release static` → `build_static`，`armv7l release static` → `build_mp135`，
  其他维度 → `build/rtunnel-<arch>-<build>-<link>`，互不覆盖。
- 包名：`rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz`，
  解压后的顶层目录与包名（去掉 `.tar.gz`）一致。
- 插件：`--component plugin --kind <agent|relay|client>` 只编译并校验对应 kind 的
  `rtunnel-plugins-<kind>`，暂存到 `build/deploy/plugins-<kind>-<arch>/`（`all`/`agent`
  也会顺带收集；源码在 `rtunnel/plugins/<kind>/<id>/`）；插件独立分发，版本取各
  `plugin.json`，没有 debug/release、static/dynamic 维度。发布走
  `publish.sh --component plugin --kind <kind> --arch <arch>`（或 `publish_plugins.sh`），
  `--component all` 同时发布已构建的三类插件产物。

三个组件同一套包格式；包内 `lib/` 仅在 dynamic 包出现：

```
bin/            实体二进制（relay/agent 为 a/b 槽，client 版本化）+ 软链 + agent-boot-check.sh
etc/            默认配置
lib/            dynamic 包：libhv.so（RPATH=$ORIGIN/../lib 加载）
service/        systemd unit（可选）
install.sh      只做文件操作：校验 manifest/版本/SHA256SUMS → 原子切软链
manifest.json   组件/版本/架构/变体/构建形态/链接类型
SHA256SUMS
```

已有产物单独打包：`./rtunnel/deploy/build_packages.sh <ver> --component all|agent|relay|client
--arch <arch> --build-type <build> --link <link>`；`package_agent.sh` / `build_mp135.sh` 只是兼容入口。
`build_packages.sh` 会按链接类型校验 ELF 动态段（static 不得 `NEEDED libhv.so`，dynamic 必须
有且 RPATH 包含 `$ORIGIN/../lib`）并核对随包 `libhv.so` 架构。

agent 包不带 `rtunnel-client` 与 `rt-bootstrap.sh`：升级由 agent 自己完成（`ota_install.cpp`），
首次接入走一键安装脚本，设备侧不需要 client。

`install.sh` 的退出码（2 参数错、3 权限不足、4 无可回滚版本、5 包校验失败、6 版本降级、
7 启后健康检查失败）以 [`design/deploy-packages.md`](design/deploy-packages.md) §5 为准。
`--start/--restart` 才动 systemd，重启失败自动回滚一次；没有 systemd 时改调
`restart.sh`，不会“假装启动成功”。容器里用 `--no-units`（`RTUNNEL_INSTALL_NO_UNITS=1`）
完全不碰 unit。

## 发布与自举

**操作步骤以 [`deploy/DEPLOY.md`](../deploy/DEPLOY.md)「发布规范」为准**，这里不重复命令：
一份手册里写顺序（构建 → 打包 → 发布 → 安装 → 验证），改流程只改那一处。
本节只说明仓库布局与两个约束：

- 发布顺序固定「先仓库、后安装」：`publish.sh` 幂等（同 sha256 跳过），失败重跑安全；
- `manifest.json` 里带 `commit` 与 `built_at`：版本号是提交序号，同一版本可能对应两次构建，
  对不上时用这两个字段确认设备上到底是哪次产物。

`rt-bootstrap.sh` 是目标机自举入口（取 latest → 下载 → 校验 → 解包 → `install.sh`），
日常运维用 `/opt/rtunnel/<component>/install.sh --status|--rollback`；
无 systemd 环境用包里的 `restart.sh`/`install-boot.sh`（容器与 `/tmp` 部署就是这种）。

仓库布局：

```
packages/<component>/<ver>/<arch>/<pkg>.tar.gz
packages/<component>/latest/<arch>.json          # agent 为 <arch>-<variant>.json
packages/<component>/<ver>/<arch>/manifest.json  # 包内副本
```

- `publish.sh` 需要 `atk-` 令牌（`ATK_FILE` 0600，不写进脚本或仓库）。
- 版本号取二进制 `--version`，架构取 `uname -m`；交叉编译用 `RTUNNEL_ARCH` 指定，
  两者不一致 `install.sh` 会拒绝。
- 测试环境直推（不经文件仓库）见 [`../deploy/DEPLOY.md`](../deploy/DEPLOY.md)。