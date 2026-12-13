# 局域网 nmap（lan-nmap）

用设备当跳板做场景化 nmap 扫描。七个场景分别对应一个分组：主机发现、端口扫描、
服务识别、系统识别、脚本扫描、综合扫描、自定义。

## 为什么要作业（start / poll / cancel）

nmap 在板子上经常要跑几十秒到几分钟，而插件调用受两个硬限制：relay 等 33 秒、
SYSOP 通道单帧 30 KB。所以：

1. `start` 只校验参数、起插件线程、立刻返回作业号；
2. 前端每 1.5 秒 `poll` 一次，拿 `state=done` 后停止；
3. 想中止就 `cancel`，插件杀掉 nmap 进程组。

结果在插件里先收口：原始文本留 8 KB，主机按 28 KB 上限裁剪，裁掉的台数用
`hosts_dropped` 说明。

## 参数校验

所有参数（网段是否私有、端口格式、脚本名/参数白名单、速率与超时范围）都由
`common/nmap_run.cpp` 校验并拼 argv，不经过 shell。目标只允许私有 IPv4，最多 1024 个地址。

## op

| op | 说明 |
|---|---|
| `start` | 参数 + `profile`，返回 `{job}` |
| `poll` | `{job}`，返回 `{state, done, hosts, text, ...}` |
| `cancel` | 停止当前扫描 |
| `info` | nmap 是否可用、版本、是否有作业在跑 |

## 依赖

设备上要有 `/usr/bin/nmap`。没有时界面能打开，但请先在设备上安装 nmap
（`apt-get install nmap` / `opkg install nmap` / `apk add nmap`）。
