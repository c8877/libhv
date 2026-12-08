// 填表提示词库：把「表单 → 字段定义 + 提示词」放进 DB，页面只报 form_key。
//
// 为什么放 DB 而不是每个页面写死：同一个能力（按 URL/表单 id 取提示词）要覆盖几十张表单，
// 放代码里意味着每加一张表都要改后端、重新发版；放库里，新增/调优只是一行数据，
// 而且提示词可以按现场经验改，不用等发版。内置条目在 kFormSeeds 里，启动时补齐（不覆盖改动）。
#include "ai/ai_internal.hpp"

#include "core/api_reply.hpp"
#include "common/logging.hpp"

#include <mutex>
#include <sqlite3.h>
#include <string>

using nlohmann::json;

namespace {

struct FormSeed {
    const char* key;
    const char* page;
    const char* action;
    const char* route;
    const char* title;
    const char* prompt;
    const char* fields;
    const char* chips;
};

// fields 里的 key 必须和页面 v-model 上的字段名一致，apply 时按 key 直接写回表单。
// prompt 只写这张表独有的约束；通用规则（只输出 JSON、只能用给定 key）在 ai_assist 里。
const FormSeed kFormSeeds[] = {
    {
        "sysop.addr.add_addr",
        "sysop.addr", "add_addr", "#/agents/:devid",
        "网络 · 添加地址",
        R"TXT(给一个已在用的接口追加地址，不改默认路由、不改 DHCP。
- ifname 只能取自 context.interfaces 里已有的接口名，不要虚构。
- cidr 优先用该接口已有网段里的空闲地址，必须避开 context.neighbors、该接口现有 addresses 和网段网关。
- 这里不给网关和 DNS：它们属于「地址配置」表单，追加地址只加 IP。)TXT",
        R"TXT([{"key":"ifname","label":"接口","type":"text","hint":"context.interfaces 里的接口名","required":true},{"key":"cidr","label":"地址/前缀","type":"cidr","hint":"如 192.168.1.20/24","required":true}])TXT",
        R"TXT(["加到 eth0 同网段","用现有接口的网段给个空闲地址","避开邻居表和网关","用 DHCP 池外的高位地址","保留当前地址再加一个别名","选一个不容易冲突的地址","按已有网段补一个管理地址","给 eth1 加同网段地址","在 .200-.250 里挑一个","离网关远一点的地址"])TXT",
    },
    {
        "sysop.network.net_static",
        "sysop.network", "net_static", "#/agents/:devid",
        "网络 · 静态地址",
        R"TXT(改的是设备正在使用的接口的持久配置，可能切断管理通道。
- cidr 必须与该接口现有网段一致，避开 context.neighbors、现有 addresses 和网段网关。
- gateway 只在设备还没有默认路由（context.default_routes 为空）或用户明确要换默认路由时给；
  否则留空，避免抢掉另一条链路的默认路由。
- dns 优先沿用 context.nameservers；要换就换公共 DNS，最多两个。
- 若该接口承载管理通道（其地址与当前访问来源同网段），不要建议 rollback=0。
- 改的是在用接口的地址，每个方案的 risk 至少给 warn；不要给 normal。
- 多个方案之间 cidr 必须各不相同，不要重复同一个地址。)TXT",
        R"TXT([{"key":"cidr","label":"地址/前缀","type":"cidr","hint":"CIDR，如 192.168.1.20/24","required":true},{"key":"gateway","label":"网关","type":"ip","hint":"可留空"},{"key":"dns","label":"DNS","type":"dns","hint":"多个用空格分隔"},{"key":"rollback","label":"回滚窗口","type":"int","hint":"0-900 秒，0 表示不回滚"}])TXT",
        R"TXT(["同网段找个没被占用的地址","按现有配置补全网关和 DNS","避开 DHCP 池","只改地址，网关和 DNS 不动","网关沿用当前默认路由","DNS 用公共的","回滚窗口给 5 分钟","改成 DHCP 池外的高位地址","这是管理通道，回滚别关","换地址但保留原网关"])TXT",
    },
    {
        "sysop.network.net_dhcp",
        "sysop.network", "net_dhcp", "#/agents/:devid",
        "网络 · 改为 DHCP",
        R"TXT(接口改为 DHCP，地址由上游分配，这张表只有回滚窗口可填。
- 若该接口承载管理通道（地址或默认路由指向它），建议 120-300 秒。
- 否则可以建议 0（不回滚）。
- 在 summary 里说明地址将由上游下发，避免用户以为填的值会生效。)TXT",
        R"TXT([{"key":"rollback","label":"回滚窗口","type":"int","hint":"0-900 秒"}])TXT",
        R"TXT(["管理通道，窗口给长一点","不是管理通道，可以关掉回滚","回滚窗口 60 秒","回滚窗口 5 分钟","用默认回滚窗口","切换前留足时间","这是临时调试，回滚短一点","生产设备，回滚长一点","别自动回滚","按上次成功配置回滚"])TXT",
    },
    {
        "sysop.network.route_add",
        "sysop.network", "route_add", "#/agents/:devid",
        "网络 · 添加路由",
        R"TXT(添加的是临时路由，重启后失效。
- dst 是网段或 default；直连网段（与某接口地址同网段）不要给 via。
- dev 必须是 context.interfaces 里的接口名。
- dst=default 且已有默认路由时，必须在 warnings 里说明会替换现有默认路由；via 要落在 dev 的网段内。
- metric 可留空，只有同目标存在两条路由时才给具体值。)TXT",
        R"TXT([{"key":"dst","label":"目标","type":"text","hint":"default 或 10.0.0.0/8","required":true},{"key":"via","label":"网关","type":"ip","hint":"直连路由可留空"},{"key":"dev","label":"出口接口","type":"text","hint":"如 eth0"},{"key":"metric","label":"metric","type":"int","hint":"可留空"}])TXT",
        R"TXT(["加一条到 10.0.0.0/8 的内网路由","默认路由指到 eth1 的网关","走 eth0 的网关去 172.16.0.0/12","加到 192.168.0.0/16 的直连路由","给 eth1 加一条默认路由","内网走 eth1，其余走默认","metric 给 100 的备用路由","加一条测试网段的路由","上一跳用现有网关","只有一条出口，metric 留空"])TXT",
    },
    {
        "sysop.network.iface_rename",
        "sysop.network", "iface_rename", "#/agents/:devid",
        "网络 · 接口改名",
        R"TXT(重命名接口会影响依赖旧名字的防火墙、DHCP、路由和脚本。
- name 最长 15 字符，只能用小写字母、数字、- 和 _，不能与 context.interfaces 里其它接口重名。
- 优先给能表达用途的名字（lan0/wan0/dmz0），不要大写、空格或中文。
- 必须在 warnings 里提示：依赖旧名的配置要同步改，接口启用状态下改名可能失败。)TXT",
        R"TXT([{"key":"ifname","label":"原接口","type":"text","hint":"如 eth0","required":true},{"key":"name","label":"新名称","type":"text","hint":"最长 15 字符","required":true}])TXT",
        R"TXT(["按用途改名，如 lan0","把 eth1 改成 wan0","用位置命名，如 rack2-eth0","改成 mgmt0","按 VLAN 命名","按机房和端口命名","用业务名，如 plc-net","改成 uplink0","保持 eth 前缀只改编号","用简短的英文名"])TXT",
    },
    {
        "sysop.core.core_pattern",
        "sysop.core", "core_pattern", "#/agents/:devid",
        "崩溃转储设置",
        R"TXT(只在用户明确要改崩溃转储位置时给值。
- pattern 保留 %e（进程名）和 %p（pid），便于区分。
- 以 | 开头表示交给管道程序，必须写完整可执行路径，且只能建议 context 里确认存在的程序；不确定就不要用管道形式。
- 不要建议写到 /tmp 或会被 tmpfs 清理的位置。
- usesPid=true 只在内核较老、pattern 里没有 %p 时才有必要。)TXT",
        R"TXT([{"key":"pattern","label":"core_pattern","type":"text","hint":"如 core.%e.%p","required":true},{"key":"usesPid","label":"core_uses_pid","type":"bool","hint":"true/false"}])TXT",
        R"TXT(["写本地 core 文件","交给 systemd-coredump","按进程名分目录","文件名带 pid 和时间","只保留最近一次 core","写到 /var/crash","用 apport 接管","路径里带容器 id","不写 core，只记日志","用 %e-%p-%t 命名"])TXT",
    },
    {
        "sysop.rlimit.rlimit_set",
        "sysop.rlimit", "rlimit_set", "#/agents/:devid",
        "资源限制",
        R"TXT(只对目标进程当前实例生效，重启后恢复。
- 值只能是数字或 unlimited；soft 不能大于 hard。
- 提高 hard 需要 CAP_SYS_RESOURCE；没有 root 时只能降不能升，这种情况写进 warnings。
- 没有明确需求时优先把 soft 提到 hard，而不是两个都给 unlimited。)TXT",
        R"TXT([{"key":"soft","label":"软限制","type":"text","hint":"数字或 unlimited"},{"key":"hard","label":"硬限制","type":"text","hint":"数字或 unlimited"}])TXT",
        R"TXT(["软限制提到硬限制","两个都给 unlimited","nofile 给 65535","soft 给 1024，hard 给 4096","按当前进程上限给","只提高 soft，hard 不动","给 nproc 放宽","按服务推荐值给","保守一点，不要 unlimited","恢复默认限制"])TXT",
    },
    {
        "sysop.fw.fw_add",
        "sysop.fw", "fw_add", "#/agents/:devid",
        "防火墙 · 添加规则",
        R"TXT(添加一条防火墙规则，chain 必须取自 context.chains 里的 id（形如 table/chain）。
- spec 使用该后端的原生语法；只给最小必要的匹配和动作，不要建议 flush、删除整链或全量放行。
- 放行规则必须带来源限制（-s / ip saddr）；管理端口不要对 0.0.0.0/0 开放。
- 如果规则会切断当前管理通道（默认策略改 drop 且没放行 ssh/管理端口），写进 warnings。)TXT",
        R"TXT([{"key":"chain","label":"链","type":"text","hint":"context.chains 里的 id","required":true},{"key":"spec","label":"规则","type":"text","hint":"后端原生语法","required":true}])TXT",
        R"TXT(["放行 22 端口","只允许 192.168.1.0/24 访问管理端口","只允许内网访问 80/443","允许内网网段访问数据库端口","给监控机放行 9100","限制来源后放行 8080","只允许本机回环访问","放行 ICMP","按接口限制来源","加一条带来源的拒绝规则"])TXT",
    },
    {
        "sysop.diag.diag_cmd",
        "sysop.diag", "diag_cmd", "#/agents/:devid",
        "系统诊断 · 选命令",
        R"TXT(用户说不清该怎么查，你要选一个诊断命令并补参数。
- cmd 只能从 context.commands 里的 id 里选，不要编造命令。
- host 只在命令需要目标时给（ping/dns/tcp 探测），用 context 里出现过的地址或用户提到的地址。
- ifname 只在按接口取数时给，必须是 context.interfaces 里的接口名。
- lines 按信息量给 100-500，不要给极端值。
- summary 用一句话说清「先看什么、什么算正常」。)TXT",
        R"TXT([{"key":"cmd","label":"项目","type":"text","hint":"context.commands 里的 id","required":true},{"key":"host","label":"目标","type":"text","hint":"IP 或域名"},{"key":"ifname","label":"接口","type":"text","hint":"如 eth0"},{"key":"lines","label":"行数","type":"int","hint":"10-2000"}])TXT",
        R"TXT(["设备上不了外网，该看什么","DNS 解析慢","某个端口连不上","看默认路由对不对","看接口有没有丢包","看最近的内核日志","看系统负载和内存","看防火墙规则","看磁盘空间","看某个进程还在不在"])TXT",
    },
    {
        "sysop.diag.strace",
        "sysop.diag", "strace", "#/agents/:devid",
        "进程诊断 · strace",
        R"TXT(跟踪指定进程的系统调用，开销随调用量上升。
- pid 必须是 context.processes 里真实存在的进程号，不要猜。
- seconds 控制在 1-10；lines 200-400 足够定位。
- filter 用逗号分隔的 syscall 名（如 openat,connect,read），只在与问题相关时给；不确定就留空。
- 目标进程 CPU 很高或是关键服务时，在 warnings 里提示跟踪本身有开销。)TXT",
        R"TXT([{"key":"pid","label":"PID","type":"int","hint":"context.processes 里的 pid"},{"key":"seconds","label":"持续","type":"int","hint":"1-20 秒"},{"key":"lines","label":"行数","type":"int","hint":"20-800"},{"key":"filter","label":"syscall","type":"text","hint":"逗号分隔，留空=全部"}])TXT",
        R"TXT(["跟文件打开失败","看网络相关调用","跟 DNS 解析卡住","看进程为什么退出","跟配置读取失败","只跟 5 秒别影响业务","看信号处理","跟子进程创建","跟权限被拒","抓一次完整的启动过程"])TXT",
    },
    {
        "certs.manual.issue",
        "certs.manual", "issue", "#/certs",
        "证书 · 签发",
        R"TXT(签发一张证书。
- cn 与用途匹配：设备证书用 devid，服务端证书用访问用的域名；不要放空格或中文。
- days 默认 365；内网自用最长 3650；要兼容 iOS/macOS 时不超过 825。
- key_type 默认 ec（曲线 P-256）；只有对端明确不支持 ECDSA 时才用 rsa。
- rsa 时 key_bits 用 2048 或 4096，不要给 1024。
- SAN 不在这几个字段里，需在页面上手工确认：用 IP 访问就必须有 IP SAN。)TXT",
        R"TXT([{"key":"cn","label":"CN（主题名）","type":"text","hint":"devid 或域名","required":true},{"key":"days","label":"有效期","type":"int","hint":"天，365 / 825 / 3650"},{"key":"key_type","label":"密钥算法","type":"enum","hint":"ec 或 rsa"},{"key":"key_bits","label":"密钥长度","type":"int","hint":"rsa 用 2048/4096"}])TXT",
        R"TXT(["给这台设备签一张一年的证书","内网服务，兼容老设备用 RSA","签一张 90 天的短期证书","用设备 devid 当 CN","给域名签证书带 SAN","用 EC 密钥，体积小","内部 CA，签 10 年","给多个域名签一张","只签客户端证书","证书快到期，续一张"])TXT",
    },
    // ---------------------------------------------------------------- CSR 签名
    {
        "certs.csr.sign",
        "certs.csr", "sign", "#/certs",
        "证书 · CSR 签名",
        R"TXT(给设备侧生成的 CSR 签名。CSR 由设备生成，不要建议改写或重新生成它；
这张表只有「有效期」一个字段。
- days 只能是 1-3650 的整数。
- 先看 context.csr：cn 与 sans 说明这是什么身份。域名、对外服务 → 服务端证书，90 或 365 天；
  devid / PILE-xxxx / 纯主机名 → 设备证书，365 天；只有 IP SAN 时说明按地址访问，按设备处理。
- 要兼容 iOS/macOS 的 TLS 证书不超过 825 天；内部自用设备证书最长 3650。
- 用户明确说是临时联调就给 30 或 90。
- context.csr 为空说明还没粘 CSR：只按用户的话给，并在 summary 里提醒先粘上 CSR 再签。
- 不要建议 keyUsage / SAN / 密钥算法：这些已经写在 CSR 里，签名时以 CSR 为准。)TXT",
        R"TXT([{"key":"days","label":"有效期(天)","type":"int","min":1,"max":3650,"hint":"365 / 825 / 3650"}])TXT",
        R"TXT(["内网设备证书，签一年","公网服务，签 90 天","要兼容 iOS/macOS，不超过 825 天","内部自用，签 10 年","临时联调，30 天","证书快到期，续 365 天","测试环境，签 90 天","长期在线的网关，签 3 年","按公司规范签 365 天","先签短期，验证通过后再换长期"])TXT",
    },
    // ---------------------------------------------------------------- 自动处置规则
    {
        "playbooks.rule.edit",
        "playbooks", "edit", "#/playbooks",
        "告警规则 · 新建/编辑",
        R"TXT(写一条「事件触发的自动处置」规则。命令会在匹配的设备上按 argv 执行，不经过 shell。
- argvText 能确定就给（用户说「重启 agent」就是 systemctl / restart / rtunnel-agent 三行）；
  不确定服务名、或不想替用户下这种命令时留空，让用户自己填，并在 summary 里说明差哪一步。
  这条规则没有命令就保存不了，但给一条错命令比留空更糟。
- name 说清「什么事件 → 做什么」，例如「离线后重启 agent」。
- event 从 options 里选；只有用户明确说要匹配所有告警才用 *。
- devid_glob 默认 *；用户点名了设备就写成那台（或 dev* 这类前缀）。
- argvText 每行一段：第一行是可执行程序，后面是参数。不要写 sh -c、管道、重定向，这里没有 shell。
  设备上 rtunnel agent 的服务名就是 rtunnel-agent，用户没说具体服务名时用它（systemctl restart rtunnel-agent），
  不要写 <服务名> 这种占位符。argvText 是必填项，不能因为"不确定"留空。
  只给只读或低风险的命令（查看状态、重启单个服务）；清数据、改系统配置、关机重启这类不要主动给，
  用户要求时在 warnings 里写明后果。
- verifyText 是复核命令（exit_code=0 才算成功），能写就写，例如 systemctl is-active nginx。
- auto_apply 默认 false；改成 true 必须同时给 max_per_hour（>0），否则事件反复触发会无限执行。
- cooldown_s 按事件节奏给：上线/离线 300 左右，告警类 600 以上。)TXT",
        R"TXT([{"key":"name","label":"名称","type":"text","required":true,"hint":"什么事件 → 做什么"},{"key":"event","label":"触发事件","type":"enum","options":["device.online","device.offline","task.failed","cert.expiring","*"],"hint":"设备上线/离线、任务失败、证书将过期、任意告警"},{"key":"devid_glob","label":"设备匹配","type":"text","hint":"* 或 dev*、mp135"},{"key":"argvText","label":"命令","type":"argv","hint":"每行一段，如 systemctl / restart / rtunnel-agent"},{"key":"verifyText","label":"复核命令","type":"argv","hint":"每行一段；exit_code=0 才算成功"},{"key":"auto_apply","label":"自动执行","type":"bool","hint":"true=不用审批直接执行"},{"key":"cooldown_s","label":"冷却","type":"int","min":0,"max":86400,"hint":"秒，0=不冷却"},{"key":"max_per_hour","label":"每小时上限","type":"int","min":0,"max":1000,"hint":"次，0=不限；自动执行时必须 >0"},{"key":"note","label":"备注","type":"text","hint":"可选"}])TXT",
        R"TXT(["设备离线后自动重启 agent","证书快到期时发一条提醒","任务失败后重启 agent","设备上线后补一次配置","只对三号线的设备生效","关闭自动执行，只记录","每小时最多重启 3 次","冷却 10 分钟","重启后检查服务是否起来","先只匹配一台设备试运行"])TXT",
    },
    // ---------------------------------------------------------------- nmap（字段由场景动态给）
    {
        "device.nmap.scan",
        "device.nmap", "scan", "#/agents/:devid",
        "局域网 · nmap 参数",
        R"TXT(这是在设备上跑 nmap 的参数表单。fields 由当前场景（主机发现/端口扫描/服务识别/系统识别/脚本/综合/自定义）
动态给出，含义看每个字段的 label 和 hint。
- 只调 fields 里出现的参数；场景没有的参数不要凭空补。
- 目标在 context.target；exclude 只填用户点名的地址，不要替用户排除网关或管理机。
- timing 越大越快也越容易被记录：生产网段默认 3-4，用户说要隐蔽时才往下调。
- 脚本分类默认 default 或 safe；vuln 需要用户明确说要查漏洞；brute、exploit 不要主动给。
- scan_type 用 syn 需要设备上有 root（看 context.priv）。
- 一次扫不完就缩小范围（Top 100、限制端口），并在 summary 里说明预计耗时。)TXT",
        R"TXT([])TXT",
        R"TXT(["快速看一下这个网段里有哪些主机","只扫 Web 和数据库的常用端口","对这台做服务识别，看是什么版本","扫 1-1000 端口，别太慢","跳过 ping 直接扫端口","只列开放端口，不做识别","用 -T4 快速扫内网","排除网关和管理机","识别操作系统（需要 root）","对指定主机做完整扫描"])TXT",
    },
    // ---------------------------------------------------------------- 部署选项
    {
        "deploy.agent.options",
        "deploy", "options", "#/deploy",
        "部署 · 安装选项",
        R"TXT(给一台目标机装 rtunnel 组件时的安装选项。
- devid 是设备的唯一标识，可留空：留空时安装作业用目标机第一块网卡 MAC（去掉冒号）当 ID。
  用户没点名要起名时就留空，不要自己编；用户给了名字就原样用，小写字母/数字/._-，不要改写。
- allow 是设备侧允许被转发的端口，逗号分隔；只放用户提到的服务端口，默认 22。
- variant：目标机内存紧张、或用户要小包/不要本地页时用 lite，否则 web。
- prefix 留空用默认；只有用户指定安装目录时才给，且必须是绝对路径。
- no_units：context.probe.systemd 为 false（容器/临时目录）时才建议 true。
- admin_port 只在装 relay 且用户要求改管理端口时给。)TXT",
        R"TXT([{"key":"variant","label":"安装包","type":"enum","options":["web","lite"],"hint":"web 含设备本地页，lite 体积小"},{"key":"devid","label":"设备 ID","type":"text","required":true,"hint":"小写字母/数字/._-，1-64"},{"key":"allow","label":"允许端口","type":"list","hint":"逗号分隔，如 22,8080"},{"key":"admin_port","label":"管理端口","type":"int","min":1,"max":65535,"hint":"仅装 relay 时有意义"},{"key":"prefix","label":"安装目录","type":"text","hint":"留空用默认 /opt/rtunnel/<组件>"},{"key":"no_units","label":"只装文件","type":"bool","hint":"不接管 systemd"}])TXT",
        R"TXT(["这是一台工控机，装精简版，只开 22","装到 /data/rtunnel 下","装完整版，含设备本地页","只开 22 和 8080","用默认安装目录","容器里装，不接管 systemd","设备 ID 用位置命名","装 relay，管理端口改 9443","内存小，用 lite","先只装文件，稍后手动起"])TXT",
    },
    // ---------------------------------------------------------------- 中继地址
    {
        "relay.dict.add",
        "relay-list", "add", "#/relay-list",
        "中继地址 · 新增",
        R"TXT(往中继地址字典里加一条 relay 地址。
- host 来自用户给的地址；去掉协议头、路径和端口，端口写进 port（没说端口就是 18443）。
- context.existing 里已有的地址不要再加一遍。
- name 用「主 relay / 备 relay / 区域-用途」这类一眼能分清的短名；description 写用途或机房位置，没依据就留空。)TXT",
        R"TXT([{"key":"host","label":"地址","type":"text","required":true,"hint":"IP 或域名，不带端口和协议"},{"key":"port","label":"端口","type":"int","min":1,"max":65535,"hint":"默认 18443"},{"key":"name","label":"名称","type":"text","hint":"如 主 relay / 备 relay"},{"key":"description","label":"备注","type":"text","hint":"用途或机房位置"}])TXT",
        R"TXT(["把 10.0.0.3 加成备 relay","加一台机房 B 的 relay","用域名加 relay，端口默认","加一台 18443 端口的 relay","加主 relay，备注机房位置","加一台测试 relay","加 IPv6 地址的 relay","加同城灾备 relay","加一台只给三号线用的 relay","加端口 8443 的 relay"])TXT",
    },
    // ---------------------------------------------------------------- 经设备接入新主机
    {
        "lan.deploy.host",
        "lan", "deploy", "#/agents/:devid",
        "接入新主机 · 安装选项",
        R"TXT(经一台已接入的设备，把局域网里另一台主机接入 rtunnel。
- 只给 username、sudo、variant、allow；密码必须由用户自己填，绝对不要给。
- username 默认 root；用户说是普通用户登录时就用那个用户名，并把 sudo 设为 true（装服务和写 /opt 要提权）。
- allow 是新主机允许被转发的端口，默认 22；用户提到要访问的服务端口再加。
- variant：目标是嵌入式/内存小、或用户要小包时用 lite，否则 web。)TXT",
        R"TXT([{"key":"username","label":"SSH 用户","type":"text","hint":"默认 root"},{"key":"sudo","label":"sudo","type":"bool","hint":"需要 sudo 提权"},{"key":"variant","label":"安装包","type":"enum","options":["web","lite"],"hint":"web 含设备本地页，lite 体积小"},{"key":"allow","label":"允许端口","type":"list","hint":"逗号分隔，留空不开放"}])TXT",
        R"TXT(["用 ops 账号登录，装精简版","用 root 登录，装完整版","普通用户加 sudo","只开 22 端口","开 22 和 3389","目标内存小，用 lite","装到默认目录","用厂区管理员账号","只开 SSH，其他不开放","给临时主机装，先不接管服务"])TXT",
    },
    // ---------------------------------------------------------------- 字典
    {
        "dicts.ports.add",
        "dicts", "add_port", "#/dicts",
        "字典 · 新增端口",
        R"TXT(往端口字典里加一条。用户通常说的是服务名（「把 Modbus 加上」），要把它换成端口号。
- value 写端口或范围：单个端口如 502，范围如 8000-8100；一个服务只加一条，范围从小到大。
- name 用服务的通用名（Modbus TCP、RTSP），description 写一句用途或默认协议。
- 不确定端口号就不要给：在 summary 里说明「需要确认端口」，不要猜。context.existing 里已有的不再加。)TXT",
        R"TXT([{"key":"value","label":"端口","type":"text","required":true,"hint":"22 或 8000-8100"},{"key":"name","label":"名称","type":"text","hint":"服务通用名"},{"key":"description","label":"说明","type":"text","hint":"用途或协议"}])TXT",
        R"TXT(["把 Modbus TCP 加上","加一段临时端口 8000-8100","加 HTTPS 443","加 MQTT 1883","加 RTSP 554","加数据库 3306","加 Redis 6379","加一段监控端口 9100-9200","加 OPC UA 4840","加自定义服务端口"])TXT",
    },
    {
        "dicts.ttys.add",
        "dicts", "add_tty", "#/dicts",
        "字典 · 新增串口",
        R"TXT(往串口字典里加一条。
- value 是设备上的串口路径或通配：/dev/ttyS0、/dev/ttyUSB*、/dev/ttyAMA0；用户说了就用用户的，没说就别猜。
- name 写接的是什么（PLC / 电表 / 条码枪），description 写波特率等参数（用户给了才写）。)TXT",
        R"TXT([{"key":"value","label":"路径","type":"text","required":true,"hint":"/dev/ttyS0 或 ttyUSB*"},{"key":"name","label":"名称","type":"text","hint":"接的是什么设备"},{"key":"description","label":"说明","type":"text","hint":"波特率等"}])TXT",
        R"TXT(["把 USB 转串口加进来，接的是电表","加 /dev/ttyS0，接 PLC","加 /dev/ttyAMA0，树莓派串口","加 ttyUSB*，接多个设备","波特率 9600 的电表","波特率 115200 的 PLC","加 RS485 转换器","加调试串口","加条码枪串口","加一个预留串口"])TXT",
    },
    // ---------------------------------------------------------------- 账号 / 租户 / 令牌
    {
        "accounts.create",
        "accounts", "create", "#/accounts",
        "账号 · 新建",
        R"TXT(新建一个管理台登录账号。
- username 用小写字母/数字/._-，按「姓名拼音或工号」这类稳定写法；用户给了就逐字符照抄
  （ops-ro 不能写成 ops.ro 或 ops_ro），连字符、下划线、点都要保留。
  context.existing_usernames 里已有的不要重复。
- role：只看信息用 viewer；要执行操作用 operator；要管账号和配置用 manager。
  拿不准就给最小的 viewer，并在 summary 里说明可以再调高。
- 密码由用户自己设，不要给。)TXT",
        R"TXT([{"key":"username","label":"用户名","type":"text","required":true,"hint":"小写字母/数字/._-"},{"key":"role","label":"角色","type":"enum","options":["viewer","operator","manager"],"hint":"浏览者/操作员/管理员"}])TXT",
        R"TXT(["给巡检同事建一个只读账号","给运维建一个操作员账号","给管理员建一个 manager 账号","用户名用姓名拼音","用户名用工号","只读账号，最小权限","临时账号，先给 viewer","给外包建一个受限账号","按岗位起名，如 ops01","建一个只用来查看的账号"])TXT",
    },
    {
        "tenants.create",
        "tenants", "create", "#/tenants",
        "租户 · 新建",
        R"TXT(新建一个租户（一组账号/设备/配额的隔离单元）。
- name 用客户或产线的简称，2-32 个字；context.existing 里已有的不要重复。
- note 写一句用途或联系人角色，不写具体姓名电话。)TXT",
        R"TXT([{"key":"name","label":"名称","type":"text","required":true,"hint":"客户或产线简称"},{"key":"note","label":"备注","type":"text","hint":"用途"}])TXT",
        R"TXT(["给三号线单独建一个租户","给客户 A 建一个租户","按产线建租户","按厂区建租户","给测试环境建租户","租户名用客户简称","给外包团队建租户","按项目建租户","备注写用途","建一个临时租户"])TXT",
    },
    {
        "tokens.create",
        "tokens", "create", "#/tokens",
        "API Token · 新建",
        R"TXT(给脚本或外部系统签一个管理 API 令牌。
- name 写用途或来源（构建机 / 监控采集 / 巡检脚本）。
- expires_in_days 从 options 里选：临时联调 7，常用 30，长期 90；只有用户明确说要永久时才用 0。
- 令牌本身和权限由页面后续步骤决定，这里只填这两项。)TXT",
        R"TXT([{"key":"name","label":"名称","type":"text","required":true,"hint":"用途或来源"},{"key":"expires_in_days","label":"有效期","type":"int","options":[0,7,30,90,365],"hint":"天；0=永久"}])TXT",
        R"TXT(["给监控采集用一个，一个月后过期","给构建机用一个，90 天","给巡检脚本用，30 天","临时联调，7 天过期","长期集成，一年","给 CI 用，30 天","给告警系统用，90 天","只读用途的令牌","一次性令牌，7 天","给外部系统对接，90 天"])TXT",
    },
    {
        "access.account.create",
        "access", "create_account", "#/access",
        "接入账号 · 新建",
        R"TXT(新建一个接入账号（客户端 --user 用的身份）。
- username 用小写字母/数字/._-，一般是「设备或系统名-用途」；用户给了就原样用。
  context.existing_usernames 里已有的不要重复。
- display_name 写中文展示名，note 写一句用途；没依据就留空。)TXT",
        R"TXT([{"key":"username","label":"用户名","type":"text","required":true,"hint":"与客户端 --user 一致"},{"key":"display_name","label":"展示名","type":"text","hint":"可选"},{"key":"note","label":"备注","type":"text","hint":"可选"}])TXT",
        R"TXT(["给厂区的网关建一个接入账号","给三号线的 PLC 建账号","给测试设备建账号","用户名用 devid","用户名用位置-用途","给外包设备建账号","给临时设备建账号","给客户设备建账号","展示名写中文","备注写设备位置"])TXT",
    },
    {
        "access.token.create",
        "access", "create_token", "#/access",
        "接入 Token · 新建",
        R"TXT(给一个接入账号新建一枚接入 Token。
- name 写用途（构建机 / 巡检）。
- expires_in_days 从 options 里选，默认 30；只有用户明确说要永久才用 0。
- quota_gb：用户说了流量上限才给（GB，0=不限），周期默认 monthly。)TXT",
        R"TXT([{"key":"name","label":"名称","type":"text","required":true,"hint":"用途"},{"key":"expires_in_days","label":"有效期","type":"int","options":[0,7,30,90,365],"hint":"天；0=永久"},{"key":"quota_gb","label":"流量配额","type":"text","hint":"GB，0=不限"},{"key":"quota_period","label":"周期","type":"enum","options":["monthly","daily","total"],"hint":"每月/每日/总量"}])TXT",
        R"TXT(["给巡检脚本用，每月 10G","给构建机用，不限流量","临时联调，7 天","给监控用，每天 1G","长期使用，一年","只给 30 天","总量 100G 的令牌","给现场调试用，7 天","给第三方对接，每月 50G","不限流量，90 天"])TXT",
    },
    {
        "agents.rename",
        "agents", "rename", "#/agents",
        "设备 · 命名",
        R"TXT(给设备起一个展示名。名字要一眼看出位置或用途（三号线-PLC01 / 机房网关），
保留用户给的名字不改写；context 里有型号或系统时可以参考，没有就不要编。最长 64 字。)TXT",
        R"TXT([{"key":"name","label":"命名","type":"text","required":true,"hint":"位置或用途"}])TXT",
        R"TXT(["这是三号线的 PLC","这是机房网关","按位置命名","按用途命名","用「产线-设备」格式","用「机房-机柜」格式","改成中文展示名","用设备型号命名","用资产编号命名","保持简短，一眼能认出"])TXT",
    },
};

// 字段级提示词：点单个 ✦ 时只用这一段，不再套整表提示词（两者关注点不一样：
// 整表要讲字段之间的取舍，单字段只讲这个值怎么定）。
// 内置默认按字段类型生成，少数高风险字段单独写死；两者都会落进 ai_form_prompts.field_prompts，
// 用户可以在「填表提示词」页逐字段改。
struct FieldPromptOverride {
    const char* form;
    const char* field;
    const char* text;
};

const FieldPromptOverride kFieldPromptOverrides[] = {
    {"sysop.network.net_static", "cidr",
     "在这个接口现有网段里选一个没被占用的地址：避开 context.neighbors、接口已有 addresses 和默认网关；"
     "没有邻居表时优先给 DHCP 池外的 .200-.250 段。"},
    {"sysop.network.net_static", "gateway",
     "只有这个接口本来就是默认路由出口（context.default_routes 里 dev 与它一致）时才给网关，"
     "否则留空，别抢默认路由。"},
    {"sysop.addr.add_addr", "cidr",
     "沿用该接口已有网段，避开接口已有地址与邻居表里的地址；不要换网段。"},
    {"sysop.fw.fw_add", "spec",
     "一条可以追加的规则串：放行必须带 -s 来源，不能 flush、不能整链替换、不能对 0.0.0.0/0 放行。"},
    {"sysop.rlimit.rlimit_set", "soft",
     "不超过 hard 的数值；只有用户明确说要无限才用 unlimited。"},
    {"sysop.rlimit.rlimit_set", "hard",
     "必须大于或等于 soft；不要主动放大到 unlimited。"},
    {"sysop.diag.strace", "pid",
     "只能从 context.processes 里选一个真实存在的 pid；看不到进程就留空让用户自己选。"},
    {"sysop.core.core_pattern", "pattern",
     "绝对路径模板，可用 %e（进程名）、%p（pid）、%t（时间）；不要含空格和管道。"},
    {"certs.manual.issue", "cn",
     "设备证书用 devid，服务端证书用访问用的域名；只能字母/数字/._-，不要空格或中文。"},
    {"certs.manual.issue", "days",
     "默认 365；要兼容 iOS/macOS 就不超过 825；内网自用最长 3650。"},
    {"certs.csr.sign", "days",
     "按 context.csr 的身份定：设备证书 365；服务端证书 90 或 365（要兼容 iOS/macOS 不超过 825）；"
     "内部自用最长 3650；临时联调 30 或 90。还没粘 CSR 时按用户的话给，并提醒先粘 CSR。"},
    {"playbooks.rule.edit", "argvText",
     "每行一段，第一行是程序：例如 systemctl / restart / rtunnel-agent。不经过 shell，不要管道和重定向；"
     "不确定就留空，让用户自己写。"},
    {"deploy.agent.options", "variant",
     "目标是嵌入式、内存小，或用户要小包时用 lite，否则 web。"},
    {"deploy.agent.options", "no_units",
     "context.probe.systemd 为 false（容器、临时目录、无 systemd）时给 true，否则 false。"},
};

json buildFieldPrompts(const FormSeed& s) {
    json fields = json::parse(s.fields, nullptr, false);
    json out = json::object();
    if (!fields.is_array()) return out;
    for (auto& f : fields) {
        std::string k = f.value("key", std::string());
        if (k.empty()) continue;
        std::string text;
        for (const auto& o : kFieldPromptOverrides) {
            if (k == o.field && std::string(s.key) == o.form) text = o.text;
        }
        if (text.empty()) {
            std::string label = f.value("label", k);
            std::string type = f.value("type", std::string("text"));
            bool req = f.value("required", false);
            text = "只给「" + label + "」这一个值。";
            if (type == "cidr" || type == "ip")
                text += "必须是合法的地址，取自 context 里已有的事实，不要编造网段或占用情况。";
            else if (type == "int") {
                text += "填整数";
                if (f.contains("min") && f["min"].is_number())
                    text += "，不小于 " + std::to_string(f["min"].get<long long>());
                if (f.contains("max") && f["max"].is_number())
                    text += "，不大于 " + std::to_string(f["max"].get<long long>());
                text += "；拿不准时给范围内最保守的那个值。";
            } else if (type == "bool")
                text += "给 true 或 false；没有明确依据就给 false。";
            else if (type == "enum") {
                text += "只能从这些里选：";
                if (f.contains("options") && f["options"].is_array()) {
                    bool first = true;
                    for (auto& o : f["options"]) {
                        if (o.is_string()) text += (first ? "" : " / ") + o.get<std::string>();
                        else if (o.is_number_integer()) text += (first ? "" : " / ") + std::to_string(o.get<long long>());
                        first = false;
                    }
                }
                text += "；拿不准就选最保守的那个。";
            } else if (type == "list")
                text += "逗号分隔，只放用户明确提到的项。";
            else if (type == "argv")
                text += "每行一段（程序 + 参数），不经过 shell，不要管道和重定向。";
            else
                text += "按 label 与 hint 的意思给，简短、可直接保存；没有依据就留空并在理由里说明。";
            if (req) text += "这是必填项，不能留空。";
        }
        out[k] = text;
    }
    return out;
}

const FormSeed* findSeed(const std::string& key) {
    for (const auto& s : kFormSeeds)
        if (key == s.key) return &s;
    return nullptr;
}

const char* kSelectCols =
    "SELECT form_key,page,action,route,title,prompt,fields,chips,enabled,builtin,updated_by,updated_ms,"
    "field_prompts FROM ai_form_prompts";

json rowJson(sqlite3_stmt* st) {
    auto text = [&](int i) {
        const unsigned char* p = sqlite3_column_text(st, i);
        return std::string(p ? (const char*)p : "");
    };
    json j;
    j["form_key"] = text(0);
    j["page"] = text(1);
    j["action"] = text(2);
    j["route"] = text(3);
    j["title"] = text(4);
    j["prompt"] = text(5);
    j["fields"] = json::parse(text(6), nullptr, false);
    if (!j["fields"].is_array()) j["fields"] = json::array();
    j["chips"] = json::parse(text(7), nullptr, false);
    if (!j["chips"].is_array()) j["chips"] = json::array();
    j["enabled"] = sqlite3_column_int(st, 8) != 0;
    j["builtin"] = sqlite3_column_int(st, 9) != 0;
    j["field_prompts"] = json::parse(text(12), nullptr, false);
    if (!j["field_prompts"].is_object()) j["field_prompts"] = json::object();
    j["updated_by"] = text(10);
    j["updated_ms"] = (long long)sqlite3_column_int64(st, 11);
    j["has_builtin"] = findSeed(j["form_key"].get<std::string>()) != nullptr;
    return j;
}

bool keyOk(const std::string& k) {
    if (k.empty() || k.size() > 96) return false;
    for (char c : k) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')
            continue;
        return false;
    }
    return true;
}

// 字段 key 跟着页面 v-model 走，允许驼峰（argvText / usesPid）
bool fieldKeyOk(const std::string& k) {
    if (k.empty() || k.size() > 40) return false;
    for (char c : k) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')
            continue;
        return false;
    }
    return true;
}

std::string clampText(std::string s, size_t max_bytes) {
    if (s.size() > max_bytes) {
        size_t n = max_bytes;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
        s = s.substr(0, n) + "…";
    }
    return s;
}

// fields/chips 收窄成合法 JSON 数组；非法就给空数组，不写坏数据进库
json normArray(const json& in, size_t max_items) {
    if (!in.is_array()) return json::array();
    json out = json::array();
    for (auto& x : in) {
        if (out.size() >= max_items) break;
        out.push_back(x);
    }
    return out;
}

void sendRows(const HttpContextPtr& ctx, const json& rows) {
    json resp;
    resp["ok"] = true;
    resp["rows"] = rows;
    ctx->send(resp.dump(-1, ' ', false, json::error_handler_t::replace));
}

}  // namespace

// 启动时补齐内置条目：已有行（包括用户改过的）不动
bool AdminDb::aiFormSeed(std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "INSERT OR IGNORE INTO ai_form_prompts"
        "(form_key,page,action,route,title,prompt,fields,chips,field_prompts,"
        "enabled,builtin,updated_by,updated_ms)"
        " VALUES(?,?,?,?,?,?,?,?,?,1,1,'builtin',0)";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    for (const auto& s : kFormSeeds) {
        sqlite3_bind_text(st, 1, s.key, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, s.page, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 3, s.action, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 4, s.route, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 5, s.title, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 6, s.prompt, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 7, s.fields, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 8, s.chips, -1, SQLITE_STATIC);
        std::string fps = buildFieldPrompts(s).dump();
        sqlite3_bind_text(st, 9, fps.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) != SQLITE_DONE) {
            err = sqlite3_errmsg(db_);
            sqlite3_finalize(st);
            return false;
        }
        sqlite3_reset(st);
        sqlite3_clear_bindings(st);
    }
    sqlite3_finalize(st);

    // 内置条目升级：用户没改过的行（updated_ms=0 且 builtin=1）跟着代码走，
    // 改了提示词、字段或新增了字段级提示词，重启即生效；用户改过的不动。
    sqlite3_stmt* up = nullptr;
    const char* usql =
        "UPDATE ai_form_prompts SET page=?,action=?,route=?,title=?,prompt=?,fields=?,chips=?,"
        "field_prompts=? WHERE form_key=? AND builtin=1 AND updated_ms=0";
    if (sqlite3_prepare_v2(db_, usql, -1, &up, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    for (const auto& s : kFormSeeds) {
        sqlite3_bind_text(up, 1, s.page, -1, SQLITE_STATIC);
        sqlite3_bind_text(up, 2, s.action, -1, SQLITE_STATIC);
        sqlite3_bind_text(up, 3, s.route, -1, SQLITE_STATIC);
        sqlite3_bind_text(up, 4, s.title, -1, SQLITE_STATIC);
        sqlite3_bind_text(up, 5, s.prompt, -1, SQLITE_STATIC);
        sqlite3_bind_text(up, 6, s.fields, -1, SQLITE_STATIC);
        sqlite3_bind_text(up, 7, s.chips, -1, SQLITE_STATIC);
        std::string fps = buildFieldPrompts(s).dump();
        sqlite3_bind_text(up, 8, fps.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(up, 9, s.key, -1, SQLITE_STATIC);
        if (sqlite3_step(up) != SQLITE_DONE) {
            err = sqlite3_errmsg(db_);
            sqlite3_finalize(up);
            return false;
        }
        sqlite3_reset(up);
        sqlite3_clear_bindings(up);
    }
    sqlite3_finalize(up);
    return true;
}

bool AdminDb::aiFormList(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "SELECT f.form_key,f.page,f.action,f.route,f.title,f.prompt,f.fields,f.chips,"
        "f.enabled,f.builtin,f.updated_by,f.updated_ms,f.field_prompts,"
        " (SELECT COUNT(*) FROM ai_assist_log l WHERE l.form_key=f.form_key AND l.created_ms>=?),"
        " (SELECT COUNT(*) FROM ai_assist_log l WHERE l.form_key=f.form_key AND l.adopted_ms>0"
        "  AND l.created_ms>=?),"
        " (SELECT COUNT(*) FROM ai_assist_log l WHERE l.form_key=f.form_key AND l.checked_ms>0"
        "  AND l.created_ms>=?),"
        " (SELECT COUNT(*) FROM ai_assist_log l WHERE l.form_key=f.form_key AND l.checked_ms>0"
        "  AND l.changed<>'' AND l.created_ms>=?)"
        " FROM ai_form_prompts f ORDER BY f.page,f.action,f.form_key";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    const long long since = AdminDb::nowMs() - 30LL * 24 * 3600 * 1000;
    sqlite3_bind_int64(st, 1, since);
    sqlite3_bind_int64(st, 2, since);
    sqlite3_bind_int64(st, 3, since);
    sqlite3_bind_int64(st, 4, since);
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j = rowJson(st);
        j["assist_count"] = sqlite3_column_int64(st, 13);
        j["adopt_count"] = sqlite3_column_int64(st, 14);
        j["submit_count"] = sqlite3_column_int64(st, 15);
        j["edited_count"] = sqlite3_column_int64(st, 16);
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::aiFormGet(const std::string& form_key, std::string& json_out) {
    if (form_key.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    std::string sql = std::string(kSelectCols) + " WHERE form_key=?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    bool found = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        json_out = rowJson(st).dump();
        found = true;
    }
    sqlite3_finalize(st);
    return found;
}

bool AdminDb::aiFormUpsert(const std::string& form_key, const std::string& page,
                           const std::string& action, const std::string& route,
                           const std::string& title, const std::string& prompt,
                           const std::string& fields_json, const std::string& chips_json,
                           const std::string& field_prompts_json, bool enabled, bool builtin,
                           const std::string& who, std::string& err) {
    if (!keyOk(form_key)) {
        err = "form_key 只能是 a-z 0-9 . _ -，长度 1-96";
        return false;
    }
    // 先留上一版：改坏了能看出改之前是什么
    {
        std::string prev;
        if (aiFormGet(form_key, prev)) {
            json pj = json::parse(prev, nullptr, false);
            if (pj.is_object())
                aiFormVersionAdd(form_key, pj.value("title", std::string()),
                                 pj.value("prompt", std::string()), pj["fields"].dump(),
                                 pj["chips"].dump(),
                                 (pj.contains("field_prompts") ? pj["field_prompts"].dump() : "{}"),
                                 pj.value("enabled", true),
                                 pj.value("updated_by", std::string("builtin")));
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "INSERT INTO ai_form_prompts(form_key,page,action,route,title,prompt,fields,chips,"
        "field_prompts,enabled,builtin,updated_by,updated_ms) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)"
        " ON CONFLICT(form_key) DO UPDATE SET page=excluded.page,action=excluded.action,"
        "route=excluded.route,title=excluded.title,prompt=excluded.prompt,"
        "fields=excluded.fields,chips=excluded.chips,field_prompts=excluded.field_prompts,"
        "enabled=excluded.enabled,"
        "builtin=excluded.builtin,updated_by=excluded.updated_by,updated_ms=excluded.updated_ms";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, page.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, action.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, route.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, prompt.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 7, fields_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 8, chips_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 9, field_prompts_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 10, enabled ? 1 : 0);
    sqlite3_bind_int(st, 11, builtin ? 1 : 0);
    sqlite3_bind_text(st, 12, who.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 13, AdminDb::nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (!ok) err = sqlite3_errmsg(db_);
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::aiFormDelete(const std::string& form_key) {
    if (form_key.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM ai_form_prompts WHERE form_key=?", -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

// ---------------------------------------------------------------- 供 /ai/assist 取提示词

json aiFormResolve(AdminDb& db, const std::string& form_key) {
    if (!keyOk(form_key)) return json::object();
    std::string out;
    if (!db.aiFormGet(form_key, out)) return json::object();
    json j = json::parse(out, nullptr, false);
    return j.is_object() ? j : json::object();
}

// ---------------------------------------------------------------- handler

void handleAiForms(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string out;
    if (!d.db->aiFormList(out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取提示词库失败");
        return;
    }
    json arr = json::parse(out, nullptr, false);
    sendRows(ctx, arr.is_array() ? arr : json::array());
}

void handleAiFormGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string key = ctx->param("key");
    json row = aiFormResolve(*d.db, key);
    if (row.empty()) {
        apiNotFound(ctx, "没有这个表单的提示词");
        return;
    }
    json resp;
    resp["ok"] = true;
    resp["data"] = row;
    ctx->send(resp.dump(-1, ' ', false, json::error_handler_t::replace));
}

void handleAiFormPut(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string who = currentActorLabel();
    if (who.empty()) who = actor.username.empty() ? "anonymous" : actor.username;
    std::string key = clampText(ctx->param("key"), 96);
    if (!keyOk(key)) {
        apiBad(ctx, "form_key 只能是 a-z 0-9 . _ -");
        return;
    }
    json req = reqBodyObj(ctx);
    json fields = normArray(req.contains("fields") ? req["fields"] : json::array(), 16);
    json chips = normArray(req.contains("chips") ? req["chips"] : json::array(), 6);
    for (auto& f : fields) {
        if (!f.is_object() || !fieldKeyOk(f.value("key", std::string()))) {
            apiBad(ctx, "fields 里每项都要有合法的 key（字母/数字/下划线）");
            return;
        }
    }

    std::string page = clampText(reqStr(req, "page"), 48);
    std::string action = clampText(reqStr(req, "action"), 32);
    std::string route = clampText(reqStr(req, "route"), 96);
    std::string title = clampText(reqStr(req, "title"), 48);
    std::string prompt = clampText(reqStr(req, "prompt"), 4000);

    // 字段级提示词：key 必须是本表声明过的字段，一段不超过 600 字。
    // 没传就按字段定义重新生成（自定义表保持为空，等用户自己写）。
    json fps = json::object();
    if (req.contains("field_prompts") && req["field_prompts"].is_object()) {
        for (auto it = req["field_prompts"].begin(); it != req["field_prompts"].end(); ++it) {
            if (!it.value().is_string()) continue;
            bool declared = false;
            for (auto& f : fields)
                if (f.value("key", std::string()) == it.key()) declared = true;
            if (!declared) {
                apiBad(ctx, "field_prompts 里的 key 不在 fields 里：" + it.key());
                return;
            }
            std::string t = it.value().get<std::string>();
            if (t.empty()) continue;
            fps[it.key()] = clampText(t, 600);
        }
    } else if (const FormSeed* s = findSeed(key)) {
        fps = buildFieldPrompts(*s);
    }

    std::string err;
    bool builtin = false;
    if (!d.db->aiFormUpsert(key, page, action, route, title, prompt, fields.dump(), chips.dump(),
                            fps.dump(), reqBool(req, "enabled", true), builtin, who, err)) {
        apiBad(ctx, err.empty() ? "保存失败" : err);
        return;
    }
    aiAudit(*d.audit, "ai:assistant|" + who, "ai.form.save", "ai_form", key, "ok",
            "fields=" + std::to_string(fields.size()) + " field_prompts=" + std::to_string(fps.size()),
            std::string());
    apiOk(ctx);
}

// 恢复内置：把代码里的默认值写回去；代码里没有的（自定义 key）直接删除
void handleAiFormReset(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string who = currentActorLabel();
    if (who.empty()) who = actor.username.empty() ? "anonymous" : actor.username;
    std::string key = clampText(ctx->param("key"), 96);
    const FormSeed* s = findSeed(key);
    std::string err;
    if (s) {
        if (!d.db->aiFormUpsert(s->key, s->page, s->action, s->route, s->title, s->prompt,
                                s->fields, s->chips, buildFieldPrompts(*s).dump(), true, true, who,
                                err)) {
            apiBad(ctx, err.empty() ? "恢复失败" : err);
            return;
        }
    } else if (!d.db->aiFormDelete(key)) {
        apiBad(ctx, "删除失败");
        return;
    }
    aiAudit(*d.audit, "ai:assistant|" + who, "ai.form.reset", "ai_form", key, "ok",
            s ? "restore builtin" : "delete custom", std::string());
    apiOk(ctx);
}

// ---------------------------------------------------------------- 改动历史 / 采纳记录

bool AdminDb::aiFormVersionAdd(const std::string& form_key, const std::string& title,
                               const std::string& prompt, const std::string& fields_json,
                               const std::string& chips_json, const std::string& field_prompts_json,
                               bool enabled, const std::string& who) {
    if (form_key.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO ai_form_versions(form_key,title,prompt,fields,chips,field_prompts,"
            "enabled,saved_by,saved_ms) VALUES(?,?,?,?,?,?,?,?,?)", -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, prompt.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, fields_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, chips_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, field_prompts_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 7, enabled ? 1 : 0);
    sqlite3_bind_text(st, 8, who.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 9, AdminDb::nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) return false;
    // 只留最近 10 版，别让历史无限长
    sqlite3_stmt* del = nullptr;
    if (sqlite3_prepare_v2(db_,
            "DELETE FROM ai_form_versions WHERE form_key=? AND id NOT IN"
            " (SELECT id FROM ai_form_versions WHERE form_key=? ORDER BY id DESC LIMIT 10)",
            -1, &del, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(del, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(del, 2, form_key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(del);
        sqlite3_finalize(del);
    }
    return true;
}

bool AdminDb::aiFormVersionList(const std::string& form_key, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT id,form_key,title,prompt,fields,chips,enabled,saved_by,saved_ms,field_prompts"
            " FROM ai_form_versions WHERE form_key=? ORDER BY id DESC LIMIT 10", -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        auto text = [&](int i) {
            const unsigned char* p = sqlite3_column_text(st, i);
            return std::string(p ? (const char*)p : "");
        };
        json j;
        j["id"] = (long long)sqlite3_column_int64(st, 0);
        j["form_key"] = text(1);
        j["title"] = text(2);
        j["prompt"] = text(3);
        j["fields"] = json::parse(text(4), nullptr, false);
        if (!j["fields"].is_array()) j["fields"] = json::array();
        j["chips"] = json::parse(text(5), nullptr, false);
        if (!j["chips"].is_array()) j["chips"] = json::array();
        j["enabled"] = sqlite3_column_int(st, 6) != 0;
        j["saved_by"] = text(7);
        j["saved_ms"] = (long long)sqlite3_column_int64(st, 8);
        j["field_prompts"] = json::parse(text(9), nullptr, false);
        if (!j["field_prompts"].is_object()) j["field_prompts"] = json::object();
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::aiFormVersionGet(long long id, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT id,form_key,title,prompt,fields,chips,enabled,saved_by,saved_ms"
            " FROM ai_form_versions WHERE id=?", -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bool found = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        auto text = [&](int i) {
            const unsigned char* p = sqlite3_column_text(st, i);
            return std::string(p ? (const char*)p : "");
        };
        json j;
        j["id"] = (long long)sqlite3_column_int64(st, 0);
        j["form_key"] = text(1);
        j["title"] = text(2);
        j["prompt"] = text(3);
        j["fields"] = json::parse(text(4), nullptr, false);
        if (!j["fields"].is_array()) j["fields"] = json::array();
        j["chips"] = json::parse(text(5), nullptr, false);
        if (!j["chips"].is_array()) j["chips"] = json::array();
        j["enabled"] = sqlite3_column_int(st, 6) != 0;
        j["saved_by"] = text(7);
        j["saved_ms"] = (long long)sqlite3_column_int64(st, 8);
        json_out = j.dump();
        found = true;
    }
    sqlite3_finalize(st);
    return found;
}

bool AdminDb::aiAssistLogAdd(const std::string& form_key, const std::string& subject,
                             const std::string& fields_json, const std::string& risk,
                             long long& out_id) {
    std::lock_guard<std::mutex> lk(mu_);
    // 顺手清 30 天前的记录：这张表只用来算采纳率，不需要长期留存
    sqlite3_stmt* del = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM ai_assist_log WHERE created_ms<?", -1, &del, nullptr) ==
        SQLITE_OK) {
        sqlite3_bind_int64(del, 1, AdminDb::nowMs() - 30LL * 24 * 3600 * 1000);
        sqlite3_step(del);
        sqlite3_finalize(del);
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO ai_assist_log(form_key,subject,fields,risk,created_ms,adopted_ms)"
            " VALUES(?,?,?,?,?,0)", -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, subject.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, fields_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, risk.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 5, AdminDb::nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (ok) out_id = sqlite3_last_insert_rowid(db_);
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::aiAssistEdited(long long id, const std::string& changed_json) {
    if (id <= 0) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // 同一份建议只回执一次，重复提交不重复计数
    if (sqlite3_prepare_v2(db_,
            "UPDATE ai_assist_log SET checked_ms=?,changed=? WHERE id=? AND checked_ms=0", -1, &st,
            nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, AdminDb::nowMs());
    sqlite3_bind_text(st, 2, changed_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::aiAssistAdopt(long long id, const std::string& subject) {
    if (id <= 0) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // 只记第一次采纳，重复点不重复计数
    if (sqlite3_prepare_v2(db_,
            "UPDATE ai_assist_log SET adopted_ms=? WHERE id=? AND adopted_ms=0", -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, AdminDb::nowMs());
    sqlite3_bind_int64(st, 2, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    (void)subject;
    return ok;
}

void handleAiFormVersions(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string key = clampText(ctx->param("key"), 96);
    if (!keyOk(key)) {
        apiBad(ctx, "form_key 不合法");
        return;
    }
    std::string out;
    if (!d.db->aiFormVersionList(key, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取改动历史失败");
        return;
    }
    json arr = json::parse(out, nullptr, false);
    sendRows(ctx, arr.is_array() ? arr : json::array());
}

// 把某一版写回当前提示词；历史本身不动（回滚也可再回滚）
void handleAiFormRestore(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string who = currentActorLabel();
    if (who.empty()) who = actor.username.empty() ? "anonymous" : actor.username;
    std::string key = clampText(ctx->param("key"), 96);
    long long vid = atoll(ctx->param("id").c_str());
    if (!keyOk(key) || vid <= 0) {
        apiBad(ctx, "参数不合法");
        return;
    }
    std::string out;
    if (!d.db->aiFormVersionGet(vid, out)) {
        apiNotFound(ctx, "没有这一版");
        return;
    }
    json v = json::parse(out, nullptr, false);
    if (!v.is_object() || v.value("form_key", std::string()) != key) {
        apiBad(ctx, "这一版不属于该表单");
        return;
    }
    // page/action/route 不随提示词改动，取当前行；表不存在时按 form_key 兜底
    json cur = aiFormResolve(*d.db, key);
    std::string page = cur.value("page", std::string());
    std::string action = cur.value("action", std::string());
    std::string route = cur.value("route", std::string());
    if (page.empty() && key.find('.') != std::string::npos) {
        page = key.substr(0, key.rfind('.'));
        action = key.substr(key.rfind('.') + 1);
    }
    std::string err;
    if (!d.db->aiFormUpsert(key, page, action, route, v.value("title", std::string()),
                            v.value("prompt", std::string()), v["fields"].dump(),
                            v["chips"].dump(),
                            (v.contains("field_prompts") ? v["field_prompts"].dump() : "{}"),
                            v.value("enabled", true), false, who, err)) {
        apiBad(ctx, err.empty() ? "回滚失败" : err);
        return;
    }
    aiAudit(*d.audit, "ai:assistant|" + who, "ai.form.restore", "ai_form", key, "ok",
            "version=" + std::to_string(vid), std::string());
    apiOk(ctx);
}

// 提交回执：用户点提交时，把这次提交里与建议不同的字段报上来（只记 key 不记值）
void handleAiAssistEdited(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    json req = reqBodyObj(ctx);
    long long id = reqInt(req, "id");
    if (id <= 0) {
        apiBad(ctx, "缺少建议 id");
        return;
    }
    json changed = json::array();
    if (req.contains("changed") && req["changed"].is_array()) {
        for (auto& k : req["changed"]) {
            if (!k.is_string()) continue;
            std::string s = clampText(k.get<std::string>(), 64);
            if (!s.empty() && changed.size() < 32) changed.push_back(s);
        }
    }
    if (!d.db->aiAssistEdited(id, changed.dump())) {
        apiBad(ctx, "记录失败");
        return;
    }
    (void)actor;
    apiOk(ctx);
}

// 采纳回执：前端点了「填入」才记，采纳率 = adopt / assist
void handleAiAssistAdopt(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    json req = reqBodyObj(ctx);
    long long id = reqInt(req, "id");
    if (id <= 0) {
        apiBad(ctx, "缺少建议 id");
        return;
    }
    std::string who = currentActorLabel();
    if (who.empty()) who = actor.username.empty() ? "anonymous" : actor.username;
    if (!d.db->aiAssistAdopt(id, who)) {
        apiBad(ctx, "记录失败");
        return;
    }
    apiOk(ctx);
}
