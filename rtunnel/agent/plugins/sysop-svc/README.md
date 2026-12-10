# 服务管理

systemd 服务的启停/重启/使能与 journal 日志，动作全部异步下发。

## 操作

| op | 权限 | 说明 |
|---|---|---|
| `svc_action` | 写 | start / stop / restart / enable / disable / mask / unmask |
| `svc_logs` | 读 | 读取某个 unit 的最后 N 行 journal |

## 调用路径

```
管理台 / 本地页
      │  POST /api/v1/agents/<devid>/plugin
      │  {"op":"plugin_call","params":{"id":"sysop-svc","op":"<op>","params":{...}}}
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysop-svc.so)
                                        │
                                        ├─ 只读：直接执行
                                        └─ 需 root：unix socket ──► rtunnel-agent-root
                                                                     （再做一次参数校验）
```

## 权限与提权

- 所有动作带 `--no-block`，使能类再加 `--no-reload`，daemon-reload 由后台补，界面不会卡住。
- unit 名必须是 `<name>.service`，长度 9–255，拒绝以 `-`/`.` 开头。
- 日志读取走 helper（journal 文件通常只有 root 可读），未保留日志时返回空文本。

## 示例

```bash
curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call","params":{"id":"sysop-svc","op":"svc_action","params":{}}}' \
  "$RT/api/v1/agents/mp135/plugin"
```
