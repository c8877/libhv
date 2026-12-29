# 写一个插件：从源码到设备

这份文档只讲「新增/修改一个插件要动哪些文件、按什么顺序验证」。界面长什么样看
[`plugin-ia.md`](plugin-ia.md)，卡片与通道契约看 [`plugin-ui.md`](plugin-ui.md)，
交互规则看 [`plugin-ixd.md`](plugin-ixd.md)，运行时与安装校验看
[`agent-plugins.md`](agent-plugins.md)。开放平台（开发者账号、发布审核、类型/标签、评分排行与推荐）见
[`plugin-platform.md`](plugin-platform.md)。

## 1. 先决定放在哪一层

| 能力 | 放哪里 | 原因 |
|---|---|---|
| 设备采集、控制、诊断 | 插件 | 可以单独升级/回滚，不带 agent 走 OTA |
| 设备上报的会话、隧道、OTA | 核心 | 与 RTNP 帧和生命周期强耦合 |
| relay 侧的仓库、权限、任务 | relay | 不跑在设备上 |

一条判断标准：**这个能力失败时，能不能只回滚它自己？** 能就做成插件。
三类宿主（agent / relay / client）共用统一插件框架 ABI 3：头文件 `rtunnel/plugin/rt_plugin.h`，
运行时 `rtunnel/plugin/plugin_host.cpp`，插件只依赖 libc 与头文件，不链接 libhv，也不共享宿主的 C++ 类型。

## 2. 目录布局

```
rtunnel/plugins/<kind>/<id>/          # kind ∈ agent / relay / client
├── plugin.json          # 仓库/设备读取的元数据（版本唯一来源，含 "kind"）
├── README.md            # 设备「说明」页签与仓库详情页
└── plugin_<name>.cpp    # 描述符 + kUi + op 分发
```

- `<id>` 用小写字母、数字、`-`（如 `sysop-net`、`sysinfo-storage`），必须与包内目录、
  `lib<id>.so`、`plugin.json.id` 完全一致。
- 实现代码可以复用 `agent/` 下的 service（如 `agent/sysop_net.cpp`），但插件只链接
  自己用到的那份；不要为了省事把整组实现打进一个 `.so`。
- 插件自己需要的落盘状态放 `host->data_dir()`（`/opt/data/etc/plugins/<id>`），
  不要写到 `/etc` 或 agent 的配置目录。

## 3. 描述符与版本

`plugin.json`（v2 开放平台元数据，`schema`: 2；完整字段/取值规则见
[`plugin-platform.md`](plugin-platform.md) §3）：

```json
{
  "schema": 2,
  "id": "sysop-svc",
  "kind": "agent",
  "name": "服务",
  "version": "1.2.12",
  "arch": "all",
  "description": "systemd 服务列表、启停与 journal 日志",
  "publisher": "official",
  "type": "ops",
  "category": "system",
  "tags": ["系统", "服务"],
  "keywords": ["systemd", "journalctl"],
  "license": "MIT",
  "homepage": "https://example.com/sysop-svc",
  "repository": "https://github.com/example/rtunnel-plugins",
  "host_min": "1.6.0",
  "default_enabled": true,
  "changelog": "一句人话，说明这次改了什么"
}
```

- v2 发布必填：`schema=2`、`id/kind/name/version/arch/description/publisher/type/category/tags/keywords/license/changelog`；
  `type`、`category` 必须是当前启用的字典项（`GET /api/v1/plugin-taxonomy`），`tags` ≤8、`keywords` ≤16（单个 2–20 字符），
  `homepage`/`repository` 只接受 `http(s)://`，`license` 使用 SPDX 标识。
- `version` 为 SemVer；已发布的版本不可覆盖，新版本必须大于已发布最大版本，`changelog` 不得与上一已发布版本相同。
- `publisher` 是开发者 `devkey`，发布账号必须是该开发者成员；README 至少一级标题 + 两个 `##` 分节（声明了 ops 时其中一节包含「操作」）。
- 本地先跑 `rtunnel-client plugin lint` 核对元数据/README/产物，再发布；`default_enabled` 缺省仍为 `false`（安装后不自动加载）。

`plugin_<name>.cpp` 里的 `kDesc` 元数据不再手写，而是引用 CMake 配置期生成的
`plugin_meta_generated.h`（来源就是 `plugin.json`）：

```cpp
#include "plugin_meta_generated.h"

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysop_svc::id,
    rt_plugin_meta_sysop_svc::name,
    rt_plugin_meta_sysop_svc::version,
    rt_plugin_meta_sysop_svc::description,
    kUi,
    kOps,
    rt_plugin_meta_sysop_svc::arch,
    nullptr,             // doc_md；包里的 README.md 优先
    rt_plugin_meta_sysop_svc::default_enabled,
    "",                  // build_time：固定空串，保证同一份源码构建结果一致
};
```

规则：

- **可复现构建**：`build_time` 固定写 `""`，不要用 `__DATE__`/`__TIME__`；同一份源码重复构建的 `.so` 应一致，否则同版本发布会因 sha256 变化被误判为新产物，已发布版本也会被重复提交并触发不可覆盖校验。
- **元数据唯一来源是 `plugin.json`**：`id`（必须等于目录名）、`name`、`version`、
  `description`、`arch` 缺一不可，`default_enabled` 缺省为 false；改版本只改
  `plugin.json`，`kDesc` 编译期自动跟随，不要再手写第二份字符串。
- 插件版本独立于 agent 版本，按内容递增（`1.2.12 → 1.2.13`）；只有 ABI 变化才需要
  跟 `RT_PLUGIN_ABI` 一起讨论。
- `agent_min` 是能用这个插件的最低 agent 版本；用到新宿主 API 时必须抬。
- `arch` 写 `all` 或具体架构（`x86_64` / `armv7l` / `aarch64`）；宿主安装时校验，
  仓库按架构分目录。
- 改了界面 schema 就同时把 `schema_version` 抬一档（见第 5 节），并在 changelog 里写清。

## 4. ABI 与线程模型

```c
const rt_plugin_desc* rt_plugin_entry(void);
char* rt_plugin_invoke(const char* op, const char* params_json);
void  rt_plugin_free(char* s);
int   rt_plugin_init(const rt_host_api* host);     // 可选
void  rt_plugin_shutdown(void);                    // 可选
int   rt_plugin_busy(void);                        // 可选：有长任务在跑时返回非 0
char* rt_plugin_stream(const char* op, const char* params_json); // 可选，流式 op
```

- 所有跨边界数据都是 JSON 字符串，返回的 `char*` 用 `malloc` 分配，由宿主调
  `rt_plugin_free` 释放（或插件自己实现 free，二者必须匹配）。
- `invoke` 会被多个线程并发调用（采集、卡片订阅、页面动作），插件自己保证线程安全；
  共享状态加锁，别把 `g_host` 指向栈上对象。
- `rt_plugin_init` 里保存的宿主指针是进程级的，可以在后台线程继续用；不要在
  `shutdown` 之后再碰它，也不要留下线程或 fd。
- **插件是按需加载、空闲自动卸载的**：宿主启动时不 dlopen，第一次调用才加载；空闲
  超过 5 分钟（且没有在途调用、没有插件流、租约到期）会被 `shutdown` + `dlclose`，
  下次调用再加载。所以内存里的状态（采样缓冲、作业进度）跨卸载就没了——需要保留的
  自己落盘到 `data_dir`，不能被打断的长任务必须导出 `rt_plugin_busy`（返回非 0 时
  宿主跳过回收）。`shutdown` 里必须停掉自己起的线程，否则 `dlclose` 后线程还在跑
  已卸载的代码。
- 导出符号只允许 `rt_plugin_*`：构建用 `-fvisibility=hidden` + `--exclude-libs,ALL`，
  否则插件里的 `rtsysop::run` 会抢掉 agent 的同名桥接符号，表现为无限递归。
- 返回体上限 30KB（本地接口与 relay 都会截断），查询类 op 要支持分页/过滤，
  不要把整张表一次吐出来。

### 入口样板用 `RT_PLUGIN_INVOKE`

`agent/plugin/rt_plugin_json.hpp` 提供参数解析、应答分配与异常兜底，插件里只写分派：

```cpp
#include "rt_plugin.h"
#include "rt_plugin_json.hpp"

static json runPlugin(const std::string& op, const json& p) {
    if (op == "list") return listJson(p);
    return json{{"ok", false}, {"error", "不支持的操作: " + op}};
}

RT_PLUGIN_INVOKE(runPlugin, "服务管理返回异常")
```

展开结果与手写等价：参数不是对象时按空对象处理、返回非对象时用第二个参数兜底、
异常转 `{"ok":false,"error":...}`。**不要**再各写一份 `malloc+memcpy` 的应答函数
（`dupStr`/`dupJson` 那类），宿主只认 `rt_plugin_free` 释放，多一份实现就多一处内存约定。

### 特权操作

agent 以 `rtunnel` 账号运行，需要 root 的动作用宿主 API：

```cpp
json r = json::parse(host->root_call("svc_logs", params.dump(), 9000), nullptr, false);
```

新增特权 op 时先在 `agent/sysop_service.cpp` 的白名单里加（参数校验 + 固定 argv +
超时），再在插件里调用；helper 不可用时直接报「root 辅助服务未运行」，不要回退到
`sudo` 或本地执行。

## 5. 界面 schema

`kUi` 是一段 `R"JSON(...)JSON"`。最小骨架：

```json
{
  "schema_version": 3,
  "title": "服务",
  "nav": [
    {
      "id": "svc",
      "label": "服务",
      "cards": [
        {
          "id": "svc-list",
          "type": "table",
          "title": "服务",
          "sub": "5 秒刷新；启停立即生效",
          "load": "svc_list",
          "data_path": "rows",
          "refresh_ms": 5000,
          "search": true,
          "empty": "没有匹配的服务",
          "columns": [
            { "key": "unit", "label": "服务" },
            { "key": "active", "label": "状态", "format": "tag" }
          ],
          "actions": [
            { "label": "重启", "op": "svc_action", "params": { "unit": "$row.unit", "verb": "restart" },
              "when": { "field": "active", "equals": "active" },
              "confirm": "$row.unit？" }
          ]
        }
      ]
    }
  ]
}
```

约定（详细能力见 `plugin-ui.md`）：

- 一个 `nav` 是一个分组。**按任务分**（地址/路由、账号、外设类别），不要把单张卡
  单独成一个分组，除非它是独立设备类别。
- 每张卡必须有 `sub`（说明数据来源、刷新节奏或风险），表格必须有 `empty`。
- `schema_version`：当前宿主支持 4（v2 增加 `chart`/`row_edit`，v3 增加 `stats`/`console`/`row_detail`/选择联动/抽屉表单/`rollback`/折叠卡片/`show_if` 组合，v4 曾增加 `filetree` 文件管理卡片，该原语已于 2026-12-18 移除，宿主仍接受 4）。改掉卡片语义、删字段、改 `data_path` 时抬一档；
  高于 `RT_UI_SCHEMA_VERSION` 的插件会被拒绝加载。
- `meta_scope` + `meta_key`：允许管理台给条目起名/写备注（存 relay，不写设备）。
  新增 scope 时同步 `relay/admin/backend/device/plugin_meta.cpp` 的 `kScopes`。
- 表单字段可以挂 `ai_form`（提示词键，如 `sysop.network.net_static`）。字段名与提示词
  不一致时用 `ai_map` 声明 `提示词键 → 表单字段`；纯开关或固定枚举用 `ai_skip` 跳过。
- 长任务（目录扫描）声明 `cancel_op`，并在 op 里真正支持取消；只隐藏按钮不算。
- 危险动作 `danger: true` 必须带 `confirm`，确认文案点名对象（`$row.unit`、`$form.ifname`）。
- 卡片渲染只认 Element 组件与 `shared/*` 内核，不要为单个插件写页面。

## 6. ops 声明

```cpp
const char* kOps = R"JSON([
 {"name":"svc_list","title":"服务列表","write":false,"timeout_ms":9000},
 {"name":"svc_action","title":"服务启停","write":true,"timeout_ms":30000}
])JSON";
```

- 未声明的 op 会被宿主直接拒绝；`write: true` 的 op 只能经 `plugin_call_write`
  进入，relay 侧校验 `device.plugin.write` 并写审计。
- `timeout_ms` 是宿主等待上限，超时返回 `{"ok":false,"error":"timeout"}`；
  阻塞型 op 在 agent 的 worker 线程里跑，不要自己 sleep 占线程。
- 返回统一信封：`{"ok":true,"data":{...}}`，失败 `{"ok":false,"error":"人话原因"}`。
  错误信息要能直接给现场看，不要只回 errno。

## 7. 接进构建

- 每个插件只需要一个目录 `plugins/<kind>/<id>/`，放 `plugin.json`、`README.md` 和若干 `.cpp`
  （入口/op 实现，`rt_plugin_desc kDesc` 引用 `plugin_meta_generated.h` 里的
  `rt_plugin_meta_<id>` 命名空间）。
- 在 `rtunnel/CMakeLists.txt` 里调用一次统一入口：

```cmake
rtunnel_add_plugin(agent sysinfo-metrics)               # 自动收集 plugins/agent/<id>/*.cpp
rtunnel_add_plugin(agent sysinfo-storage)
rtunnel_add_plugin(relay relay-netprobe)
rtunnel_add_plugin(client client-netprobe)
```

  它会完成：`MODULE` 目标 `rtunnel_<id>_plugin`、`OUTPUT_NAME`/输出目录
  `plugins/<id>`、`-fvisibility=hidden`、`-static-libstdc++`、非 Debug 的
  `-Os -ffunction-sections -fdata-sections` + `--gc-sections`、`plugin.json`/`README.md`
  复制，并把目标登记进聚合目标 `rtunnel-plugins`。`plugin.json` 有目录但没调用
  `rtunnel_add_plugin()` 时 CMake 配置期直接报错。
- 系统运维组（host/proc/svc/sec/net/dev）用 `RTUNNEL_SYSOP_GROUPS` 循环逐个调用
  `rtunnel_add_plugin`；需要走系统运维 op 分发的插件仍要改 `agent/sysop_route.cpp`。
  页签顺序与分类**不用登记**：
  在 `kUi` 里写 `"order": 120, "category": "运维"` 即可，前端按 `order` 排、命令面板按分类分组。
- **改动特权 op 的插件不能只发插件**：helper 的兼容指纹覆盖 `agent/sysop_*.cpp`、
  `agent/sysop_*.inc` 与 `agent/sysop_route.cpp`。这些文件变了，指纹就变，设备上必须
  重装 agent（换 helper），否则运行期会报「不支持的操作」或跑旧逻辑。只改 `kUi`、
  只读 op、或纯前端行为不受这条约束。
- **换 helper 时同一批要把插件也重新部署**：`/opt/data/plugins` 里的已安装版本带的是
  它自己编译时的指纹，会盖住随包插件。agent 换新 helper 之后，旧插件一律报
  「root 辅助程序不兼容」；新版 sysop 插件在 `rt_plugin_init` 里通过宿主的 `rt_host_api.helper_id`
  对齐指纹，升级后只需重新部署一次 M 版插件（更早的插件没有拿宿主指纹，才会报这句）。发布 helper 变更的批次里，用插件中心
  把受影响的插件按同版本重发一次，或删掉已安装版本回落到随包版本。

## 8. 插件 IDE 自动交付闭环

普通新建开发不是只生成源码：默认执行 generate → skeleton → develop → verify → compile → package → publish → deploy。发布前自动递增 patch 版本，并把版本同步到项目 spec、编译生成的描述符和仓库清单。relay 插件在当前 Relay 安装、启用并调用无参只读 op；agent 插件等待编程 Agent 所在设备的部署任务结束，再逐台执行 plugin_enable 和只读 plugin_call；client 插件只报告需要客户端本机安装验证，不伪造远程部署成功。

生成阶段可用 `clarification` 返回阻塞性问题。Relay 将该轮作业持久化为 `needs_confirmation`，保留会话中的问题及计划阶段，且不执行后续阶段。回答在同一项目创建一轮新作业，继续原阶段计划与目标；若无法续接 Agent 会话，显式标明回退或不支持。

续开发与反馈迭代显式关闭 publish/deploy，只生成候选包；候选包必须独立回归、人工确认后再发布。已恢复旧项目但输入明显的新插件或新宿主需求时，IDE 先要求新建会话，避免把新需求写进旧插件。

## 9. 构建、打包与发布（唯一流程）

插件是独立分发的产物，编译、优化级别、strip、导出符号与上传发布都在统一入口里，
不跟宿主工程的 `CMAKE_BUILD_TYPE` 走（以前 x86_64 按 Release 出 `-O3`、ARM 按
MinSizeRel 出 `-Os`，同一个插件两种体积口径）。

| 阶段 | 命令 | 产物/落点 |
|---|---|---|
| 统一入口 | `./rtunnel/deploy/build.sh --component plugin --kind <agent|relay|client> --arch armv7l`（配置 + 构建聚合目标 `rtunnel-plugins-<kind>` + 收集校验） | `build/deploy/plugins-<kind>-armv7l/plugins/<kind>/<id>/`（含 `manifest.json`） |
| 单独编译 + 裁剪 + 校验 | `./rtunnel/deploy/build_plugins.sh --arch armv7l`（复用已有构建目录） | 同上 |
| 随包进 agent | `./build_mp135.sh` 或 `build.sh --component all/agent` → `build_packages.sh` | 自动选 `build/deploy/plugins-agent-<arch>/plugins`；包内 `plugins/agent/<id>/`，装机落到 `/opt/data/plugins/agent/<id>`（旧 `plugins/<id>` 仍兜底） |
| 本地检查 | `rtunnel-client plugin lint --build-dir DIR [--kind K] [--arch A] [--developer devkey]` | 校验 v2 元数据、类型/分类字典、README 分节与包产物，不联网 |
| 入库 | `./rtunnel/deploy/publish.sh --component plugin --kind <kind> --arch armv7l`，或 `publish_plugins.sh --kind <kind> --arch armv7l [--ids a,b]`（薄壳，转调 `rtunnel-client plugin publish --kind`）；也可 `rtunnel-client plugin publish --developer <devkey> --atk-file <file>` | 仓库 `plugins/<kind>/<id>/<ver>/<arch>/`（含签名 `plugin.sig`） |
| 批量部署 | 上一条再加 `--deploy devid,...`；或 `rtunnel-client plugin deploy/jobs/cancel` | 任务队列 → 设备 `plugins/stage/` → `plugin_install` |

`rtunnel-client plugin` 子命令组统一承载插件仓库操作（复用 `client_http.hpp` 的
ATK/TLS/分片实现，不再依赖 curl + python3）：

| 子命令 | 作用 |
|---|---|
| `publish --build-dir DIR [--arch A] [--ids a,b] [--version V] [--deploy devs] [--dry]` | 上传 + 入库 + 可选批量安装 |
| `list` / `get --id ID` / `doc --id ID` | 仓库列表、版本详情、README |
| `download --id ID [--version V --arch A] [--out F]` / `delete --id ID --version V --arch A` | 下载 / 删除版本 |
| `deploy --id ID --devices devs [--action ...]` / `jobs [--batch B]` / `cancel --job ID` | 部署与任务查询/取消 |

规范（脚本会拦住不合规的产物）：

- **优化级别**：非 Debug 一律 `-Os -ffunction-sections -fdata-sections`，链接加
  `-Wl,--gc-sections`；Debug 保留 `-O0`。这组参数在 `rtunnel_add_plugin()` 里统一施加，
  新增插件只调用一次函数，不再维护 target 清单（`build_mp135.sh` 也只构建 `rtunnel-plugins`）。
- **strip**：发布/进包的一律 `strip --strip-all`；构建树不 strip，留给 UI 用例和回溯。
  client `plugin publish` 见到 `.symtab` 直接拒绝（`--allow-unstripped` 只给排障用）。
- **导出符号**：只允许 `rt_plugin_*`（`entry/invoke/free` 必选，`init/shutdown/stream/busy`
  可选）；多一个就按符号抢占处理。
- **依赖**：不许出现 `NEEDED libhv.so`，设备上没有这个库。
- **架构**：ELF 头必须与 `--arch` 一致；x86_64 用 `build_static`，armv7l 用
  `build_mp135`，交叉 strip 用 `arm-linux-gnueabi-strip`（先 source 工具链 env）。
  `package_agent.sh` 打包时还会核对插件架构与目标一致，避免混入另一种架构的暂存产物。
- **上传与权限**：`rtunnel-client plugin publish` 走插件专用上传通道
  `POST /api/v1/plugins/upload/:name` + `GET /api/v1/plugins/upload-status/:name`
  （分片续传、sha256 跳过、TLS 校验都在 client 内），入库 `commit`、部署 `deploy` 也由
  client 发 JSON 请求。平台管理员用 `plugin.write` 可直接发布；普通开发者账号用
  `plugin.publish` + 所属开发者成员身份提交，进入待审核队列（`state=pending`），审核通过后公开；
  发布令牌是用途 `plugin_publish` 的 `atk-`（只能继承所属账号的 `plugin.read/plugin.publish`，
  不能管理令牌、审核或评分）。不再需要文件仓库的 `repo.write`。
  `publish_plugins.sh` 只是参数薄壳，不要再往脚本或页面里另写分片上传/裸 curl。
- **版本**：`plugin.json.version` 是唯一来源（`kDesc` 经生成头文件引用），改实现就递增，
  不要只改代码不改版本——仓库和设备都会显示旧版本。插件不随 rtunnel 版本号走，也不区分
  debug/release、static/dynamic；`build.sh --component plugin` 只按架构产出可发布插件目录，
  `publish.sh --component plugin` 不带 `--version` 时按各插件自己的版本发布。

体积参考（1.2.x，strip 后）：armv7l 80–170 KB，x86_64 240–840 KB。

本地验证：

```bash
# 生命周期/ABI/schema 约定（样本插件固定用 sysop-host，其它 id 不要喂给它）
./build/bin/rtunnel-plugin-test build/plugins/sysop-host/libsysop-host.so

# 改前端或 schema 后
cd rtunnel/relay/admin/web && npm run check:ui
./rtunnel/tests/ui/run-ui.sh admin/plugin-svc    # 用例在 tests/ui/admin/plugin-*.js
```

`-Os` + `gc-sections` 之后要按 id 抽验：先调一次该插件的主要读 op（按需加载会把
它拉起来），再跑 `plugin_list` 看 `loaded=true`，避免裁掉只在特定路径用到的符号。

## 9. 设备侧安装与回滚

- 设备侧安装顺序：推 tar.gz 到 `plugins/stage/<id>/<version>/` → `plugin_install` → 写版本目录后删除暂存包
  `<primary>/<id>/versions/<ver>/` → `current` 软链 → 卸载旧版本 → 加载新版本。
- 失败会保留 `previous` 供 `plugin_rollback`；回滚后 `active_version` 必须跟着变。
- 升级后检查 `plugin_list` 里的 `active_version` 与 `loaded`，确认新 `.so` 真的加载了；
  只换文件不重载是现场最常见的问题。
- `/opt/data/plugins` 里的已安装版本会盖住随包插件；换过 helper 的批次要把插件一起
  重新部署，否则特权 op 报「root 辅助程序不兼容」（见 §7 最后两条）。

## 10. 上线前检查清单

- [ ] `plugin.json.id` = 目录名 = `lib<id>.so`，`arch` 与目标机一致
- [ ] `plugin.json.version` 已递增（`kDesc` 由生成头文件引用它，不用再对第二份），changelog 写人话
- [ ] 每个 op 在 `kOps` 里声明，写操作标 `write: true`，超时合理
- [ ] 返回 `{ok,data}` / `{ok,error}`，错误可直接展示
- [ ] 界面：每张卡有 `sub`，表格有 `empty`，分组按任务，危险动作有具名 `confirm`
- [ ] 需要 root 的动作走 `root_call`，helper 不在时有明确报错
- [ ] `schema_version` 与改动匹配，`meta_scope` 已登记，`ai_form` 通过 `check:ui`
- [ ] `rtunnel-plugin-test`、相关 UI 用例通过
- [ ] 在目标架构上真实加载过（`plugin_list` 的 `loaded=true`），再发批量部署