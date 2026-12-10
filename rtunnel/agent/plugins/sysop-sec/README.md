# 安全与账号

防火墙规则、账号锁定与会话、口令校验。

## 操作

| op | 权限 | 说明 |
|---|---|---|
| `firewall` | 读 | nft/iptables/ufw/firewalld 规则汇总 |
| `fw_add` | 写 | 按 token 形式添加规则 |
| `fw_del` | 写 | 按规则 id 删除 |
| `users` | 读 | /etc/passwd 与锁定状态、登录会话 |
| `user_lock` | 写 | passwd -l / -u |
| `check_password` | 写 | 校验某账号口令是否正确 |

## 调用路径

```
管理台 / 本地页
      │  POST /api/v1/agents/<devid>/plugin
      │  {"op":"plugin_call","params":{"id":"sysop-sec","op":"<op>","params":{...}}}
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysop-sec.so)
                                        │
                                        ├─ 只读：直接执行
                                        └─ 需 root：unix socket ──► rtunnel-agent-root
                                                                     （再做一次参数校验）
```

## 权限与提权

- `check_password` 只返回匹配结果，不返回 shadow 内容，也不写入日志。
- 防火墙与账号写操作需要 root，走 helper；参数在 helper 再校验一次。
- 规则 id 来自 `firewall` 的返回，不要在客户端自己拼。

## 示例

```bash
curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call","params":{"id":"sysop-sec","op":"firewall","params":{}}}' \
  "$RT/api/v1/agents/mp135/plugin"
```
