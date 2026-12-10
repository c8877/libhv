# 网络快照

读取 `/proc/net/{tcp,tcp6,udp,udp6,unix}` 和 `lsipc`，生成 TCP/UDP/UNIX/IPC
连接列表，用于设备详情的「网络」页签。只读，不需要 root。

## 操作

| op | 权限 | 说明 |
|---|---|---|
| `snapshot` | 读 | scope=tcp/udp/unix/ipc/all；支持关键字、排序、分页、只看监听 |

## 采集与缓存

```
snapshot ──┬── scope 含 ipc 且 30s 内采过 ──► 复用 IPC 结果
           └── 其余 ──► 实时读 /proc/net，IPC 需要时 fork lsipc
```

IPC 采集要 fork 三次 `lsipc`，所以单独缓存 30 秒；`refresh=1` 强制重采。
单帧受 26KB 预算限制，超出时截断并置 `truncated`。

## 相关插件

- `sysinfo-proc`：进程列表与详情
- `sysop-net`：地址/路由修改、ping、静态地址与 DHCP（需要 root）
