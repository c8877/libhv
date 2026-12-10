// op → 功能模块的归属表。核心的 sysop 桥接、helper 的合并入口、
// 各功能插件的入口都用同一份，避免出现「插件里有、helper 不认」的偏差。
#include "sysop_groups.hpp"

#include <set>
#include <string>

namespace rtsysop {
namespace {

const std::set<std::string>& hostOps() {
    static const std::set<std::string> s = {
        "info", "host", "host_set", "time_set", "limits", "rlimit_set",
        "coredump", "core_set", "rtc", "rtc_sync",
    };
    return s;
}
const std::set<std::string>& procOps() {
    static const std::set<std::string> s = {"diag", "strace", "proc_signal"};
    return s;
}
const std::set<std::string>& svcOps() {
    static const std::set<std::string> s = {"svc_action", "svc_logs"};
    return s;
}
const std::set<std::string>& secOps() {
    static const std::set<std::string> s = {
        "firewall", "fw", "fw_add", "fw_del", "users", "user_lock", "check_password",
    };
    return s;
}
const std::set<std::string>& netOps() {
    static const std::set<std::string> s = {
        "ip", "ping", "net_link", "net_rename", "net_addr_add", "net_addr_del",
        "net_config", "net_static", "net_dhcp", "net_confirm", "net_rollback",
        "route_add", "route_del",
    };
    return s;
}
const std::set<std::string>& devOps() {
    static const std::set<std::string> s = {
        "usb", "gpio", "gpio_read", "gpio_apply", "gpio_release", "wpa", "wifi", "wifi_set",
        "modem", "modem_set", "ble", "ble_set", "i2c", "spi",
    };
    return s;
}

} // namespace

const char* groupOfOp(const std::string& op) {
    if (hostOps().count(op)) return "host";
    if (procOps().count(op)) return "proc";
    if (svcOps().count(op)) return "svc";
    if (secOps().count(op)) return "sec";
    if (netOps().count(op)) return "net";
    if (devOps().count(op)) return "dev";
    return nullptr;
}

std::string pluginIdOfGroup(const char* group) {
    if (!group) return std::string();
    return std::string("sysop-") + group;
}

} // namespace rtsysop
