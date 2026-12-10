# 主机与系统

读取设备身份、资源限制、崩溃转储与 RTC；修改主机名/时间、调整 rlimit、写 core_pattern、同步硬件时钟。

## 操作

| op | 权限 | 说明 |
|---|---|---|
| `info` | 读 | 能力信息（版本、priv、允许的能力） |
| `host` | 读 | 主机名、发行版、内核、架构、运行时长 |
| `limits` | 读 | rlimit 软硬限制，可按 PID |
| `coredump` | 读 | core_pattern 与转储文件列表 |
| `rtc` | 读 | RTC 设备与当前时间 |
| `host_set` | 写 | 修改主机名并立即生效 |
| `time_set` | 写 | 设置系统时间 |
| `rlimit_set` | 写 | 调整 rlimit |
| `core_set` | 写 | 修改 core_pattern |
| `rtc_sync` | 写 | 系统时间 ↔ RTC |

## 调用路径

```
管理台 / 本地页
      │  POST /api/v1/agents/<devid>/plugin
      │  {"op":"plugin_call","params":{"id":"sysop-host","op":"<op>","params":{...}}}
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysop-host.so)
                                        │
                                        ├─ 只读：直接执行
                                        └─ 需 root：unix socket ──► rtunnel-agent-root
                                                                     （再做一次参数校验）
```

## 权限与提权

- `host_set` / `time_set` / `rlimit_set` / `core_set` / `rtc_sync` 以 rtunnel 身份运行时经 root helper 提权。
- `core_set` 在 helper 里只接受已有、root 所有且他人不可写的管道程序，避免借 core_pattern 执行任意程序。
- `limits` 读取自身进程不需要 root；指定 PID 时走 helper。

## 示例

```bash
curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call","params":{"id":"sysop-host","op":"info","params":{}}}' \
  "$RT/api/v1/agents/mp135/plugin"
```
