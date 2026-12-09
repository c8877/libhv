// 系统运维插件：把现有的 sysop 实现装进 libsysop.so。
//
// 业务代码仍在 sysop_service.cpp 里，这里只负责 ABI、op 白名单和 UI schema。
// 迁移的目的不是重写逻辑，而是让系统运维可以独立安装/卸载/重载，
// 并且和后续插件走同一条调用与权限路径。
#include "rt_plugin.h"
#include "sysop_service.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

using nlohmann::json;

namespace {

const char* kOps = R"JSON([
{"name":"info","title":"能力信息"},
{"name":"host","title":"主机信息"},
{"name":"limits","title":"资源限制"},
{"name":"coredump","title":"崩溃转储"},
{"name":"strace","title":"strace 跟踪","timeout_ms":24000},
{"name":"firewall","title":"防火墙规则","timeout_ms":12000},
{"name":"ip","title":"地址与路由"},
{"name":"ping","title":"连通性测试","timeout_ms":33000},
{"name":"users","title":"账号与会话"},
{"name":"usb","title":"USB 设备"},
{"name":"gpio","title":"GPIO 列表"},
{"name":"wpa","title":"Wi-Fi 状态"},
{"name":"rtc","title":"RTC 时钟"},
{"name":"diag","title":"诊断命令","timeout_ms":20000},
{"name":"i2c","title":"I2C 扫描"},
{"name":"spi","title":"SPI 设备"},
{"name":"wifi","title":"Wi-Fi 扫描"},
{"name":"modem","title":"4G 状态"},
{"name":"ble","title":"蓝牙状态"},

{"name":"host_set","title":"修改主机名","write":true},
{"name":"time_set","title":"设置时间","write":true},
{"name":"net_link","title":"网口启停","write":true},
{"name":"net_rename","title":"网口改名","write":true},
{"name":"net_addr_add","title":"添加地址","write":true},
{"name":"net_addr_del","title":"删除地址","write":true},
{"name":"net_config","title":"网络配置","write":true,"timeout_ms":12000},
{"name":"net_static","title":"应用静态地址","write":true,"timeout_ms":55000},
{"name":"net_dhcp","title":"切换 DHCP","write":true,"timeout_ms":55000},
{"name":"net_confirm","title":"保留网络配置","write":true},
{"name":"net_rollback","title":"回滚网络配置","write":true,"timeout_ms":30000},
{"name":"route_add","title":"添加路由","write":true,"timeout_ms":12000},
{"name":"route_del","title":"删除路由","write":true,"timeout_ms":12000},
{"name":"gpio_read","title":"读取 GPIO","write":true},
{"name":"gpio_apply","title":"设置 GPIO","write":true},
{"name":"gpio_release","title":"释放 GPIO","write":true},
{"name":"rtc_sync","title":"同步 RTC","write":true},
{"name":"rlimit_set","title":"调整 rlimit","write":true},
{"name":"core_set","title":"修改 core 配置","write":true},
{"name":"user_lock","title":"锁定/解锁账号","write":true},
{"name":"fw_add","title":"添加防火墙规则","write":true},
{"name":"fw_del","title":"删除防火墙规则","write":true},
{"name":"wifi_set","title":"连接 Wi-Fi","write":true},
{"name":"modem_set","title":"配置 4G","write":true},
{"name":"ble_set","title":"蓝牙操作","write":true},

{"name":"svc_action","title":"服务启停","write":true},
{"name":"svc_logs","title":"服务日志"},
{"name":"proc_signal","title":"进程信号","write":true},
{"name":"power","title":"电源操作","write":true},
{"name":"check_password","title":"校验口令","write":true}
])JSON";

// 界面 schema 目前只声明分组。各组的具体卡片在后续步骤里按
// docs/design/agent-plugins.md 的格式补上，前端仍复用现有 SysopPanel。
const char* kUi = R"JSON({
"title":"系统运维",
"nav":[
 {"id":"host","label":"设备","cards":[
   {"id":"host-kv","type":"kv","title":"设备信息","load":"host","columns":2,"items":[
     {"label":"主机名","key":"hostname","format":"mono"},
     {"label":"系统","key":"os"},
     {"label":"内核","key":"kernel","format":"mono"},
     {"label":"架构","key":"arch"},
     {"label":"运行时长","key":"uptime_sec","format":"duration"},
     {"label":"时区","key":"timezone"},
     {"label":"NTP 同步","key":"ntp_synced","format":"bool"},
     {"label":"RTC","key":"rtc.date","format":"mono"}
   ]},
   {"id":"host-set","type":"form","title":"修改主机名","sub":"写入 /etc/hostname 并立即生效",
    "fields":[{"key":"hostname","label":"主机名","required":true,"placeholder":"board-01"}],
    "submit":"host_set","submit_text":"保存","confirm":"修改主机名可能影响依赖主机名的服务，继续？"}
 ]},
 {"id":"diag","label":"进程诊断"},
 {"id":"sysdiag","label":"系统诊断"},
 {"id":"limits","label":"资源限制","cards":[
   {"id":"limits-table","type":"table","title":"rlimit","sub":"PID 留空读 agent 自身","load":"limits",
    "data_path":"rows","page_size":12,"columns":[
     {"key":"item","label":"项目","min_width":180},
     {"key":"soft","label":"软限制","width":140},
     {"key":"hard","label":"硬限制","width":140},
     {"key":"unit","label":"单位","width":90}
   ]}
 ]},
 {"id":"fw","label":"防火墙"},
 {"id":"net","label":"网络配置"},
 {"id":"users","label":"用户","cards":[
   {"id":"users-table","type":"table","title":"账号","load":"users","data_path":"users","page_size":12,
    "columns":[
     {"key":"name","label":"用户名","min_width":140,"format":"mono"},
     {"key":"uid","label":"UID","width":90},
     {"key":"system","label":"系统账号","width":100,"format":"bool"},
     {"key":"locked","label":"锁定","width":80,"format":"bool"},
     {"key":"has_password","label":"有密码","width":90,"format":"bool"},
     {"key":"home","label":"主目录","min_width":160}
    ],
    "actions":[
     {"label":"锁定","op":"user_lock","params":{"name":"$row.name","action":"lock"},
      "confirm":"锁定后该账号无法用密码登录，继续？","success":"已锁定"},
     {"label":"解锁","op":"user_lock","params":{"name":"$row.name","action":"unlock"},
      "confirm":"解锁后该账号可以重新用密码登录，继续？","success":"已解锁"}
    ]}
 ]},
 {"id":"dev","label":"外设"}
]})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop",
    "系统运维",
    "1.0.0",
    "strace、资源限制、防火墙、网络、用户与外设",
    kUi,
    kOps,
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) char* rt_plugin_invoke(const char* op, const char* params_json) {
    json p = params_json ? json::parse(params_json, nullptr, false) : json::object();
    if (p.is_discarded() || !p.is_object()) p = json::object();
    std::string name = op ? op : "";
    json out = rtsysop::run(name, p);
    std::string body = out.is_object() ? out.dump() : json{{"ok", false}, {"error", "系统运维返回异常"}}.dump();
    char* s = (char*)malloc(body.size() + 1);
    if (!s) return nullptr;
    memcpy(s, body.data(), body.size());
    s[body.size()] = '\0';
    return s;
}

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"
