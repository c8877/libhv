# 存储

分「文件」一页：

- **挂载点容量表**（类型/设备/总量/已用/可用/使用率，每 15 秒刷新）；点击挂载点行会把下方文件管理的
  当前根目录切到该挂载点（按设备 `fs_root` 换算成虚拟路径，超出范围时提示不跳转）。
- **文件管理**不在插件里实现，而是由宿主渲染 schema 的 `type: "fs"` 卡片，直接复用设备详情
  「文件」页签的 `FileManagerCard` + `fs-ui`（同一组件、同一 `fs` WS 通道、同一权限），
  不存在第二套文件界面。文件管理支持 Shift 点击复选框范围选中。

## op

| op | 权限 | 说明 |
|---|---|---|
| `mounts` | 读 | 挂载点容量（statvfs） |
| `tree` | 读 | 取当前统计快照；`force` 重扫，`ensure` 只让任务跑起来（接口调用保留，页面不再展示） |
| `cancel` | 读 | 取消目录占用扫描 |
| `push` | 读 | 取一份有新内容的快照，核心压缩后推送 |

## 调用路径

```
管理台「插件 → 存储」/ 本地页
      │  POST /api/v1/agents/<devid>/plugin（或 /ws/plugin-rpc/<devid>）
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysinfo-storage.so)
                                        ├─ mounts：/proc/mounts + statvfs
                                        └─ fs 卡片：宿主 FileManagerCard（走 fs 通道）
```

## 缓存

- 统计快照超过 5 分钟视为过期，下次请求自动重扫（接口路径）。
- 结果落盘在插件数据目录 `state/storage/*.json`，升级或重启后不必重扫。
- 同时只跑一个扫描任务，没人再问的任务 2 分钟后自动取消。
