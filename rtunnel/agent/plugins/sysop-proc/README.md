# 进程与诊断

诊断命令、对指定进程做有限时长的 strace、发送信号。

## 操作

| op | 权限 | 说明 |
|---|---|---|
| `diag` | 读 | 白名单诊断命令：uname/uptime/free/df/meminfo/cpuinfo/mounts/dmesg/journal 等 |
| `strace` | 读 | 附加到进程，最多 15 秒，结果裁剪后返回 |
| `proc_signal` | 写 | 向进程发送 TERM/KILL/HUP 等信号 |

## 调用路径

```
管理台 / 本地页
      │  POST /api/v1/agents/<devid>/plugin
      │  {"op":"plugin_call","params":{"id":"sysop-proc","op":"<op>","params":{...}}}
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysop-proc.so)
                                        │
                                        ├─ 只读：直接执行
                                        └─ 需 root：unix socket ──► rtunnel-agent-root
                                                                     （再做一次参数校验）
```

## 权限与提权

- 诊断命令由 argv 拼装，不经过 shell；行数上限 2000，输出上限受 32KB 帧约束。
- `strace` 与 `proc_signal` 需要 root（ptrace EPERM / kill EPERM），一律走 helper。
- `diag` 的 `journal` 在未保留 journal 的设备上返回空文本并附 note，不当作失败。

## 示例

```bash
curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call","params":{"id":"sysop-proc","op":"diag","params":{}}}' \
  "$RT/api/v1/agents/mp135/plugin"
```
