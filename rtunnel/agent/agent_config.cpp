// 配置：从磁盘加载、保存、relay 列表下发与 CONFIG_SET 处理。
#include "agent_app.hpp"
#include "agent_util.hpp"
#include "common/gzip_util.hpp"
#include "common/stream_util.hpp"
#include "common/sha256.hpp"
#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/logging.hpp"
#include "common/shell_spawn.hpp"
#include "fs_session.hpp"
#include "net_service.hpp"
#include "proc_service.hpp"
#include "storage_service.hpp"
#include "exec_service.hpp"
#include "../common/net_scan.hpp"
#include "../common/nmap_run.hpp"
#include "../common/device_fp.hpp"
#include "../common/token_util.hpp"
#include "ota_pkg.hpp"
#include "ota_internal.hpp"
#ifdef RTUNNEL_AGENT_WEB
#include "agent_web.hpp"
#endif
#include "agent_post.hpp"

#include <stdio.h>
#include <sys/utsname.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/sysinfo.h>
#include <sys/reboot.h>
#include <shadow.h>
#include <crypt.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <string.h>
#include <unistd.h>
#include <fstream>
#include <chrono>
#include <pthread.h>
#include <set>
#include <sstream>
#include <thread>
#include <vector>
#if defined(WITH_OPENSSL)
#include "openssl/evp.h"
#include "openssl/x509.h"
#include "openssl/pem.h"
#include "openssl/bio.h"
#endif

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <pty.h>


void AgentApp::loadConfig() {
    if (config_file.empty()) return;
    FILE* fp = fopen(config_file.c_str(), "r");
    if (!fp) {
        logf_("[agent] config file %s not found, using command line options", config_file.c_str());
        return;
    }
    std::string js;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) js.append(buf, n);
    fclose(fp);
    auto j = nlohmann::json::parse(js, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        logf_("[agent] config file %s is not valid json, using command line options", config_file.c_str());
        return;
    }
    config_loaded = true;
    if (j.contains("allow") && j["allow"].is_array()) {
        int idx = 0;
        for (auto& v : j["allow"]) {
            if (!v.is_number_integer()) continue;
            int p = v.get<int>();
            if (p > 0 && p < 65536 && idx < 31) allow_ports[idx++] = p;
        }
        allow_ports[idx] = 0;
        nallow = idx;
    }
    if (j.contains("shell") && j["shell"].is_boolean()) allow_shell = j["shell"].get<bool>() ? 1 : 0;
    if (j.contains("ota") && j["ota"].is_boolean()) allow_ota = j["ota"].get<bool>() ? 1 : 0;
    if (j.contains("reboot") && j["reboot"].is_boolean()) allow_reboot = j["reboot"].get<bool>() ? 1 : 0;
    if (j.contains("poweroff") && j["poweroff"].is_boolean()) allow_poweroff = j["poweroff"].get<bool>() ? 1 : 0;
    if (j.contains("allow_tty") && j["allow_tty"].is_array()) {
        std::string joined;
        for (auto& v : j["allow_tty"]) {
            if (!v.is_string()) continue;
            std::string one = v.get<std::string>();
            if (one.empty() || one[0] != '/' || one.find("..") != std::string::npos) continue;
            if (!joined.empty()) joined += ",";
            joined += one;
            if (joined.size() > sizeof(allow_tty) - 2) break;
        }
        snprintf(allow_tty, sizeof(allow_tty), "%s", joined.c_str());
    }
    // 命令白名单只从本地配置文件/启动参数加载，不接受 CONFIG_SET 下发：
    // 否则管理面（或被攻陷的 relay）就能自行把任意命令加进白名单。
    if (j.contains("exec_allow") && j["exec_allow"].is_array()) {
        std::string joined;
        for (auto& v : j["exec_allow"]) {
            if (!v.is_string()) continue;
            std::string one = v.get<std::string>();
            if (one.empty() || one.size() > 512) continue;
            if (!joined.empty()) joined += ";";
            joined += one;
            if (joined.size() > 4096) break;
        }
        allow_exec = joined;
    }
    if (j.contains("exec_timeout_ms") && j["exec_timeout_ms"].is_number()) {
        exec_timeout_ms = j["exec_timeout_ms"].get<int>();
        if (exec_timeout_ms < 1000) exec_timeout_ms = 1000;
        if (exec_timeout_ms > 300000) exec_timeout_ms = 300000;
    }
    if (j.contains("exec_max_bytes") && j["exec_max_bytes"].is_number()) {
        exec_max_bytes = j["exec_max_bytes"].get<int>();
        if (exec_max_bytes < 1024) exec_max_bytes = 1024;
        if (exec_max_bytes > 4 * 1024 * 1024) exec_max_bytes = 4 * 1024 * 1024;
    }
    if (j.contains("metrics") && j["metrics"].is_object()) {
        auto& m = j["metrics"];
        if (m.contains("series") && m["series"].is_array()) {
            for (auto& r : m["series"]) {
                if (!r.is_object()) continue;
                std::string name = r.value("series", "");
                if (name.empty()) continue;
                SeriesCfg c;
                c.enabled = r.value("enabled", true) ? 1 : 0;
                c.interval = r.value("interval_sec", 5);
                c.points = r.value("points", 720);
                series_cfgs[name] = c;
            }
        }
    }
    if (j.contains("file_dir") && j["file_dir"].is_string()) {
        std::string v = j["file_dir"].get<std::string>();
        if (!v.empty() && v[0] == '/' && v.find("..") == std::string::npos) file_dir = v;
    }
    if (j.contains("fs_enabled") && j["fs_enabled"].is_boolean()) file_enabled = j["fs_enabled"].get<bool>() ? 1 : 0;
    if (j.contains("fs_root") && j["fs_root"].is_string()) {
        std::string v = j["fs_root"].get<std::string>();
        if (!v.empty() && v[0] == '/' && v.find("..") == std::string::npos && v.size() <= 512) file_root = v;
    }
    if (j.contains("fs_rw") && j["fs_rw"].is_boolean()) file_rw = j["fs_rw"].get<bool>() ? 1 : 0;
    if (j.contains("svc_enabled") && j["svc_enabled"].is_boolean()) svc_enabled = j["svc_enabled"].get<bool>() ? 1 : 0;
    if (j.contains("svc_rw") && j["svc_rw"].is_boolean()) svc_rw = j["svc_rw"].get<bool>() ? 1 : 0;
    if (j.contains("fs_max_mb") && j["fs_max_mb"].is_number_integer()) {
        int v = j["fs_max_mb"].get<int>();
        if (v > 0 && v <= 10240) file_max_mb = v;
    }
    if (j.contains("local_web")) {
        if (j["local_web"].is_boolean() && !j["local_web"].get<bool>()) {
#ifdef RTUNNEL_AGENT_WEB
            web_enabled = 0;
            web_listen.clear();
#endif
        }
        else if (j["local_web"].is_string()) {
            std::string v = j["local_web"].get<std::string>();
#ifdef RTUNNEL_AGENT_WEB
            if (!v.empty()) {
                web_listen = v;
                web_enabled = 1;
            }
#else
            logf_("[agent] config local_web=%s ignored: binary built without local web", v.c_str());
#endif
        }
    }
    if (j.contains("relay_servers") && j["relay_servers"].is_string()) {
        // relay 下发的地址列表：优先于 --server，--server 里的地址补在末尾兜底。
        // 兜底地址不落盘，方便现场只改 args 就能把设备救回来。
        std::string spec = j["relay_servers"].get<std::string>();
        std::vector<TunnelEndpoint> pushed;
        std::string err;
        if (!spec.empty() && tunnel_parse_endpoints(spec, port, pushed, err)) {
            relay_servers_spec = tunnel_format_endpoints(pushed);
            if (j.contains("relay_servers_rev") && j["relay_servers_rev"].is_number()) {
                relay_servers_rev = j["relay_servers_rev"].get<unsigned int>();
            }
            std::vector<TunnelEndpoint> eps = pushed;
            for (auto& b : bootstrap_endpoints) {
                if (tunnel_endpoint_index(eps, b) == eps.size()) eps.push_back(b);
            }
            endpoints = eps;
            host = endpoints[0].host.c_str();
            logf_("[agent] relay list from config: %s (rev=%u, %zu endpoints)",
                  relay_servers_spec.c_str(), relay_servers_rev, endpoints.size());
        } else {
            logf_("[agent] config relay_servers ignored: %s", spec.empty() ? "empty" : err.c_str());
        }
    }
    logf_("[agent] config loaded from %s (allow=%d shell=%d)", config_file.c_str(), allow_ports[0], allow_shell);
}

// 把配置写回文件。
//
// 两种写法，取决于权限模型：
//  1) 文件本身可写（降权后 /opt/data/etc 归 root:rtunnel 0750，配置文件归运行用户）：
//     原地写。目录不可写时无法创建 .tmp 也做不了 rename，只能这样。
//  2) 文件不可写但目录可写（root 部署的老设备）：写 .tmp 再 rename，避免半截文件。
//
// 之前只有第 2 种，agent 降到普通用户后 config 目录是 root 只读的，
// saveConfig 永远失败 —— 表现为 ack 里 persisted=false，设备重启后
// 能力配置与 relay 地址列表全部回退。
static bool writeConfigFile(const std::string& path, const std::string& body) {
    FILE* fp = fopen(path.c_str(), "w");
    if (fp != nullptr) {
        bool ok = fwrite(body.data(), 1, body.size(), fp) == body.size();
        if (ok) ok = fflush(fp) == 0;
        if (ok) ok = fsync(fileno(fp)) == 0;
        if (fclose(fp) != 0) ok = false;
        if (ok) return true;
        // 原地写失败就把文件留成半截？再尝试临时文件路径（目录可写时可用）
    }
    std::string tmp = path + ".tmp";
    fp = fopen(tmp.c_str(), "w");
    if (fp == nullptr) return false;
    bool ok = fwrite(body.data(), 1, body.size(), fp) == body.size();
    fclose(fp);
    if (!ok) {
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool AgentApp::saveConfig() {
    if (config_file.empty()) return false;
    std::string dir = config_file.substr(0, config_file.find_last_of('/'));
    if (!dir.empty()) {
        std::string cmd = "mkdir -p '" + dir + "'";
        if (system(cmd.c_str()) != 0) { /* 目录可能已存在 */
        }
    }
    // 以现有文件为底稿，保留本版本不认识的键（例如手工写入的 local_web）
    nlohmann::json j = nlohmann::json::object();
    {
        FILE* fp = fopen(config_file.c_str(), "r");
        if (fp) {
            std::string js;
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) js.append(buf, n);
            fclose(fp);
            auto old = nlohmann::json::parse(js, nullptr, false);
            if (!old.is_discarded() && old.is_object()) j = old;
        }
    }
    j["allow"] = nlohmann::json::array();
    for (int i = 0; i < 32 && allow_ports[i] > 0; ++i) j["allow"].push_back(allow_ports[i]);
    j["shell"] = allow_shell != 0;
    j["file_dir"] = file_dir;
    j["fs_enabled"] = file_enabled != 0;
    j["fs_root"] = file_root.empty() ? file_dir : file_root;
    j["fs_rw"] = file_rw != 0;
    j["fs_max_mb"] = file_max_mb;
    j["svc_enabled"] = svc_enabled != 0;
    j["svc_rw"] = svc_rw != 0;
    j["ota"] = allow_ota != 0;
    j["reboot"] = allow_reboot != 0;
    j["poweroff"] = allow_poweroff != 0;
    // local_web 不在这里写：它来自部署配置或命令行，运行期端口占用导致的失败
    // 不能固化成 "local_web": false，否则下次启动本地页会被永久关掉。
    j["metrics"] = nlohmann::json::object();
    {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& kv : series_cfgs) {
            nlohmann::json r;
            r["series"] = kv.first;
            r["enabled"] = kv.second.enabled != 0;
            r["interval_sec"] = kv.second.interval;
            r["points"] = kv.second.points;
            arr.push_back(r);
        }
        j["metrics"]["series"] = arr;
    }
    j["allow_tty"] = nlohmann::json::array();
    {
        std::string list = allow_tty;
        size_t pos = 0;
        while (pos <= list.size()) {
            size_t comma = list.find(',', pos);
            std::string one = list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (!one.empty()) j["allow_tty"].push_back(one);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    j["exec_allow"] = nlohmann::json::array();
    {
        std::string list = allow_exec;
        size_t pos = 0;
        while (pos <= list.size()) {
            size_t semi = list.find(';', pos);
            std::string one = list.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
            if (!one.empty()) j["exec_allow"].push_back(one);
            if (semi == std::string::npos) break;
            pos = semi + 1;
        }
    }
    j["exec_timeout_ms"] = exec_timeout_ms;
    j["exec_max_bytes"] = exec_max_bytes;
    // relay 下发的地址列表：saveRelayList 单独维护，这里只保证不被能力配置覆盖。
    // 以现有文件为底稿读写，本函数不认识该键时也会原样保留。
    if (!writeConfigFile(config_file, j.dump(2))) return false;
    config_loaded = true;
    return true;
}

// 只写 relay 下发的地址列表。文件不存在时只创建这两个键，
// 避免把命令行里的能力参数固化进配置文件。
bool AgentApp::saveRelayList() {
    if (config_file.empty()) return false;
    std::string dir = config_file.substr(0, config_file.find_last_of('/'));
    if (!dir.empty()) {
        std::string cmd = "mkdir -p '" + dir + "'";
        if (system(cmd.c_str()) != 0) { /* 目录可能已存在 */
        }
    }
    nlohmann::json j = nlohmann::json::object();
    {
        FILE* fp = fopen(config_file.c_str(), "r");
        if (fp) {
            std::string js;
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) js.append(buf, n);
            fclose(fp);
            auto old = nlohmann::json::parse(js, nullptr, false);
            if (!old.is_discarded() && old.is_object()) j = old;
        }
    }
    j["relay_servers"] = relay_servers_spec;
    j["relay_servers_rev"] = relay_servers_rev;
    return writeConfigFile(config_file, j.dump(2));
}

int AgentApp::applyFileConfig(const std::string& root, int rw, int max_mb, int enabled, std::string& err) {
    std::string effective = root.empty() ? file_dir : root;
    if (max_mb <= 0) max_mb = 512;
    if (!enabled) {
        fs_.close();
        file_root = root;
        file_rw = rw ? 1 : 0;
        file_max_mb = max_mb;
        file_enabled = 0;
        return 0;
    }
    rtfs::Config c;
    c.root = effective;
    c.rw = rw != 0;
    c.max_upload = (uint64_t)max_mb * 1024 * 1024;
    c.token = file_token;
    if (fs_.open(c, err) != 0) return -1; // 失败时保留原服务与配置
    file_root = root;
    file_rw = rw ? 1 : 0;
    file_max_mb = max_mb;
    file_enabled = 1;
    return 0;
}

// relay 下发地址列表：校验 -> 替换后续使用的列表 -> 落盘 -> 回 ACK。
// 当前 relay 不在新列表且未允许离开时拒绝（防止 relay 把设备赶到连不上的地址）。
void AgentApp::handleRelayList(const rtnp::Frame* f) {
    nlohmann::json ack;
    rtnp::Reader r(f->payload, f->len);
    static char buf[8192];
    r.str(buf, sizeof buf);
    auto reply = [&](bool ok, const std::string& err) {
        ack["ok"] = ok;
        if (!err.empty()) ack["error"] = err;
        sendJsonFrame(io, rtnp::RELAY_LIST_ACK, f->sid, ack);
    };
    if (r.err) { reply(false, "bad payload"); return; }

    auto j = nlohmann::json::parse(buf, nullptr, false);
    if (j.is_discarded() || !j.is_object()) { reply(false, "bad json"); return; }
    std::string servers = j.value("servers", "");
    bool allow_leave = j.value("allow_leave", false);
    unsigned int rev = 0;
    if (j.contains("rev") && j["rev"].is_number()) rev = j["rev"].get<unsigned int>();
    ack["rev"] = rev;

    std::vector<TunnelEndpoint> eps;
    std::string err;
    if (!tunnel_parse_endpoints(servers, port, eps, err)) { reply(false, err); return; }

    std::string from = tunnel_format_endpoints({currentEndpoint()});
    bool switching = false;
    if (!replaceEndpoints(eps, allow_leave, switching)) {
        reply(false, "current relay " + from + " not in list");
        return;
    }
    // 启动参数里的地址始终留在列表末尾：下发列表整体不可达时还能回到原地
    appendEndpoints(bootstrap_endpoints);
    relay_servers_spec = tunnel_format_endpoints(eps);
    relay_servers_rev = rev;
    bool persisted = saveRelayList();
    ack["ok"] = true;
    ack["rev"] = rev;
    ack["count"] = (int)eps.size();
    ack["current"] = from;
    ack["switching"] = switching;
    ack["persisted"] = persisted;
    if (switching) ack["next"] = tunnel_format_endpoints({eps[0]});
    sendJsonFrame(io, rtnp::RELAY_LIST_ACK, f->sid, ack);
    logf_("[agent] relay list applied: %s (rev=%u switch=%d persisted=%d)",
          relay_servers_spec.c_str(), relay_servers_rev, switching ? 1 : 0, persisted ? 1 : 0);
}

void AgentApp::handleConfigSet(const rtnp::Frame* f) {
    rtnp::Reader rr(f->payload, f->len);
    static char cfg[8192];
    rr.str(cfg, sizeof(cfg));
    auto r = nlohmann::json::parse(rr.err ? std::string() : std::string(cfg), nullptr, false);
    if (r.is_discarded() || !r.is_object()) {
        ackConfigError(io, f->sid, "bad json");
        return;
    }
    int new_ports[32] = {0};
    bool ports_set = false, shell_set = false;
    int new_shell = allow_shell;
    if (r.contains("ports")) {
        if (!r["ports"].is_array()) {
            ackConfigError(io, f->sid, "ports must be array");
            return;
        }
        int idx = 0;
        for (auto& v : r["ports"]) {
            if (!v.is_number_integer()) {
                ackConfigError(io, f->sid, "bad port");
                return;
            }
            int p = v.get<int>();
            if (p <= 0 || p > 65535 || idx >= 32) {
                ackConfigError(io, f->sid, "port out of range or too many");
                return;
            }
            bool dup = false;
            for (int k = 0; k < idx; ++k)
                if (new_ports[k] == p) dup = true;
            if (!dup) new_ports[idx++] = p;
        }
        ports_set = true;
        new_ports[idx] = 0;
    }
    if (r.contains("shell")) {
        if (!r["shell"].is_boolean()) {
            ackConfigError(io, f->sid, "shell must be bool");
            return;
        }
        new_shell = r["shell"].get<bool>() ? 1 : 0;
        shell_set = true;
    }
    std::string new_file_dir = file_dir;
    if (r.contains("file_dir")) {
        if (!r["file_dir"].is_string()) {
            ackConfigError(io, f->sid, "file_dir must be string");
            return;
        }
        std::string v = r["file_dir"].get<std::string>();
        if (v.empty() || v[0] != '/' || v.find("..") != std::string::npos || v.size() > 200) {
            ackConfigError(io, f->sid, "bad file_dir");
            return;
        }
        new_file_dir = v;
    }
    bool fs_set = false;
    int new_fs_enabled = file_enabled;
    std::string new_fs_root = file_root;
    int new_fs_rw = file_rw;
    int new_fs_max = file_max_mb;
    if (r.contains("fs")) {
        if (!r["fs"].is_boolean()) {
            ackConfigError(io, f->sid, "fs must be bool");
            return;
        }
        new_fs_enabled = r["fs"].get<bool>() ? 1 : 0;
        fs_set = true;
    }
    if (r.contains("fs_root")) {
        if (!r["fs_root"].is_string()) {
            ackConfigError(io, f->sid, "fs_root must be string");
            return;
        }
        std::string v = r["fs_root"].get<std::string>();
        if (v.empty() || v[0] != '/' || v.find("..") != std::string::npos || v.size() > 512) {
            ackConfigError(io, f->sid, "bad fs_root");
            return;
        }
        new_fs_root = v;
        fs_set = true;
    }
    if (r.contains("fs_rw")) {
        if (!r["fs_rw"].is_boolean()) {
            ackConfigError(io, f->sid, "fs_rw must be bool");
            return;
        }
        new_fs_rw = r["fs_rw"].get<bool>() ? 1 : 0;
        fs_set = true;
    }
    if (r.contains("fs_max_mb")) {
        if (!r["fs_max_mb"].is_number_integer()) {
            ackConfigError(io, f->sid, "fs_max_mb must be integer");
            return;
        }
        int v = r["fs_max_mb"].get<int>();
        if (v <= 0 || v > 10240) {
            ackConfigError(io, f->sid, "fs_max_mb out of range");
            return;
        }
        new_fs_max = v;
        fs_set = true;
    }
    bool svc_set = false;
    int new_svc_enabled = svc_enabled;
    int new_svc_rw = svc_rw;
    if (r.contains("svc")) {
        if (!r["svc"].is_boolean()) {
            ackConfigError(io, f->sid, "svc must be bool");
            return;
        }
        new_svc_enabled = r["svc"].get<bool>() ? 1 : 0;
        svc_set = true;
    }
    if (r.contains("svc_rw")) {
        if (!r["svc_rw"].is_boolean()) {
            ackConfigError(io, f->sid, "svc_rw must be bool");
            return;
        }
        new_svc_rw = r["svc_rw"].get<bool>() ? 1 : 0;
        svc_set = true;
    }
    bool ota_set = false;
    int new_ota = allow_ota;
    if (r.contains("ota")) {
        if (!r["ota"].is_boolean()) {
            ackConfigError(io, f->sid, "ota must be bool");
            return;
        }
        new_ota = r["ota"].get<bool>() ? 1 : 0;
        ota_set = true;
    }
    bool reboot_set = false;
    int new_reboot = allow_reboot;
    if (r.contains("reboot")) {
        if (!r["reboot"].is_boolean()) {
            ackConfigError(io, f->sid, "reboot must be bool");
            return;
        }
        new_reboot = r["reboot"].get<bool>() ? 1 : 0;
        reboot_set = true;
    }
    bool poweroff_set = false;
    int new_poweroff = allow_poweroff;
    if (r.contains("poweroff")) {
        if (!r["poweroff"].is_boolean()) {
            ackConfigError(io, f->sid, "poweroff must be bool");
            return;
        }
        new_poweroff = r["poweroff"].get<bool>() ? 1 : 0;
        poweroff_set = true;
    }
    bool tty_set = false;
    std::string new_allow_tty = allow_tty;
    if (r.contains("allow_tty")) {
        if (!r["allow_tty"].is_array()) {
            ackConfigError(io, f->sid, "allow_tty must be array");
            return;
        }
        std::string joined;
        for (auto& v : r["allow_tty"]) {
            if (!v.is_string()) {
                ackConfigError(io, f->sid, "bad tty path");
                return;
            }
            std::string one = v.get<std::string>();
            if (one.empty() || one[0] != '/' || one.size() > 200 || one.find("..") != std::string::npos) {
                ackConfigError(io, f->sid, "bad tty path");
                return;
            }
            if (!joined.empty()) joined += ",";
            joined += one;
            if (joined.size() > sizeof(allow_tty) - 2) {
                ackConfigError(io, f->sid, "too many tty");
                return;
            }
        }
        new_allow_tty = joined;
        tty_set = true;
    }
    if (fs_set) {
        std::string ferr;
        if (applyFileConfig(new_fs_root, new_fs_rw, new_fs_max, new_fs_enabled, ferr) != 0) {
            nlohmann::json e;
            e["ok"] = false;
            e["error"] = ferr.empty() ? std::string("file service unavailable") : ferr;
            sendJsonFrame(io, rtnp::CONFIG_ACK, f->sid, e);
            return;
        }
    }
    if (ports_set) {
        memcpy(allow_ports, new_ports, sizeof(allow_ports));
        nallow = 0;
        while (nallow < 32 && allow_ports[nallow] > 0) nallow++;
    }
    if (shell_set) allow_shell = new_shell;
    if (ota_set) allow_ota = new_ota;
    if (reboot_set) allow_reboot = new_reboot;
    if (poweroff_set) allow_poweroff = new_poweroff;
    if (tty_set) snprintf(allow_tty, sizeof(allow_tty), "%s", new_allow_tty.c_str());
    if (svc_set) {
        svc_enabled = new_svc_enabled;
        svc_rw = new_svc_rw;
        svc_.setEnabled(svc_enabled != 0);
        svc_.setWritable(svc_rw != 0);
    }
    file_dir = new_file_dir;
    bool persisted = saveConfig();
    nlohmann::json ack;
    ack["ok"] = true;
    ack["persisted"] = persisted;
    ack["ports"] = nlohmann::json::array();
    for (int i = 0; i < 32 && allow_ports[i] > 0; ++i) ack["ports"].push_back(allow_ports[i]);
    ack["shell"] = allow_shell != 0;
    ack["file_dir"] = file_dir;
    ack["fs"] = file_enabled && fs_.ready();
    ack["fs_root"] = file_root.empty() ? file_dir : file_root;
    ack["fs_rw"] = file_rw != 0;
    ack["fs_max_mb"] = file_max_mb;
    ack["svc"] = svc_.ready();
    ack["svc_rw"] = svc_.ready() && svc_rw != 0;
    ack["ota"] = allow_ota != 0;
    ack["reboot"] = allow_reboot != 0;
    ack["poweroff"] = allow_poweroff != 0;
    ack["allow_tty"] = nlohmann::json::array();
    {
        std::string list = allow_tty;
        size_t pos = 0;
        while (pos <= list.size()) {
            size_t comma = list.find(',', pos);
            std::string one = list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (!one.empty()) ack["allow_tty"].push_back(one);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    logf_("[agent] config set: ports=%d shell=%d fs=%d svc=%d reboot=%d poweroff=%d persisted=%d", allow_ports[0],
          allow_shell, file_enabled && fs_.ready(), svc_.ready(), allow_reboot, allow_poweroff, (int)persisted);
    sendJsonFrame(io, rtnp::CONFIG_ACK, f->sid, ack);
}
