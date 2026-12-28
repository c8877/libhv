# 插件开发指南

这份指南按「准备开发者身份 → 写第一个插件 → 本地构建自检 → 发布审核 → 装到设备/relay/client → 升级维护」走一遍。
接口字段、ABI 符号与校验规则的完整参考见「插件开发文档」（管理台 `#/plugins?view=develop&sub=dev`，仓库文档 `rtunnel/docs/plugin-dev.md`）。

## 1. 先看全流程 {#flow}

1. **开发者身份**：平台管理员建一个「插件开发者」账号，再在「插件中心 → 发布与部署 → 开发者」创建开发者主体并指定 owner。
2. **发布令牌**：开发者用浏览器登录管理台，在开发者详情里生成发布令牌（`atk-…`，只显示一次，保存成 0600 文件）。
3. **写插件**：在 `rtunnel/plugins/<kind>/<id>/` 下放 `plugin.json`、`README.md` 和 C++ 实现，接入 CMake。
4. **构建自检**：`build.sh --component plugin --kind <kind> --arch <arch>` 产出插件目录，`rtunnel-client plugin lint` 校验元数据、文档与产物。
5. **上传入库**：`rtunnel-client plugin publish` 上传并提交；普通开发者进入 `pending` 待审核，审核通过后变 `published`。
6. **安装调用**：Agent 插件通过插件中心批量部署到设备；Relay 插件安装到 relay 本机；Client 插件在本机用 `client-plugin install` 安装。
7. **迭代**：改实现就递增 `plugin.json.version` 并写新 `changelog`，重新发布审核；问题版本可回滚、下架或废弃。

> 权限只来自权限组：插件仓库读写用 `plugin.read`，发布用 `plugin.publish`（或 `plugin.write`），审核用 `plugin.review`，开发者/成员管理用 `plugin.developer`，字典与推荐位用 `plugin.moderate`。
> 内置角色 `developer`（显示「插件开发者」）只有 `plugin.read` + `plugin.publish` + `device.plugin.read`，看不到设备页也看不到审核队列。

## 2. 准备开发者账号与发布令牌 {#account}

### 2.1 创建开发者账号

由超级管理员操作：

1. 打开「账号」（`#/accounts`）→「新建账号」，用户名/密码，角色选 **插件开发者**（`developer`）。
2. 打开「插件中心 → 发布与部署 → 开发者」（`#/plugins?view=publish&sub=developers`）→「新建开发者」：
   - `devkey`：2–24 位小写字母开头，只能含小写字母、数字和 `-`，例如 `acme`；
   - 名称、简介、主页、联系方式；
   - 「负责人」选刚建的开发者账号（不选则默认当前管理员账号）。
3. 需要多人协作时，打开该开发者详情 →「成员」页签 → 选择账号并添加（角色为「所有者」或「成员」）。只有 owner 或平台管理员能维护成员和发布令牌。

### 2.2 生成发布令牌

发布令牌只能由**真实登录会话**创建，API Token（`atk-`）不能创建任何令牌。步骤：

1. 用开发者账号在浏览器登录管理台（`#/login`）。
2. 进入「插件中心 → 发布与部署 → 开发者」，点开自己所属的开发者详情。
3. 切到「发布令牌」页签，选择账号（默认当前账号）、填名称与有效期（0 表示不过期），点「生成发布令牌」。
4. 明文 `atk-…` 只在生成时显示一次，立即复制并落盘：

```bash
install -m 600 /dev/null "$HOME/.rtunnel-plugin-atk"
# 把页面上显示的 atk-... 粘贴进去（只占一行）
printf '%s\n' 'atk-替换成生成结果' > "$HOME/.rtunnel-plugin-atk"
chmod 600 "$HOME/.rtunnel-plugin-atk"
```

发布令牌只继承所属账号的 `plugin.read` + `plugin.publish`：能上传自己所属开发者的插件、查看仓库，**不能**管理账号/令牌、审核、评分评论或操作设备。令牌丢了就重新生成一条并停用旧文件。

> 管理员/审核员也可以用带 `plugin.write` 的 `atk-` 直接发布，但不要把它当开发者令牌分发；开发者发布一律用开发者账号签发的发布令牌。

## 3. 创建第一个插件 {#scaffold}

三类宿主共用一套结构，在 rtunnel 仓库内开发：

```text
rtunnel/plugins/<kind>/<id>/
├── plugin.json          # 元数据与版本唯一来源
├── README.md            # 插件说明文档（管理台/设备说明页签）
└── plugin_<id>.cpp      # 入口、描述符、ops 与界面 schema
```

- `kind` 只能是 `agent`（设备侧）、`relay`（relay 本机）、`client`（客户端本机）。
- `id` 跨三类全局唯一，小写字母开头，只含小写字母、数字、`-`、`_`，与目录名、`lib<id>.so`、`plugin.json.id` 完全一致。
- 选型判断：**这个能力失败时，能不能只回滚它自己？** 能就做成插件；与隧道/OTA 帧强耦合的核心能力留在宿主。

### 3.1 最小示例（Agent 插件 `demo-hello`）

以下示例可以直接改成自己的插件。先准备 `rtunnel/plugins/agent/demo-hello/plugin.json`：

```json
{
  "schema": 2,
  "id": "demo-hello",
  "kind": "agent",
  "name": "示例问候",
  "version": "1.0.0",
  "arch": "all",
  "description": "演示插件元数据、op 声明与最小界面",
  "publisher": "acme",
  "type": "tool",
  "category": "other",
  "tags": ["示例", "demo"],
  "keywords": ["hello", "demo"],
  "license": "MIT",
  "host_min": "1.6.0",
  "default_enabled": true,
  "changelog": "首个版本：提供 hello 示例 op 与一张信息卡片"
}
```

把 `publisher` 改成你的开发者 `devkey`；`type` / `category` 必须是平台启用字典里的组合（`GET /api/v1/plugin-taxonomy`，或在管理台「插件中心 → 平台运营 → 插件类型 / 功能分类 / 标签与别名」查看）。

`README.md` 至少包含一级标题、两个二级分节，声明了 ops 时必须有一节标题带「操作」：

```markdown
# 示例问候

演示插件开发流程的最小插件，返回一条问候和当前宿主类型。

## 功能

- 提供只读 op `hello`，返回问候消息与宿主类型；
- 界面只注册一张 kv 卡片，用来验证插件加载与调用。

## 操作

| op | 权限 | 说明 |
|---|---|---|
| `hello` | 读 | 返回问候消息与宿主类型 |

## 权限与影响

- 只读，不访问设备文件、不调用 root helper、不发网络请求；
- 不持久化状态，空闲卸载后重新加载结果一致。

## 界面

- 分组「问候」只有一张信息卡片，读取 `hello` 的返回值。

## 变更日志

- 1.0.0：首个版本。
```

实现 `rtunnel/plugins/agent/demo-hello/plugin_demo_hello.cpp`：

```cpp
#include "rt_plugin.h"
#include "rt_plugin_json.hpp"
#include "plugin_meta_generated.h"

#include "cpputil/json.hpp"

#include <cstdlib>
#include <string>

using nlohmann::json;

namespace {

const rt_host_api* g_host = nullptr;

const char kOps[] = R"JSON([
 {"name":"hello","title":"问候","write":false,"timeout_ms":5000}
])JSON";

const char kUi[] = R"JSON({
 "schema_version": 4,
 "order": 200,
 "category": "工具",
 "title": "示例问候",
 "nav": [
  {
   "id": "hello",
   "label": "问候",
   "cards": [
    {
     "id": "hello-card",
     "type": "kv",
     "title": "问候",
     "sub": "只读示例；调用 hello op 读取宿主信息",
     "load": "hello",
     "columns": 2,
     "items": [
      {"label": "消息", "key": "message", "format": "mono"},
      {"label": "宿主", "key": "host", "format": "mono"}
     ]
    }
   ]
  }
 ]
})JSON";

json runPlugin(const std::string& op, const json& p) {
    if (op == "hello") {
        const char* kind = (g_host && g_host->host_kind) ? g_host->host_kind() : "";
        return json{{"ok", true},
                    {"data", json{{"message", "hello from demo-hello"},
                                  {"host", kind ? kind : ""}}}};
    }
    return json{{"ok", false}, {"error", "不支持的操作: " + op}};
}

} // namespace

extern "C" __attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    static const rt_plugin_desc kDesc = {
        RT_PLUGIN_ABI,
        rt_plugin_meta_demo_hello::id,
        rt_plugin_meta_demo_hello::name,
        rt_plugin_meta_demo_hello::version,
        rt_plugin_meta_demo_hello::description,
        kUi,
        kOps,
        rt_plugin_meta_demo_hello::arch,
        nullptr,
        rt_plugin_meta_demo_hello::default_enabled,
        __DATE__,
        rt_plugin_meta_demo_hello::kind,
        rt_plugin_meta_demo_hello::host_min,
    };
    return &kDesc;
}

extern "C" __attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_host = host;
    return 0;
}

RT_PLUGIN_INVOKE(runPlugin, "示例插件执行失败")

extern "C" __attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    std::free(s);
}
```

说明：

- `kDesc` 的 id/name/version/description/arch/kind/host_min/default_enabled 全部来自 CMake 配置期生成的 `plugin_meta_generated.h`（源是 `plugin.json`），只改版本号时只动 `plugin.json`。
- `rt_plugin_invoke` 用 `RT_PLUGIN_INVOKE` 生成，不要自己写 `malloc/memcpy` 应答分配；返回统一 `{"ok":true,"data":…}` / `{"ok":false,"error":"…"}`。
- 不导出其它 C++ 符号；插件不链接 libhv，只依赖 libc 和 ABI 头。

### 3.2 接入 CMake 构建

在 `rtunnel/CMakeLists.txt` 的插件接入区加一行（现有插件也都在那里）：

```cmake
rtunnel_add_plugin(agent demo-hello)
```

目录 `<kind>` 与 `plugin.json.kind` 必须一致，插件 id 不能与已有插件重名；`plugin.json` 有目录但没调用 `rtunnel_add_plugin()` 时 CMake 配置期直接报错。

### 3.3 用插件 IDE 生成项目骨架

不想手抄元数据、文档和 C++ 骨架时，打开管理台「插件中心 → 开发 → 插件 IDE」（`#/plugins?view=develop&sub=ide`，
需要 `plugin.read`；保存草稿还需 `plugin.publish` 或 `plugin.write`）：

页面首屏是「智能编程会话」：在输入框用自然语言描述需求或修改意见，点「发送并开发」；输入框可粘贴多张截图，
相同内容去重并按首次出现顺序保留。发送后自动创建项目并启动异步任务，后续轮次在同一项目中继续。
会话卡片右上「放大会话」把会话放大到整个主内容区，输入区固定在底部；「开发历史」也在卡片头部。
项目与工具入口在顶部工具栏：「我的项目」「开发任务」与「更多工具」菜单——菜单里有「新建会话」「规范与模板检查」
「三类宿主框架」和「提示词库」。「配置编程 Agent」在会话输入区上方，弹出抽屉选择目标设备和设备上的编程 Agent
（可再选模型；选择按登录账号保存，下次进入自动恢复，多账号不共享）。只填需求即可启动：元数据必填项未填完不会
拦截，前端先创建占位草稿项目，由设备编程 Agent 在 generate 阶段生成完整方案并回填。

人工填表模式收在「更多工具 → 规范与模板检查」抽屉里，用于核对宿主规范、UI Schema 和模板，不是第二条日常开发入口：

1. 「三类宿主框架」抽屉（更多工具菜单）用页签展示 Agent / Relay / Client 的宿主进程、源码目录、产物、
   安装/调用入口、权限、能力（`root_call` / `stream` 仅 Agent 支持）与默认元数据；切换页签即查看对应宿主，
   默认元数据与能力边界一起切换。
2. 按 5 步表单填写：宿主与元数据 → 需求分析 → 功能建模（ops 与能力声明）→ 界面建模
   （卡片类型 kv/form/table/text/actions/fs/console，页签 ID 与名称）→ 生成与下载（实现源码、
   验证场景/备注）。
   - 界面建模支持表格行选择（`select single|multi`、`select_key`、`auto_select`、`empty`）
     与列宽/阈值（`width/min_width/warn_at/danger_at`）；`fs` 卡片复用宿主文件管理，填
     `path_from_sel` 指向上方表格的 `select_key` 字段即可点击挂载点切换根目录；`console`
     卡片绑定 `load` 或 `submit` 输出日志/命令结果。多页签 `ui.nav` 项目载入表单时只编辑
     首页签并弹提示，其余页签合并展示（完整结构可在项目包里的 `spec/plugin-model.json` 维护）。
   - 步骤 5 的「生成与下载」提供「实现源码（可选）」：留空会生成每个 op 为占位的 ABI 3 骨架；
     要直接交付可运行插件，点「载入当前骨架」取得当前规格的骨架再补全业务逻辑，或粘贴完整
     实现。下载包里的 `plugins/<kind>/<id>/<id>.cpp` 会使用这份源码。
3. 步骤 5 点「生成预览」查看风险等级/权限矩阵/数据流/验证清单/警告和各文件全文；点「保存草稿」
   存入「我的项目」（搜索、分页、载入、下载、删除），再点「下载项目包」得到
   `<id>-plugin-ide-<version>.tar.gz`。
4. 开发历史与回放：保存过草稿后，会话卡片头部的「开发历史 (N)」或「我的项目」行「项目更多操作 → 开发历史」
   打开历史抽屉。
   历史自动记录创建、下载、生成预览、AI 生成/完善、载入骨架和表单编辑（1.2s 防抖快照），
   每条有操作人、来源、类型、步骤、操作细节和与上一快照的字段差异。可在抽屉里翻页/切正倒序，
   点行看详情（差异前后值、完整快照 JSON），点「载入此步到表单」把该步方案回填到 IDE；
   或点「从头回放」逐屏回看开发过程：上一步/播放暂停/下一步/切换速度（0.5x-4x），
   回放时表单只读、步骤自动跟随，关闭抽屉仍保留回放横幅，点「退出回放」后可在当前快照上继续修改/保存；无快照事件（如下载、预览）自动沿用最近前置快照。

项目包内容（根目录 `<id>/`）：

```text
AGENTS.md  README.md  docs/{01-requirements,02-functional-model,03-design,04-verification}.md
spec/plugin-model.json  plugins/<kind>/<id>/{plugin.json,README.md,<id>.cpp}
scripts/apply-to-libhv.sh  scripts/verify.sh
```

把包解压到本机后复用编码 Agent 开发：

```bash
# 已解压在 libhv 仓库外时，先接入源码并注册 rtunnel_add_plugin(<kind> <id>)
bash scripts/apply-to-libhv.sh /path/to/libhv

# 构建插件 + lint 自检（依赖本机 libhv 仓库与构建产物）
LIBHV_ROOT=/path/to/libhv bash scripts/verify.sh x86_64
```

生成器只是起点：`AGENTS.md` 与 `docs/` 是交给编码 Agent 的需求/设计/验证约束，业务逻辑仍需
在 `plugins/<kind>/<id>/<id>.cpp` 的 `handle_<op>` 中实现，并按第 5、6 节发布与部署。

## 4. 构建与本地自检 {#build}

在 rtunnel 仓库根目录执行：

```bash
# 1) 构建并 strip + 校验产物（只构建插件，输出 build/deploy/plugins-agent-x86_64/）
./rtunnel/deploy/build.sh --component plugin --kind agent --arch x86_64

# 产物结构
# build/deploy/plugins-agent-x86_64/manifest.json
# build/deploy/plugins-agent-x86_64/plugins/agent/demo-hello/libdemo-hello.so
# build/deploy/plugins-agent-x86_64/plugins/agent/demo-hello/plugin.json
# build/deploy/plugins-agent-x86_64/plugins/agent/demo-hello/README.md
```

`build_plugins.sh` 会检查：导出符号只有 `rt_plugin_*`、不依赖 `libhv.so`、ELF 架构与 `--arch` 一致、已 strip、`lib<id>.so` 存在。

本地自检（不需要令牌；带上 `--rt` / `--atk-file` 会拉平台当前启用的字典）：

```bash
# 校验构建产物目录（v2 元数据、SemVer、type/category 字典、README 分节、so 架构）
./build_static/bin/rtunnel-client plugin lint \
  --build-dir build/deploy/plugins-agent-x86_64 --arch x86_64

# 只校验源码目录里的 plugin.json + README（不需要先构建）
./build_static/bin/rtunnel-client plugin lint --dir rtunnel/plugins/agent/demo-hello

# 用线上字典校验（推荐：本地没有对应版本时管理员改过字典也能提前发现）
./build_static/bin/rtunnel-client plugin lint \
  --build-dir build/deploy/plugins-agent-x86_64 --arch x86_64 \
  --developer acme --rt https://192.168.1.133:9443 --atk-file "$HOME/.rtunnel-plugin-atk"
```

> `rtunnel-client` 可以用安装目录里的可执行文件，也可以用仓库 x86_64 构建目录的 `build_static/bin/rtunnel-client`。
> lint 退出码 5 表示校验不通过，按错误原因改完重跑。

## 5. 发布、审核与公开 {#review}

### 5.1 提交发布

```bash
RT=https://192.168.1.133:9443
ATK_FILE="$HOME/.rtunnel-plugin-atk"

# 先预演（只做本地 lint，不上传）
./build_static/bin/rtunnel-client plugin publish \
  --kind agent --build-dir build/deploy/plugins-agent-x86_64 --arch x86_64 \
  --developer acme --rt "$RT" --atk-file "$ATK_FILE" --dry

# 上传 .so、生成 tar.gz、入库并提交审核
./build_static/bin/rtunnel-client plugin publish \
  --kind agent --build-dir build/deploy/plugins-agent-x86_64 --arch x86_64 \
  --developer acme --rt "$RT" --atk-file "$ATK_FILE"
```

输出 `ok agent/demo-hello 1.0.0 (x86_64) … state=pending` 表示已入库等待审核；同一版本如果远程 sha256 已一致会打印 `skip`（此时没重新入库，要发新东西先递增版本号）。

- **普通开发者**（只有 `plugin.publish`）提交后是 `pending`，只有本人/所属开发者与审核员能看到；
- **管理员/审核员**（`plugin.write` 或 `plugin.review`）可直发 `published`；
- 开发者开启 `auto_publish` 且平台审核模式为 `trusted` 时也可直发；具体条件看审核页/开发者详情。

### 5.2 等待审核

- 开发者登录管理台 →「插件中心 → 发布与部署 → 我的发布」（`#/plugins?view=publish&sub=review`）查看提交状态和驳回原因。
- 审核员在「插件中心 → 发布与部署 → 审核队列」（同路由，管理员显示「审核队列」）：预览 README/操作、按版本与架构通过或驳回；驳回必须填写原因。
- 审核通过后状态变为 `published`，插件出现在市场/仓库列表；通过前其他人看不到，也不能被下载/部署。
- 被驳回后修正内容可以重新提交：同版本重传会覆盖被驳回/待审核记录；已发布版本不可覆盖，必须递增版本号。
- 开发者不能审核自己名下的提交（即使是审核员也需另一审核员或管理员处理）。

审核和上架动作都会写审计（`plugin.commit` / `plugin.review.approve` / `plugin.review.reject` 等）。

## 6. 安装、调用与验证 {#deploy}

### 6.1 Agent 插件：部署到设备

1. 管理台「插件中心 → 插件市场 →（宿主筛选 Agent）→ 全部插件」找到插件，点「部署…」选设备；也可以勾选后批量部署；
   或者用 CLI：

```bash
./build_static/bin/rtunnel-client plugin deploy \
  --id demo-hello --version 1.0.0 --arch x86_64 \
  --devices <devid> --rt "$RT" --atk-file "$ATK_FILE"

./build_static/bin/rtunnel-client plugin jobs --rt "$RT" --atk-file "$ATK_FILE"
```

2. 在插件中心「部署任务」观察批次，成功后到设备详情 →「插件」打开卡片；
3. 也可以用设备插件接口验证（先 load，再 call）：

```bash
RT=https://192.168.1.133:9443
ATK_FILE=/path/to/admin-atk   # 有 device.plugin.write 权限的管理令牌

curl -sS -X POST -H "Authorization: Bearer $(cat "$ATK_FILE")" \
  -H 'Content-Type: application/json' \
  -d '{"op":"plugin_load","params":{"id":"demo-hello"}}' \
  "$RT/api/v1/agents/<devid>/plugin"

curl -sS -X POST -H "Authorization: Bearer $(cat "$ATK_FILE")" \
  -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call","params":{"id":"demo-hello","op":"hello","params":{}}}' \
  "$RT/api/v1/agents/<devid>/plugin"
```

预期返回 `{"ok":true,"data":{"message":"hello from demo-hello","host":"agent"}}`。
插件是**按需加载**的：设备收到安装后不一定立刻 dlopen，首次页面打开/调用/显式 `plugin_load` 才加载；空闲约 5 分钟自动卸载，下次调用会重新加载。

### 6.2 Relay 插件：安装到当前 relay

1. 管理台「插件中心 → 插件市场 →（宿主筛选 Relay）→ 全部插件」选版本 →「安装到本 relay…」（需要 `plugin.write`/管理员）；
2. 或者调用接口：

```bash
curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"id":"demo-hello","version":"1.0.0","arch":"x86_64"}' \
  "$RT/api/v1/relay-plugins/install"

curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"op":"hello"}' "$RT/api/v1/relay-plugins/demo-hello/call"
```

3. 在 Relay 插件详情页的「本机状态与界面」查看已加载插件并按 schema 调用。

### 6.3 Client 插件：装到客户端本机

```bash
RT=https://192.168.1.133:9443
ATK_FILE="$HOME/.rtunnel-plugin-atk"
# 安装（从插件仓库下载 tar.gz 到本机插件目录，默认 ~/.rtunnel/plugins）
./build_static/bin/rtunnel-client client-plugin install \
  --id demo-hello --version 1.0.0 --arch x86_64 \
  --rt "$RT" --atk-file "$ATK_FILE"

./build_static/bin/rtunnel-client client-plugin list
./build_static/bin/rtunnel-client client-plugin load --id demo-hello
./build_static/bin/rtunnel-client client-plugin call --id demo-hello --op hello
```

也可以直接打开客户端本地控制台（`rtunnel-client --web 127.0.0.1:8081`）→ 插件页查看/调用；
`--plugin-dir DIR` 可以切换测试用的插件目录，不污染默认目录。

## 7. 发新版本、回滚与下架 {#upgrade}

- **递增版本**：改 `plugin.json.version`（SemVer，如 `1.0.0 → 1.0.1`）并写新的 `changelog`，重新构建后发布。已发布版本不可覆盖；新版本必须大于同插件已发布最大版本，`changelog` 不得与上一已发布版本相同。
- **同版本多架构**：先发 `x86_64` 再发 `armv7l` 可以用同一个版本号，分别提交、分别审核。
- **设备回滚**：设备详情 →「插件」的管理区可切回上一版本，或用 `plugin_rollback`；客户端用
  `rtunnel-client client-plugin rollback --id <id> [--version <ver>]`。
- **下架/废弃**：审核员在插件详情/审核操作里改状态为 `unlisted`（下架：新安装不可用，已安装设备不受影响）或
  `deprecated`（标废弃仍可见但降权），必要时可重新上架。
- **删除版本**：只有 `plugin.write` 可删；删除最后一个版本会连同插件档案、评分、推荐位一起清理，不会留下空壳详情。

升级注意：

- 改宿主 ABI、特权 helper 指纹或插件依赖宿主 API 时，先同步抬 `host_min` 并重新部署对应宿主；只发插件可能报版本/辅助程序不兼容。
- 改了权限、读写行为、数据落盘路径时，在 README 的「权限与影响」与 changelog 里写清楚；设备侧插件自己落盘的状态放在 `<data_dir>/plugins/<id>`。

## 8. 评分、排行与推荐 {#rank}

插件发布后，登录管理台的账号（不是 `atk-` 令牌、不是接入账号）可在插件详情页评分与评论：

- 1–5 星，每账号每插件一条，再次提交覆盖；可填评论（≤1000 字）与版本；
- 评分即时重算插件统计，并影响 `rating` 榜与热度里的贝叶斯评分；
- 管理员可在详情页评论行隐藏/恢复恶意评论，隐藏后不计入评分统计；
- 榜单支持 `hot / rating / downloads / installs / new / trending` 与 `7d / 30d / all` 时间窗；
- 推荐位（`featured / banner / kind_top / category_top`）由运营在「插件中心 → 平台运营 → 推荐位 / 榜单与审核」配置，人工位优先、不足按算法补位；相似插件（同标签/分类/类型）自动计算。

## 9. 常见问题与排查 {#troubleshoot}

| 现象 | 原因 | 处理 |
|---|---|---|
| 开发者页「生成发布令牌」报 `API Token 不能创建发布令牌` | 只在 API Token 上下文调用 | 用浏览器真实登录开发者/管理员账号，再进开发者详情生成 |
| `只有开发者 owner 或平台管理员可创建发布令牌` | 当前账号不是该开发者 owner | 让 owner 操作，或把账号加为成员/owner；超级管理员可管理全部 |
| lint 报 `缺少 schema` / `缺少 publisher` | 还是旧版 v1 `plugin.json` | 补 `schema:2`、`publisher`（开发者 devkey）、`type`、`category`、`license`、`changelog` 等 |
| lint 报 `publisher 不是合法 devkey` | 含大写/下划线或长度不对 | 用 2–24 位小写字母开头，仅小写/数字/`-`；与开发者 `devkey` 完全一致 |
| lint 报 `未知的功能分类` 或 `不属于类型 type` | `type`/`category` 没取启用字典或配错父子关系 | 在「插件中心 → 平台运营 → 插件类型 / 功能分类」或用 `GET /api/v1/plugin-taxonomy` 查启用项 |
| README 报 `缺少操作说明章节` | 声明了 ops 但 README 没有含「操作」或「op」的 `##` 标题 | 加 `## 操作` 并列出 op 表 |
| 发布报 `未 strip` | 直接传了构建树里未裁剪的 .so | 用 `deploy/build.sh --component plugin` / `build_plugins.sh` 的产物 |
| publish 打印 `skip … sha256 已一致` | 同版本 .so 没变化 | 递增 `plugin.json.version`（及新 changelog）后重新构建发布 |
| 提交后市场看不到 | 普通开发者提交为 `pending` | 开发者看「我的发布」，审核员在「审核」通过；驳回按原因修改 |
| 设备/客户端调用报 `插件未加载` | 插件还没加载或尚未部署成功 | 设备端先 `plugin_load` / 打开设备插件页；客户端先 `client-plugin load`；确认状态为已发布并已成功安装 |
| 线上报 `root 辅助程序不兼容` 或 `不支持的操作` | 插件与 agent/root helper 指纹不一致，或 op 未声明/白名单未加 | 重新部署受影响的插件；新增特权 op 先改 helper 白名单并重装 agent |
| 界面上卡片空白/不显示 | `ui_json` 语法错误或 `schema_version` 高于宿主支持 | 校对 JSON 与 `schema_version`；重新加载插件看日志 |
| 发布令牌过期/丢失 | 一次性明文只显示一次 | 开发者详情重新生成新令牌，更新本机 0600 文件即可 |

## 10. 上线前检查清单 {#checklist}

- [ ] `plugin.json` 是 v2：`schema=2`、`id/kind/name/version/arch/description/publisher/type/category/tags/keywords/license/changelog` 齐全合法
- [ ] `id` = 目录名 = `lib<id>.so`，跨 kind 全局唯一，`version` 大于已发布版本且 changelog 是新写的
- [ ] `README.md` 有标题、`## 功能`、`## 权限与影响`、`## 操作`（有 ops 时）和 `## 变更日志`
- [ ] 每个 op 在 `kOps` 声明；写操作标 `write:true`，超时合理，返回统一 `{ok,data|error}`
- [ ] 界面 schema 每张卡有 `sub`、表格有 `empty`、危险动作有具名 `confirm`，分组按任务而不是按单卡
- [ ] 需要 root 的操作走 `host->root_call` 白名单，不自行调用 sudo 或本地降级
- [ ] 长任务导出 `rt_plugin_busy`，`shutdown` 停掉线程/fd，需要跨卸载保留的状态落盘到 `data_dir`
- [ ] `plugin lint`、构建脚本的导出符号/架构/libhv 校验通过，目标架构上实际加载调用成功
- [ ] 开发者在 `plugin` 发布令牌下能提交、审核员通过后能发布、能部署并回滚验证
