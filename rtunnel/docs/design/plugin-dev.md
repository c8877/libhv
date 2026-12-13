# 写一个插件：从源码到设备

这份文档只讲「新增/修改一个插件要动哪些文件、按什么顺序验证」。界面长什么样看
[`plugin-ia.md`](plugin-ia.md)，卡片与通道契约看 [`plugin-ui.md`](plugin-ui.md)，
交互规则看 [`plugin-ixd.md`](plugin-ixd.md)，运行时与安装校验看
[`agent-plugins.md`](agent-plugins.md)。

## 1. 先决定放在哪一层

| 能力 | 放哪里 | 原因 |
|---|---|---|
| 设备采集、控制、诊断 | 插件 | 可以单独升级/回滚，不带 agent 走 OTA |
| 设备上报的会话、隧道、OTA | 核心 | 与 RTNP 帧和生命周期强耦合 |
| relay 侧的仓库、权限、任务 | relay | 不跑在设备上 |

一条判断标准：**这个能力失败时，能不能只回滚它自己？** 能就做成插件。
插件只依赖 libc 与 `agent/plugin/rt_plugin.h`，不链接 libhv，也不共享 agent 的 C++ 类型。

## 2. 目录布局

```
rtunnel/agent/plugins/<id>/
├── plugin.json          # 仓库/设备读取的元数据（版本唯一来源）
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

`plugin.json`：

```json
{
  "id": "sysop-svc",
  "name": "服务管理",
  "version": "1.2.12",
  "arch": "all",
  "description": "systemd 服务列表、启停与 journal 日志",
  "agent_min": "1.5.0",
  "default_enabled": true,
  "changelog": "一句人话，说明这次改了什么"
}
```

`plugin_<name>.cpp` 里的 `kDesc` 是编译进 `.so` 的副本：

```cpp
const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-svc",
    "服务管理",
    "1.2.12",            // 必须与 plugin.json 完全一致
    "systemd 服务列表、启停与 journal 日志",
    kUi,
    kOps,
    "all",
    nullptr,             // doc_md；包里的 README.md 优先
    1,                   // default_enabled
    __DATE__,
};
```

规则：

- **版本只有一个来源**：改功能就同时改 `plugin.json.version` 与 `kDesc` 的版本字符串。
  `rtunnel/CMakeLists.txt` 在配置期比对两处，不一致直接 `FATAL_ERROR`。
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
char* rt_plugin_stream(const char* op, const char* params_json); // 可选，流式 op
```

- 所有跨边界数据都是 JSON 字符串，返回的 `char*` 用 `malloc` 分配，由宿主调
  `rt_plugin_free` 释放（或插件自己实现 free，二者必须匹配）。
- `invoke` 会被多个线程并发调用（采集、卡片订阅、页面动作），插件自己保证线程安全；
  共享状态加锁，别把 `g_host` 指向栈上对象。
- `rt_plugin_init` 里保存的宿主指针是进程级的，可以在后台线程继续用；不要在
  `shutdown` 之后再碰它，也不要留下线程或 fd。
- 导出符号只允许 `rt_plugin_*`：构建用 `-fvisibility=hidden` + `--exclude-libs,ALL`，
  否则插件里的 `rtsysop::run` 会抢掉 agent 的同名桥接符号，表现为无限递归。
- 返回体上限 30KB（本地接口与 relay 都会截断），查询类 op 要支持分页/过滤，
  不要把整张表一次吐出来。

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
  "schema_version": 1,
  "title": "服务管理",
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
- `schema_version`：当前宿主支持 1。改掉卡片语义、删字段、改 `data_path` 时抬一档；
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

- 系统运维组（host/proc/svc/sec/net/dev）：加进 `RTUNNEL_SYSOP_GROUPS` 的
  `foreach` 即可，CMake 会自动产出 `rtunnel_sysop_<g>_plugin` → `libsysop-<g>.so`。
- 只读采集：照 `rtunnel_sysinfo_*_plugin` 的写法新增 `MODULE` 目标，设置
  `OUTPUT_NAME` 与 `LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/<id>"`。
- 三种目标共同的属性：

```cmake
set_target_properties(${t} PROPERTIES
    OUTPUT_NAME <id>
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/<id>"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
target_link_libraries(${t} dl)
if (NOT CMAKE_CROSSCOMPILING)
    target_link_options(${t} PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
endif()
```

- 新的 `plugin.json` / `README.md` 会自动随 `stage_plugins.sh` 进包；不要手写复制步骤。
- 新插件还要登记到两处：`RTUNNEL_PLUGIN_DESCS`（版本一致性校验）与
  `agent/sysop_route.cpp`（如果它要走系统运维的 op 分发）。页签顺序与分类**不用登记**：
  在 `kUi` 里写 `"order": 120, "category": "运维"` 即可，前端按 `order` 排、命令面板按分类分组。
- **改动特权 op 的插件不能只发插件**：helper 的兼容指纹覆盖 `agent/sysop_*.cpp`、
  `agent/sysop_*.inc` 与 `agent/sysop_route.cpp`。这些文件变了，指纹就变，设备上必须
  重装 agent（换 helper），否则运行期会报「不支持的操作」或跑旧逻辑。只改 `kUi`、
  只读 op、或纯前端行为不受这条约束。
- **换 helper 时同一批要把插件也重新部署**：`/opt/data/plugins` 里的已安装版本带的是
  它自己编译时的指纹，会盖住随包插件。agent 换新 helper 之后，旧插件一律报
  「root 辅助程序不兼容」，重装 agent 救不回来。发布 helper 变更的批次里，用插件中心
  把受影响的插件按同版本重发一次，或删掉已安装版本回落到随包版本。

## 8. 构建与本地验证

```bash
# 共享构建：跑 UI 用例用这套
cmake --build build --target rtunnel_sysop_svc_plugin -j

# 静态构建：打包用这套（不能依赖 libhv.so）
cmake --build build_static --target rtunnel_sysop_svc_plugin -j

# 运行时生命周期与接口约定（加载/卸载/安装/删除/schema 校验）
./build/bin/rtunnel-plugin-test build/plugins/sysop-host/libsysop-host.so

# 只跑 shell 检查
bash -n deploy/stage_plugins.sh
```

- 改前端或 schema 后先跑 `cd rtunnel/relay/admin/web && npm run check:ui`，它会校验
  Element 使用、AI 表单字段、健康阈值与插件 schema 里的 `ai_form` 对应关系。
- 插件 UI 用例在 `rtunnel/tests/ui/admin/plugin-*.js`，跑法
  `./rtunnel/tests/ui/run-ui.sh admin/plugin-svc`；新增用例要登记到 `run-ui.sh` 的 `SUITES`。
- 交叉编译 ARM 用 `./build_mp135.sh`，产物在 `build/deploy/packages/rtunnel-agent-web-<ver>-armv7l.tar.gz`
  与 `build_mp135/plugins/<id>/`。

## 9. 打包与发布

```bash
# 1) 收集进 agent 包（install.sh 会把它装到 /opt/data/plugins）
./deploy/stage_plugins.sh build_static build/deploy/agent/plugins

# 2) 上传到 relay 插件仓库（按架构分目录，生成 plugin.json / README.md / tar.gz）
RT=https://192.168.1.133:9443 ATK_FILE=/tmp/.atk_pub \
  ./deploy/publish_plugins.sh --arch armv7l --ids sysop-svc --insecure

# 3) 直接批量部署到在线设备（不加 --deploy 只入库）
RT=... ATK_FILE=... ./deploy/publish_plugins.sh --arch armv7l --ids sysop-svc \
  --deploy 3ebb6bc04e14,5a8e2223b9ef --insecure
```

- `--version` 不填时取各插件 `plugin.json` 的版本；`--ids` 不填时发全部。
- 仓库布局 `plugins/<id>/<version>/<arch>/`，入库时校验 ELF、架构与描述符。
- 设备侧安装顺序：推 tar.gz 到 `plugins/stage/` → `plugin_install` → 写版本目录 →
  `current` 软链 → 卸载旧版本 → 加载新版本。失败会保留 `previous` 供
  `plugin_rollback`。
- 升级后检查 `/proc/<pid>/maps` 或 `plugin_list` 里的 `active_version`，确认新 `.so`
  真的加载了；只换文件不重载是线上最常见的问题。

## 10. 上线前检查清单

- [ ] `plugin.json.id` = 目录名 = `lib<id>.so`，`arch` 与目标机一致
- [ ] `plugin.json.version` 与 `kDesc` 一致（CMake 已校验），changelog 写人话
- [ ] 每个 op 在 `kOps` 里声明，写操作标 `write: true`，超时合理
- [ ] 返回 `{ok,data}` / `{ok,error}`，错误可直接展示
- [ ] 界面：每张卡有 `sub`，表格有 `empty`，分组按任务，危险动作有具名 `confirm`
- [ ] 需要 root 的动作走 `root_call`，helper 不在时有明确报错
- [ ] `schema_version` 与改动匹配，`meta_scope` 已登记，`ai_form` 通过 `check:ui`
- [ ] `rtunnel-plugin-test`、相关 UI 用例通过
- [ ] 在目标架构上真实加载过（`plugin_list` 的 `loaded=true`），再发批量部署
