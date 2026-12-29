// 管理台 HTTP 接口文档（atk Token / 账号会话通用）。
// 唯一数据源：/docs 页面与「API Token · 用法」抽屉都读这里。
// 新增路由时必须同步本文件，scripts/check-api-docs.mjs 会对表 admin_routes.cpp。

export const GROUPS = [
  { key: 'device', label: '设备与监控' },
  { key: 'fs', label: '文件仓库' },
  { key: 'dist', label: '分发与 OTA' },
  { key: 'task', label: '任务' },
  { key: 'perm', label: '权限与接入账号' },
  { key: 'ops', label: '会话、ACL 与指标' },
  { key: 'sys', label: '账号与系统' },
]

// params: [{ name, in, desc }]；in = path|query|body|header
export const DOCS = [
  // ---------------------------------------------------------------- 设备
  {
    group: 'device', method: 'GET', path: '/api/v1/overview', minRole: 'viewer',
    summary: '全局概览：在线 agent/client/会话数、流量、版本',
    note: '绑定权限组的 Token 只统计组内设备（返回 scoped=true）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/overview"`,
    resp: `{ "agents": 3, "clients": 1, "streams": 2, "bytes_in": 812345, "bytes_out": 991234, "version": "1.4.2", "scoped": false }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents', minRole: 'viewer',
    summary: '设备列表（在线 + 已登记的离线设备，按 Token 设备范围过滤）',
    note: '带 `page`/`per_page` 时返回 `{items,total,online,offline,page,per_page}`，' +
      '不带则返回完整数组（脚本用）。10 万台时完整数组约 38MB，超过 libhv 16MB 写缓冲，' +
      '所以管理台一律按页取。`online=false` 的是曾经上线、现在离线的设备；`name` 是命名' +
      '（空表示用 MAC 展示），`ip` 是去掉端口的对端地址，`enabled=false` 表示设备已在权限页停用',
    params: [
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'per_page', in: 'query', desc: '每页条数，默认 20，上限 200' },
      { name: 'q', in: 'query', desc: '按命名 / 设备 ID / IP 过滤' },
      { name: 'status', in: 'query', desc: 'all / online / offline' },
      { name: 'sort', in: 'query', desc: 'name / devid / version / ip / online，其他值回默认（在线优先）' },
      { name: 'dir', in: 'query', desc: '1 升序，其余降序' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/agents?page=1&per_page=20&status=online"`,
    resp: `[{ "devid": "aabbccddeeff", "name": "车间网关", "online": true, "enabled": true, "version": "1.4.2", "ip": "10.0.0.8", "remote_addr": "10.0.0.8:51000", "streams": 0 }]`,
  },
  {
    group: 'device', method: 'PUT', path: '/api/v1/agents/:devid/name', minRole: 'manager',
    summary: '设备命名（只改显示名，ID 不变）',
    params: [{ name: 'devid', in: 'path', desc: '设备 ID（MAC）' }],
    note: '需要 `device.rename`；命名最多 64 个字符，不能含控制字符，传空串恢复成 MAC 展示',
    body: `{ "name": "车间网关" }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\\
  -d '{"name":"车间网关"}' "$RT/api/v1/agents/aabbccddeeff/name"`,
    resp: `{ "ok": true, "devid": "aabbccddeeff", "name": "车间网关" }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid', minRole: 'viewer',
    summary: '设备详情与活动会话',
    params: [{ name: 'devid', in: 'path', desc: '设备 ID' }],
    note: '设备离线返回 404 {"error":"device not online"}',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/agents/mp135"`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/upgrade', minRole: 'viewer',
    summary: 'Agent 可更新信息：当前版本、架构/变体、仓库匹配包与最近一次 OTA 任务',
    params: [{ name: 'devid', in: 'path', desc: '设备 ID' }],
    note: '按设备架构与 lite/web 变体从 packages/agent 选最新安装包；update_available 表示仓库版本高于当前版本。'
      + '升级操作复用 POST /api/v1/distributions（kind=ota），需要 dist.write；agent 开启 auto_update 后也会通过 OTA_CHECK 自行请求升级',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/agents/mp135/upgrade"`,
    resp: `{ "devid": "mp135", "online": true, "version": "1.6.160", "arch": "armv7l", "variant": "web", "ota_enabled": true, "auto_update": false, "latest": "1.6.161", "update_available": true, "candidate": { "version": "1.6.161", "path": "packages/agent/1.6.161/armv7l/rtunnel-agent-web-1.6.161-armv7l.tar.gz" }, "task": null }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/sysinfo', minRole: 'viewer',
    summary: '实时系统信息（CPU/内存/磁盘/网络）',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'mode', in: 'query', desc: 'inc=增量（设备支持时），省略=全量' },
    ],
    note: '最多等待 2s；超时回最近一次缓存',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/agents/mp135/sysinfo?mode=inc"`,
    resp: `{ "ts": 1763349000123, "mode": "full", "sysinfo": { "cpu": 12.5, "mem": { "used": 182, "total": 512 } } }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/procs', minRole: 'viewer',
    summary: '进程列表与资源占用',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'sort', in: 'query', desc: 'cpu / mem / pid / start，默认 cpu' },
      { name: 'q', in: 'query', desc: '匹配 PID / 名称 / 命令行 / 用户' },
      { name: 'limit', in: 'query', desc: '条目上限，默认 200，最大 500' },
    ],
    note: 'CPU 为 300ms 双采样的单核百分比；结果按 26KB 预算截断（truncated=true）；agent 过旧返回 501',
    curl: `curl -sS -H "Authorization: Bearer $ATK" \\\n     "$RT/api/v1/agents/mp135/procs?sort=cpu&limit=100"`,
    resp: `{ "ts": 1763349000123, "sample_ms": 300, "op": "list", "summary": { "total": 128, "running": 2, "threads": 231, "load1": 0.12, "mem_total_kb": 496000, "mem_used_kb": 210000 }, "entries": [{ "pid": 812, "user": "root", "comm": "sshd", "state": "S", "state_text": "睡眠", "cpu_pct": 0.3, "rss_kb": 4096, "threads": 1, "cmd": "sshd: root@pts/0", "kernel": false, "start_ms": 1763300000000 }], "truncated": false }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/procs/:pid', minRole: 'viewer',
    summary: '单个进程详情',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'pid', in: 'path', desc: '进程 PID' },
    ],
    note: '返回命令行、可执行文件、工作目录、RSS/VSZ/峰值/Swap、CPU 时间与启动时间',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/agents/mp135/procs/812"`,
    resp: `{ "op": "detail", "pid": 812, "ppid": 1, "user": "root", "state": "S", "comm": "sshd", "cmd": "sshd: root@pts/0", "exe": "/usr/sbin/sshd", "cwd": "/", "rss_kb": 4096, "vsz_kb": 15360, "cpu_sec": 1.23, "start_ms": 1763300000000 }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/agents/:devid/procs/signal', minRole: 'manager',
    summary: '向进程发送信号',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'pid', in: 'body', desc: '目标 PID，必须 > 1' },
      { name: 'signal', in: 'body', desc: '信号号 1–64，常用 15=SIGTERM、9=SIGKILL' },
    ],
    note: '需要 device.proc.signal；拒绝 PID 1 与 agent 自身；操作写入审计日志',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"pid":812,"signal":15}' "$RT/api/v1/agents/mp135/procs/signal"`,
    resp: `{ "op": "signal", "ok": true, "pid": 812, "signal": 15 }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/agents/:devid/plugin', minRole: 'operator',
    summary: '设备插件：列表 / 界面 schema / 调用 / 安装与生命周期（系统运维的唯一入口）',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'op', in: 'body', desc: 'plugin_list / plugin_schema / plugin_call（只读）/ '
        + 'plugin_call_write / plugin_install / plugin_load / plugin_unload / plugin_reload / plugin_delete' },
      { name: 'params', in: 'body', desc: 'plugin_schema{id}；plugin_call{id,op,params}；'
        + 'plugin_install{path}；生命周期{id}' },
    ],
    note: '读操作需要 device.plugin.read，写操作需要 device.plugin.write；安装只接受设备 file_dir 或 /tmp 下的 '
      + 'lib<id>.so；插件调用走设备插件桥，结果同样受 30KB 限制；写操作写入审计。'
      + '服务、网络、账号、外设等所有设备运维能力都通过 plugin_call / plugin_call_write 进入，'
      + '没有独立的 sysop 接口',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"op":"plugin_call","params":{"id":"sysop-host","op":"host"}}' "$RT/api/v1/agents/mp135/plugin"`,
    resp: `{ "ok": true, "data": { "hostname": "mp135", "kernel": "5.15.0", "timezone": "CST-8" } }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/plugin-meta', minRole: 'operator',
    summary: '插件条目的自定义名称与备注',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
    ],
    note: '需要 device.plugin.read；元数据存管理端数据库，不写设备。scope 见 PUT 说明，key 为条目原始标识',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/agents/mp135/plugin-meta"`,
    resp: `{ "ok": true, "items": [{ "scope": "ip", "key": "eth0", "name": "上联口", "note": "接核心交换机", "updated_ms": 1764750000000 }] }`,
  },
  {
    group: 'device', method: 'PUT', path: '/api/v1/agents/:devid/plugin-meta', minRole: 'operator',
    summary: '设置插件条目的名称与备注',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'scope', in: 'body', desc: 'ip / users / usb / gpio / rtc / fw' },
      { name: 'key', in: 'body', desc: '条目原始标识，例如 eth0、root、1-1.2、gpio12、rtc0、iptables' },
      { name: 'name', in: 'body', desc: '显示名称，最长 40 字，留空则显示原始标识' },
      { name: 'note', in: 'body', desc: '备注，最长 400 字' },
    ],
    note: '需要 device.plugin.write 并写审计；name 与 note 都为空时删除该条元数据。'
      + '本地设备页没有元数据库，该接口只在管理台可用',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"scope":"ip","key":"eth0","name":"上联口","note":"接核心交换机"}' "$RT/api/v1/agents/mp135/plugin-meta"`,
    resp: `{ "ok": true, "item": { "scope": "ip", "key": "eth0", "name": "上联口", "note": "接核心交换机", "updated_ms": 1764750000000 } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/agents/:devid/exec', minRole: 'manager',
    summary: '在设备上执行白名单内的命令（argv，不经过 shell）',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'argv', in: 'body', desc: '字符串数组，逐段匹配 agent 的 --allow-exec 模板' },
      { name: 'cwd', in: 'body', desc: '工作目录，可选' },
      { name: 'timeout_ms', in: 'body', desc: '1000–30000，默认 30000' },
      { name: 'max_bytes', in: 'body', desc: 'stdout+stderr 合计上限，默认 65536，最大 1 MiB' },
    ],
    note: '需要 device.exec；agent 必须用 --allow-exec 配了白名单，否则 501。'
      + '不经过 shell，超时/超字节会强杀子进程并在结果里标 timed_out/truncated；写审计 device.exec',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"argv":["df","-h"],"timeout_ms":5000}' "$RT/api/v1/agents/mp135/exec"`,
    resp: `{ "ok": true, "exit_code": 0, "stdout": "Filesystem Size Used Avail Use%\n...", "stderr": "", "duration_ms": 12, "truncated": false, "timed_out": false }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/operations/plan', minRole: 'manager',
    summary: '为一个写操作生成计划（不做任何设备动作）',
    params: [
      { name: 'kind', in: 'body', desc: '目前只支持 exec' },
      { name: 'devid', in: 'body', desc: '目标设备' },
      { name: 'argv', in: 'body', desc: '要执行的 argv' },
      { name: 'Idempotency-Key', in: 'header', desc: '可选；同键返回同一作业' },
    ],
    note: '需要 device.exec。返回 id 与 plan_hash；apply 必须回传同一个 hash。risk 1=只读 2=改状态 3=破坏性',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"kind":"exec","devid":"mp135","argv":["systemctl","restart","nginx"]}' "$RT/api/v1/operations/plan"`,
    resp: `{ "id": 7, "status": "planned", "risk": 2, "plan_hash": "9f2c…", "plan": { "kind": "exec", "devid": "mp135", "argv": ["systemctl","restart","nginx"] } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/operations/:id/apply', minRole: 'manager',
    summary: '执行计划（plan_hash 必须匹配）',
    params: [
      { name: 'id', in: 'path', desc: '作业 id' },
      { name: 'plan_hash', in: 'body', desc: 'plan 返回的 hash' },
      { name: 'Idempotency-Key', in: 'header', desc: '可选；同 actor+key 只执行一次' },
    ],
    note: '需要 device.exec。状态 applied/failed 后重复 apply 直接返回原结果，不会重跑命令',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"plan_hash":"9f2c…"}' "$RT/api/v1/operations/7/apply"`,
    resp: `{ "id": 7, "status": "applied", "result": { "ok": true, "exit_code": 0, "stdout": "" } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/operations/:id/verify', minRole: 'manager',
    summary: '复核作业结果（可带探针命令）',
    params: [
      { name: 'id', in: 'path', desc: '作业 id' },
      { name: 'argv', in: 'body', desc: '可选探针命令；不传则以 apply 结果判定' },
    ],
    note: '需要 device.exec。带 argv 时探针 exit_code=0 才算通过；结果写审计 operation.verify',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"argv":["systemctl","is-active","nginx"]}' "$RT/api/v1/operations/7/verify"`,
    resp: `{ "id": 7, "verified": true, "probe": { "ok": true, "exit_code": 0, "stdout": "active\n" } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/operations/:id/approve', minRole: 'manager',
    summary: '批准或拒绝待审批的作业',
    params: [
      { name: 'id', in: 'path', desc: '作业 id' },
      { name: 'decision', in: 'body', desc: 'approve 或 reject' },
      { name: 'note', in: 'body', desc: '备注 / 拒绝原因，可选（≤300 字）' },
    ],
    note: '需要 op.approve（接入令牌不生效）。risk ≥ ops.require_approval_risk 的作业落库即待审批，'
      + '必须由另一个账号批准：自己批自己返回 403。批准后 status=approved，可继续 apply',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\\
     -d '{"decision":"approve","note":"已确认"}' "$RT/api/v1/operations/7/approve"`,
    resp: `{ "id": 7, "status": "approved", "approver": "ops#2/manager/10.0.0.9", "approved_ms": 1764192000000 }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/operations', minRole: 'viewer',
    summary: '操作作业列表',
    params: [
      { name: 'devid', in: 'query', desc: '只看某台设备' },
      { name: 'limit', in: 'query', desc: '默认 50，最大 500' },
    ],
    note: '需要 device.view；受限账号只能看到授权范围内设备的作业',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/operations?devid=mp135&limit=20"`,
    resp: `{ "items": [{ "id": 7, "kind": "exec", "target_id": "mp135", "status": "applied", "risk": 2 }] }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/playbooks', minRole: 'manager',
    summary: '自愈规则列表',
    note: '需要 playbook.read（接入令牌不生效）。规则只做一件事：告警匹配后生成一个 operation，'
      + '是否自动执行由规则开关 + playbook.auto_apply_max_risk 共同决定。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/playbooks"`,
    resp: `{ "items": [{ "id": 1, "name": "上线自检", "event": "device.online", "devid_glob": "dev*", "argv": ["uptime"], "verify_argv": ["uptime"], "risk": 1, "auto_apply": true, "cooldown_s": 300, "max_per_hour": 6, "enabled": true }] }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/playbooks/:id', minRole: 'manager',
    summary: '自愈规则详情',
    params: [{ name: 'id', in: 'path', desc: '规则 ID' }],
    note: '需要 playbook.read',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/playbooks/1"`,
    resp: `{ "id": 1, "name": "上线自检", "event": "device.online", "argv": ["uptime"], "risk": 1 }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/playbooks', minRole: 'manager',
    summary: '新建自愈规则',
    params: [
      { name: 'name', in: 'body', desc: '唯一名称，1-64 字节' },
      { name: 'event', in: 'body', desc: 'device.online | device.offline | task.failed | cert.expiring | *' },
      { name: 'devid_glob', in: 'body', desc: '设备 glob（* ?），默认 *' },
      { name: 'argv', in: 'body', desc: '命令 argv 数组（不经过 shell，需在 agent 白名单内）' },
      { name: 'verify_argv', in: 'body', desc: '可选复核 argv，exit_code=0 才算自愈成功' },
      { name: 'auto_apply', in: 'body', desc: '是否自动执行（仍受全局风险上限约束）' },
      { name: 'cooldown_s', in: 'body', desc: '同规则冷却秒数，默认 300' },
      { name: 'max_per_hour', in: 'body', desc: '每规则每小时上限，默认 6' },
    ],
    note: '需要 playbook.write。risk 由服务端按 argv 计算，客户端传 risk 会被忽略——'
      + '否则可以把「重启服务」标成只读来绕过审批',
    body: `{ "name": "上线自检", "event": "device.online", "devid_glob": "dev*", "argv": ["uptime"], "auto_apply": true }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"name":"上线自检","event":"device.online","argv":["uptime"],"auto_apply":true}' "$RT/api/v1/playbooks"`,
    resp: `{ "id": 1, "name": "上线自检", "risk": 1, "auto_apply": true, "enabled": true }`,
  },
  {
    group: 'device', method: 'PUT', path: '/api/v1/playbooks/:id', minRole: 'manager',
    summary: '修改自愈规则',
    params: [
      { name: 'id', in: 'path', desc: '规则 ID' },
      { name: 'argv', in: 'body', desc: '新的 argv（risk 重新计算）' },
    ],
    note: '需要 playbook.write。字段与新建相同，未传的用默认值（不是部分更新）',
    body: `{ "name": "上线自检", "event": "device.online", "argv": ["uptime"], "auto_apply": false }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"name":"上线自检","event":"device.online","argv":["uptime"],"auto_apply":false}' "$RT/api/v1/playbooks/1"`,
    resp: `{ "id": 1, "auto_apply": false }`,
  },
  {
    group: 'device', method: 'DELETE', path: '/api/v1/playbooks/:id', minRole: 'manager',
    summary: '删除自愈规则',
    params: [{ name: 'id', in: 'path', desc: '规则 ID' }],
    note: '需要 playbook.write。只删规则，历史触发记录（operations）保留',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/playbooks/1"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/playbooks/:id/enable', minRole: 'manager',
    summary: '启用 / 停用自愈规则',
    params: [
      { name: 'id', in: 'path', desc: '规则 ID' },
      { name: 'enabled', in: 'body', desc: 'true 启用，false 停用' },
    ],
    note: '需要 playbook.write',
    body: `{ "enabled": false }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"enabled":false}' "$RT/api/v1/playbooks/1/enable"`,
    resp: `{ "id": 1, "enabled": false }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/playbooks/:id/run', minRole: 'manager',
    summary: '按规则给指定设备生成作业',
    params: [
      { name: 'id', in: 'path', desc: '规则 ID' },
      { name: 'devid', in: 'body', desc: '目标设备（必须在授权范围内）' },
    ],
    note: '需要 playbook.write。与自动触发走同一路径：auto_apply 且风险不超上限才直接执行，'
      + '否则生成待审批作业',
    body: `{ "devid": "mp135" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"devid":"mp135"}' "$RT/api/v1/playbooks/1/run"`,
    resp: `{ "id": 12, "actor": "playbook:1:上线自检", "status": "verified", "risk": 1 }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/playbooks/fires', minRole: 'manager',
    summary: '自愈触发记录',
    params: [{ name: 'limit', in: 'query', desc: '默认 50，最大 500' }],
    note: '需要 playbook.read。受限账号只看得到授权设备上的记录；记录来自 operations 里 '
      + 'actor_type=playbook 的作业',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/playbooks/fires?limit=20"`,
    resp: `{ "items": [{ "op_id": 12, "playbook_id": 1, "playbook": "上线自检", "devid": "mp135", "status": "verified", "created_ms": 1764136800000 }] }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/config', minRole: 'operator',
    summary: '本账号的模型配置（不含密钥内容）',
    note: '需要 ai.chat。配置按账号隔离：每个账号一份，别人的配置和密钥你看不到也用不到。'
      + '返回 provider/model/endpoint/key_set/ready/kind/command 与 agent_* 字段，以及 providers 预置清单（含 kind=http|cli|agent、command）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/config"`,
    resp: `{ "subject": "u-3", "provider": "deepseek", "endpoint": "https://api.deepseek.com/v1", "model": "deepseek-chat", "key_set": true, "key_hint": "sk-…abcd", "ready": true, "insecure": false, "tools": 9, "providers": [{ "key": "deepseek", "label": "DeepSeek", "endpoint": "https://api.deepseek.com/v1", "model": "deepseek-chat" }] }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/config', minRole: 'operator',
    summary: '保存本账号的模型配置',
    params: [
      { name: 'provider', in: 'body', desc: 'deepseek / moonshot / openai / qwen / zhipu / ollama / custom，或 CLI 提供方 cli-codebuddy / cli-kimi / cli-deepseek / cli，或设备端插件 agent-plugin' },
      { name: 'model', in: 'body', desc: '模型名；不传时用该服务商的默认值（CLI 提供方可留空）' },
      { name: 'endpoint', in: 'body', desc: 'HTTP 时覆盖服务商默认地址（自定义网关必填）；CLI 时是可执行文件路径/命令名覆盖' },
      { name: 'insecure', in: 'body', desc: '可选：跳过 TLS 证书校验（内网自签）' },
      { name: 'agent_devid', in: 'body', desc: 'agent-plugin 时必填：执行插件的目标设备 devid（需在授权范围内）' },
      { name: 'agent_plugin', in: 'body', desc: 'agent-plugin 时必填：agent 插件 id（如 coding-agent）' },
      { name: 'agent_op', in: 'body', desc: 'agent-plugin 时填插件操作名，默认 run' },
      { name: 'agent_write', in: 'body', desc: 'agent-plugin 时是否走 plugin_call_write，默认 true' },
    ],
    note: '需要 ai.chat。只影响调用者自己的账号；采样参数（max_tokens/temperature/超时/轮次）'
      + '固定在服务端，不作为配置项暴露。CLI 提供方走子进程执行（codebuddy-code / kimi / deepseek-harness / 自定义），不需要 API Key；'
      + 'agent-plugin 经目标设备的 agent 插件执行编程 CLI（需 device.plugin.read，写操作另需插件写权限），不需要 API Key',
    body: `{ "provider": "deepseek", "model": "deepseek-chat" }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"provider":"deepseek","model":"deepseek-chat"}' "$RT/api/v1/ai/config"`,
    resp: `{ "subject": "u-3", "provider": "deepseek", "model": "deepseek-chat", "key_set": true, "ready": true }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/key', minRole: 'operator',
    summary: '保存（或替换）本账号的模型 API Key',
    params: [{ name: 'key', in: 'body', desc: '密钥明文，1-512 字节，不能含空白' }],
    note: '需要 ai.chat。写到 relay 本机 <admin.db 同目录>/ai/<subject>.key（0600），'
      + '不进数据库、不回显；审计只记前后各几位',
    body: `{ "key": "sk-..." }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"key":"sk-..."}' "$RT/api/v1/ai/key"`,
    resp: `{ "key_set": true, "key_hint": "sk-…abcd", "ready": true }`,
  },
  {
    group: 'sys', method: 'DELETE', path: '/api/v1/ai/key', minRole: 'operator',
    summary: '清除本账号的模型密钥',
    note: '需要 ai.chat。清除后 /ai/chat 返回 503 并提示去配置，模型名与服务商保留',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/key"`,
    resp: `{ "key_set": false, "ready": false }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/chat', minRole: 'operator',
    summary: '与模型对话（只读工具 + 提议作业，OpenAI 兼容 function calling）',
    params: [
      { name: 'messages', in: 'body', desc: '[{role: user|assistant, content}]，只接受这两种角色' },
      { name: 'devid', in: 'body', desc: '可选：当前设备上下文，必须在授权范围内' },
      { name: 'session_id', in: 'body', desc: '可选：续在已有会话上；0/缺省则自动新建并返回 id' },
    ],
    note: '需要 ai.chat，且本账号已配好 provider/model/key。每轮问答都会写入会话记录（永久保留）。模型只能调用只读工具'
      + '（设备/指标/审计/作业/用量/自愈），工具内部按调用者的资源权限与设备范围收窄。'
      + '客户端传的 system 消息会被丢弃；写操作不会被执行：模型用 propose_exec 生成待确认作业、'
      + 'draft_playbook 生成规则草稿，在 actions 里返回，由页面渲染成确认卡片',
    body: `{ "messages": [{ "role": "user", "content": "现在有哪些设备在线？" }] }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"messages":[{"role":"user","content":"现在有哪些设备在线？"}]}' "$RT/api/v1/ai/chat"`,
    resp: `{ "reply": "共 3 台设备，在线 2 台……", "actions": [], "tools": [{ "name": "list_devices", "args": {}, "ok": true }], "rounds": 2 }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/test', minRole: 'operator',
    summary: '测试本账号的模型连通性（发一次最小请求）',
    note: '需要 ai.chat 且本账号配置完整。返回耗时与实际模型名；上游错误原文一并返回，'
      + '便于排查 /v1 前缀、模型名、令牌权限',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/test"`,
    resp: `{ "ok": true, "provider": "deepseek", "endpoint": "https://api.deepseek.com/v1", "model": "deepseek-chat", "latency_ms": 860, "reply": "正常", "served_model": "deepseek-chat" }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/assist', minRole: 'operator',
    summary: '表单字段辅助：按页面上下文给出逐字段建议（只生成草稿，不落库、不执行）',
    params: [
      { name: 'page', in: 'body', desc: '页面标识，如 sysop.network' },
      { name: 'action', in: 'body', desc: '目标操作，如 net_static' },
      { name: 'devid', in: 'body', desc: '可选：设备 id' },
      { name: 'intent', in: 'body', desc: '可选：用户那句人话，留空则由 focus 推断' },
      { name: 'focus', in: 'body', desc: '可选：只给这一个字段建议（字段级 ✦）' },
      { name: 'fields', in: 'body', desc: '[{key,label,type,hint,required}]，key 只允许小写字母/数字/下划线' },
      { name: 'values', in: 'body', desc: '当前表单值，用于对比和避让' },
      { name: 'context', in: 'body', desc: '页面已经取到的数据（接口/路由/DNS 等），超过 20KB 会被忽略' },
    ],
    note: '需要 ai.chat 且本账号配置完整。只返回建议值、依据和风险，不修改任何配置；'
      + '前端把值填进表单后仍走原有校验与提交接口。只接受 fields 里声明过的 key，'
      + 'focus 非空时只返回该字段',
    body: `{ "page": "sysop.network", "action": "net_static", "focus": "cidr",
  "fields": [{ "key": "cidr", "label": "地址/前缀", "type": "cidr", "required": true }],
  "values": { "cidr": "192.168.123.123/24" },
  "context": { "ifname": "eth0", "interfaces": [{ "ifname": "eth0", "addresses": ["192.168.123.123/24"] }] } }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"page":"sysop.network","action":"net_static","focus":"cidr","fields":[{"key":"cidr","label":"地址/前缀","type":"cidr"}],"values":{"cidr":"192.168.123.123/24"}}' \
     "$RT/api/v1/ai/assist"`,
    resp: `{ "ok": true, "data": { "summary": "同网段 .200 未被占用", "fields": { "cidr": "192.168.123.200/24" },
  "reasons": { "cidr": ".200 在 DHCP 池之外" }, "warnings": [], "risk": "normal" } }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/forms', minRole: 'operator',
    summary: '填表提示词库：所有表单的提示词、字段定义与开关',
    note: '需要 ai.chat。页面上的 ✦ 用 form_key（页面标识 + 表单 id）查这一份，'
      + '改一处所有入口同步生效；builtin=1 表示内容与内置默认值一致，has_builtin 表示能恢复回默认',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms"`,
    resp: `{ "ok": true, "rows": [{ "form_key": "sysop.network.net_static", "page": "sysop.network",
  "action": "net_static", "route": "#/agents/:devid", "title": "网络 · 静态地址",
  "prompt": "改的是设备正在使用的接口…", "fields": [{ "key": "cidr", "label": "地址/前缀", "type": "cidr" }],
  "chips": ["同网段找个没被占用的地址"], "enabled": true, "builtin": true, "has_builtin": true,
  "updated_by": "builtin", "updated_ms": 0 }] }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/forms/:key', minRole: 'operator',
    summary: '按 form-key 取一张表的提示词与字段定义',
    params: [{ name: 'key', in: 'path', desc: '如 sysop.network.net_static' }],
    note: '需要 ai.chat。表单组件挂载时取一次；没有登记会返回 404，页面可以退回通用提示词',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms/sysop.network.net_static"`,
    resp: `{ "ok": true, "data": { "form_key": "sysop.network.net_static", "title": "网络 · 静态地址",
  "enabled": true, "fields": [{ "key": "cidr", "label": "地址/前缀", "type": "cidr" }] } }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/forms/:key', minRole: 'admin',
    summary: '新建或修改一张表的提示词',
    params: [
      { name: 'key', in: 'path', desc: 'form-key，只能用小写字母/数字/点/下划线/连字符' },
      { name: 'title', in: 'body', desc: '显示名' },
      { name: 'page', in: 'body', desc: '页面标识，如 sysop.network' },
      { name: 'action', in: 'body', desc: '动作名，如 net_static' },
      { name: 'route', in: 'body', desc: '可选：URL 形态，便于检索' },
      { name: 'prompt', in: 'body', desc: '这张表独有的约束，≤ 4000 字节' },
      { name: 'fields', in: 'body', desc: '[{key,label,type,hint,required}]，最多 16 个' },
      { name: 'chips', in: 'body', desc: '气泡里的示例句子，最多 6 条' },
      { name: 'enabled', in: 'body', desc: 'false 时页面上不再出现 AI 入口' },
    ],
    note: '需要 settings.write。只影响提示词，不改变任何设备配置；保存后立即对新请求生效',
    body: `{ "page": "sysop.network", "action": "net_static", "title": "网络 · 静态地址",
  "prompt": "改的是设备正在使用的接口…", "enabled": true,
  "fields": [{ "key": "cidr", "label": "地址/前缀", "type": "cidr", "required": true }],
  "chips": ["同网段找个没被占用的地址"] }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"page":"sysop.network","action":"net_static","title":"网络 · 静态地址","prompt":"…","enabled":true}' \
     "$RT/api/v1/ai/forms/sysop.network.net_static"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'DELETE', path: '/api/v1/ai/forms/:key', minRole: 'admin',
    summary: '恢复内置提示词（自定义 key 则删除该条）',
    params: [{ name: 'key', in: 'path', desc: 'form-key' }],
    note: '需要 settings.write。内置条目会写回默认值，自定义条目直接删掉；不可恢复自己改的内容',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms/sysop.network.net_static"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/forms/:key/versions', minRole: 'operator',
    summary: '一张表的提示词改动历史（最近 10 版）',
    params: [{ name: 'key', in: 'path', desc: 'form-key' }],
    note: '需要 ai.chat。每次保存前会把上一版记下来，含提示词、字段、示例句子与保存人；'
      + '只留最近 10 版，30 天内的生成/采纳数在列表接口里返回',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms/sysop.network.net_static/versions"`,
    resp: `{ "ok": true, "rows": [{ "id": 8, "form_key": "sysop.network.net_static", "prompt": "…",
  "fields": [], "enabled": true, "saved_by": "admin#1", "saved_ms": 1796356537000 }] }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/forms/:key/versions/:id', minRole: 'admin',
    summary: '回滚到某一版提示词',
    params: [
      { name: 'key', in: 'path', desc: 'form-key' },
      { name: 'id', in: 'path', desc: '版本 id' },
    ],
    note: '需要 settings.write。当前内容会先存进历史，所以回滚本身也能再回滚；只改提示词，不动设备',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms/sysop.network.net_static/versions/8"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/assist/edited', minRole: 'operator',
    summary: '提交回执：记录提交时与建议不同的字段',
    params: [
      { name: 'id', in: 'body', desc: '建议 id' },
      { name: 'changed', in: 'body', desc: '被改过的字段名数组' },
    ],
    note: '需要 ai.chat。只记字段名，不记值；每份建议只回执一次。'
      + '「填表提示词」页的「改后编辑率」= 改过的提交数 / 有回执的提交数，越低说明提示词给的值越准',
    body: `{ "id": 128, "changed": ["gateway"] }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\\
     -d '{"id":128,"changed":["gateway"]}' "$RT/api/v1/ai/assist/edited"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/assist/adopt', minRole: 'operator',
    summary: '采纳回执：记录某条建议被真正填入表单',
    params: [{ name: 'id', in: 'body', desc: '「生成建议」返回的 id' }],
    note: '需要 ai.chat。「填表提示词」页按 30 天窗口算采纳率（采纳/生成），'
      + '用来发现哪张表的提示词或上下文该补；重复上报只记第一次',
    body: `{ "id": 128 }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
     -d '{"id":128}' "$RT/api/v1/ai/assist/adopt"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/sessions', minRole: 'operator',
    summary: '本账号的历史会话（最近 10 个，可翻页）',
    params: [
      { name: 'limit', in: 'query', desc: '默认 10，最大 100' },
      { name: 'before', in: 'query', desc: '翻页游标：上一页的 next_before_ms' },
      { name: 'before_id', in: 'query', desc: '翻页游标：上一页的 next_before_id' },
    ],
    note: '需要 ai.chat。会话按账号隔离、**永久保留**（没有过期清理，只能主动删除）。'
      + '列表按最后活动时间倒序；has_more 为真时用 next_before_ms/next_before_id 继续翻',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/sessions?limit=10"`,
    resp: `{ "items": [{ "id": 12, "title": "mp135 掉线的排查", "msg_count": 6, "created_ms": 1764136800000, "updated_ms": 1764137400000 }], "has_more": true, "next_before_ms": 1764137400000, "next_before_id": 12 }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/sessions', minRole: 'operator',
    summary: '显式新建一个空会话',
    params: [{ name: 'title', in: 'body', desc: '可选；不给时第一句话会自动成为标题' }],
    note: '需要 ai.chat。一般不用手动建：带 session_id=0 提问会自动建一个并返回 id',
    body: `{ "title": "新会话" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"title":"新会话"}' "$RT/api/v1/ai/sessions"`,
    resp: `{ "id": 13, "title": "新会话", "msg_count": 0 }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/sessions/:id', minRole: 'operator',
    summary: '读取一个会话的全部消息',
    params: [{ name: 'id', in: 'path', desc: '会话 id' }],
    note: '需要 ai.chat。只能读自己的会话，别人的 id 返回 404。'
      + 'assistant 消息里还原了 actions / tools / meta / error，可以直接渲染成原来的样子',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/sessions/12"`,
    resp: `{ "id": 12, "title": "mp135 掉线的排查", "msg_count": 2, "messages": [{ "role": "user", "content": "mp135 为什么老掉线" }, { "role": "assistant", "content": "…", "tools": [{ "name": "device_detail", "ok": true }], "meta": "2 轮 · 96 tokens" }] }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/sessions/:id', minRole: 'operator',
    summary: '给会话改名',
    params: [
      { name: 'id', in: 'path', desc: '会话 id' },
      { name: 'title', in: 'body', desc: '新标题，1-80 字节' },
    ],
    note: '需要 ai.chat。只能改自己的会话',
    body: `{ "title": "mp135 掉线排查" }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"title":"mp135 掉线排查"}' "$RT/api/v1/ai/sessions/12"`,
    resp: `{ "id": 12, "title": "mp135 掉线排查" }`,
  },
  {
    group: 'sys', method: 'DELETE', path: '/api/v1/ai/sessions/:id', minRole: 'operator',
    summary: '删除会话（含全部消息）',
    params: [{ name: 'id', in: 'path', desc: '会话 id' }],
    note: '需要 ai.chat。只能删自己的会话；删除不可恢复，其它会话不受影响',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/sessions/12"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/events', minRole: 'viewer',
    summary: '事件流（SSE）：设备上下线、会话、审计、告警、任务',
    params: [
      { name: 'last', in: 'query', desc: '从该 seq 之后开始（也可用 Last-Event-ID 头）' },
    ],
    note: '需要 device.view。响应是 text/event-stream：先一条 hello（带 cursor），之后每条事件带 id/event/data，'
      + '15s 一次心跳注释。受限账号只收自己设备的事件；游标过期会收到 bus.lost 并跳到最旧一条。'
      + '断线重连带 Last-Event-ID 即可续传',
    curl: `curl -N -H "Authorization: Bearer $ATK" "$RT/api/v1/events"`,
    resp: `event: hello\\ndata: {"cursor":42,"restricted":false}\\n\\nevent: device.online\\nid: 43\\ndata: {"devid":"mp135","version":"1.4.137","ts":1764136800000}\\n\\n`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/net', minRole: 'viewer',
    summary: '网络与 IPC 快照（TCP/UDP/UNIX/IPC）',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'scope', in: 'query', desc: 'tcp / udp / unix / ipc / all，默认 tcp' },
      { name: 'proc', in: 'query', desc: '1=反查占用进程（默认），0=关闭' },
      { name: 'refresh', in: 'query', desc: '1=绕过 relay 3s 缓存' },
      { name: 'limit', in: 'query', desc: '每类条目上限，默认 200，最大 500' },
    ],
    note: '设备离线时返回最后一次快照（cached=true）；agent < 1.4.28 返回 501',
    curl: `curl -sS -H "Authorization: Bearer $ATK" \\\n     "$RT/api/v1/agents/mp135/net?scope=tcp&proc=1"`,
    resp: `{ "ts": 1763349000123, "scope": "tcp", "cached": false, "summary": { "tcp": 12, "udp": 6, "unix": 41, "ipc": 3 }, "tcp": { "total": 12, "listening": 5, "connected": 6, "entries": [{ "local_addr": "0.0.0.0", "local_port": 22, "remote_addr": "0.0.0.0", "remote_port": 0, "state": "LISTEN", "pid": 812, "comm": "sshd" }] } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/agents/:devid/plugin', minRole: 'operator',
    summary: '设备插件：列表 / 界面 schema / 调用 / 安装与生命周期（系统运维的唯一入口）',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'op', in: 'body', desc: 'plugin_list / plugin_schema / plugin_call（只读）/ '
        + 'plugin_call_write / plugin_install / plugin_load / plugin_unload / plugin_reload / plugin_delete' },
      { name: 'params', in: 'body', desc: 'plugin_schema{id}；plugin_call{id,op,params}；'
        + 'plugin_install{path}；生命周期{id}' },
    ],
    note: '读操作需要 device.plugin.read，写操作需要 device.plugin.write；安装只接受设备 file_dir 或 /tmp 下的 '
      + 'lib<id>.so；插件调用走设备插件桥，结果同样受 30KB 限制；写操作写入审计。'
      + '服务、网络、账号、外设等所有设备运维能力都通过 plugin_call / plugin_call_write 进入，'
      + '没有独立的 sysop 接口',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"op":"plugin_call","params":{"id":"sysop-host","op":"host"}}' "$RT/api/v1/agents/mp135/plugin"`,
    resp: `{ "ok": true, "data": { "hostname": "mp135", "kernel": "5.15.0", "timezone": "CST-8" } }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/plugin-meta', minRole: 'operator',
    summary: '插件条目的自定义名称与备注',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
    ],
    note: '需要 device.plugin.read；元数据存管理端数据库，不写设备。scope 见 PUT 说明，key 为条目原始标识',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/agents/mp135/plugin-meta"`,
    resp: `{ "ok": true, "items": [{ "scope": "ip", "key": "eth0", "name": "上联口", "note": "接核心交换机", "updated_ms": 1764750000000 }] }`,
  },
  {
    group: 'device', method: 'PUT', path: '/api/v1/agents/:devid/plugin-meta', minRole: 'operator',
    summary: '设置插件条目的名称与备注',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'scope', in: 'body', desc: 'ip / users / usb / gpio / rtc / fw' },
      { name: 'key', in: 'body', desc: '条目原始标识，例如 eth0、root、1-1.2、gpio12、rtc0、iptables' },
      { name: 'name', in: 'body', desc: '显示名称，最长 40 字，留空则显示原始标识' },
      { name: 'note', in: 'body', desc: '备注，最长 400 字' },
    ],
    note: '需要 device.plugin.write 并写审计；name 与 note 都为空时删除该条元数据。'
      + '本地设备页没有元数据库，该接口只在管理台可用',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"scope":"ip","key":"eth0","name":"上联口","note":"接核心交换机"}' "$RT/api/v1/agents/mp135/plugin-meta"`,
    resp: `{ "ok": true, "item": { "scope": "ip", "key": "eth0", "name": "上联口", "note": "接核心交换机", "updated_ms": 1764750000000 } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/agents/:devid/exec', minRole: 'manager',
    summary: '在设备上执行白名单内的命令（argv，不经过 shell）',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'argv', in: 'body', desc: '字符串数组，逐段匹配 agent 的 --allow-exec 模板' },
      { name: 'cwd', in: 'body', desc: '工作目录，可选' },
      { name: 'timeout_ms', in: 'body', desc: '1000–30000，默认 30000' },
      { name: 'max_bytes', in: 'body', desc: 'stdout+stderr 合计上限，默认 65536，最大 1 MiB' },
    ],
    note: '需要 device.exec；agent 必须用 --allow-exec 配了白名单，否则 501。'
      + '不经过 shell，超时/超字节会强杀子进程并在结果里标 timed_out/truncated；写审计 device.exec',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"argv":["df","-h"],"timeout_ms":5000}' "$RT/api/v1/agents/mp135/exec"`,
    resp: `{ "ok": true, "exit_code": 0, "stdout": "Filesystem Size Used Avail Use%\n...", "stderr": "", "duration_ms": 12, "truncated": false, "timed_out": false }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/operations/plan', minRole: 'manager',
    summary: '为一个写操作生成计划（不做任何设备动作）',
    params: [
      { name: 'kind', in: 'body', desc: '目前只支持 exec' },
      { name: 'devid', in: 'body', desc: '目标设备' },
      { name: 'argv', in: 'body', desc: '要执行的 argv' },
      { name: 'Idempotency-Key', in: 'header', desc: '可选；同键返回同一作业' },
    ],
    note: '需要 device.exec。返回 id 与 plan_hash；apply 必须回传同一个 hash。risk 1=只读 2=改状态 3=破坏性',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"kind":"exec","devid":"mp135","argv":["systemctl","restart","nginx"]}' "$RT/api/v1/operations/plan"`,
    resp: `{ "id": 7, "status": "planned", "risk": 2, "plan_hash": "9f2c…", "plan": { "kind": "exec", "devid": "mp135", "argv": ["systemctl","restart","nginx"] } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/operations/:id/apply', minRole: 'manager',
    summary: '执行计划（plan_hash 必须匹配）',
    params: [
      { name: 'id', in: 'path', desc: '作业 id' },
      { name: 'plan_hash', in: 'body', desc: 'plan 返回的 hash' },
      { name: 'Idempotency-Key', in: 'header', desc: '可选；同 actor+key 只执行一次' },
    ],
    note: '需要 device.exec。状态 applied/failed 后重复 apply 直接返回原结果，不会重跑命令',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"plan_hash":"9f2c…"}' "$RT/api/v1/operations/7/apply"`,
    resp: `{ "id": 7, "status": "applied", "result": { "ok": true, "exit_code": 0, "stdout": "" } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/operations/:id/verify', minRole: 'manager',
    summary: '复核作业结果（可带探针命令）',
    params: [
      { name: 'id', in: 'path', desc: '作业 id' },
      { name: 'argv', in: 'body', desc: '可选探针命令；不传则以 apply 结果判定' },
    ],
    note: '需要 device.exec。带 argv 时探针 exit_code=0 才算通过；结果写审计 operation.verify',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"argv":["systemctl","is-active","nginx"]}' "$RT/api/v1/operations/7/verify"`,
    resp: `{ "id": 7, "verified": true, "probe": { "ok": true, "exit_code": 0, "stdout": "active\n" } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/operations/:id/approve', minRole: 'manager',
    summary: '批准或拒绝待审批的作业',
    params: [
      { name: 'id', in: 'path', desc: '作业 id' },
      { name: 'decision', in: 'body', desc: 'approve 或 reject' },
      { name: 'note', in: 'body', desc: '备注 / 拒绝原因，可选（≤300 字）' },
    ],
    note: '需要 op.approve（接入令牌不生效）。risk ≥ ops.require_approval_risk 的作业落库即待审批，'
      + '必须由另一个账号批准：自己批自己返回 403。批准后 status=approved，可继续 apply',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\\
     -d '{"decision":"approve","note":"已确认"}' "$RT/api/v1/operations/7/approve"`,
    resp: `{ "id": 7, "status": "approved", "approver": "ops#2/manager/10.0.0.9", "approved_ms": 1764192000000 }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/operations', minRole: 'viewer',
    summary: '操作作业列表',
    params: [
      { name: 'devid', in: 'query', desc: '只看某台设备' },
      { name: 'limit', in: 'query', desc: '默认 50，最大 500' },
    ],
    note: '需要 device.view；受限账号只能看到授权范围内设备的作业',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/operations?devid=mp135&limit=20"`,
    resp: `{ "items": [{ "id": 7, "kind": "exec", "target_id": "mp135", "status": "applied", "risk": 2 }] }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/playbooks', minRole: 'manager',
    summary: '自愈规则列表',
    note: '需要 playbook.read（接入令牌不生效）。规则只做一件事：告警匹配后生成一个 operation，'
      + '是否自动执行由规则开关 + playbook.auto_apply_max_risk 共同决定。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/playbooks"`,
    resp: `{ "items": [{ "id": 1, "name": "上线自检", "event": "device.online", "devid_glob": "dev*", "argv": ["uptime"], "verify_argv": ["uptime"], "risk": 1, "auto_apply": true, "cooldown_s": 300, "max_per_hour": 6, "enabled": true }] }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/playbooks/:id', minRole: 'manager',
    summary: '自愈规则详情',
    params: [{ name: 'id', in: 'path', desc: '规则 ID' }],
    note: '需要 playbook.read',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/playbooks/1"`,
    resp: `{ "id": 1, "name": "上线自检", "event": "device.online", "argv": ["uptime"], "risk": 1 }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/playbooks', minRole: 'manager',
    summary: '新建自愈规则',
    params: [
      { name: 'name', in: 'body', desc: '唯一名称，1-64 字节' },
      { name: 'event', in: 'body', desc: 'device.online | device.offline | task.failed | cert.expiring | *' },
      { name: 'devid_glob', in: 'body', desc: '设备 glob（* ?），默认 *' },
      { name: 'argv', in: 'body', desc: '命令 argv 数组（不经过 shell，需在 agent 白名单内）' },
      { name: 'verify_argv', in: 'body', desc: '可选复核 argv，exit_code=0 才算自愈成功' },
      { name: 'auto_apply', in: 'body', desc: '是否自动执行（仍受全局风险上限约束）' },
      { name: 'cooldown_s', in: 'body', desc: '同规则冷却秒数，默认 300' },
      { name: 'max_per_hour', in: 'body', desc: '每规则每小时上限，默认 6' },
    ],
    note: '需要 playbook.write。risk 由服务端按 argv 计算，客户端传 risk 会被忽略——'
      + '否则可以把「重启服务」标成只读来绕过审批',
    body: `{ "name": "上线自检", "event": "device.online", "devid_glob": "dev*", "argv": ["uptime"], "auto_apply": true }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"name":"上线自检","event":"device.online","argv":["uptime"],"auto_apply":true}' "$RT/api/v1/playbooks"`,
    resp: `{ "id": 1, "name": "上线自检", "risk": 1, "auto_apply": true, "enabled": true }`,
  },
  {
    group: 'device', method: 'PUT', path: '/api/v1/playbooks/:id', minRole: 'manager',
    summary: '修改自愈规则',
    params: [
      { name: 'id', in: 'path', desc: '规则 ID' },
      { name: 'argv', in: 'body', desc: '新的 argv（risk 重新计算）' },
    ],
    note: '需要 playbook.write。字段与新建相同，未传的用默认值（不是部分更新）',
    body: `{ "name": "上线自检", "event": "device.online", "argv": ["uptime"], "auto_apply": false }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"name":"上线自检","event":"device.online","argv":["uptime"],"auto_apply":false}' "$RT/api/v1/playbooks/1"`,
    resp: `{ "id": 1, "auto_apply": false }`,
  },
  {
    group: 'device', method: 'DELETE', path: '/api/v1/playbooks/:id', minRole: 'manager',
    summary: '删除自愈规则',
    params: [{ name: 'id', in: 'path', desc: '规则 ID' }],
    note: '需要 playbook.write。只删规则，历史触发记录（operations）保留',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/playbooks/1"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/playbooks/:id/enable', minRole: 'manager',
    summary: '启用 / 停用自愈规则',
    params: [
      { name: 'id', in: 'path', desc: '规则 ID' },
      { name: 'enabled', in: 'body', desc: 'true 启用，false 停用' },
    ],
    note: '需要 playbook.write',
    body: `{ "enabled": false }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"enabled":false}' "$RT/api/v1/playbooks/1/enable"`,
    resp: `{ "id": 1, "enabled": false }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/playbooks/:id/run', minRole: 'manager',
    summary: '按规则给指定设备生成作业',
    params: [
      { name: 'id', in: 'path', desc: '规则 ID' },
      { name: 'devid', in: 'body', desc: '目标设备（必须在授权范围内）' },
    ],
    note: '需要 playbook.write。与自动触发走同一路径：auto_apply 且风险不超上限才直接执行，'
      + '否则生成待审批作业',
    body: `{ "devid": "mp135" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"devid":"mp135"}' "$RT/api/v1/playbooks/1/run"`,
    resp: `{ "id": 12, "actor": "playbook:1:上线自检", "status": "verified", "risk": 1 }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/playbooks/fires', minRole: 'manager',
    summary: '自愈触发记录',
    params: [{ name: 'limit', in: 'query', desc: '默认 50，最大 500' }],
    note: '需要 playbook.read。受限账号只看得到授权设备上的记录；记录来自 operations 里 '
      + 'actor_type=playbook 的作业',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/playbooks/fires?limit=20"`,
    resp: `{ "items": [{ "op_id": 12, "playbook_id": 1, "playbook": "上线自检", "devid": "mp135", "status": "verified", "created_ms": 1764136800000 }] }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/config', minRole: 'operator',
    summary: '本账号的模型配置（不含密钥内容）',
    note: '需要 ai.chat。配置按账号隔离：每个账号一份，别人的配置和密钥你看不到也用不到。'
      + '返回 provider/model/endpoint/key_set/ready/kind/command 与 agent_* 字段，以及 providers 预置清单（含 kind=http|cli|agent、command）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/config"`,
    resp: `{ "subject": "u-3", "provider": "deepseek", "endpoint": "https://api.deepseek.com/v1", "model": "deepseek-chat", "key_set": true, "key_hint": "sk-…abcd", "ready": true, "insecure": false, "tools": 9, "providers": [{ "key": "deepseek", "label": "DeepSeek", "endpoint": "https://api.deepseek.com/v1", "model": "deepseek-chat" }] }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/config', minRole: 'operator',
    summary: '保存本账号的模型配置',
    params: [
      { name: 'provider', in: 'body', desc: 'deepseek / moonshot / openai / qwen / zhipu / ollama / custom，或 CLI 提供方 cli-codebuddy / cli-kimi / cli-deepseek / cli，或设备端插件 agent-plugin' },
      { name: 'model', in: 'body', desc: '模型名；不传时用该服务商的默认值（CLI 提供方可留空）' },
      { name: 'endpoint', in: 'body', desc: 'HTTP 时覆盖服务商默认地址（自定义网关必填）；CLI 时是可执行文件路径/命令名覆盖' },
      { name: 'insecure', in: 'body', desc: '可选：跳过 TLS 证书校验（内网自签）' },
      { name: 'agent_devid', in: 'body', desc: 'agent-plugin 时必填：执行插件的目标设备 devid（需在授权范围内）' },
      { name: 'agent_plugin', in: 'body', desc: 'agent-plugin 时必填：agent 插件 id（如 coding-agent）' },
      { name: 'agent_op', in: 'body', desc: 'agent-plugin 时填插件操作名，默认 run' },
      { name: 'agent_write', in: 'body', desc: 'agent-plugin 时是否走 plugin_call_write，默认 true' },
    ],
    note: '需要 ai.chat。只影响调用者自己的账号；采样参数（max_tokens/temperature/超时/轮次）'
      + '固定在服务端，不作为配置项暴露。CLI 提供方走子进程执行（codebuddy-code / kimi / deepseek-harness / 自定义），不需要 API Key；'
      + 'agent-plugin 经目标设备的 agent 插件执行编程 CLI（需 device.plugin.read，写操作另需插件写权限），不需要 API Key',
    body: `{ "provider": "deepseek", "model": "deepseek-chat" }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"provider":"deepseek","model":"deepseek-chat"}' "$RT/api/v1/ai/config"`,
    resp: `{ "subject": "u-3", "provider": "deepseek", "model": "deepseek-chat", "key_set": true, "ready": true }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/key', minRole: 'operator',
    summary: '保存（或替换）本账号的模型 API Key',
    params: [{ name: 'key', in: 'body', desc: '密钥明文，1-512 字节，不能含空白' }],
    note: '需要 ai.chat。写到 relay 本机 <admin.db 同目录>/ai/<subject>.key（0600），'
      + '不进数据库、不回显；审计只记前后各几位',
    body: `{ "key": "sk-..." }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"key":"sk-..."}' "$RT/api/v1/ai/key"`,
    resp: `{ "key_set": true, "key_hint": "sk-…abcd", "ready": true }`,
  },
  {
    group: 'sys', method: 'DELETE', path: '/api/v1/ai/key', minRole: 'operator',
    summary: '清除本账号的模型密钥',
    note: '需要 ai.chat。清除后 /ai/chat 返回 503 并提示去配置，模型名与服务商保留',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/key"`,
    resp: `{ "key_set": false, "ready": false }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/chat', minRole: 'operator',
    summary: '与模型对话（只读工具 + 提议作业，OpenAI 兼容 function calling）',
    params: [
      { name: 'messages', in: 'body', desc: '[{role: user|assistant, content}]，只接受这两种角色' },
      { name: 'devid', in: 'body', desc: '可选：当前设备上下文，必须在授权范围内' },
      { name: 'session_id', in: 'body', desc: '可选：续在已有会话上；0/缺省则自动新建并返回 id' },
    ],
    note: '需要 ai.chat，且本账号已配好 provider/model/key。每轮问答都会写入会话记录（永久保留）。模型只能调用只读工具'
      + '（设备/指标/审计/作业/用量/自愈），工具内部按调用者的资源权限与设备范围收窄。'
      + '客户端传的 system 消息会被丢弃；写操作不会被执行：模型用 propose_exec 生成待确认作业、'
      + 'draft_playbook 生成规则草稿，在 actions 里返回，由页面渲染成确认卡片',
    body: `{ "messages": [{ "role": "user", "content": "现在有哪些设备在线？" }] }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"messages":[{"role":"user","content":"现在有哪些设备在线？"}]}' "$RT/api/v1/ai/chat"`,
    resp: `{ "reply": "共 3 台设备，在线 2 台……", "actions": [], "tools": [{ "name": "list_devices", "args": {}, "ok": true }], "rounds": 2 }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/test', minRole: 'operator',
    summary: '测试本账号的模型连通性（发一次最小请求）',
    note: '需要 ai.chat 且本账号配置完整。返回耗时与实际模型名；上游错误原文一并返回，'
      + '便于排查 /v1 前缀、模型名、令牌权限',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/test"`,
    resp: `{ "ok": true, "provider": "deepseek", "endpoint": "https://api.deepseek.com/v1", "model": "deepseek-chat", "latency_ms": 860, "reply": "正常", "served_model": "deepseek-chat" }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/assist', minRole: 'operator',
    summary: '表单字段辅助：按页面上下文给出逐字段建议（只生成草稿，不落库、不执行）',
    params: [
      { name: 'page', in: 'body', desc: '页面标识，如 sysop.network' },
      { name: 'action', in: 'body', desc: '目标操作，如 net_static' },
      { name: 'devid', in: 'body', desc: '可选：设备 id' },
      { name: 'intent', in: 'body', desc: '可选：用户那句人话，留空则由 focus 推断' },
      { name: 'focus', in: 'body', desc: '可选：只给这一个字段建议（字段级 ✦）' },
      { name: 'fields', in: 'body', desc: '[{key,label,type,hint,required}]，key 只允许小写字母/数字/下划线' },
      { name: 'values', in: 'body', desc: '当前表单值，用于对比和避让' },
      { name: 'context', in: 'body', desc: '页面已经取到的数据（接口/路由/DNS 等），超过 20KB 会被忽略' },
    ],
    note: '需要 ai.chat 且本账号配置完整。只返回建议值、依据和风险，不修改任何配置；'
      + '前端把值填进表单后仍走原有校验与提交接口。只接受 fields 里声明过的 key，'
      + 'focus 非空时只返回该字段',
    body: `{ "page": "sysop.network", "action": "net_static", "focus": "cidr",
  "fields": [{ "key": "cidr", "label": "地址/前缀", "type": "cidr", "required": true }],
  "values": { "cidr": "192.168.123.123/24" },
  "context": { "ifname": "eth0", "interfaces": [{ "ifname": "eth0", "addresses": ["192.168.123.123/24"] }] } }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"page":"sysop.network","action":"net_static","focus":"cidr","fields":[{"key":"cidr","label":"地址/前缀","type":"cidr"}],"values":{"cidr":"192.168.123.123/24"}}' \
     "$RT/api/v1/ai/assist"`,
    resp: `{ "ok": true, "data": { "summary": "同网段 .200 未被占用", "fields": { "cidr": "192.168.123.200/24" },
  "reasons": { "cidr": ".200 在 DHCP 池之外" }, "warnings": [], "risk": "normal" } }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/forms', minRole: 'operator',
    summary: '填表提示词库：所有表单的提示词、字段定义与开关',
    note: '需要 ai.chat。页面上的 ✦ 用 form_key（页面标识 + 表单 id）查这一份，'
      + '改一处所有入口同步生效；builtin=1 表示内容与内置默认值一致，has_builtin 表示能恢复回默认',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms"`,
    resp: `{ "ok": true, "rows": [{ "form_key": "sysop.network.net_static", "page": "sysop.network",
  "action": "net_static", "route": "#/agents/:devid", "title": "网络 · 静态地址",
  "prompt": "改的是设备正在使用的接口…", "fields": [{ "key": "cidr", "label": "地址/前缀", "type": "cidr" }],
  "chips": ["同网段找个没被占用的地址"], "enabled": true, "builtin": true, "has_builtin": true,
  "updated_by": "builtin", "updated_ms": 0 }] }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/forms/:key', minRole: 'operator',
    summary: '按 form-key 取一张表的提示词与字段定义',
    params: [{ name: 'key', in: 'path', desc: '如 sysop.network.net_static' }],
    note: '需要 ai.chat。表单组件挂载时取一次；没有登记会返回 404，页面可以退回通用提示词',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms/sysop.network.net_static"`,
    resp: `{ "ok": true, "data": { "form_key": "sysop.network.net_static", "title": "网络 · 静态地址",
  "enabled": true, "fields": [{ "key": "cidr", "label": "地址/前缀", "type": "cidr" }] } }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/forms/:key', minRole: 'admin',
    summary: '新建或修改一张表的提示词',
    params: [
      { name: 'key', in: 'path', desc: 'form-key，只能用小写字母/数字/点/下划线/连字符' },
      { name: 'title', in: 'body', desc: '显示名' },
      { name: 'page', in: 'body', desc: '页面标识，如 sysop.network' },
      { name: 'action', in: 'body', desc: '动作名，如 net_static' },
      { name: 'route', in: 'body', desc: '可选：URL 形态，便于检索' },
      { name: 'prompt', in: 'body', desc: '这张表独有的约束，≤ 4000 字节' },
      { name: 'fields', in: 'body', desc: '[{key,label,type,hint,required}]，最多 16 个' },
      { name: 'chips', in: 'body', desc: '气泡里的示例句子，最多 6 条' },
      { name: 'enabled', in: 'body', desc: 'false 时页面上不再出现 AI 入口' },
    ],
    note: '需要 settings.write。只影响提示词，不改变任何设备配置；保存后立即对新请求生效',
    body: `{ "page": "sysop.network", "action": "net_static", "title": "网络 · 静态地址",
  "prompt": "改的是设备正在使用的接口…", "enabled": true,
  "fields": [{ "key": "cidr", "label": "地址/前缀", "type": "cidr", "required": true }],
  "chips": ["同网段找个没被占用的地址"] }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"page":"sysop.network","action":"net_static","title":"网络 · 静态地址","prompt":"…","enabled":true}' \
     "$RT/api/v1/ai/forms/sysop.network.net_static"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'DELETE', path: '/api/v1/ai/forms/:key', minRole: 'admin',
    summary: '恢复内置提示词（自定义 key 则删除该条）',
    params: [{ name: 'key', in: 'path', desc: 'form-key' }],
    note: '需要 settings.write。内置条目会写回默认值，自定义条目直接删掉；不可恢复自己改的内容',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms/sysop.network.net_static"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/forms/:key/versions', minRole: 'operator',
    summary: '一张表的提示词改动历史（最近 10 版）',
    params: [{ name: 'key', in: 'path', desc: 'form-key' }],
    note: '需要 ai.chat。每次保存前会把上一版记下来，含提示词、字段、示例句子与保存人；'
      + '只留最近 10 版，30 天内的生成/采纳数在列表接口里返回',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms/sysop.network.net_static/versions"`,
    resp: `{ "ok": true, "rows": [{ "id": 8, "form_key": "sysop.network.net_static", "prompt": "…",
  "fields": [], "enabled": true, "saved_by": "admin#1", "saved_ms": 1796356537000 }] }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/forms/:key/versions/:id', minRole: 'admin',
    summary: '回滚到某一版提示词',
    params: [
      { name: 'key', in: 'path', desc: 'form-key' },
      { name: 'id', in: 'path', desc: '版本 id' },
    ],
    note: '需要 settings.write。当前内容会先存进历史，所以回滚本身也能再回滚；只改提示词，不动设备',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/forms/sysop.network.net_static/versions/8"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/assist/edited', minRole: 'operator',
    summary: '提交回执：记录提交时与建议不同的字段',
    params: [
      { name: 'id', in: 'body', desc: '建议 id' },
      { name: 'changed', in: 'body', desc: '被改过的字段名数组' },
    ],
    note: '需要 ai.chat。只记字段名，不记值；每份建议只回执一次。'
      + '「填表提示词」页的「改后编辑率」= 改过的提交数 / 有回执的提交数，越低说明提示词给的值越准',
    body: `{ "id": 128, "changed": ["gateway"] }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\\
     -d '{"id":128,"changed":["gateway"]}' "$RT/api/v1/ai/assist/edited"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/assist/adopt', minRole: 'operator',
    summary: '采纳回执：记录某条建议被真正填入表单',
    params: [{ name: 'id', in: 'body', desc: '「生成建议」返回的 id' }],
    note: '需要 ai.chat。「填表提示词」页按 30 天窗口算采纳率（采纳/生成），'
      + '用来发现哪张表的提示词或上下文该补；重复上报只记第一次',
    body: `{ "id": 128 }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
     -d '{"id":128}' "$RT/api/v1/ai/assist/adopt"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/sessions', minRole: 'operator',
    summary: '本账号的历史会话（最近 10 个，可翻页）',
    params: [
      { name: 'limit', in: 'query', desc: '默认 10，最大 100' },
      { name: 'before', in: 'query', desc: '翻页游标：上一页的 next_before_ms' },
      { name: 'before_id', in: 'query', desc: '翻页游标：上一页的 next_before_id' },
    ],
    note: '需要 ai.chat。会话按账号隔离、**永久保留**（没有过期清理，只能主动删除）。'
      + '列表按最后活动时间倒序；has_more 为真时用 next_before_ms/next_before_id 继续翻',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/sessions?limit=10"`,
    resp: `{ "items": [{ "id": 12, "title": "mp135 掉线的排查", "msg_count": 6, "created_ms": 1764136800000, "updated_ms": 1764137400000 }], "has_more": true, "next_before_ms": 1764137400000, "next_before_id": 12 }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/ai/sessions', minRole: 'operator',
    summary: '显式新建一个空会话',
    params: [{ name: 'title', in: 'body', desc: '可选；不给时第一句话会自动成为标题' }],
    note: '需要 ai.chat。一般不用手动建：带 session_id=0 提问会自动建一个并返回 id',
    body: `{ "title": "新会话" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"title":"新会话"}' "$RT/api/v1/ai/sessions"`,
    resp: `{ "id": 13, "title": "新会话", "msg_count": 0 }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/ai/sessions/:id', minRole: 'operator',
    summary: '读取一个会话的全部消息',
    params: [{ name: 'id', in: 'path', desc: '会话 id' }],
    note: '需要 ai.chat。只能读自己的会话，别人的 id 返回 404。'
      + 'assistant 消息里还原了 actions / tools / meta / error，可以直接渲染成原来的样子',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/sessions/12"`,
    resp: `{ "id": 12, "title": "mp135 掉线的排查", "msg_count": 2, "messages": [{ "role": "user", "content": "mp135 为什么老掉线" }, { "role": "assistant", "content": "…", "tools": [{ "name": "device_detail", "ok": true }], "meta": "2 轮 · 96 tokens" }] }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/ai/sessions/:id', minRole: 'operator',
    summary: '给会话改名',
    params: [
      { name: 'id', in: 'path', desc: '会话 id' },
      { name: 'title', in: 'body', desc: '新标题，1-80 字节' },
    ],
    note: '需要 ai.chat。只能改自己的会话',
    body: `{ "title": "mp135 掉线排查" }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
     -d '{"title":"mp135 掉线排查"}' "$RT/api/v1/ai/sessions/12"`,
    resp: `{ "id": 12, "title": "mp135 掉线排查" }`,
  },
  {
    group: 'sys', method: 'DELETE', path: '/api/v1/ai/sessions/:id', minRole: 'operator',
    summary: '删除会话（含全部消息）',
    params: [{ name: 'id', in: 'path', desc: '会话 id' }],
    note: '需要 ai.chat。只能删自己的会话；删除不可恢复，其它会话不受影响',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/ai/sessions/12"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/events', minRole: 'viewer',
    summary: '事件流（SSE）：设备上下线、会话、审计、告警、任务',
    params: [
      { name: 'last', in: 'query', desc: '从该 seq 之后开始（也可用 Last-Event-ID 头）' },
    ],
    note: '需要 device.view。响应是 text/event-stream：先一条 hello（带 cursor），之后每条事件带 id/event/data，'
      + '15s 一次心跳注释。受限账号只收自己设备的事件；游标过期会收到 bus.lost 并跳到最旧一条。'
      + '断线重连带 Last-Event-ID 即可续传',
    curl: `curl -N -H "Authorization: Bearer $ATK" "$RT/api/v1/events"`,
    resp: `event: hello\\ndata: {"cursor":42,"restricted":false}\\n\\nevent: device.online\\nid: 43\\ndata: {"devid":"mp135","version":"1.4.137","ts":1764136800000}\\n\\n`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/net', minRole: 'viewer',
    summary: '网络与 IPC 快照（TCP/UDP/UNIX/IPC）',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'scope', in: 'query', desc: 'tcp / udp / unix / ipc / all，默认 tcp' },
      { name: 'proc', in: 'query', desc: '1=反查占用进程（默认），0=关闭' },
      { name: 'refresh', in: 'query', desc: '1=绕过 relay 3s 缓存' },
      { name: 'limit', in: 'query', desc: '每类条目上限，默认 200，最大 500' },
    ],
    note: '设备离线时返回最后一次快照（cached=true）；agent < 1.4.28 返回 501',
    curl: `curl -sS -H "Authorization: Bearer $ATK" \\\n     "$RT/api/v1/agents/mp135/net?scope=tcp&proc=1"`,
    resp: `{ "ts": 1763349000123, "scope": "tcp", "cached": false, "summary": { "tcp": 12, "udp": 6, "unix": 41, "ipc": 3 }, "tcp": { "total": 12, "listening": 5, "connected": 6, "entries": [{ "local_addr": "0.0.0.0", "local_port": 22, "remote_addr": "0.0.0.0", "remote_port": 0, "state": "LISTEN", "pid": 812, "comm": "sshd" }] } }`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/agents/:devid/power', minRole: 'manager',
    summary: '设备重启 / 关机',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'action', in: 'body', desc: 'reboot 或 poweroff' },
      { name: 'password', in: 'body', desc: '设备 root 密码，agent 侧校验，不落日志' },
      { name: 'delay_ms', in: 'body', desc: '延迟毫秒，默认 1000，最大 60000' },
    ],
    note: '需要 device.power；操作写审计；密码只透传不记录',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n     -d '{"action":"reboot","password":"***","delay_ms":1000}' "$RT/api/v1/agents/mp135/power"`,
    resp: `{ "ok": true, "action": "reboot", "delay_ms": 1000 }`,
  },
  {
    group: 'device', method: 'GET', path: '/api/v1/agents/:devid/diag', minRole: 'manager',
    summary: '下载诊断包（日志 + sysinfo）',
    params: [{ name: 'devid', in: 'path', desc: '设备 ID' }],
    note: '返回 application/gzip，响应头 X-Diag-Sha256；最多等 30s；需要 device.diag',
    curl: `curl -sS -H "Authorization: Bearer $ATK" -o diag.tar.gz "$RT/api/v1/agents/mp135/diag"`,
  },
  {
    group: 'device', method: 'PUT', path: '/api/v1/agents/:devid/caps', minRole: 'manager',
    summary: '下发设备能力配置（文件/服务/串口/OTA/Shell）',
    params: [{ name: 'devid', in: 'path', desc: '设备 ID' }],
    note: '能力字段需 device.caps.write，ota 需 device.ota.write，allow_tty 需 device.tty.write；设备需在线并在 2s 内应答',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"ports":[22,8080],"fs":true,"fs_root":"/","fs_rw":true,"fs_max_mb":512,\n       "ota":true,"allow_tty":["/dev/ttyS0"]}' \\\n  "$RT/api/v1/agents/mp135/caps"`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/agents/:devid/kick', minRole: 'manager',
    summary: '把设备踢下线（设备会自动重连）',
    params: [{ name: 'devid', in: 'path', desc: '设备 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/agents/mp135/kick"`,
  },
  {
    group: 'device', method: 'POST', path: '/api/v1/agents/batch-kick', minRole: 'manager',
    summary: '批量把设备踢下线（逐台返回结果，离线设备标记为失败但不影响其它设备）',
    params: [{ name: 'devids', in: 'body', desc: '设备 ID 数组，最多 200 台' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"devids":["mp135","mp135-2"]}' "$RT/api/v1/agents/batch-kick"`,
    note: '返回 {ok, failed, total, items:[{devid, ok, error}]}；越权设备不会投递到数据面。',
  },
  {
    group: 'device', method: 'GET', path: '/device/:devid/:port/*', minRole: 'operator',
    summary: '反向代理到设备上的 HTTP 服务',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'port', in: 'path', desc: '设备端口，需在 caps.ports 中' },
      { name: '*', in: 'path', desc: '转发到上游的路径' },
    ],
    note: '支持 GET/POST/PUT/DELETE/HEAD/OPTIONS；不支持 WebSocket；并发上限 proxy.max_concurrent（默认 32）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/device/mp135/80/api/status"`,
  },

  // ---------------------------------------------------------------- 文件仓库
  {
    group: 'fs', method: 'GET', path: '/api/v1/files', minRole: 'operator',
    summary: '仓库列表：目录 + 文件（含 sha256）',
    params: [
      { name: 'dir', in: 'query', desc: '相对仓库根的目录，如 agent 或 firmware/mp135' },
      { name: 'sort', in: 'query', desc: 'name | size | mtime，默认 name；目录始终排在前' },
      { name: 'order', in: 'query', desc: 'asc | desc' },
      { name: 'recursive', in: 'query', desc: '=1 配合 q 递归搜索子目录' },
      { name: 'q', in: 'query', desc: '按名称过滤，最多返回 500 条' },
    ],
    note: '需要 relay 启动参数 --admin-file-dir；recursive 模式不返回 sha256',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/files?dir=agent"\ncurl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/files?dir=agent&recursive=1&q=lite"`,
    resp: `[{ "name": "rtunnel-agent-lite-1.4.3-x86_64.tar.gz", "type": "file", "size": 240372, "mtime_ms": 1763340000000, "sha256": "9f2c…" }]`,
  },
  {
    group: 'fs', method: 'GET', path: '/api/v1/files/:name', minRole: 'operator',
    summary: '下载文件，支持单段 Range 断点续传',
    params: [
      { name: 'name', in: 'path', desc: '文件名，不含 /' },
      { name: 'dir', in: 'query', desc: '文件所在子目录，默认根目录' },
      { name: 'Range', in: 'header', desc: 'bytes=start-end 或 bytes=-suffix' },
    ],
    note: '默认上限 file.max_download_mb=32',
    curl: `curl -sS -OJ -H "Authorization: Bearer $ATK" "$RT/api/v1/files/fw.bin?dir=firmware"\ncurl -sS -H "Authorization: Bearer $ATK" -H 'Range: bytes=0-1048575' -o part0 "$RT/api/v1/files/fw.bin?dir=firmware"`,
  },
  {
    group: 'fs', method: 'POST', path: '/api/v1/files/:name', minRole: 'operator',
    summary: '上传文件（整包/分片），或 action=mkdir / move',
    params: [
      { name: 'name', in: 'path', desc: '文件名；action=mkdir 时是目录名' },
      { name: 'dir', in: 'query', desc: '目标子目录，默认根目录' },
      { name: 'action', in: 'query', desc: 'mkdir 新建目录；move 移动/改名' },
      { name: 'to', in: 'query', desc: 'action=move 时的目标相对路径（含新文件名）' },
      { name: 'upload', in: 'query', desc: '分片上传 ID（字母数字 _-，≤64）' },
      { name: 'append', in: 'query', desc: '=1 追加到临时文件' },
      { name: 'offset', in: 'query', desc: '已收字节数，必须等于服务端当前大小' },
      { name: 'finalize', in: 'query', desc: '=1 落盘并计算 sha256' },
    ],
    note: '默认上限 file.max_upload_mb=32；分片 offset 不匹配返回 409；目录已存在时 mkdir 返回 409',
    curl: `# 整包上传到 agent/\ncurl -sS -X POST -H "Authorization: Bearer $ATK" --data-binary @rtunnel-agent-lite-1.4.3-x86_64.tar.gz \\\n  "$RT/api/v1/files/rtunnel-agent-lite-1.4.3-x86_64.tar.gz?dir=agent"\n\n# 建目录\ncurl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/files/agent?action=mkdir"\n\n# 移动 / 改名：agent/a.bin -> agent/old/a.bin\ncurl -sS -X POST -H "Authorization: Bearer $ATK" \\\n  "$RT/api/v1/files/a.bin?action=move&dir=agent&to=agent/old/a.bin"\n\n# 分片\ncurl -sS -X POST -H "Authorization: Bearer $ATK" --data-binary @c0 \\\n  "$RT/api/v1/files/fw.bin?dir=firmware&upload=u1&append=1&offset=0"\ncurl -sS -X POST -H "Authorization: Bearer $ATK" --data-binary @c1 \\\n  "$RT/api/v1/files/fw.bin?dir=firmware&upload=u1&append=1&offset=1048576"\ncurl -sS -X POST -H "Authorization: Bearer $ATK" \\\n  "$RT/api/v1/files/fw.bin?dir=firmware&upload=u1&finalize=1"`,
  },
  {
    group: 'fs', method: 'GET', path: '/api/v1/uploads/:name', minRole: 'operator',
    summary: '查询分片上传进度',
    params: [
      { name: 'name', in: 'path', desc: '文件名' },
      { name: 'dir', in: 'query', desc: '文件所在子目录' },
      { name: 'upload', in: 'query', desc: '分片上传 ID' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/uploads/fw.bin?dir=firmware&upload=u1"`,
    resp: `{ "received": 2097152 }`,
  },
  {
    group: 'fs', method: 'PUT', path: '/api/v1/files/:name', minRole: 'manager',
    summary: '整文件替换（文本编辑保存）',
    params: [
      { name: 'name', in: 'path', desc: '文件名' },
      { name: 'dir', in: 'query', desc: '文件所在子目录' },
    ],
    note: '默认上限 file.max_edit_mb=4；原子写（临时文件 + rename）',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" --data-binary @config.json \\\n  "$RT/api/v1/files/config.json?dir=firmware"`,
  },
  {
    group: 'fs', method: 'DELETE', path: '/api/v1/files/:name', minRole: 'manager',
    summary: '删除仓库文件或目录',
    params: [
      { name: 'name', in: 'path', desc: '文件名或目录名' },
      { name: 'dir', in: 'query', desc: '所在父目录' },
      { name: 'recursive', in: 'query', desc: '删除非空目录时必须为 1' },
    ],
    note: '非空目录不带 recursive=1 返回 409',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/files/agent?dir=&recursive=1"`,
  },

  // ---------------------------------------------------------------- 任务
  {
    group: 'task', method: 'GET', path: '/api/v1/tasks', minRole: 'viewer',
    summary: '统一任务列表（文件/OTA/中继下发/部署作业）',
    note: '按 kind 映射读权限：file/ota -> file.read，relay -> relay.read，deploy -> deploy.read；' +
      '设备类任务套设备范围，部署作业是主机维度不套',
    params: [
      { name: 'kind', in: 'query', desc: 'file / ota / relay / deploy，留空为全部可读' },
      { name: 'status', in: 'query', desc: 'active / done / failed_group / 具体状态' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'per_page', in: 'query', desc: '每页条数，默认 20' },
      { name: 'batch', in: 'query', desc: '只看某个批次的任务' },
      { name: 'sort', in: 'query', desc: 'id / target / status / file_name / file_size / created_ms / finished_ms / deadline_ms，其他值回默认' },
      { name: 'dir', in: 'query', desc: '1 升序，其余降序（默认按 id 降序）' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/tasks?status=active&sort=created_ms&dir=-1"`,
  },
  {
    group: 'task', method: 'GET', path: '/api/v1/tasks/summary', minRole: 'viewer',
    summary: '任务汇总（按状态分组计数）',
    note: '与列表相同的 kind / 设备范围过滤；冲突只对文件分发生效',
    params: [{ name: 'kind', in: 'query', desc: 'file / ota / relay / deploy，留空为全部可读' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/tasks/summary"`,
  },
  {
    group: 'task', method: 'GET', path: '/api/v1/tasks/:id', minRole: 'viewer',
    summary: '任务详情（含最近 200 条事件）',
    params: [{ name: 'id', in: 'path', desc: '任务 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/tasks/12"`,
  },
  {
    group: 'task', method: 'GET', path: '/api/v1/tasks/:id/events', minRole: 'viewer',
    summary: '任务事件（按时间顺序；部署作业的日志就是这些事件）',
    params: [
      { name: 'id', in: 'path', desc: '任务 ID' },
      { name: 'limit', in: 'query', desc: '最多返回多少条，默认 200' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/tasks/12/events"`,
  },

  // ---------------------------------------------------------------- 分发
  {
    group: 'dist', method: 'POST', path: '/api/v1/distributions', minRole: 'manager',
    summary: '创建分发任务（普通文件或 OTA）',
    note: 'devids 1..200；file 跳过离线设备，ota 可排队；时间窗最长 30 天',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"file":"fw.bin","devids":["mp135","mp136"],"dir":"firmware",\n       "kind":"file","force":false,"max_retries":3}' \\\n  "$RT/api/v1/distributions"\n\n# OTA（升级包放在 agent/ 目录，文件名带架构）\ncurl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"file":"agent/rtunnel-agent-lite-1.4.3-x86_64.tar.gz","devids":["mp135"],"kind":"ota","version":"1.4.3"}' \\\n  "$RT/api/v1/distributions"`,
  },
  {
    group: 'dist', method: 'GET', path: '/api/v1/distributions', minRole: 'manager',
    summary: '分发任务列表',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/distributions"`,
  },
  {
    group: 'dist', method: 'GET', path: '/api/v1/distributions/summary', minRole: 'manager',
    summary: '分发任务汇总（按状态计数）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/distributions/summary"`,
  },
  {
    group: 'dist', method: 'GET', path: '/api/v1/distributions/:id', minRole: 'manager',
    summary: '分发任务详情（每台设备的进度）',
    params: [{ name: 'id', in: 'path', desc: '任务 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/distributions/12"`,
  },
  {
    group: 'dist', method: 'POST', path: '/api/v1/distributions/:id/retry', minRole: 'manager',
    summary: '重试失败设备',
    params: [{ name: 'id', in: 'path', desc: '任务 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/distributions/12/retry"`,
  },
  {
    group: 'dist', method: 'POST', path: '/api/v1/distributions/:id/cancel', minRole: 'manager',
    summary: '取消任务',
    params: [{ name: 'id', in: 'path', desc: '任务 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/distributions/12/cancel"`,
  },
  {
    group: 'dist', method: 'POST', path: '/api/v1/distributions/:id/verify', minRole: 'manager',
    summary: '校验冲突设备（目标文件已存在时确认覆盖）',
    params: [{ name: 'id', in: 'path', desc: '任务 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/distributions/12/verify"`,
  },
  {
    group: 'dist', method: 'POST', path: '/api/v1/distributions/:id/force', minRole: 'manager',
    summary: '强制覆盖冲突设备',
    params: [{ name: 'id', in: 'path', desc: '任务 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/distributions/12/force"`,
  },
  {
    group: 'dist', method: 'POST', path: '/api/v1/distributions/:id/extend', minRole: 'manager',
    summary: '延长超时任务的截止时间',
    params: [{ name: 'id', in: 'path', desc: '任务 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"deadline_at_ms":1763435400000}' "$RT/api/v1/distributions/12/extend"`,
  },

  // ---------------------------------------------------------------- 权限
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/dict/ports', minRole: 'operator',
    summary: '端口字典',
    params: [{ name: 'q', in: 'query', desc: '搜索关键词' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/dict/ports?q=80"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/permission/dict/ports', minRole: 'manager',
    summary: '新增端口字典项',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"value":"8080","name":"HTTP 备用","description":"调试端口"}' \\\n  "$RT/api/v1/permission/dict/ports"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/permission/dict/ports/:id', minRole: 'manager',
    summary: '修改端口字典项',
    params: [{ name: 'id', in: 'path', desc: '字典项 ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"HTTP 备用","description":"调试","enabled":true}' \\\n  "$RT/api/v1/permission/dict/ports/7"`,
  },
  {
    group: 'perm', method: 'DELETE', path: '/api/v1/permission/dict/ports/:id', minRole: 'manager',
    summary: '删除端口字典项（被引用时 409）',
    params: [{ name: 'id', in: 'path', desc: '字典项 ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/dict/ports/7"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/permission/dict/ports/batch', minRole: 'manager',
    summary: '批量新增端口',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"values":["80","443","8080"],"name_prefix":"常用"}' \\\n  "$RT/api/v1/permission/dict/ports/batch"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/permission/dict/ports/batch-delete', minRole: 'manager',
    summary: '批量删除端口',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"ids":[7,8]}' "$RT/api/v1/permission/dict/ports/batch-delete"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/dict/ttys', minRole: 'operator',
    summary: '串口字典',
    params: [{ name: 'q', in: 'query', desc: '搜索关键词' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/dict/ttys?q=ttyS"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/permission/dict/ttys', minRole: 'manager',
    summary: '新增串口字典项',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"value":"/dev/ttyS1","name":"RS485","description":"产线总线"}' \\\n  "$RT/api/v1/permission/dict/ttys"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/permission/dict/ttys/:id', minRole: 'manager',
    summary: '修改串口字典项',
    params: [{ name: 'id', in: 'path', desc: '字典项 ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"RS485","description":"产线总线","enabled":true}' \\\n  "$RT/api/v1/permission/dict/ttys/3"`,
  },
  {
    group: 'perm', method: 'DELETE', path: '/api/v1/permission/dict/ttys/:id', minRole: 'manager',
    summary: '删除串口字典项（被引用时 409）',
    params: [{ name: 'id', in: 'path', desc: '字典项 ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/dict/ttys/3"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/permission/dict/ttys/batch', minRole: 'manager',
    summary: '批量新增串口',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"values":["/dev/ttyS1","/dev/ttyS2"],"name_prefix":"串口"}' \\\n  "$RT/api/v1/permission/dict/ttys/batch"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/permission/dict/ttys/batch-delete', minRole: 'manager',
    summary: '批量删除串口',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"ids":[3,4]}' "$RT/api/v1/permission/dict/ttys/batch-delete"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/client-accounts', minRole: 'operator',
    summary: '接入账号列表',
    params: [{ name: 'q', in: 'query', desc: '搜索用户名' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/client-accounts?q=box"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/client-accounts/:id', minRole: 'operator',
    summary: '接入账号详情',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/client-accounts/1"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/client-accounts/:id/effective', minRole: 'operator',
    summary: '接入账号生效权限',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/client-accounts/1/effective"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/client-accounts/:id/tokens', minRole: 'operator',
    summary: '接入账号的 Token 列表',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/client-accounts/1/tokens"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/client-accounts', minRole: 'manager',
    summary: '新建接入账号',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"username":"box02","display_name":"产线 B","note":"2026 新增"}' \\\n  "$RT/api/v1/client-accounts"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/client-accounts/:id', minRole: 'manager',
    summary: '修改接入账号（不含用户名）',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"display_name":"产线 B","note":"","status":"active"}' \\\n  "$RT/api/v1/client-accounts/1"`,
  },
  {
    group: 'perm', method: 'DELETE', path: '/api/v1/client-accounts/:id', minRole: 'admin',
    summary: '删除接入账号',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/client-accounts/1"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/client-accounts/:id/kick', minRole: 'manager',
    summary: '断开该接入账号的全部在线会话（令牌吊销/停用、权限组变更时自动执行）',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/client-accounts/1/kick"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/client-accounts/:id/tokens', minRole: 'manager',
    summary: '为接入账号创建 Token（配额/限速在这里）',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    note: 'rate_per_min/burst/max_sessions/rate_kbps/quota_gb/quota_period/quota_action 可选；'
      + 'rate_kbps 是带宽上限（kilobit/s，0 不限），双向合计计量',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"box02-main","expires_in_days":180,"rate_per_min":600,"burst":100,\n       "max_sessions":16,"quota_gb":50,"quota_period":"month","quota_action":"block"}' \\\n  "$RT/api/v1/client-accounts/1/tokens"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/client-tokens/:id', minRole: 'manager',
    summary: '修改接入 Token（未传字段保持原值）',
    params: [{ name: 'id', in: 'path', desc: 'Token ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"rate_per_min":1200,"rate_kbps":20000,"status":"active"}' "$RT/api/v1/client-tokens/7"`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/client-tokens/:id/rotate', minRole: 'manager',
    summary: '轮换接入 Token',
    params: [{ name: 'id', in: 'path', desc: 'Token ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/client-tokens/7/rotate"`,
  },
  {
    group: 'perm', method: 'DELETE', path: '/api/v1/client-tokens/:id', minRole: 'manager',
    summary: '吊销接入 Token',
    params: [{ name: 'id', in: 'path', desc: 'Token ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/client-tokens/7"`,
  },

  // ---------------------------------------------------------------- 会话/ACL/指标
  {
    group: 'ops', method: 'GET', path: '/api/v1/streams', minRole: 'operator',
    summary: '活动会话列表',
    note: '设备字段名是 c_devid（不是 devid）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/streams"`,
    resp: `[{ "c_devid": "mp135", "c_sid": 7, "a_user": "box01", "a_sid": 3, "state": "OPEN" }]`,
  },
  {
    group: 'ops', method: 'GET', path: '/api/v1/clients', minRole: 'operator',
    summary: '在线客户端（A 端）列表',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/clients"`,
  },
  {
    group: 'ops', method: 'DELETE', path: '/api/v1/streams/:a_sid', minRole: 'manager',
    summary: '断开一条会话',
    params: [{ name: 'a_sid', in: 'path', desc: '客户端侧会话 ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/streams/12345"`,
  },
  {
    group: 'ops', method: 'GET', path: '/metrics', minRole: 'operator',
    summary: 'relay 自身的 Prometheus 文本指标',
    note: '连接/帧/流/管理面 HTTP/SQLite 耗时；绑定分组的 Token 只看组内设备，全局累计计数不返回',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/metrics"`,
  },

  // ---------------------------------------------------------------- 部署
  {
    group: 'ops', method: 'GET', path: '/api/v1/deploy/hosts', minRole: 'manager',
    summary: '部署目标主机列表（不回显密码/私钥）',
    note: '凭据只在 relay 本机 `<admin.db 同目录>/deploy/`（0600）；`secret_set` 只表示有没有存过',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/deploy/hosts"`,
    resp: `{ "items": [{ "id": 1, "name": "车间-01", "host": "10.0.0.21", "port": 22, "username": "root", "auth": "password", "sudo": false, "secret_set": true, "last_status": "ok" }] }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/deploy/hosts', minRole: 'manager',
    summary: '登记一台可 SSH 登录的目标主机',
    note: '`auth` 取 password 或 key；`secret` 是密码或私钥全文，只写不读',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"车间-01","host":"10.0.0.21","port":22,"username":"root","auth":"password","secret":"******"}' \\\n  "$RT/api/v1/deploy/hosts"`,
    resp: `{ "id": 1 }`,
  },
  {
    group: 'ops', method: 'PUT', path: '/api/v1/deploy/hosts/:id', minRole: 'manager',
    summary: '修改主机信息（secret 留空表示不改凭据）',
    params: [{ name: 'id', in: 'path', desc: '主机 ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"车间-01","host":"10.0.0.21","port":22,"username":"root","auth":"key","secret":"-----BEGIN OPENSSH PRIVATE KEY-----"}' \\\n  "$RT/api/v1/deploy/hosts/1"`,
  },
  {
    group: 'ops', method: 'DELETE', path: '/api/v1/deploy/hosts/:id', minRole: 'manager',
    summary: '删除主机与凭据（有执行中的作业时 409）',
    params: [{ name: 'id', in: 'path', desc: '主机 ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/deploy/hosts/1"`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/deploy/hosts/:id/probe', minRole: 'manager',
    summary: 'SSH 连通性测试 + 环境探测',
    note: '返回架构、是否 root、是否 systemd、/tmp 剩余空间与已安装版本；失败返回 502 与原因',
    params: [{ name: 'id', in: 'path', desc: '主机 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/deploy/hosts/1/probe"`,
    resp: `{ "ok": true, "arch": "x86_64", "uid": 0, "systemd": true, "free_kb": 8123456, "installed": "none", "raw": "..." }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/deploy/scan', minRole: 'manager',
    summary: '扫描私有网段里开着 SSH 的主机',
    note: 'relay 上有 nmap 时用 `nmap -Pn -T4 --open -p<port>`，没有则退回内置 TCP 连接扫描并读 SSH 横幅；' +
      '只接受私有网段（10/8、172.16/12、192.168/16、127/8、169.254/16、100.64/10），单次最多 1024 个地址，掩码 /16~-32',
    body: `{ "cidr": "192.168.1.0/24", "port": 22, "timeout_ms": 800 }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H "Content-Type: application/json" \
  -d '{"cidr":"192.168.1.0/24","port":22}' "$RT/api/v1/deploy/scan"`,
    resp: `{ "engine": "nmap", "cidr": "192.168.1.0/24", "port": 22, "scanned": 256, "duration_ms": 4310,
  "items": [{ "host": "192.168.1.20", "port": 22, "service": "ssh", "known": false }] }`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins', minRole: 'operator',
    summary: '插件列表（平台目录 + 仓库版本聚合，分页）',
    note: '布局 plugins/<kind>/<id>/<version>/<arch>/；默认只返回已发布/弃用插件，带 plugin.write/review/publish 可用 state 过滤；sort 支持 hot/rating/downloads/installs/new/trending/updated',
    params: [
      { name: 'kind', in: 'query', desc: '按类型过滤：agent / relay / client，空返回全部' },
      { name: 'q', in: 'query', desc: '关键词搜索（id/名称/描述/标签）' },
      { name: 'type', in: 'query', desc: '插件类型字典 key' },
      { name: 'category', in: 'query', desc: '功能分类字典 key' },
      { name: 'tag', in: 'query', desc: '标签过滤' },
      { name: 'sort', in: 'query', desc: '排序：hot/rating/downloads/installs/new/trending/updated' },
      { name: 'state', in: 'query', desc: '状态过滤（审核员/发布者）：published/pending/rejected/unlisted/deprecated，默认 published' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 20，最大 100' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins?kind=relay&page=1&page_size=20"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/signing-key', minRole: 'operator',
    summary: 'relay 插件签名公钥（PEM）',
    note: 'Ed25519 公钥；部署任务使用对应私钥对 tar.gz 签名，设备安装期写入的 rtunnel-agent.plugin-pub.pem 用它验签。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/signing-key"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/:kind/:id', minRole: 'operator',
    summary: '插件详情（版本列表 + 资料 + 评分汇总 + 推荐位 + 相似推荐）',
    note: '返回 buildItem + profile（type/category/tags/keywords/license/publisher/state/latest_version/developer）+ reviews_summary + recommendations + similar；对当前账号不可见的插件返回 404',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型：agent / relay / client' },
      { name: 'id', in: 'path', desc: '插件 ID，如 sysop-host' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/agent/sysop-host"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/:kind/:id/doc', minRole: 'operator',
    summary: '插件说明（Markdown 原文）',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型：agent / relay / client' },
      { name: 'id', in: 'path', desc: '插件 ID' },
      { name: 'version', in: 'query', desc: '版本，空取最新' },
      { name: 'arch', in: 'query', desc: '架构，空取任意' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/agent/sysop-host/doc?version=1.0.0&arch=x86_64"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/:kind/:id/download', minRole: 'operator',
    summary: '下载插件 .so 或 tar.gz 安装包',
    note: '`pkg=1` 返回 tar.gz 安装包（带 X-Package-Sha256 头），缺省返回 lib<id>.so',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型：agent / relay / client' },
      { name: 'id', in: 'path', desc: '插件 ID' },
      { name: 'version', in: 'query', desc: '版本，空取最新' },
      { name: 'arch', in: 'query', desc: '架构' },
      { name: 'pkg', in: 'query', desc: '1=下载 tar.gz 安装包' },
    ],
    curl: `curl -sS -OJ -H "Authorization: Bearer $ATK" \\
  "$RT/api/v1/plugins/client/client-netprobe/download?version=1.0.0&arch=x86_64&pkg=1"`,
  },
  {
    group: 'plugin', method: 'DELETE', path: '/api/v1/plugins/:kind/:id', minRole: 'manager',
    summary: '删除仓库里的插件版本',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型：agent / relay / client' },
      { name: 'id', in: 'path', desc: '插件 ID' },
      { name: 'version', in: 'query', desc: '版本（必填）' },
      { name: 'arch', in: 'query', desc: '架构（必填）' },
    ],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" \\
  "$RT/api/v1/plugins/agent/sysop-host?version=1.0.0&arch=x86_64"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/upload/:name', minRole: 'manager',
    summary: '上传插件包到 plugins/_incoming/<dir>',
    note: '与 /api/v1/files 相同的分片协议；只允许写 plugins/_incoming/ 前缀',
    params: [
      { name: 'name', in: 'path', desc: '文件名，如 libsysop-host.so' },
      { name: 'dir', in: 'query', desc: 'plugins/_incoming/<agent|relay|client>/<随机串>' },
      { name: 'upload', in: 'query', desc: '分片上传 ID' },
      { name: 'append', in: 'query', desc: '1=追加分片' },
      { name: 'offset', in: 'query', desc: '分片偏移' },
      { name: 'finalize', in: 'query', desc: '1=落盘' },
    ],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" --data-binary @libsysop-host.so \\
  "$RT/api/v1/plugins/upload/libsysop-host.so?dir=plugins/_incoming/agent/u1"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/upload-status/:name', minRole: 'manager',
    summary: '查询插件上传进度（断点续传）',
    note: '与 upload 相同的 dir/upload 参数；发布一律用 rtunnel-client plugin publish',
    params: [
      { name: 'name', in: 'path', desc: '文件名，如 libsysop-host.so' },
      { name: 'dir', in: 'query', desc: 'plugins/_incoming/<目录>' },
      { name: 'upload', in: 'query', desc: '分片上传 ID' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" \
  "$RT/api/v1/plugins/upload-status/libsysop-host.so?dir=plugins/_incoming/u1&upload=abc"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/commit', minRole: 'manager',
    summary: '把上传文件收进仓库版本目录',
    note: '会校验 ELF、id/版本/架构、SemVer 递增、plugin.json v2 元数据（type/category/tags/keywords/license 必填）与 README 结构；kind 缺省 agent；按审核模式落 pending 或 published，响应带 state',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"kind":"agent","id":"sysop-host","version":"1.0.0","arch":"x86_64","dir":"plugins/_incoming/agent/u1",\\
       "name":"libsysop-host.so","label":"系统","description":"设备信息与时钟","doc":"# 说明"}' \\
  "$RT/api/v1/plugins/commit"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/deploy', minRole: 'manager',
    summary: '批量部署插件（安装/加载/卸载/回滚/删除）',
    note: 'devids 1..64；install 会先推送 .so 再调用设备 plugin_install，其余动作直接下发',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"action":"install","id":"sysop-host","version":"1.0.0","arch":"x86_64",\\
       "devids":["mp135","mp136"]}' \\
  "$RT/api/v1/plugins/deploy"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/jobs', minRole: 'operator',
    summary: '批量部署任务（按批次）',
    params: [{ name: 'batch', in: 'query', desc: '批次 ID，空取最近 200 条' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/jobs?batch=a1b2c3d4"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/jobs/:id/cancel', minRole: 'manager',
    summary: '取消排队或执行中的部署任务',
    params: [{ name: 'id', in: 'path', desc: '任务 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/jobs/12/cancel"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/metric', minRole: 'operator',
    summary: '上报插件安装结果指标（client 安装回执）',
    note: 'event 只能是 install/install_fail；kind 缺省 client；写审计 plugin.metric',
    body: `{ "kind": "client", "id": "client-netprobe", "event": "install" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"kind":"client","id":"client-netprobe","event":"install"}' "$RT/api/v1/plugins/metric"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/taxonomy', minRole: 'operator',
    summary: '插件字典：类型、分类、标签使用数与别名',
    note: '返回 { types, categories, tags: [{ tag, display, usage_count }], aliases: [{ alias, tag }] }；与 /api/v1/plugin-taxonomy 同一实现',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/taxonomy"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-taxonomy', minRole: 'operator',
    summary: '插件字典（同 /api/v1/plugins/taxonomy）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-taxonomy"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-taxonomy/types', minRole: 'manager',
    summary: '新增或更新插件类型',
    note: '需要 plugin.moderate 或 plugin.write；key 1-32 位小写字母/数字/下划线，已存在则更新',
    body: `{ "key": "tool", "name": "工具", "description": "", "sort": 10, "enabled": true }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"key":"tool","name":"工具","sort":10,"enabled":true}' "$RT/api/v1/plugin-taxonomy/types"`,
  },
  {
    group: 'plugin', method: 'PATCH', path: '/api/v1/plugin-taxonomy/types/:key', minRole: 'manager',
    summary: '修改插件类型',
    params: [{ name: 'key', in: 'path', desc: '类型 key' }],
    body: `{ "name": "工具", "description": "", "sort": 10, "enabled": true }`,
    curl: `curl -sS -X PATCH -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"name":"工具","enabled":false}' "$RT/api/v1/plugin-taxonomy/types/tool"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-taxonomy/categories', minRole: 'manager',
    summary: '新增或更新插件功能分类',
    note: 'type_key 必须指向已存在类型；分类归属决定「类型 + 功能」两级筛选',
    body: `{ "key": "monitor", "type_key": "ops", "name": "监控", "description": "", "sort": 10, "enabled": true }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"key":"monitor","type_key":"ops","name":"监控","sort":10,"enabled":true}' \\
  "$RT/api/v1/plugin-taxonomy/categories"`,
  },
  {
    group: 'plugin', method: 'PATCH', path: '/api/v1/plugin-taxonomy/categories/:key', minRole: 'manager',
    summary: '修改插件功能分类',
    params: [{ name: 'key', in: 'path', desc: '分类 key' }],
    body: `{ "name": "监控", "description": "", "sort": 10, "enabled": true }`,
    curl: `curl -sS -X PATCH -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"name":"监控"}' "$RT/api/v1/plugin-taxonomy/categories/monitor"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-taxonomy/tags/merge', minRole: 'manager',
    summary: '合并标签（from 归并到 to）',
    body: `{ "from": "系统信息", "to": "系统" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"from":"系统信息","to":"系统"}' "$RT/api/v1/plugin-taxonomy/tags/merge"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-taxonomy/aliases', minRole: 'manager',
    summary: '添加标签别名（同义标签归并到主标签）',
    body: `{ "alias": "系统信息", "tag": "系统" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"alias":"系统信息","tag":"系统"}' "$RT/api/v1/plugin-taxonomy/aliases"`,
  },
  {
    group: 'plugin', method: 'DELETE', path: '/api/v1/plugin-taxonomy/aliases/:alias', minRole: 'manager',
    summary: '删除标签别名',
    params: [{ name: 'alias', in: 'path', desc: '别名（URL 编码）' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" \\
  "$RT/api/v1/plugin-taxonomy/aliases/%E7%B3%BB%E7%BB%9F%E4%BF%A1%E6%81%AF"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-developers', minRole: 'operator',
    summary: '插件开发者列表',
    params: [
      { name: 'q', in: 'query', desc: '按名称/devkey 模糊搜索' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 20，最大 100' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-developers?q=official"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-developers', minRole: 'manager',
    summary: '创建插件开发者',
    note: '需要 plugin.developer 或 plugin.write；devkey 2-24 位小写字母/数字/连字符',
    body: `{ "devkey": "acme", "name": "Acme 团队", "bio": "", "homepage": "", "contact": "", "owner_user_id": 1 }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"devkey":"acme","name":"Acme 团队"}' "$RT/api/v1/plugin-developers"`,
    resp: `{ "ok": true, "data": { "id": 2, "devkey": "acme" } }`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-developers/:id', minRole: 'operator',
    summary: '开发者详情（成员、插件与统计）',
    params: [{ name: 'id', in: 'path', desc: '开发者 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-developers/1"`,
  },
  {
    group: 'plugin', method: 'PATCH', path: '/api/v1/plugin-developers/:id', minRole: 'operator',
    summary: '修改开发者信息 / 成员自管',
    note: 'owner 或平台管理员可改名称等资料；status/verified/auto_publish 仅平台管理员（plugin.developer/plugin.write）可改',
    params: [{ name: 'id', in: 'path', desc: '开发者 ID' }],
    body: `{ "name": "Acme 团队", "bio": "", "homepage": "https://acme.example", "contact": "", "verified": true, "auto_publish": false, "status": "active" }`,
    curl: `curl -sS -X PATCH -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"name":"Acme 团队"}' "$RT/api/v1/plugin-developers/2"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-developers/:id/members', minRole: 'operator',
    summary: '添加开发者成员',
    note: 'owner 或平台管理员可操作；role 为 owner/member，账号必须已存在',
    params: [{ name: 'id', in: 'path', desc: '开发者 ID' }],
    body: `{ "user_id": 2, "role": "member" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"user_id":2,"role":"member"}' "$RT/api/v1/plugin-developers/2/members"`,
  },
  {
    group: 'plugin', method: 'DELETE', path: '/api/v1/plugin-developers/:id/members/:user_id', minRole: 'operator',
    summary: '移除开发者成员（至少保留一个 owner）',
    params: [
      { name: 'id', in: 'path', desc: '开发者 ID' },
      { name: 'user_id', in: 'path', desc: '账号 ID' },
    ],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" \\
  "$RT/api/v1/plugin-developers/2/members/3"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-developers/:id/tokens', minRole: 'operator',
    summary: '创建插件发布令牌（一次性返回明文 token）',
    note: '令牌 purpose=plugin_publish，继承账号权限，只用于插件发布/只读插件；不能管理令牌、审核、评分评论；API Token 账号不可再签发',
    params: [{ name: 'id', in: 'path', desc: '开发者 ID' }],
    body: `{ "user_id": 1, "name": "ci-publish", "expires_in_days": 90 }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"name":"ci-publish","expires_in_days":90}' "$RT/api/v1/plugin-developers/2/tokens"`,
    resp: `{ "ok": true, "token": "atk-...", "data": { "id": 5, "name": "ci-publish", "purpose": "plugin_publish", "expires_at_ms": 1790000000000 } }`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/rankings', minRole: 'operator',
    summary: '插件榜单（综合/评分/下载/安装/最新/趋势）',
    note: 'dimension=hot/rating/downloads/installs/new/trending；window=7d/30d/all；只含已发布/弃用插件；q 模糊匹配 id/名称/描述/标签',
    params: [
      { name: 'kind', in: 'query', desc: 'agent/relay/client，空为全部' },
      { name: 'dimension', in: 'query', desc: '榜单维度，默认 hot' },
      { name: 'window', in: 'query', desc: '统计窗口 7d/30d/all，默认 7d' },
      { name: 'type', in: 'query', desc: '类型 key 过滤' },
      { name: 'category', in: 'query', desc: '分类 key 过滤' },
      { name: 'tag', in: 'query', desc: '标签过滤' },
      { name: 'q', in: 'query', desc: '关键词搜索' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 20，最大 100' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" \\
  "$RT/api/v1/plugins/rankings?kind=agent&dimension=hot&window=7d&page=1&page_size=20"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/recommended', minRole: 'operator',
    summary: '推荐位内容（运营人工优先，不足按权重算法补位）',
    params: [
      { name: 'slot', in: 'query', desc: 'featured/banner/kind_top/category_top，默认 featured' },
      { name: 'kind', in: 'query', desc: 'agent/relay/client' },
      { name: 'type', in: 'query', desc: '类型 key 过滤' },
      { name: 'category', in: 'query', desc: '分类 key 过滤' },
      { name: 'tag', in: 'query', desc: '标签过滤' },
      { name: 'limit', in: 'query', desc: '条数，默认 6，最大 20' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/recommended?slot=featured&kind=agent"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/rank-config', minRole: 'manager',
    summary: '榜单权重 / 推荐补位 / 审核模式配置',
    note: '需要 plugin.moderate 或 plugin.write；weights 0-1，bayes_c 0-1000，bayes_m 0-5，freshness_days 1-3650',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/rank-config"`,
  },
  {
    group: 'plugin', method: 'PATCH', path: '/api/v1/plugins/rank-config', minRole: 'manager',
    summary: '修改榜单权重 / 推荐补位 / 审核模式',
    note: '只更新传入的字段；review_mode=always 需人工审核（plugin.write 可直发），trusted 时开发者 auto_publish=1 免审直发',
    body: `{ "weights": { "installs_7d": 0.3, "installs_30d": 0.2, "downloads_7d": 0.15, "rating": 0.2, "freshness": 0.1, "success": 0.05 }, "fallback": { "featured": 3, "banner": 2, "kind_top": 3, "category_top": 2, "limit_max": 20 }, "review_mode": "always" }`,
    curl: `curl -sS -X PATCH -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"review_mode":"always"}' "$RT/api/v1/plugins/rank-config"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/:kind/:id/similar', minRole: 'operator',
    summary: '相似插件推荐（标签 Jaccard + 分类/类型 + 热度）',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型' },
      { name: 'id', in: 'path', desc: '插件 ID' },
      { name: 'limit', in: 'query', desc: '条数，默认 5，最大 20' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/agent/sysop-host/similar?limit=5"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/recommendations', minRole: 'operator',
    summary: '推荐位人工配置列表',
    params: [
      { name: 'slot', in: 'query', desc: '推荐位过滤' },
      { name: 'kind', in: 'query', desc: 'kind 过滤' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/recommendations?slot=featured"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/recommendations', minRole: 'manager',
    summary: '添加推荐位配置',
    note: '需要 plugin.moderate 或 plugin.write；start_ms/end_ms 可为空（立即生效/长期），sort 小的在前',
    body: `{ "slot": "featured", "kind": "agent", "plugin_id": "sysop-host", "sort": 10, "start_ms": 0, "end_ms": 0, "remark": "" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"slot":"featured","kind":"agent","plugin_id":"sysop-host","sort":10}' \\
  "$RT/api/v1/plugins/recommendations"`,
  },
  {
    group: 'plugin', method: 'PATCH', path: '/api/v1/plugins/recommendations/:id', minRole: 'manager',
    summary: '修改推荐位配置（排序、生效时间、备注）',
    params: [{ name: 'id', in: 'path', desc: '推荐配置 ID' }],
    body: `{ "sort": 5, "start_ms": 0, "end_ms": 0, "remark": "首页主推" }`,
    curl: `curl -sS -X PATCH -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"sort":5,"remark":"首页主推"}' "$RT/api/v1/plugins/recommendations/1"`,
  },
  {
    group: 'plugin', method: 'DELETE', path: '/api/v1/plugins/recommendations/:id', minRole: 'manager',
    summary: '删除推荐位配置',
    params: [{ name: 'id', in: 'path', desc: '推荐配置 ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/recommendations/1"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/review/queue', minRole: 'operator',
    summary: '插件版本审核队列（版本/架构粒度）',
    note: '有 plugin.review/plugin.write 时可查全部（可按 publisher 过滤）；否则只能带 mine=1 看自己开发者的提交',
    params: [
      { name: 'state', in: 'query', desc: 'pending/rejected/published/unlisted/deprecated/all，默认 pending' },
      { name: 'kind', in: 'query', desc: 'agent/relay/client 过滤' },
      { name: 'publisher', in: 'query', desc: '开发者 devkey 过滤（审核员）' },
      { name: 'mine', in: 'query', desc: '1=仅自己所属开发者' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 20，最大 100' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugins/review/queue?state=pending"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/review/:kind/:id/:version/approve', minRole: 'manager',
    summary: '审核通过一个版本/架构并发布',
    note: '需要 plugin.review 或 plugin.write，不能审核自己提交的版本（除非 plugin.write）；body 的 arch 必填',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型' },
      { name: 'id', in: 'path', desc: '插件 ID' },
      { name: 'version', in: 'path', desc: '版本号' },
    ],
    body: `{ "arch": "x86_64" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"arch":"x86_64"}' "$RT/api/v1/plugins/review/agent/sysop-host/1.0.0/approve"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/review/:kind/:id/:version/reject', minRole: 'manager',
    summary: '审核驳回版本（必须填写原因）',
    note: '需要 plugin.review 或 plugin.write；reason 1-500 字，会回显在提交人与审核队列',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型' },
      { name: 'id', in: 'path', desc: '插件 ID' },
      { name: 'version', in: 'path', desc: '版本号' },
    ],
    body: `{ "arch": "x86_64", "reason": "README 缺少操作说明章节" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"arch":"x86_64","reason":"README 缺少操作说明章节"}' \\
  "$RT/api/v1/plugins/review/agent/sysop-host/1.0.0/reject"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/:kind/:id/state', minRole: 'manager',
    summary: '修改已发布插件版本状态（下架/弃用/重新上架）',
    note: 'state=unlisted/deprecated/published；需要 plugin.review 或 plugin.write；version 与 arch 必填',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型' },
      { name: 'id', in: 'path', desc: '插件 ID' },
    ],
    body: `{ "state": "deprecated", "version": "1.0.0", "arch": "x86_64" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"state":"deprecated","version":"1.0.0","arch":"x86_64"}' \\
  "$RT/api/v1/plugins/agent/sysop-host/state"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/:kind/:id/feedback-projects', minRole: 'manager',
    summary: '查询可采纳该插件反馈的 IDE 项目及会话目标',
    note: '需要发布权限与插件归属，项目仍按其所有者授权；不返回会话 ID',
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/:kind/:id/reviews', minRole: 'operator',
    summary: '插件评分与评论列表（分页）',
    note: '返回 items/total/summary/mine；summary.ratings 是 1-5 星的 5 元数组；hidden 评论只有审核员可见',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型' },
      { name: 'id', in: 'path', desc: '插件 ID' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 20，最大 100' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" \\
  "$RT/api/v1/plugins/agent/sysop-host/reviews?page=1&page_size=20"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/:kind/:id/reviews', minRole: 'operator',
    summary: '提交或更新我的评分与评论',
    note: '仅管理台登录账号可写（发布令牌/API Token 不行）；1 小时内最多 20 次；只能评价已发布插件；score 1-5，content 最多 1000 字',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型' },
      { name: 'id', in: 'path', desc: '插件 ID' },
    ],
    body: `{ "score": 5, "content": "开箱即用", "version": "1.0.0", "images": [{ "image_mime": "image/png", "image_base64": "...", "annotations": [] }] }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"score":5,"content":"开箱即用","version":"1.0.0"}' \\
  "$RT/api/v1/plugins/agent/sysop-host/reviews"`,
    resp: `{ "ok": true, "data": { "id": 1, "score": 5, "content": "开箱即用", "status": "visible" }, "summary": { "rating_avg": 5, "rating_count": 1, "ratings": [0,0,0,0,1] }, "mine": { "id": 1, "score": 5 } }`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/:kind/:id/reviews/:review_id/attachments', minRole: 'operator',
    summary: '上传评论截图及红框标注',
    note: '仅管理台登录账号可写；评论可原子提交 images 数组，最多 6 张、单张不超过 8 MiB、总大小不超过 16 MiB；同一评论内按 SHA-256 拒绝重复截图；每张最多 16 个归一化红色矩形标注；图片保存在 Relay 私有数据库中，不进入文件仓库',
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/:kind/:id/reviews/:review_id/attachments/:attachment_id', minRole: 'operator',
    summary: '读取有权限的评论截图',
    note: '评论作者、审核员或公开可见评论的读取者可访问；URL 只经过评论与插件双重绑定校验',
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugins/:kind/:id/reviews/:review_id/feedback-history', minRole: 'operator',
    summary: '读取评论分析与迭代历史',
    note: '路由严格绑定 kind/plugin/review；审核员可看隐藏评论，普通账号只看公开记录',
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/:kind/:id/reviews/:review_id/feedback-analyze', minRole: 'manager',
    summary: '使用已配置的视觉模型分析评论截图',
    note: '仅插件维护者或审核员可调用；原图只作为本次模型请求输入，不写入提示词或文件仓库；分析结果必须由维护者确认后才能进入编程 Agent',
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugins/:kind/:id/reviews/:review_id/feedback-confirm', minRole: 'manager',
    summary: '确认评论截图分析结果',
    note: '绑定评论修订号、截图哈希、标注哈希、分析结果哈希和 IDE 源码基线；过期或被替换的内容会被拒绝',
  },
  {
    group: 'plugin', method: 'DELETE', path: '/api/v1/plugins/:kind/:id/reviews/mine', minRole: 'operator',
    summary: '删除我的评分与评论',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型' },
      { name: 'id', in: 'path', desc: '插件 ID' },
    ],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" \\
  "$RT/api/v1/plugins/agent/sysop-host/reviews/mine"`,
  },
  {
    group: 'plugin', method: 'PATCH', path: '/api/v1/plugins/:kind/:id/reviews/:review_id', minRole: 'manager',
    summary: '隐藏或恢复一条评论（审核员）',
    note: '需要 plugin.review 或 plugin.write；status=visible/hidden；hidden 不计入均分',
    params: [
      { name: 'kind', in: 'path', desc: '插件类型' },
      { name: 'id', in: 'path', desc: '插件 ID' },
      { name: 'review_id', in: 'path', desc: '评论 ID' },
    ],
    body: `{ "status": "hidden" }`,
    curl: `curl -sS -X PATCH -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"status":"hidden"}' \\
  "$RT/api/v1/plugins/agent/sysop-host/reviews/1"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/relay-plugins', minRole: 'operator',
    summary: '当前 relay 已安装的 relay 插件（版本、加载状态、op 列表）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-plugins"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/relay-plugins/:id/schema', minRole: 'operator',
    summary: 'relay 插件的界面 schema',
    params: [{ name: 'id', in: 'path', desc: '插件 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-plugins/relay-netprobe/schema"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/relay-plugins/:id/doc', minRole: 'operator',
    summary: 'relay 插件的说明文档（Markdown）',
    params: [{ name: 'id', in: 'path', desc: '插件 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-plugins/relay-netprobe/doc"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/relay-plugins/:id/call', minRole: 'operator',
    summary: '调用 relay 插件 op',
    note: '读 op 需要 plugin.read；写 op 需要 plugin.write 并写审计 relay.plugin.call',
    body: `{ "op": "tcp_connect", "params": { "host": "127.0.0.1", "port": 443, "timeout_ms": 3000 } }`,
    params: [{ name: 'id', in: 'path', desc: '插件 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"op":"about"}' "$RT/api/v1/relay-plugins/relay-netprobe/call"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/relay-plugins/install', minRole: 'manager',
    summary: '从插件仓库安装 relay 插件到当前 relay',
    body: `{ "id": "relay-netprobe", "version": "1.0.0", "arch": "x86_64" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"id":"relay-netprobe","version":"1.0.0","arch":"x86_64"}' "$RT/api/v1/relay-plugins/install"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/relay-plugins/:id/action', minRole: 'manager',
    summary: 'relay 插件生命周期动作',
    note: 'action：load/enable/unload/disable/reload/remove/activate/rollback/delete_version；delete_version 需 version，activate/rollback 可带 version',
    body: `{ "action": "reload" }`,
    params: [{ name: 'id', in: 'path', desc: '插件 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\
  -d '{"action":"reload"}' "$RT/api/v1/relay-plugins/relay-netprobe/action"`,
  },
  {
    group: 'ops', method: 'GET', path: '/api/v1/deploy/packages', minRole: 'manager',
    summary: '文件仓库里的安装包（packages/，与 OTA 同一份）',
    note: '递归扫 `packages/` 下的 `rtunnel-<component>[-<variant>]-<version>-<arch>.tar.gz`，' +
      '`path` 就是创建作业时要传的 `package`',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/deploy/packages"`,
    resp: `{ "items": [{ "name": "rtunnel-agent-web-1.4.151-x86_64.tar.gz", "path": "packages/agent/1.4.151/x86_64/rtunnel-agent-web-1.4.151-x86_64.tar.gz", "component": "agent", "version": "1.4.151", "arch": "x86_64", "variant": "web", "size": 4212345 }] }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/deploy/packages/:name', minRole: 'manager',
    summary: '上传安装包（分片，按包名落到 packages/<组件>/<版本>/<架构>/）',
    note: '与 `/api/v1/files` 相同的分片协议：`?append=1&upload=ID&offset=N` 追加，`?finalize=1&upload=ID` 落盘；' +
      '目录按包名自动创建，和 `publish.sh` 的布局一致，OTA 能直接看到；单包上限见 `file.max_upload_mb`',
    params: [{ name: 'name', in: 'path', desc: '包文件名（.tar.gz）' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" --data-binary @rtunnel-agent-web-1.4.151-x86_64.tar.gz \\\n  "$RT/api/v1/deploy/packages/rtunnel-agent-web-1.4.151-x86_64.tar.gz"`,
    resp: `{ "name": "rtunnel-agent-web-1.4.151-x86_64.tar.gz", "size": 4212345, "sha256": "..." }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/deploy/jobs', minRole: 'manager',
    summary: '创建部署作业（后台执行 ssh/scp/install.sh）',
    note: '同一主机同时只允许一个未结束的作业；agent 必须给 `options.devid` 与 `options.server`；' +
      '`package` 传 `/api/v1/deploy/packages` 返回的 `path`（也接受文件名，按仓库解析），包里必须有 install.sh',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"host_id":1,"component":"agent","package":"packages/agent/1.4.151/x86_64/rtunnel-agent-web-1.4.151-x86_64.tar.gz","variant":"web","options":{"devid":"board01","server":"10.0.0.10:18443","allow":"22"}}' \\\n  "$RT/api/v1/deploy/jobs"`,
    resp: `{ "id": 12 }`,
  },
  {
    group: 'ops', method: 'GET', path: '/api/v1/deploy/jobs', minRole: 'manager',
    summary: '部署作业列表（不含日志正文）',
    params: [{ name: 'limit', in: 'query', desc: '条数，默认 30，最大 200' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/deploy/jobs?limit=20"`,
  },
  {
    group: 'ops', method: 'GET', path: '/api/v1/deploy/jobs/:id', minRole: 'manager',
    summary: '单个作业详情（含实时日志，轮询这个接口）',
    params: [{ name: 'id', in: 'path', desc: '作业 ID' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/deploy/jobs/12"`,
    resp: `{ "id": 12, "component": "agent", "status": "running", "step": "安装", "log": "[...] 执行包内 install.sh" }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/deploy/jobs/:id/cancel', minRole: 'manager',
    summary: '取消部署（终止 ssh 子进程）',
    params: [{ name: 'id', in: 'path', desc: '作业 ID' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/deploy/jobs/12/cancel"`,
  },

  {
    group: 'ops', method: 'POST', path: '/api/v1/deploy/install-token', minRole: 'manager',
    summary: '一键安装：签发临时 atk 并返回 curl 命令（agent / relay）',
    note: '令牌 `purpose=install`，只能取安装脚本与安装包，不能调管理 API；`ttl_minutes` 1~1440（默认 30）。' +
      'agent：设备 ID 就是目标机的 MAC（去掉冒号），同一条命令可在多台机器执行；' +
      'relay：命令用 `sudo sh`，在目标机生成管理台初始化令牌并只打印一次，不通过 URL 传递',
    body: `{ "component": "agent", "variant": "web", "server": "10.0.0.10:18443", "allow": "22", "ttl_minutes": 30 }\n// relay：{ "component": "relay", "data_port": 18443, "admin_addr": "0.0.0.0:9443", "tls": true }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"variant":"web","server":"10.0.0.10:18443","allow":"22","ttl_minutes":30}' \\\n  "$RT/api/v1/deploy/install-token"`,
    resp: `{ "token": "atk-...", "command": "curl -fsSLk 'https://relay:9443/install/atk-...' | sh", "url": "https://relay:9443/install/atk-...", "expires_at_ms": 1790000000000, "component": "agent", "variant": "web" }`,
  },
  {
    group: 'ops', method: 'GET', path: '/api/v1/deploy/download-options', minRole: 'manager',
    summary: '文件仓库里可下载的版本与架构',
    note: '列 agent / client / relay；版本新的在前。下载面板用它填「版本」「架构」下拉',
    params: [
      { name: 'component', in: 'query', desc: 'agent（默认）、client 或 relay' },
    ],
    resp: `{ "component": "client", "items": [ { "version": "1.4.366", "arch": "x86_64", "filename": "rtunnel-client-1.4.366-x86_64.tar.gz", "size": 1258291 } ] }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/deploy/download', minRole: 'manager',
    summary: '生成一次性安装包下载 URL（600 秒有效）',
    note: 'URL 里带独立 `dl-` 令牌与过期时间，只能下载一次；同一管理员再次生成时，上一条未使用的链接立即作废。version 留空取该架构最新版本，variant 只对 agent 有效',
    body: `{ "component": "client", "version": "", "arch": "x86_64" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"component":"client","version":"","arch":"x86_64"}' \\\n  "$RT/api/v1/deploy/download"`,
    resp: `{ "ok": true, "url": "https://relay:9443/download/dl-...?e=1790000000000", "component": "client", "filename": "rtunnel-client-1.4.366-x86_64.tar.gz", "size": 1258291, "arch": "x86_64", "version": "1.4.366", "expires_at_ms": 1790000000000, "ttl_seconds": 600 }`,
  },
  {
    group: 'ops', method: 'GET', path: '/download/:token', minRole: 'public',
    summary: '一次性下载安装包（agent / client / relay，令牌在路径里）',
    note: '不需要 Authorization；令牌只能用一次，过期或重复访问返回 403',
    params: [
      { name: 'token', in: 'path', desc: '一次性下载令牌（dl-…）' },
      { name: 'e', in: 'query', desc: '过期时间（毫秒时间戳），必须与签发时一致' },
    ],
  },
  {
    group: 'ops', method: 'GET', path: '/install/:token', minRole: 'public',
    summary: '一键安装脚本（目标机直连，令牌在路径里）',
    note: '不需要 Authorization；脚本只依赖 sh + curl + tar。`component` 决定装 agent 还是 relay；' +
      'agent 的 `server` / `allow`、relay 的 `admin` / `data_port` / `tls` 由生成的命令带在查询串里',
    params: [
      { name: 'token', in: 'path', desc: '临时安装 atk' },
      { name: 'component', in: 'query', desc: 'agent（默认）或 relay' },
      { name: 'server', in: 'query', desc: 'agent：写进设备的 --server' },
      { name: 'allow', in: 'query', desc: 'agent：允许转发的端口' },
      { name: 'admin', in: 'query', desc: 'relay：管理台监听 host:port' },
      { name: 'data_port', in: 'query', desc: 'relay：数据面端口' },
      { name: 'tls', in: 'query', desc: 'relay：1=自签 HTTPS，0=明文' },
    ],
    curl: `curl -fsSLk "$RT/install/atk-xxx?server=10.0.0.10:18443&allow=22"`,
  },
  {
    group: 'ops', method: 'POST', path: '/install/:token/register', minRole: 'public',
    summary: '一键安装：目标机登记设备指纹',  // 安装脚本在下载前调用
    note: '由安装脚本自动调用，不需要 Authorization；`token` 是临时安装 atk（purpose=install）。' +
      'relay 用分量重新计算指纹并与安装令牌绑定的 dtk 关联，之后设备 AUTH 必须带同一个 dtk 和指纹',
    params: [{ name: 'token', in: 'path', desc: '临时安装 atk' }],
    body: `{ "devid": "aabbccddeeff", "arch": "armv7l", "hostname": "gw1", "machine_id": "...", "product_uuid": "...", "board_serial": "...", "product_serial": "...", "mac": "aa:bb:cc:dd:ee:ff" }`,
    resp: `{ "ok": true, "devid": "aabbccddeeff", "fingerprint": "f31c1992…", "variant": "web" }`,
  },
  {
    group: 'ops', method: 'GET', path: '/install/:token/pkg', minRole: 'public',
    summary: '下载安装包（agent / relay，目标机直连，令牌在路径里）',
    note: '按安装令牌的 variant 选组件：agent 取该变体最新包，relay 取 relay 包；armv6l/armv7l/armv8l/arm 都会回落到 armv7l',
    params: [
      { name: 'token', in: 'path', desc: '临时安装 atk' },
      { name: 'arch', in: 'query', desc: '目标机 uname -m' },
    ],
    curl: `curl -fsSLk "$RT/install/atk-xxx/pkg?arch=armv7l" -o agent.tar.gz`,
  },

  // ---------------------------------------------------------------- 中继列表
  {
    group: 'ops', method: 'GET', path: '/api/v1/relay-dict', minRole: 'manager',
    summary: '中继地址字典（分页，含是否已加入下发列表）',
    params: [
      { name: 'q', in: 'query', desc: '按地址/名称/备注搜索' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 50' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-dict?page=1&page_size=20"`,
    resp: `{ "items": [{ "id": 1, "host": "10.0.0.2", "port": 18443, "name": "主 relay", "enabled": true, "in_list": true, "position": 1 }], "total": 1 }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/relay-dict', minRole: 'manager',
    summary: '新增中继地址',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"host":"10.0.0.3","port":18443,"name":"备 relay","description":"机房 B"}' \\\n  "$RT/api/v1/relay-dict"`,
    resp: `{ "id": 2 }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/relay-dict/batch', minRole: 'manager',
    summary: '批量导入中继地址',
    note: '每行 `地址 [名称] [备注...]`，地址支持 host、host:port、[v6]:port；重复地址自动跳过',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"text":"10.0.0.3:18443 备 relay 机房 B\\n10.0.0.4:18443 灾备"}' \\\n  "$RT/api/v1/relay-dict/batch"`,
    resp: `{ "added": 2, "duplicated": 0, "invalid": 0 }`,
  },
  {
    group: 'ops', method: 'PUT', path: '/api/v1/relay-dict/:id', minRole: 'manager',
    summary: '编辑中继地址（被下发列表引用时不能停用）',
    params: [{ name: 'id', in: 'path', desc: '字典 ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"host":"10.0.0.3","port":18443,"name":"备 relay","enabled":true}' \\\n  "$RT/api/v1/relay-dict/2"`,
  },
  {
    group: 'ops', method: 'DELETE', path: '/api/v1/relay-dict/:id', minRole: 'manager',
    summary: '删除中继地址（在下发列表中时返回 409）',
    params: [{ name: 'id', in: 'path', desc: '字典 ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-dict/2"`,
  },
  {
    group: 'ops', method: 'GET', path: '/api/v1/relay-list', minRole: 'manager',
    summary: '有序下发列表 + 各在线设备的 ACK',
    note: '`rev` 是列表内容哈希；`agents[].ok/rev/persisted` 判断设备是否已对齐',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-list"`,
    resp: `{ "servers": "10.0.0.2:18443,10.0.0.3:18443", "rev": 1448700810, "configured": true, "allow_leave": false, "agents": [{ "devid": "mp135", "ok": true, "rev": 1448700810, "persisted": true }] }`,
  },
  {
    group: 'ops', method: 'PUT', path: '/api/v1/relay-list', minRole: 'manager',
    summary: '保存有序下发列表（只改期望状态，不推送）',
    note: '最多 8 个；顺序即故障切换顺序。主动下发用同步任务或 `POST /api/v1/relay-list/push`',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"endpoint_ids":[1,2],"allow_leave":false}' "$RT/api/v1/relay-list"`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/relay-list/push', minRole: 'manager',
    summary: '对全部在线设备（或指定 devids）立即下发当前列表',
    note: '内部创建等同的一次性同步任务，返回 batch',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{}' "$RT/api/v1/relay-list/push"`,
    resp: `{ "batch": "r1795453048766-3fa2da", "rev": 1448700810, "total": 2 }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/relay-sync/tasks', minRole: 'manager',
    summary: '创建中继列表同步任务（一次性或分批灰度）',
    note: '任务快照当前列表；离线设备记 pending，上线自动对齐；失败率超阈值暂停',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"中继切换-1124","devids":["mp135","mp135b"],"mode":"wave","wave_size":1,"wave_interval_s":600,"fail_threshold_pct":20}' \\\n  "$RT/api/v1/relay-sync/tasks"`,
    resp: `{ "batch": "r1795453048766-3fa2da", "rev": 1448700810, "total": 2, "total_waves": 2 }`,
  },
  {
    group: 'ops', method: 'GET', path: '/api/v1/relay-sync/tasks', minRole: 'manager',
    summary: '同步任务列表',
    params: [
      { name: 'status', in: 'query', desc: 'active / done / failed_group 或具体状态' },
      { name: 'page', in: 'query', desc: '页码' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-sync/tasks?status=active"`,
  },
  {
    group: 'ops', method: 'GET', path: '/api/v1/relay-sync/tasks/:batch', minRole: 'manager',
    summary: '同步任务详情（逐设备状态与 ACK）',
    params: [{ name: 'batch', in: 'path', desc: '任务号' }],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-sync/tasks/r1795453048766-3fa2da"`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/relay-sync/tasks/:batch/pause', minRole: 'manager',
    summary: '暂停任务（不再释放下一批，已发出的继续等 ACK）',
    params: [{ name: 'batch', in: 'path', desc: '任务号' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-sync/tasks/r1795453048766-3fa2da/pause"`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/relay-sync/tasks/:batch/resume', minRole: 'manager',
    summary: '继续任务（立即释放下一批）',
    params: [{ name: 'batch', in: 'path', desc: '任务号' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-sync/tasks/r1795453048766-3fa2da/resume"`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/relay-sync/tasks/:batch/cancel', minRole: 'manager',
    summary: '取消任务（未完成/待上线的设备标记取消）',
    params: [{ name: 'batch', in: 'path', desc: '任务号' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-sync/tasks/r1795453048766-3fa2da/cancel"`,
    resp: `{ "ok": true, "cancelled": 1 }`,
  },
  {
    group: 'ops', method: 'POST', path: '/api/v1/relay-sync/tasks/:batch/retry', minRole: 'manager',
    summary: '重试失败/超时的设备（pause/resume/cancel 同一路径）',
    params: [{ name: 'batch', in: 'path', desc: '任务号' }],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/relay-sync/tasks/r1795453048766-3fa2da/retry"`,
    resp: `{ "ok": true, "retried": 1 }`,
  },

  // ---------------------------------------------------------------- 账号/系统
  {
    group: 'sys', method: 'GET', path: '/api/v1/me', minRole: 'viewer',
    summary: '当前身份（Token 归属账号与角色）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/me"`,
    resp: `{ "id": 2, "username": "deploy", "role": "manager", "display_name": "部署账号" }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/me/profile', minRole: 'viewer',
    summary: '个人偏好',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/me/profile"`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/me/profile', minRole: 'viewer',
    summary: '修改个人偏好（影响归属账号的网页显示）',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"default_page":"agents"}' "$RT/api/v1/me/profile"`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/me/logout-all', minRole: 'viewer',
    summary: '注销归属账号的全部网页会话',
    note: '不会吊销当前 Token',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/me/logout-all"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/users', minRole: 'manager',
    summary: '管理台账号列表',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/users"`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/users', minRole: 'manager',
    summary: '新建账号（manager 只能建 operator/viewer）',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"username":"ops1","password":"Passw0rd!23","role":"operator"}' "$RT/api/v1/users"`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/users/:id/password', minRole: 'viewer',
    summary: '改密码（改自己需旧密码；manager 可重置下级）',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"old_password":"old-pass","new_password":"New-pass-123"}' \\\n  "$RT/api/v1/users/5/password"`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/users/:id/status', minRole: 'manager',
    summary: '启用/停用账号（停用会同时使其 Token 失效）',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"status":"disabled"}' "$RT/api/v1/users/5/status"`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/users/:id/role', minRole: 'manager',
    summary: '调整账号角色（不能操作同级/上级）',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"role":"manager"}' "$RT/api/v1/users/5/role"`,
  },
  {
    group: 'sys', method: 'DELETE', path: '/api/v1/users/:id', minRole: 'manager',
    summary: '删除账号',
    params: [{ name: 'id', in: 'path', desc: '账号 ID' }],
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/users/5"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/devices', minRole: 'manager',
    summary: '设备资源列表（含离线）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/devices"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/settings', minRole: 'viewer',
    summary: '读取系统设置（非 admin 敏感项脱敏）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/settings"`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/settings', minRole: 'admin',
    summary: '修改系统设置',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"agent.offline_timeout_sec":90}' "$RT/api/v1/settings"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/alerts/status', minRole: 'admin',
    summary: '告警通道状态',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/alerts/status"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/alerts', minRole: 'viewer',
    summary: '告警事件列表（未确认 / 已确认 / 全部）',
    note: '`state=open|acked|all`（默认 open），`limit` 默认 100、上限 500；' +
      '返回 `counts`（total/open/critical/warning）用于页面上的计数',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/alerts?state=open&limit=100"`,
    resp: `{ "items": [{ "id": 12, "at_ms": 1764300000000, "event": "device.offline", "level": "critical",\n    "title": "设备离线", "text": "board01 超过 90s 没有心跳", "detail": { "devid": "board01" },\n    "acked_ms": 0, "acked_by": "" }],\n  "counts": { "total": 37, "open": 4, "critical": 1, "warning": 3 } }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/alerts/:id/ack', minRole: 'manager',
    summary: '确认一条告警',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/alerts/12/ack"`,
    resp: `{ "acked": true }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/alerts/ack-all', minRole: 'manager',
    summary: '确认全部未确认告警',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/alerts/ack-all"`,
    resp: `{ "acked": 4 }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/alerts/test', minRole: 'admin',
    summary: '发送测试告警',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"text":"rtunnel test"}' "$RT/api/v1/alerts/test"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/audit', minRole: 'manager',
    summary: '审计日志（默认最近 200 条，limit 最大 1000）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/audit?limit=1000"`,
    resp: `[{ "at": "2026-11-17 10:12:03", "role": "deploy", "action": "files.edit", "detail": "fw.bin size=1024" }]`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/usage', minRole: 'manager',
    summary: '用量报表（日聚合）：流量、会话、设备在线时长',
    note: '仓库是全局资源，需要 usage.read。metric=bytes|sessions|session_seconds|online_seconds；'
      + 'subject_type=token|device；granularity=day|total。日按 relay 本地时区，日期为 YYYY-MM-DD。',
    params: [
      { name: 'from', in: 'query', desc: '起始日 YYYY-MM-DD（含）' },
      { name: 'to', in: 'query', desc: '结束日 YYYY-MM-DD（含）' },
      { name: 'metric', in: 'query', desc: 'bytes / sessions / session_seconds / online_seconds' },
      { name: 'subject_type', in: 'query', desc: 'token / device' },
      { name: 'subject_id', in: 'query', desc: '令牌 id 或 devid' },
      { name: 'granularity', in: 'query', desc: 'day（默认）或 total' },
      { name: 'tenant_id', in: 'query', desc: '只统计该租户（控制台账号可用；接入令牌固定为本租户）' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" \\\n  "$RT/api/v1/usage?from=2026-11-01&to=2026-11-30&metric=bytes&granularity=day"`,
    resp: `{ "rows": [{ "day": "2026-11-25", "tenant_id": 1, "subject_type": "token", "subject_id": "3", "metric": "bytes", "qty": 1048576, "events": 288 }], "granularity": "day" }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/tenants', minRole: 'manager',
    summary: '租户列表（账号数、设备数、在线数、套餐与当月用量）',
    note: '租户是计费与设备归属边界。设备与接入账号各归属一个租户，接入令牌只能访问本租户设备。'
      + 'used_bytes_month 来自用量日聚合，用于展示；数据面强制用的是 relay 内存里的实时值。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/tenants"`,
    resp: `{ "items": [{ "id": 1, "name": "默认租户", "note": "", "status": "active", "accounts": 2, "devices": 8, "online": 5, "max_devices": 0, "max_sessions": 0, "quota_bytes": 0, "used_bytes_month": 0 }] }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/tenants', minRole: 'manager',
    summary: '新建租户',
    note: '需要 tenant.write。名称唯一，1-64 字节。',
    body: `{ "name": "某客户", "note": "可选" }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"某客户"}' "$RT/api/v1/tenants"`,
    resp: `{ "ok": true, "id": 2 }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/tenants/:id', minRole: 'manager',
    summary: '修改租户名称/备注/启停/套餐',
    note: '需要 tenant.write。停用租户等价于停用其下全部接入账号（在线连接会被断开）；默认租户不可停用。'
      + 'max_devices/max_sessions/quota_bytes/quota_gb 省略表示保持不变，0 表示不限；'
      + '设备数按已登记设备计（默认租户不受限），并发与月流量在数据面强制。',
    body: `{ "name": "某客户", "note": "", "status": "active|disabled", "max_devices": 10, "max_sessions": 20, "quota_gb": 100 }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"某客户","max_devices":10,"quota_gb":100}' "$RT/api/v1/tenants/2"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/billing/prices', minRole: 'manager',
    summary: '价目表（每个指标的计价单位与单价）',
    note: '金额单位是 1e-6 元。默认单价为 0，即只试算不收费。需要 billing.read。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/billing/prices"`,
    resp: `{ "items": [{ "metric": "bytes", "unit_size": 1073741824, "price_micro": 500000, "currency": "CNY" }] }`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/billing/prices/:metric', minRole: 'manager',
    summary: '设置某指标的计价单位与单价',
    note: '需要 billing.write（默认只有超级管理员）。metric 取 bytes|sessions|session_seconds|online_seconds；'
      + 'price_yuan 以元为单位，避免前端换算丢精度。',
    body: `{ "unit_size": 1073741824, "price_yuan": 0.5, "currency": "CNY" }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"unit_size":1073741824,"price_yuan":0.5}' "$RT/api/v1/billing/prices/bytes"`,
    resp: `{ "ok": true }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/billing/summary', minRole: 'manager',
    summary: '按租户试算费用（用量 × 单价）',
    note: '需要 billing.read。接入令牌只能算本租户；控制台账号可按 tenant_id 过滤。'
      + '金额向下取整到 0.000001 元，仅用于核算，不生成账单。',
    params: [
      { name: 'from', in: 'query', desc: '起始日 YYYY-MM-DD（含）' },
      { name: 'to', in: 'query', desc: '结束日 YYYY-MM-DD（含）' },
      { name: 'tenant_id', in: 'query', desc: '只算该租户' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/billing/summary?from=2026-11-01&to=2026-11-30"`,
    resp: `{ "tenants": [{ "tenant_id": 1, "tenant_name": "默认租户", "items": [{ "metric": "bytes", "qty": 1073741824, "amount_micro": 500000 }], "total_micro": 500000 }], "total_micro": 500000, "currency": "CNY" }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/billing/statements', minRole: 'manager',
    summary: '生成或重算账期结算单',
    note: '需要 billing.write。只处理草稿：已有草稿按最新用量重算，已出账的记录跳过。'
      + 'tenant_id 省略或 0 表示所有租户。',
    body: `{ "period": "2026-11", "tenant_id": 0 }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"period":"2026-11"}' "$RT/api/v1/billing/statements"`,
    resp: `{ "period": "2026-11", "from": "2026-11-01", "to": "2026-11-31", "created": [{ "id": 1, "tenant_id": 1, "total_micro": 500000 }], "updated": [], "skipped": [] }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/billing/statements', minRole: 'manager',
    summary: '结算单列表（含明细快照）',
    note: '接入令牌只能看本租户。',
    params: [
      { name: 'period', in: 'query', desc: '账期 YYYY-MM' },
      { name: 'status', in: 'query', desc: 'draft|issued|paid|void' },
      { name: 'tenant_id', in: 'query', desc: '只列该租户（控制台账号可用）' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/billing/statements?period=2026-11"`,
    resp: `{ "items": [{ "id": 1, "tenant_id": 1, "tenant_name": "默认租户", "period": "2026-11", "total_micro": 500000, "status": "draft", "lines": [{ "metric": "bytes", "qty": 1073741824, "unit_size": 1073741824, "price_micro": 500000, "amount_micro": 500000 }], "note": "", "created_ms": 0, "updated_ms": 0, "issued_ms": 0, "paid_ms": 0 }] }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/billing/statements/:id', minRole: 'manager',
    summary: '结算单详情',
    note: '接入令牌读取别家结算单返回 403。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/billing/statements/1"`,
  },
  {
    group: 'sys', method: 'PUT', path: '/api/v1/billing/statements/:id', minRole: 'manager',
    summary: '结算单状态流转',
    note: '需要 billing.write。draft→issued→paid；draft/issued 可→void，paid/void 为终态。'
      + 'issued 与 paid 会记录时间戳，note 可选。',
    body: `{ "status": "issued", "note": "2026-11 账期" }`,
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"status":"issued"}' "$RT/api/v1/billing/statements/1"`,
    resp: `{ "id": 1, "status": "issued", "issued_ms": 1764000000000, ... }`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/billing/statements/:id/csv', minRole: 'manager',
    summary: '导出结算单 CSV（Excel 可直接打开）',
    note: '带 UTF-8 BOM；一行一个指标明细，接入令牌只能导出本租户。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" -o statement-1.csv "$RT/api/v1/billing/statements/1/csv"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/certs', minRole: 'manager',
    summary: '证书台账',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/certs"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/security/overview', minRole: 'manager',
    summary: '安全概览：管理台 TLS 证书、插件签名公钥与接入安全等级',
    note: '管理台 TLS 返回当前证书的 subject/issuer/序列号/到期时间/剩余天数/SPKI pin/PEM；插件签名返回公钥 PEM、SHA-256 指纹与文件路径。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/security/overview"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/certs/ca', minRole: 'manager',
    summary: '下载 CA 证书（PEM）',
    note: 'agent 的 `--tls-ca` 用这份；未配置 `--admin-ca-cert` 时返回 404。',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/certs/ca"`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/certs/issue', minRole: 'admin',
    summary: '签发证书（CA 在本机）',
    note: '自动模式最小调用只要 `sans`；手动模式可指定 CN、有效期、EC 曲线/RSA 位数、keyUsage 与 extKeyUsage。',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"cn":"mp135","role":"device","days":365,"key_type":"ec","curve":"prime256v1",\\n       "key_usage":["digitalSignature"],"ext_key_usage":["clientAuth"],\\n       "sans":[{"type":"dns","value":"mp135"}]}' "$RT/api/v1/certs/issue"`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/certs/csr/inspect', minRole: 'manager',
    summary: '预检 CSR（只解析，不签名）',
    note: '返回 `cn`、`sans`（`dns`/`ip`）、`key_type`、`key_bits`、`self_signed`；'
      + '页面用它在签名前显示身份，表单 AI 用它判断该给多长有效期。私钥不在这里，也不落库。',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"csr":"-----BEGIN CERTIFICATE REQUEST-----\\n..."}' \\\n  "$RT/api/v1/certs/csr/inspect"`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/certs/revoke', minRole: 'admin',
    summary: '吊销证书',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"san":"mp135"}' "$RT/api/v1/certs/revoke"`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/certs/sign', minRole: 'admin',
    summary: '签发 CSR（私钥不出设备）',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"csr":"-----BEGIN CERTIFICATE REQUEST-----\\n...","days":365}' \\\n  "$RT/api/v1/certs/sign"`,
  },
  {
    group: 'sys', method: 'GET', path: '/api/v1/relay/self-update', minRole: 'admin',
    summary: 'relay 自更新状态：当前版本、架构、安装目录与仓库里的 relay 安装包',
    note: '需要 `system.update`；manageable=false 时 reason 说明为什么不能自更新（不在安装布局或运行用户无写权限）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/relay/self-update"`,
    resp: `{ "version": "1.6.153", "arch": "x86_64", "prefix": "/opt/rtunnel/relay", "manageable": true, "packages": [{ "version": "1.6.153", "arch": "x86_64", "name": "rtunnel-relay-1.6.153-x86_64.tar.gz", "latest": true, "current": true, "newer": false }], "latest": "1.6.153", "update_available": false }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/relay/self-update', minRole: 'admin',
    summary: '从本机仓库安装指定版本 relay 并自动重启',
    note: '需要 `system.update`；校验包 sha256（有 .sha256 旁车时）、版本与架构后写入空闲的 a/b 槽并切换 ' +
      'rtunnel-relay 软链，relay 退出后由 service 重新拉起；不能降级除非 force=true',
    params: [
      { name: 'version', in: 'body', desc: '目标版本，必须在 packages/relay 下存在同架构安装包' },
      { name: 'force', in: 'body', desc: '允许降级或重装同版本，默认 false' },
    ],
    body: `{ "version": "1.6.153", "force": false }`,
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\n  -d '{"version":"1.6.153"}' "$RT/api/v1/relay/self-update"`,
    resp: `{ "ok": true, "version": "1.6.153", "installed": "/opt/rtunnel/relay/bin/rtunnel-relay-b", "restarting": true, "message": "已安装 relay 1.6.153，正在重启" }`,
  },
  {
    group: 'sys', method: 'POST', path: '/api/v1/shutdown', minRole: 'admin',
    summary: '优雅关停 relay',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/shutdown"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/dicts', minRole: 'operator',
    summary: '字典分页：资源 / 端口 / 串口',
    params: [
      { name: 'kind', in: 'query', desc: 'resources | devices | ports | ttys' },
      { name: 'page', in: 'query', desc: '页码，从 1 开始' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 10，最大 200' },
      { name: 'q', in: 'query', desc: '按键/值/名称搜索' },
    ],
    note: '字典页使用；增删改查走 /permission/dict/ports|ttys',
    curl: `curl -sS -H "Authorization: Bearer $ATK" \\\n  "$RT/api/v1/permission/dicts?kind=ports&page=1&page_size=10"`,
    resp: `{ "kind": "ports", "page": 1, "page_size": 10, "total": 23, "items": [{ "id": 1, "value": "22", "name": "ssh" }] }`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/resources', minRole: 'operator',
    summary: '资源字典（管理台全部可授权动作）',
    note: '资源键在代码中登记，接口只能改显示名/说明/启用状态',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/resources"`,
    resp: `[{ "key": "device.ota.write", "category": "设备", "name": "OTA 升级开关", "enabled": true }]`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/permission/resources/:key', minRole: 'manager',
    summary: '修改资源显示名 / 说明 / 启用状态',
    params: [
      { name: 'key', in: 'path', desc: '资源键' },
      { name: 'name', in: 'body', desc: '显示名' },
      { name: 'description', in: 'body', desc: '说明' },
      { name: 'enabled', in: 'body', desc: '是否启用' },
    ],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"OTA 升级开关","enabled":true}' \\\n  "$RT/api/v1/permission/resources/device.ota.write"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/groups', minRole: 'operator',
    summary: '权限组列表（含资源与成员数）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/groups"`,
    resp: `[{ "id": 2, "name": "管理员", "builtin_key": "manager", "super": false, "resources": ["device.view"] }]`,
  },
  {
    group: 'perm', method: 'POST', path: '/api/v1/permission/groups', minRole: 'manager',
    summary: '新建权限组（功能资源 + 设备 + 成员一次保存）',
    params: [
      { name: 'name', in: 'body', desc: '组名，唯一' },
      { name: 'description', in: 'body', desc: '说明' },
      { name: 'resources', in: 'body', desc: '功能资源键数组' },
      { name: 'devices', in: 'body', desc: '设备 devid 数组；all_devices=true 时忽略' },
      { name: 'all_devices', in: 'body', desc: 'true = 全部设备（含以后新增）' },
      { name: 'ports', in: 'body', desc: '组级 TCP 端口范围，如 22,80-90 或 *' },
      { name: 'members', in: 'body', desc: '[{type:user|atk|client|rtk, id}]' },
    ],
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"产线运维","resources":["device.view","file.read"],"devices":["mp135"],"ports":"22","members":[{"type":"user","id":"2"}]}' \\\n  "$RT/api/v1/permission/groups"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/groups/:id', minRole: 'operator',
    summary: '权限组详情：资源、设备、成员',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/groups/5"`,
    resp: `{ "id": 5, "name": "产线运维", "all_devices": false, "ports": "22", "resources": ["device.view"], "devices": ["mp135"], "members": [{ "type": "user", "id": "2" }] }`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/subjects', minRole: 'operator',
    summary: '授权对象：账号 / atk / 接入账号 / rtk 及其有效权限',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/subjects"`,
    resp: `[{ "type": "user", "id": "2", "name": "alice", "super": false, "resource_count": 3, "device_count": 1, "groups": [{ "id": 5, "name": "产线运维" }] }]`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/subjects/:type/:id/groups', minRole: 'operator',
    summary: '授权对象所属权限组（type=user|atk|client|rtk）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/subjects/user/2/groups"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/permission/subjects/:type/:id/groups', minRole: 'manager',
    summary: '设置授权对象的权限组（整组覆盖）',
    params: [{ name: 'ids', in: 'body', desc: '权限组 id 数组' }],
    note: 'atk/rtk 的权限不会超过归属账号；清空后不再按角色回落',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"ids":[5]}' "$RT/api/v1/permission/subjects/user/2/groups"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/permission/devices/:devid', minRole: 'manager',
    summary: '设备资源：改名 / 临时停用',
    params: [
      { name: 'devid', in: 'path', desc: '设备 ID' },
      { name: 'name', in: 'body', desc: '显示名' },
      { name: 'enabled', in: 'body', desc: 'false = 所有权限组暂时看不到这台设备' },
    ],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"产线盒子","enabled":true}' "$RT/api/v1/permission/devices/mp135"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/permission/groups/:id', minRole: 'manager',
    summary: '修改权限组与资源',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"name":"仓库只读","resources":["file.read","file.write"]}' \\\n  "$RT/api/v1/permission/groups/5"`,
  },
  {
    group: 'perm', method: 'DELETE', path: '/api/v1/permission/groups/:id', minRole: 'manager',
    summary: '删除权限组（预置组不可删）',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/groups/5"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/permission/groups/:id/members', minRole: 'operator',
    summary: '权限组成员与候选账号',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/permission/groups/2/members"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/permission/groups/:id/members', minRole: 'manager',
    summary: '设置权限组成员（整组覆盖，支持四类主体）',
    params: [{ name: 'members', in: 'body', desc: '[{type,id}]，type=user|atk|client|rtk' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"members":[{"type":"user","id":"2"}]}' "$RT/api/v1/permission/groups/2/members"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/users/:id/perm-groups', minRole: 'manager',
    summary: '账号所属权限组',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/users/2/perm-groups"`,
  },
  {
    group: 'perm', method: 'GET', path: '/api/v1/client-accounts/:id/perm-groups', minRole: 'manager',
    summary: '接入账号所属资源权限组',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/client-accounts/1/perm-groups"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/client-accounts/:id/perm-groups', minRole: 'manager',
    summary: '设置接入账号的资源权限组（rtk Token 继承）',
    params: [{ name: 'ids', in: 'body', desc: '权限组 id 数组' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"ids":[2]}' "$RT/api/v1/client-accounts/1/perm-groups"`,
  },
  {
    group: 'perm', method: 'PUT', path: '/api/v1/users/:id/perm-groups', minRole: 'manager',
    summary: '设置账号的权限组（整组覆盖）',
    params: [{ name: 'ids', in: 'body', desc: '权限组 id 数组' }],
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"ids":[2,5]}' "$RT/api/v1/users/2/perm-groups"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/hosts', minRole: 'operator',
    summary: '插件 IDE 宿主框架目录（Agent/Relay/Client 能力矩阵、卡片类型与约束）',
    note: '返回 hosts/cards/limits 单点目录；后端与界面共用同一份定义',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/hosts"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/analyze', minRole: 'operator',
    summary: '校验插件 IDE 规格并返回需求分析、功能建模与生成文件预览',
    params: [{ name: 'spec', in: 'body', desc: '插件规格对象（可省略外层，直接传 spec）' }],
    note: '不落库；返回规范化 spec、analysis（风险/权限/数据流/警告/清单）与 files',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"spec":{"kind":"agent","plugin":{"id":"demo-hello","name":"示例","version":"0.1.0","description":"示例插件"},"ops":[{"name":"list_items","title":"列出条目","params":[],"returns":[{"key":"items","type":"array"}]}],"ui":{"cards":[{"id":"summary","type":"kv","title":"概览","load":"list_items","columns":2,"items":[{"label":"名称","key":"name"}]}]}}}' \\\n  "$RT/api/v1/plugin-ide/analyze"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/ai', minRole: 'operator',
    summary: '插件 IDE 的 AI 辅助：按自然语言生成/完善完整插件规格并返回分析结果',
    params: [
      { name: 'mode', in: 'body', desc: 'generate（从需求生成）或 refine（完善当前草稿），默认 generate' },
      { name: 'intent', in: 'body', desc: '自然语言插件需求或补充要求，<=3000 字' },
      { name: 'kind', in: 'body', desc: '倾向的宿主 agent/relay/client，仅作提示' },
      { name: 'spec', in: 'body', desc: 'refine 时的当前草稿 spec' },
      { name: 'stage', in: 'body', desc: '阶段：generate/develop/debug/compile_fix/verify，默认 generate（按提示词库对应版本调用）' },
      { name: 'devid', in: 'body', desc: '目标设备 ID（可选，走设备上的编程 Agent）' },
      { name: 'agent', in: 'body', desc: '设备编程 Agent 类型（提供 devid 时必填）' },
      { name: 'model', in: 'body', desc: '模型（可选）' },
      { name: 'target.mode', in: 'body', desc: '设备编程 Agent 工作模式（Agent 预设/组合，如 deepseek standard/ptc、codebuddy cli/ptc）；留空跟随默认；顶层 mode 仍为 generate/refine' },
      { name: 'target.permission_mode', in: 'body', desc: '设备编程 Agent 执行权限（沙箱/审批，如 read-only/workspace-write/danger-full-access、acceptEdits 等），与工作模式独立；留空跟随默认' },
    ],
    note: '需要 plugin.read 与 ai.chat；未指定 devid 时要求本账号已配置全局模型，指定 devid 时经 rtunnel-agent 的 coding-agent 插件调用设备编程 Agent。模型输出经 plugin_ide 的 normalizeSpec 校验（不过会自动修正重试一次）；成功返回规范化 spec/analysis/summary/notes/mode 或 verify 的 issues，不自动保存草稿。写审计 plugin.ide.ai',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\n  -d '{"mode":"generate","intent":"做一个 Agent 插件，列出日志文件并查看最后 100 行"}' \\n  "$RT/api/v1/plugin-ide/ai"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/projects', minRole: 'operator',
    summary: '插件 IDE 草稿项目列表（分页，普通账号仅自己；plugin.write/超管看全部）',
    params: [
      { name: 'page', in: 'query', desc: '页码，从 1 开始' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 10' },
      { name: 'q', in: 'query', desc: '按项目名或插件 ID 搜索' },
      { name: 'kind', in: 'query', desc: '按宿主过滤：agent / relay / client' },
    ],
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects?page=1&page_size=10"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/projects', minRole: 'manager',
    summary: '创建插件 IDE 项目草稿（校验 spec 并保存规范化规格）',
    params: [
      { name: 'project_name', in: 'body', desc: '项目名称（缺省使用插件名）' },
      { name: 'spec', in: 'body', desc: '插件规格对象' },
    ],
    note: '需要 plugin.publish 或 plugin.write；写审计 plugin.ide.create',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"project_name":"示例项目","spec":{"kind":"agent","plugin":{"id":"demo-hello","name":"示例","version":"0.1.0"}}}' \\\n  "$RT/api/v1/plugin-ide/projects"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/projects/:id', minRole: 'operator',
    summary: '插件 IDE 项目详情（规格 + 分析预览 + 生成文件）',
    params: [{ name: 'id', in: 'path', desc: '项目 ID' }],
    note: '仅项目所有者或 plugin.write/超管可读',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects/1"`,
  },
  {
    group: 'plugin', method: 'PATCH', path: '/api/v1/plugin-ide/projects/:id', minRole: 'manager',
    summary: '更新插件 IDE 项目草稿并校验 spec',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'project_name', in: 'body', desc: '项目名称（可选）' },
      { name: 'spec', in: 'body', desc: '插件规格对象（可选，缺省沿用已存规格）' },
    ],
    note: '需要 plugin.publish 或 plugin.write 且为所有者/管理；写审计 plugin.ide.update',
    curl: `curl -sS -X PATCH -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \\\n  -d '{"project_name":"示例项目 v2"}' "$RT/api/v1/plugin-ide/projects/1"`,
  },
  {
    group: 'plugin', method: 'DELETE', path: '/api/v1/plugin-ide/projects/:id', minRole: 'manager',
    summary: '删除插件 IDE 项目草稿',
    params: [{ name: 'id', in: 'path', desc: '项目 ID' }],
    note: '需要 plugin.publish 或 plugin.write 且为所有者/管理；写审计 plugin.ide.delete',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects/1"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/projects/:id/download', minRole: 'operator',
    summary: '下载插件 IDE 项目包（tar.gz，含文档/规格/模板源码/脚本）',
    params: [{ name: 'id', in: 'path', desc: '项目 ID' }],
    note: '响应头 Content-Type: application/gzip、Content-Disposition 附件名 <id>-plugin-ide-<version>.tar.gz、X-Package-SHA256；仅所有者或管理可下载',
    curl: `curl -sS -OJ -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects/1/download"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/projects/:id/events', minRole: 'operator',
    summary: '插件 IDE 项目开发历史列表（分页，默认序号倒序，含 detail/diff 不含整份快照）',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'page', in: 'query', desc: '页码，从 1 开始' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 10，上限 100' },
      { name: 'order', in: 'query', desc: 'asc 正序（回放用）或 desc 倒序（默认）' },
    ],
    note: '仅项目所有者或 plugin.write/超管可读；每条含 seq/ts_ms/actor/source/kind/title/step/detail/diff/has_snapshot',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects/1/events?page=1&page_size=10"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/projects/:id/events/:eid', minRole: 'operator',
    summary: '插件 IDE 开发历史单条详情（含完整 spec 快照；无快照事件回退最近前置快照）',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'eid', in: 'path', desc: '事件 ID' },
    ],
    note: '返回 snapshot 与 snapshot_seq（快照来源序号），可用于回放或载入到表单；仅所有者或管理可读',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects/1/events/1"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/projects/:id/events', minRole: 'manager',
    summary: '追加插件 IDE 开发历史事件（单条或 items 批量，支持带 spec 快照自动算 diff/标题）',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'items', in: 'body', desc: '事件数组（1-20 条）；也可直接把单条事件作为 body' },
      { name: 'kind', in: 'body', desc: '事件类型（小写字母开头，a-z0-9._-，<=40）' },
      { name: 'source', in: 'body', desc: 'ui / ai / api / backend，默认 ui' },
      { name: 'title', in: 'body', desc: '标题（可缺省，带快照时后端自动生成）' },
      { name: 'step', in: 'body', desc: '开发步骤 0-4' },
      { name: 'detail', in: 'body', desc: '操作细节对象（<=64KB）' },
      { name: 'spec', in: 'body', desc: '当前 spec 快照（<=512KB，能规范化则存规范化结果）' },
    ],
    note: '需要 plugin.publish 或 plugin.write 且为所有者/管理；整批先校验再逐条写入、写审计 plugin.ide.events；ui.edit 快照相同自动去重',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"kind":"project.analyze","title":"生成预览","step":4}' "$RT/api/v1/plugin-ide/projects/1/events"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/targets', minRole: 'operator',
    summary: '插件 IDE 目标设备与设备上的编程 Agent 列表（经 coding-agent 插件 probe）',
    params: [
      { name: 'devid', in: 'query', desc: '目标设备 ID；提供时返回该设备的编程 Agent 列表' },
    ],
    note: '只返回当前账号有权限的设备；agents 含可用性、版本、命令、默认模型、可选模型 models、工作模式 modes 与执行权限 permissions（均为 [{label,value}]）及安装包信息，probe 失败在 probe_error 说明',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/targets?devid=d843aee615cd"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/target', minRole: 'operator',
    summary: '读取当前登录账号保存的插件 IDE 编程 Agent 目标配置（设备/Agent/模型/工作模式/执行权限）',
    note: '按登录账号保存在 user_prefs（key plugin_ide_target），返回 {devid, agent, model, mode, permission_mode}；mode 为工作模式，permission_mode 为执行权限；未保存时各字段均为空字符串，旧版存在 mode 里的权限值读取时自动迁到 permission_mode；账号之间互不共享；需要 plugin.read',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/target"`,
  },
  {
    group: 'plugin', method: 'PUT', path: '/api/v1/plugin-ide/target', minRole: 'operator',
    summary: '保存当前登录账号的插件 IDE 编程 Agent 目标配置（设备/Agent/模型/工作模式/执行权限）',
    params: [
      { name: 'devid', in: 'body', desc: '目标设备 ID；空串表示清空配置' },
      { name: 'agent', in: 'body', desc: '编程 Agent 类型（codebuddy/kimi/deepseek/...）' },
      { name: 'model', in: 'body', desc: '可选模型；空表示使用 Agent 默认模型' },
      { name: 'mode', in: 'body', desc: '可选的工作模式（Agent 预设/组合，如 standard/ptc/cli/create）；空表示跟随 Agent 默认' },
      { name: 'permission_mode', in: 'body', desc: '可选的执行权限（沙箱/审批，如 read-only/workspace-write/danger-full-access/acceptEdits）；空表示跟随 Agent 默认；旧版把权限值提交到 mode 时仍按权限迁移' },
    ],
    note: '需要 plugin.read；按登录账号写入 user_prefs，多账号互不共享；设备不在当前账号授权范围返回 403；清空时 agent/model/mode/permission_mode 一并清空；写审计 plugin.ide.target',
    curl: `curl -sS -X PUT -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"devid":"d843aee615cd","agent":"deepseek","model":"deepseek-v4-pro"}' "$RT/api/v1/plugin-ide/target"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/verify', minRole: 'operator',
    summary: '插件 IDE 静态验证当前规格，可选编译 C++ 动态库',
    params: [
      { name: 'spec', in: 'body', desc: '插件规格对象（可省略外层，直接传 spec）' },
      { name: 'compile', in: 'body', desc: '为 true 时编译 C++ 动态库并返回编译结果' },
      { name: 'arch', in: 'body', desc: '编译目标架构，默认按宿主架构' },
    ],
    note: '返回 ok/issues/files；compile=true 时额外返回 compile（arch/size/sha256/elapsed_ms/error/output）',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"spec":{"kind":"agent"},"compile":false}' "$RT/api/v1/plugin-ide/verify"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/prompts', minRole: 'operator',
    summary: '插件 IDE 提示词库列表（按阶段/状态分页，首次访问自动种入内置提示词）',
    params: [
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 10，上限 100' },
      { name: 'stage', in: 'query', desc: '阶段：generate/develop/debug/compile_fix/verify/iterate' },
      { name: 'status', in: 'query', desc: '状态：active/draft/archived' },
    ],
    note: '返回 items/total/stages（阶段及说明）',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/prompts?page=1&page_size=10"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/prompts', minRole: 'manager',
    summary: '新建插件 IDE 提示词版本',
    params: [
      { name: 'stage', in: 'body', desc: '阶段：generate/develop/debug/compile_fix/verify/iterate' },
      { name: 'name', in: 'body', desc: '提示词名称，缺省为阶段名' },
      { name: 'content', in: 'body', desc: '提示词内容（<=64KB），支持 {{intent}} 等变量' },
      { name: 'description', in: 'body', desc: '说明' },
      { name: 'status', in: 'body', desc: 'draft/active/archived，默认 draft' },
      { name: 'source', in: 'body', desc: 'user 或 ai' },
      { name: 'parent_id', in: 'body', desc: '来源版本 ID（AI 提炼时填写）' },
    ],
    note: '需要 plugin.publish 或 plugin.write；写审计 plugin.ide.prompt.create',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"stage":"generate","name":"generate v2","content":"..."}' "$RT/api/v1/plugin-ide/prompts"`,
  },
  {
    group: 'plugin', method: 'PATCH', path: '/api/v1/plugin-ide/prompts/:id', minRole: 'manager',
    summary: '更新插件 IDE 提示词（名称/说明/内容/状态）',
    params: [
      { name: 'id', in: 'path', desc: '提示词 ID' },
      { name: 'name', in: 'body', desc: '名称（可选）' },
      { name: 'description', in: 'body', desc: '说明（可选）' },
      { name: 'content', in: 'body', desc: '内容（可选）' },
      { name: 'status', in: 'body', desc: 'active/draft/archived（可选）' },
    ],
    note: '需要 plugin.publish 或 plugin.write；写审计 plugin.ide.prompt.update',
    curl: `curl -sS -X PATCH -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"description":"修订说明"}' "$RT/api/v1/plugin-ide/prompts/1"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/prompts/runs', minRole: 'operator',
    summary: '插件 IDE 提示词运行记录（分页，含成功率/耗时/错误）',
    params: [
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 10' },
      { name: 'stage', in: 'query', desc: '按阶段过滤' },
      { name: 'project_id', in: 'query', desc: '按项目过滤' },
    ],
    note: '记录每次 AI 阶段调用使用的提示词版本、模型、设备/Agent、结果与耗时',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/prompts/runs?page=1&page_size=10"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/prompts/:id/evaluations', minRole: 'operator',
    summary: '查询提示词等效评测报告',
    params: [{ name: 'id', in: 'path', desc: '提示词 ID' }, { name: 'page', in: 'query', desc: '页码' },
             { name: 'page_size', in: 'query', desc: '每页条数，默认 10' }],
    note: '返回 benchmark、报告状态、报告摘要、报告 SHA-256；用于晋升门禁审计',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/prompts/1/evaluations?page=1&page_size=10"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/prompts/evaluations', minRole: 'manager',
    summary: '手工评测报告接口已停用',
    params: [],
    note: '评测报告只能由 Relay 内部隔离 runner 在盲测流水线结束时自动生成；该接口返回 410，不能手工提交 passed/equivalence。',
    curl: '',
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/prompts/iterate', minRole: 'operator',
    summary: 'AI 根据运行统计提炼提示词新版本（异步，默认保存为草稿）',
    params: [
      { name: 'stage', in: 'body', desc: '要提炼的阶段' },
      { name: 'guidance', in: 'body', desc: '提炼指导（可选）' },
      { name: 'count', in: 'body', desc: '参考最近运行条数，默认 5，1-20' },
      { name: 'activate', in: 'body', desc: '为 true 时新版本直接生效' },
      { name: 'project_id', in: 'body', desc: '关联项目 ID（可选）' },
      { name: 'devid', in: 'body', desc: '目标设备 ID（可选，走设备编程 Agent）' },
    ],
    note: '需要 plugin.read 与 ai.chat；返回 prompt/previous_version/new_version/summary/activated/model；写审计 plugin.ide.prompt.iterate',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"stage":"generate","guidance":"更严格","activate":false}' "$RT/api/v1/plugin-ide/prompts/iterate"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/prompts/:id/activate', minRole: 'manager',
    summary: '激活插件 IDE 提示词版本（同阶段其他 active 自动归档）',
    params: [{ name: 'id', in: 'path', desc: '提示词 ID' }],
    note: '需要 plugin.publish 或 plugin.write；写审计 plugin.ide.prompt.activate',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/prompts/1/activate"`,
  },
  {
    group: 'plugin', method: 'DELETE', path: '/api/v1/plugin-ide/prompts/:id', minRole: 'manager',
    summary: '删除插件 IDE 提示词版本（生效中的版本禁止删除）',
    params: [{ name: 'id', in: 'path', desc: '提示词 ID' }],
    note: '需要 plugin.publish 或 plugin.write；写审计 plugin.ide.prompt.delete',
    curl: `curl -sS -X DELETE -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/prompts/2"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/projects/:id/compile', minRole: 'operator',
    summary: '编译插件 IDE 项目的 C++ 源码并保存动态库产物',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'arch', in: 'body', desc: '目标架构，默认按规格/宿主' },
    ],
    note: '使用内置插件 SDK 头文件编译，校验 ELF 架构；写审计 plugin.ide.compile 并记录 project.compile 事件',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"arch":"all"}' "$RT/api/v1/plugin-ide/projects/1/compile"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/projects/:id/publish', minRole: 'manager',
    summary: '编译并发布插件 IDE 项目到插件中心仓库',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'arch', in: 'body', desc: '目标架构' },
      { name: 'publisher', in: 'body', desc: '发布者（可选，覆盖元数据）' },
      { name: 'changelog', in: 'body', desc: '更新说明（可选）' },
    ],
    note: '需要 plugin.publish 或 plugin.write；写审计 plugin.ide.publish 并记录 project.compile/project.publish 事件',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{}' "$RT/api/v1/plugin-ide/projects/1/publish"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/projects/:id/deploy', minRole: 'manager',
    summary: '为插件 IDE 项目的已发布版本排队安装验证作业',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'devids', in: 'body', desc: 'Agent 部署目标设备 ID 数组（Agent 必填）' },
      { name: 'version', in: 'body', desc: '版本（可选，默认项目规格版本）' },
      { name: 'arch', in: 'body', desc: '目标架构' },
      { name: 'wait_deploy', in: 'body', desc: 'Agent 默认等待安装、启用和只读调用验证；false 只创建部署任务' },
    ],
    note: '需要 plugin.write。返回 job_id，通过流水线作业查询安装验证结果；Relay 在本机安装，Client 需在目标客户端自行安装验证。',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"devids":["d843aee615cd"]}' "$RT/api/v1/plugin-ide/projects/1/deploy"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/projects/:id/messages', minRole: 'operator',
    summary: '读取插件 IDE 项目完整对话历史（含私有截图元数据）',
    params: [{ name: 'id', in: 'path', desc: '项目 ID' }, { name: 'page', in: 'query', desc: '页码' }, { name: 'page_size', in: 'query', desc: '每页条数，最大 500' }],
    note: '仅项目所有者或 plugin.write/超管可读；截图使用单独附件接口读取',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects/1/messages?page=1&page_size=500"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/projects/:id/messages', minRole: 'manager',
    summary: '向插件 IDE 项目追加用户会话（可含最多 6 张截图）',
    params: [{ name: 'id', in: 'path', desc: '项目 ID' }, { name: 'text', in: 'body', desc: '需求或反馈文字' }, { name: 'images', in: 'body', desc: '截图数组' }],
    note: '需要 plugin.publish 或 plugin.write；截图私有存储并按 sha256 去重',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"role":"user","text":"继续开发","images":[]}' "$RT/api/v1/plugin-ide/projects/1/messages"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/projects/:id/messages/:message_id/attachments/:attachment_id', minRole: 'operator',
    summary: '读取插件 IDE 会话中的私有截图',
    params: [{ name: 'id', in: 'path', desc: '项目 ID' }, { name: 'message_id', in: 'path', desc: '消息 ID' }, { name: 'attachment_id', in: 'path', desc: '附件 ID' }],
    note: '仅项目所有者或 plugin.write/超管可读',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects/1/messages/1/attachments/1"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/projects/:id/pipeline', minRole: 'manager',
    summary: '启动插件 IDE 智能开发流水线（生成/骨架/开发/验证/编译/打包/发布/部署）',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'intent', in: 'body', desc: '需求意图（续开发/补充需求时必填）' },
      { name: 'confirmation_job_id', in: 'body', desc: '补充当前项目 needs_confirmation 作业；继承原目标与阶段，不接受变更交付范围' },
      { name: 'conversation_message_id', in: 'body', desc: '本轮已保存的项目会话消息 ID，用于关联截图' },
      { name: 'revise', in: 'body', desc: '按新需求修改已保存源码；仅开发、验证、编译及打包，不与 stages/publish/deploy 同用' },
      { name: 'devid', in: 'body', desc: '目标设备 ID（必填，经 coding-agent 调用编程 Agent）' },
      { name: 'agent', in: 'body', desc: '编程 Agent 类型：codebuddy-code/dsh/kimi 等' },
      { name: 'model', in: 'body', desc: '模型（可选）' },
      { name: 'mode', in: 'body', desc: '编程 Agent 工作模式（可选，如 standard/ptc）；留空跟随 Agent 默认，提交值随任务和开发历史保存' },
      { name: 'permission_mode', in: 'body', desc: '编程 Agent 执行权限（可选，如 read-only/workspace-write/acceptEdits）；与工作模式独立，留空跟随 Agent 默认，提交值随任务和开发历史保存' },
      { name: 'arch', in: 'body', desc: '目标架构，默认按规格/宿主' },
      { name: 'max_fix', in: 'body', desc: '编译失败最多 AI 修复次数，0-5，默认 2' },
      { name: 'verify_ai', in: 'body', desc: '是否追加 AI 审查' },
      { name: 'publish', in: 'body', desc: '新建开发默认发布，false 只构建候选包（除非另行指定阶段）' },
      { name: 'deploy', in: 'body', desc: '默认发布后安装验证；false 停在发布阶段' },
      { name: 'deploy_devids', in: 'body', desc: 'Agent 部署目标数组，默认编程 Agent 所在设备' },
      { name: 'wait_deploy', in: 'body', desc: 'Agent 默认等待部署并验证；false 只创建部署任务' },
      { name: 'stages', in: 'body', desc: '自定义阶段数组（可选）' },
      { name: 'feedback', in: 'body', desc: '仅续开发：review_id、updated_ms、base_version、project_updated_ms、fix_version' },
    ],
    note: '需要 plugin.publish 或 plugin.write；异步执行，返回 job_id 与 stages；生成阶段缺少关键需求时终止本轮为 needs_confirmation，后续阶段未执行；写审计 plugin.ide.pipeline 并记录阶段事件',
    curl: `curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' -d '{"intent":"日志查看插件","devid":"d843aee615cd","agent":"dsh","publish":true}' "$RT/api/v1/plugin-ide/projects/1/pipeline"`,
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/projects/:id/pipeline', minRole: 'operator',
    summary: '查询项目最近的智能开发流水线作业列表',
    params: [
      { name: 'id', in: 'path', desc: '项目 ID' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 10' },
    ],
    note: '仅项目所有者或 plugin.write/超管可读',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/projects/1/pipeline?page=1&page_size=10"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/evaluations', minRole: 'manager',
    summary: '从固定人工基准启动盲测开发作业',
    params: [
      { name: 'benchmark', in: 'body', desc: '当前支持 sysinfo-storage-1.3.19-v1' },
      { name: 'devid', in: 'body', desc: '目标设备 ID，必须固定' },
      { name: 'agent', in: 'body', desc: '编程 Agent 类型，必须固定' },
      { name: 'model', in: 'body', desc: '模型，必须固定' },
      { name: 'mode', in: 'body', desc: '工作模式，必须固定' },
      { name: 'permission_mode', in: 'body', desc: '执行权限，必须固定' },
      { name: 'prompt_versions', in: 'body', desc: '可选的阶段提示词 {id,sha256} 选择；入队时固定正文' },
    ],
    note: '自动创建只读评测项目，固定提示词快照，运行 generate/skeleton/develop/verify/compile/package/evaluation；evaluation 由 Relay 隔离 runner 执行并将结构化报告写入数据库，禁止发布、部署和手工改写',
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/pipeline/:job_id/feedback-publish', minRole: 'manager',
    summary: '确认问题回归后提交已验证的反馈迭代候选包',
    params: [
      { name: 'job_id', in: 'path', desc: '已成功的反馈迭代作业' },
      { name: 'verification', in: 'body', desc: '维护者已执行的回归步骤与结果' },
      { name: 'changelog', in: 'body', desc: '版本更新说明' },
    ],
    note: '校验作业绑定候选包，按现有审核规则入库；发布后原评论显示修复版本',
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/pipeline/:job_id/artifact', minRole: 'operator',
    summary: '下载已完成流水线的作业绑定插件包',
    params: [{ name: 'job_id', in: 'path', desc: '已成功完成 package 阶段的作业 ID' }],
    note: '仅作业所有者或 plugin.write/超管可读；服务端核对路径、字节数和 SHA-256 后返回',
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/pipeline', minRole: 'operator',
    summary: '跨项目查询智能开发流水线任务（可按状态/设备筛选）',
    params: [
      { name: 'status', in: 'query', desc: '状态筛选：queued/running/succeeded/failed/cancelled' },
      { name: 'devid', in: 'query', desc: '目标设备 ID' },
      { name: 'project_id', in: 'query', desc: '项目 ID' },
      { name: 'page', in: 'query', desc: '页码，默认 1' },
      { name: 'page_size', in: 'query', desc: '每页条数，默认 10' },
    ],
    note: '仅返回当前账号可见的作业；超管/plugin.write 可查看全部作业',
  },
  {
    group: 'plugin', method: 'GET', path: '/api/v1/plugin-ide/pipeline/:job_id', minRole: 'operator',
    summary: '查询智能开发流水线作业详情（阶段状态、详情与产物）',
    params: [{ name: 'job_id', in: 'path', desc: '流水线作业 ID' }],
    note: '返回 status/stage/target/stages/result/error/timestamps；仅作业所有者或 plugin.write/超管可读',
    curl: `curl -sS -H "Authorization: Bearer $ATK" "$RT/api/v1/plugin-ide/pipeline/1"`,
  },
  {
    group: 'plugin', method: 'POST', path: '/api/v1/plugin-ide/pipeline/:job_id/cancel', minRole: 'manager',
    summary: '取消进行中的智能开发流水线作业',
    params: [{ name: 'job_id', in: 'path', desc: '流水线作业 ID' }],
    note: '仅作业所有者或 plugin.write/超管可操作；终态作业不可取消；写审计 plugin.ide.pipeline.cancel',
  },
]

// API Token 无法使用的接口（仅账号会话可用），用于文档中的「不可用能力」说明
export const ATK_UNAVAILABLE = [
  'GET/POST/PUT/DELETE /api/v1/admin-tokens* —— API Token 不能管理 Token（403）',
  'POST /api/v1/login、/api/v1/logout、/api/v1/setup* —— 仅网页会话/初始化',
]

export const ERRORS = [
  ['401', '未认证 / Token 停用、吊销、过期 / 归属账号停用'],
  ['403', '缺少对应资源权限，或设备不在授权范围内'],
  ['404', '设备离线、文件不存在、任务不存在'],
  ['409', '分片 offset 不匹配、目标文件冲突'],
  ['413', '超过 file.max_upload_mb / file.max_edit_mb'],
  ['504', '设备未在超时时间内应答'],
]

