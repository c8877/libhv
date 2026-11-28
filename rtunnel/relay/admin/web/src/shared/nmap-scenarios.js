// 局域网 → nmap 场景定义。
//
// 只放「界面上怎么调」，真正的参数校验与 argv 拼装由设备端 common/nmap_run.cpp 做，
// 这里的 preview 只用于展示（结果里返回的 command 才是实际执行的）。

export const SCRIPT_GROUPS = [
  { value: 'default', label: 'default', hint: '常规信息' },
  { value: 'safe', label: 'safe', hint: '不破坏目标' },
  { value: 'discovery', label: 'discovery', hint: '发现服务' },
  { value: 'version', label: 'version', hint: '版本细节' },
  { value: 'vuln', label: 'vuln', hint: '漏洞探测' },
  { value: 'auth', label: 'auth', hint: '认证相关' },
  { value: 'brute', label: 'brute', hint: '口令猜解' },
  { value: 'broadcast', label: 'broadcast', hint: '广播发现' },
  { value: 'exploit', label: 'exploit', hint: '利用脚本' },
]

const portModeFields = [
  {
    key: 'port_mode', type: 'radio', label: '端口范围', def: 'top',
    options: [
      { value: 'top', label: '常用端口' },
      { value: 'list', label: '指定端口' },
    ],
  },
  {
    key: 'top_ports', type: 'select', label: '常用端口数', def: 1000,
    options: [
      { value: 100, label: 'Top 100（最快）' },
      { value: 1000, label: 'Top 1000（默认）' },
      { value: 5000, label: 'Top 5000（慢）' },
    ],
    showIf: (f) => f.port_mode !== 'list',
  },
  {
    key: 'port_list', type: 'input', label: '端口列表', def: '22,80,443',
    placeholder: '22,80,1-1024',
    rule: [
      { required: true, message: '填端口或范围', trigger: 'blur' },
      { pattern: /^[0-9,\-\s]+$/, message: '只允许数字、逗号和 -', trigger: 'blur' },
    ],
    showIf: (f) => f.port_mode === 'list',
  },
]

const timingField = {
  key: 'timing', type: 'slider', label: '时序 -T', def: 4, min: 0, max: 5, step: 1,
  marks: { 0: '0', 2: '2', 4: '4', 5: '5' },
  hint: '越大越快，也越容易被防火墙记录',
}

const retriesField = {
  key: 'max_retries', type: 'slider', label: '重试次数', def: 2, min: 0, max: 5, step: 1,
  showStops: true,
}

const hostTimeoutField = {
  key: 'host_timeout_s', type: 'select', label: '单主机超时', def: 0,
  options: [
    { value: 0, label: '不限制' },
    { value: 10, label: '10 秒' },
    { value: 30, label: '30 秒' },
    { value: 60, label: '60 秒' },
    { value: 120, label: '120 秒' },
  ],
}

const excludeField = {
  key: 'exclude', type: 'input', label: '排除地址', def: '',
  placeholder: '10.0.0.1,10.0.0.2/32',
  rule: [{ pattern: /^[0-9.,/\s\-]*$/, message: '只填私有 IPv4 或网段', trigger: 'blur' }],
  hint: '多个用逗号分隔，只接受私有地址',
}

const skipPingField = {
  key: 'skip_ping', type: 'switch', label: '跳过主机发现', def: true,
  hint: '即 -Pn；屏蔽 ICMP 的主机也能扫到',
}

const noDnsField = {
  key: 'no_dns', type: 'switch', label: '跳过 DNS 解析', def: true,
  hint: '即 -n；更快，结果里没有反查域名',
}

const reasonField = {
  key: 'reason', type: 'switch', label: '显示判定原因', def: true,
  hint: '即 --reason；说明端口为什么是 open / filtered',
}

const openOnlyField = {
  key: 'open_only', type: 'switch', label: '只看开放端口', def: true,
  hint: '关闭后表格里也会出现 closed / filtered',
}

const scanTypeField = {
  key: 'scan_type', type: 'radio', label: '扫描方式', def: 'connect',
  options: [
    { value: 'connect', label: 'TCP connect' },
    { value: 'syn', label: 'SYN（需 root）' },
  ],
}

export const SCENARIOS = [
  {
    id: 'discover',
    label: '主机发现',
    hint: '只找在线主机，不扫端口。先摸清网段里有什么。',
    timeout: 60,
    fields: [
      {
        key: 'discovery_method', type: 'select', label: '探测方式', def: 'default',
        options: [
          { value: 'default', label: '默认（ARP + ICMP + TCP）' },
          { value: 'icmp', label: '仅 ICMP echo' },
          { value: 'tcp', label: 'TCP SYN 22/80/443' },
          { value: 'arp', label: '仅 ARP（同网段）' },
        ],
        hint: '本网段默认走 ARP，跨网段用 ICMP/TCP',
      },
      timingField,
      retriesField,
      noDnsField,
      reasonField,
      excludeField,
    ],
  },
  {
    id: 'ports',
    label: '端口扫描',
    hint: '找开放端口。先用 Top 1000，再对重点主机做服务识别。',
    timeout: 180,
    fields: [
      scanTypeField,
      ...portModeFields,
      openOnlyField,
      skipPingField,
      timingField,
      retriesField,
      hostTimeoutField,
      noDnsField,
      reasonField,
      excludeField,
    ],
  },
  {
    id: 'service',
    label: '服务识别',
    hint: '在开放端口上探测服务与版本，比端口扫描慢。',
    timeout: 240,
    fields: [
      scanTypeField,
      ...portModeFields,
      {
        key: 'version_intensity', type: 'slider', label: '版本强度', def: 7, min: 0, max: 9, step: 1,
        marks: { 0: '0', 2: '2', 5: '5', 7: '7', 9: '9' },
        hint: '9 最全也最慢；7 是 nmap 默认',
      },
      openOnlyField,
      skipPingField,
      timingField,
      retriesField,
      hostTimeoutField,
      excludeField,
    ],
  },
  {
    id: 'os',
    label: '系统识别',
    hint: '根据 TCP/IP 指纹猜操作系统，需要 root，目标要有开/闭端口。',
    timeout: 180,
    fields: [
      scanTypeField,
      ...portModeFields,
      {
        key: 'os_guess', type: 'switch', label: '激进系统猜测', def: true,
        hint: '即 --osscan-guess；指纹不完整时也给出最可能的系统',
      },
      skipPingField,
      timingField,
      retriesField,
      excludeField,
    ],
  },
  {
    id: 'scripts',
    label: '脚本扫描',
    hint: 'NSE 脚本取服务细节。最慢，vuln/exploit 可能触发告警。',
    timeout: 300,
    fields: [
      {
        key: 'script_groups', type: 'checkbox-group', label: '脚本分类', def: ['default'],
        options: SCRIPT_GROUPS,
        span: 'full',
        hint: '按需勾选；vuln / exploit / brute 只在内网授权范围使用',
      },
      {
        key: 'script_names', type: 'input', label: '脚本名', def: '',
        placeholder: 'http-title,ssh-hostkey,http-*',
        rule: [{ pattern: /^[A-Za-z0-9_.\-*,\s]*$/, message: '只允许字母、数字、_ . - * 和逗号', trigger: 'blur' }],
        hint: '可留空；支持 http-* 这样的通配',
      },
      {
        key: 'script_args', type: 'input', label: '脚本参数', def: '',
        placeholder: '可选，如 user=admin,pass=123',
        rule: [{ pattern: /^[A-Za-z0-9_.=,:/\-@ ]*$/, message: '参数里有不允许的字符', trigger: 'blur' }],
      },
      ...portModeFields,
      scanTypeField,
      skipPingField,
      timingField,
      hostTimeoutField,
      excludeField,
    ],
  },
  {
    id: 'intense',
    label: '综合扫描',
    hint: '版本 + 系统 + 默认脚本 + 路由追踪，信息最全也最慢。',
    timeout: 300,
    fields: [
      ...portModeFields,
      {
        key: 'os_guess', type: 'switch', label: '激进系统猜测', def: true,
      },
      {
        key: 'traceroute', type: 'switch', label: '路由追踪', def: true,
        hint: '即 --traceroute',
      },
      skipPingField,
      timingField,
      retriesField,
      hostTimeoutField,
      excludeField,
    ],
  },
  {
    id: 'custom',
    label: '自定义',
    hint: '所有开关自己组合。出问题先降时序、减端口、加超时。',
    timeout: 300,
    fields: [
      {
        key: 'scan_type', type: 'radio', label: '扫描方式', def: 'connect',
        options: [
          { value: 'connect', label: 'TCP connect' },
          { value: 'syn', label: 'SYN（需 root）' },
          { value: 'udp', label: 'UDP（很慢）' },
        ],
      },
      ...portModeFields,
      { key: 'version', type: 'switch', label: '服务版本 -sV', def: true },
      {
        key: 'version_intensity', type: 'slider', label: '版本强度', def: 7, min: 0, max: 9, step: 1,
        marks: { 0: '0', 5: '5', 9: '9' }, showIf: (f) => f.version,
      },
      { key: 'os_scan', type: 'switch', label: '系统识别 -O', def: false },
      {
        key: 'os_guess', type: 'switch', label: '激进系统猜测', def: false,
        showIf: (f) => f.os_scan,
      },
      { key: 'traceroute', type: 'switch', label: '路由追踪', def: false },
      openOnlyField,
      skipPingField,
      noDnsField,
      reasonField,
      {
        key: 'script_groups', type: 'checkbox-group', label: '脚本分类', def: [],
        options: SCRIPT_GROUPS, span: 'full',
      },
      {
        key: 'script_names', type: 'input', label: '脚本名', def: '',
        placeholder: 'http-title,ssh-hostkey',
        rule: [{ pattern: /^[A-Za-z0-9_.\-*,\s]*$/, message: '只允许字母、数字、_ . - * 和逗号', trigger: 'blur' }],
      },
      {
        key: 'script_args', type: 'input', label: '脚本参数', def: '',
        rule: [{ pattern: /^[A-Za-z0-9_.=,:/\-@ ]*$/, message: '参数里有不允许的字符', trigger: 'blur' }],
      },
      timingField,
      retriesField,
      hostTimeoutField,
      {
        key: 'min_rate', type: 'number', label: '最小速率', def: 0, min: 0, max: 100000, step: 50,
        hint: '包/秒，0 表示不限制',
      },
      {
        key: 'max_rate', type: 'number', label: '最大速率', def: 0, min: 0, max: 100000, step: 50,
        hint: '板子上建议 200-1000',
      },
      {
        key: 'timeout_s', type: 'slider', label: '总超时', def: 300, min: 30, max: 300, step: 30,
        marks: { 30: '30s', 120: '120s', 300: '300s' },
      },
      excludeField,
    ],
  },
]

export const SCENARIO_MAP = Object.fromEntries(SCENARIOS.map((s) => [s.id, s]))

export function defaultsFor(id) {
  const s = SCENARIO_MAP[id]
  if (!s) return {}
  const out = {}
  for (const f of s.fields) out[f.key] = Array.isArray(f.def) ? [...f.def] : f.def
  return out
}

function q(s) {
  if (/^[A-Za-z0-9_./:,@=*\-]+$/.test(s)) return s
  return "'" + String(s).replace(/'/g, "'\\''") + "'"
}

// 只用于界面预览；真正执行的命令在结果里（agent 返回 command）
export function buildPreview(id, f, target) {
  const a = ['nmap']
  const isDiscover = id === 'discover'
  a.push('-T' + f.timing)
  if (f.no_dns) a.push('-n')
  if (f.skip_ping && !isDiscover) a.push('-Pn')
  if (f.reason) a.push('--reason')
  if (!isDiscover && f.open_only) a.push('--open')
  if (f.max_retries > 0) a.push('--max-retries', String(f.max_retries))
  if (f.host_timeout_s > 0) a.push('--host-timeout', f.host_timeout_s + 's')
  if (f.exclude) a.push('--exclude', f.exclude)
  if (f.min_rate > 0) a.push('--min-rate', String(f.min_rate))
  if (f.max_rate > 0) a.push('--max-rate', String(f.max_rate))

  if (isDiscover) {
    a.push('-sn')
    if (f.discovery_method === 'icmp') a.push('-PE')
    else if (f.discovery_method === 'tcp') a.push('-PS22,80,443')
    else if (f.discovery_method === 'arp') a.push('-PR')
  } else {
    if (f.scan_type === 'syn') a.push('-sS')
    else if (f.scan_type === 'udp') a.push('-sU')
    else a.push('-sT')
    if (f.port_mode === 'list') a.push('-p', f.port_list)
    else a.push('--top-ports', String(f.top_ports || 1000))
  }

  let version = !!f.version
  let os = !!f.os_scan
  let trace = !!f.traceroute
  let groups = [...(f.script_groups || [])]
  const names = (f.script_names || '').split(',').map((x) => x.trim()).filter(Boolean)
  if (id === 'service') version = true
  if (id === 'os') os = true
  if (id === 'intense') {
    version = true
    os = true
    trace = true
    if (!groups.length && !names.length) groups = ['default']
  }
  if (id === 'scripts' && !groups.length && !names.length) groups = ['default']
  if (version) a.push('-sV', '--version-intensity', String(f.version_intensity))
  if (os) {
    a.push('-O')
    if (f.os_guess) a.push('--osscan-guess')
  }
  if (trace) a.push('--traceroute')
  if (groups.length || names.length) {
    a.push('--script', [...groups, ...names].join(','))
    if (f.script_args) a.push('--script-args', f.script_args)
  }
  a.push(target || '<网段>')
  return a.map(q).join(' ')
}
