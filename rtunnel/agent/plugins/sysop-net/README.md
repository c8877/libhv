# 网络管理

地址/路由查看、连通性测试、静态地址与 DHCP 切换、配置确认与回滚。

## 操作

| op | 权限 | 说明 |
|---|---|---|
| `ip` | 读 | 地址、链路、路由（scope 可选） |
| `ping` | 读 | 最多 10 个包，超时 33 秒 |
| `net_link` | 写 | 网口 up/down |
| `net_rename` | 写 | 重命名网口 |
| `net_addr_add` | 写 | 添加地址 |
| `net_addr_del` | 写 | 删除地址 |
| `net_config` | 写 | 读取/写入 netplan 或 ifcfg 配置 |
| `net_static` | 写 | 应用静态地址，带超时自动回滚 |
| `net_dhcp` | 写 | 切回 DHCP |
| `net_confirm` | 写 | 保留新配置 |
| `net_rollback` | 写 | 立即回滚 |
| `route_add` | 写 | 添加路由 |
| `route_del` | 写 | 删除路由 |

## 调用路径

```
管理台 / 本地页
      │  POST /api/v1/agents/<devid>/plugin
      │  {"op":"plugin_call","params":{"id":"sysop-net","op":"<op>","params":{...}}}
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysop-net.so)
                                        │
                                        ├─ 只读：直接执行
                                        └─ 需 root：unix socket ──► rtunnel-agent-root
                                                                     （再做一次参数校验）
```

## 权限与提权

- `net_static` / `net_dhcp` 应用后进入待确认状态，`net_confirm` 之前断线会自动回滚。
- 改网络配置会短暂断连，管理台会等到确认窗口结束再返回。
- 全部写操作走 helper；回滚脚本在 helper 侧以 root 执行。

## 示例

```bash
curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call","params":{"id":"sysop-net","op":"ip","params":{}}}' \
  "$RT/api/v1/agents/mp135/plugin"
```
