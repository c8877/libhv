# 存储

分「文件」一页：

- **挂载点容量表**（类型/设备/总量/已用/可用/使用率，每 15 秒刷新）；点击挂载点行会把下方文件管理的
  当前根目录切到该挂载点（按设备 `fs_root` 换算成虚拟路径，超出范围时提示不跳转）。
- **文件管理**不在插件里实现，而是由宿主渲染 schema 的 `type: "fs"` 卡片，直接复用设备详情
  「文件」页签的 `FileManagerCard` + `fs-ui`（同一组件、同一 `fs` WS 通道、同一权限），
  不存在第二套文件界面。文件管理支持 Shift 点击复选框范围选中。

目录占用统计入口已移除（文件管理器按需统计目录大小），插件不再维护后台扫描线程与快照推送。

## op

| op | 权限 | 说明 |
|---|---|---|
| `about` | 读 | 插件说明 |
| `mounts` | 读 | 挂载点容量（`/proc/mounts` + `statvfs`） |

## 调用路径

```
管理台「插件 → 存储」/ 本地页
      │  POST /api/v1/agents/<devid>/plugin（或 /ws/plugin-rpc/<devid>）
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysinfo-storage.so)
                                        ├─ mounts：/proc/mounts + statvfs
                                        └─ fs 卡片：宿主 FileManagerCard（走 fs 通道）
```
