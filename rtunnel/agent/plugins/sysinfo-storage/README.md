# 存储

分「文件」与「统计」两页：

- **文件**：以层级树浏览设备文件系统（挂载点作为根），支持展开/收起/全展开/全收起、
  勾选后批量删除或移动、右键菜单（打开/展开收起/新建/属性/删除/移动/复制路径）、
  创建文件/目录、三种打开方式（文本 / HEX / 尾部）与 stat 属性信息卡；目录行自动递归统计
  空间占用（du 口径），属性卡展示目录占用与包含的文件/目录数。
- **统计**：按 `du` 口径统计分区内目录占用：按块计、不跨分区、硬链接只算一次。
  整盘遍历在单核设备上要几十秒到几分钟，所以扫描放在插件的后台线程里，
  请求只取「当前快照」立即返回，进度通过 `STORAGE_SNAP` 分批推给 relay。

## op

| op | 权限 | 说明 |
|---|---|---|
| `mounts` | 读 | 挂载点容量（statvfs） |
| `file_list` | 读 | 列目录；目录在前按名称排序，最多返回 2000 项 |
| `file_stat` | 读 | 单个路径的 lstat 属性（大小/权限/uid/gid/mtime/atime/ctime/链接目标等） |
| `file_read` | 读 | 读取普通文件：`mode=txt|hex|tail`，`max_bytes` 默认 64 KB |
| `file_create` | 写 | 创建空文件（`O_EXCL`，可带可选 `content`） |
| `file_mkdir` | 写 | 创建目录 |
| `file_delete` | 写 | 批量删除 `paths`；目录递归删除且不跟随符号链接 |
| `file_move` | 写 | 批量移动 `paths` 到已存在的 `dest` 目录（同分区 rename） |
| `tree` | 读 | 取当前统计快照；`force` 重扫，`ensure` 只让任务跑起来 |
| `cancel` | 读 | 取消目录占用扫描 |
| `push` | 读 | 取一份有新内容的快照，核心压缩后推送 |

## 边界与安全

- 路径必须是绝对路径，拒绝 `.` / `..`；`/proc`、`/sys`、`/dev` 不允许写入/删除/移动，
  根目录 `/` 不允许删除/移动。
- 插件以 `rtunnel` 账号运行，写入其他用户的目录会直接返回权限不足；属性信息卡展示真实 stat。
- `file_read` 只接受普通文件，目录/设备/FIFO 会直接报错；文本预览会清洗非 UTF-8 字节。

## 调用路径

```
管理台「存储」页 / 本地页
      │  POST /api/v1/agents/<devid>/plugin（或 /ws/plugin-rpc/<devid>）
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysinfo-storage.so)
                                        ├─ file_*：POSIX 文件操作
                                        ├─ tree：读快照 / 入队扫描
                                        └─ push：核心每 1s 取一次 ──► STORAGE_SNAP
```

写 op 的权限点走默认 `device.plugin.write`，调用会进审计。

## 缓存

- 扫描快照超过 5 分钟视为过期，下次请求自动重扫，页面仍先看到上一轮数字。
- 结果落盘在插件数据目录 `state/storage/*.json`，升级或重启后不必重扫。
- 同时只跑一个扫描任务，没人再问的任务 2 分钟后自动取消。
