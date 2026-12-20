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
    auto loadPluginPubkey = [this](const std::string& path) {
        FILE* pf = fopen(path.c_str(), "rb");
        if (!pf) return;
        std::string pem;
        char kbuf[4096];
        size_t kn;
        while ((kn = fread(kbuf, 1, sizeof kbuf, pf)) > 0 && pem.size() < 8192)
            pem.append(kbuf, kn);
        fclose(pf);
        if (pem.find("BEGIN PUBLIC KEY") == std::string::npos) {
            logf_e_("[agent] plugin pubkey %s is not a PEM public key, ignored", path.c_str());
            return;
        }
        plugin_pubkey = pem;
        logf_("[agent] plugin signature pubkey loaded: %s", path.c_str());
    };
    {
        // 默认信任锚：与配置文件同目录（一键安装脚本写入）；没有时仅按 sha256 校验并在安装时提示。
        size_t sl = config_file.find_last_of('/');
        std::string dir = sl == std::string::npos ? std::string(".") : config_file.substr(0, sl);
        loadPluginPubkey(dir + "/rtunnel-agent.plugin-pub.pem");
    }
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
        // 解析失败时保留一份 .bad 供人工恢复，并明确告警，不要无提示回退。
        std::string bad = config_file + ".bad";
        FILE* bf = fopen(bad.c_str(), "w");
        if (bf) {
            fwrite(js.data(), 1, js.size(), bf);
            fclose(bf);
        }
        logf_e_("[agent] config file %s is not valid json; backed up to %s, using command line options",
                config_file.c_str(), bad.c_str());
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
    if (j.contains("auto_update") && j["auto_update"].is_boolean())
        allow_auto_update = j["auto_update"].get<bool>() ? 1 : 0;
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
    if (j.contains("fs_max_mb") && j["fs_max_mb"].is_number_integer()) {
        int v = j["fs_max_mb"].get<int>();
        if (v > 0 && v <= 10240) file_max_mb = v;
    }
    if (j.contains("web_token") && j["web_token"].is_string() && web_token.empty()) {
        web_token = j["web_token"].get<std::string>();
    }
    if (j.contains("plugin_pubkey_file") && j["plugin_pubkey_file"].is_string()) {
        std::string v = j["plugin_pubkey_file"].get<std::string>();
        if (!v.empty() && v[0] == '/' && v.find("..") == std::string::npos) {
            plugin_pubkey.clear();
            loadPluginPubkey(v);
        }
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
    // 首选：同目录临时文件 + fsync + rename（原子替换，断电不会留下半截 JSON）。
    // 旧设备上 /opt/data/etc 是 root:rtunnel 0750（运行用户无目录写权限），
    // 临时文件建不出来时退回原地写并 fsync，至少保证数据落盘。
    struct stat old_st {};
    bool had_old = stat(path.c_str(), &old_st) == 0;
    std::string tmp = path + ".tmp." + std::to_string((long)getpid());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
    if (fd >= 0) {
        if (had_old) {
            fchmod(fd, old_st.st_mode & 0777);
            if (geteuid() == 0 && fchown(fd, old_st.st_uid, old_st.st_gid) != 0) { /* 保留原属主失败不影响写入 */ }
        }
        bool ok = true;
        size_t off = 0;
        while (off < body.size()) {
            ssize_t n = write(fd, body.data() + off, body.size() - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { ok = false; break; }
            off += (size_t)n;
        }
        if (ok && fsync(fd) != 0) ok = false;
        if (close(fd) != 0) ok = false;
        if (!ok) {
            unlink(tmp.c_str());
            return false;
        }
        if (rename(tmp.c_str(), path.c_str()) != 0) {
            unlink(tmp.c_str());
            return false;
        }
        size_t slash = path.find_last_of('/');
        std::string dir = slash == std::string::npos ? std::string(".") : path.substr(0, slash);
        int dfd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            fsync(dfd);
            close(dfd);
        }
        return true;
    }
    FILE* fp = fopen(path.c_str(), "w");
    if (fp == nullptr) return false;
    bool ok = fwrite(body.data(), 1, body.size(), fp) == body.size();
    if (ok) ok = fflush(fp) == 0;
    if (ok) ok = fsync(fileno(fp)) == 0;
    if (fclose(fp) != 0) ok = false;
    return ok;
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
    j["ota"] = allow_ota != 0;
    j["auto_update"] = allow_auto_update != 0;
    j["reboot"] = allow_reboot != 0;
    j["poweroff"] = allow_poweroff != 0;
    // local_web 不在这里写：它来自部署配置或命令行，运行期端口占用导致的失败
    // 不能固化成 "local_web": false，否则下次启动本地页会被永久关掉。
    // 监控采样配置已迁到 sysinfo-metrics 插件（插件数据目录 series.json），
    // 不再写进 agent 能力配置；顺手清掉旧键。
    j.erase("metrics");
    j["allow_tty"] = nlohmann::json::array();
    for (const auto& one : agentSplitList(allow_tty, ',')) j["allow_tty"].push_back(one);
    j["exec_allow"] = nlohmann::json::array();
    for (const auto& one : agentSplitList(allow_exec, ';')) j["exec_allow"].push_back(one);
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
    bool auto_update_set = false;
    int new_auto_update = allow_auto_update;
    if (r.contains("auto_update")) {
        if (!r["auto_update"].is_boolean()) {
            ackConfigError(io, f->sid, "auto_update must be bool");
            return;
        }
        new_auto_update = r["auto_update"].get<bool>() ? 1 : 0;
        auto_update_set = true;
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
    if (auto_update_set) allow_auto_update = new_auto_update;
    if (reboot_set) allow_reboot = new_reboot;
    if (poweroff_set) allow_poweroff = new_poweroff;
    if (tty_set) snprintf(allow_tty, sizeof(allow_tty), "%s", new_allow_tty.c_str());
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
    ack["ota"] = allow_ota != 0;
    ack["auto_update"] = allow_auto_update != 0;
    ack["reboot"] = allow_reboot != 0;
    ack["poweroff"] = allow_poweroff != 0;
    ack["allow_tty"] = nlohmann::json::array();
    for (const auto& one : agentSplitList(allow_tty, ',')) ack["allow_tty"].push_back(one);
    logf_("[agent] config set: ports=%d shell=%d fs=%d ota=%d auto_update=%d reboot=%d poweroff=%d persisted=%d",
          allow_ports[0], allow_shell, file_enabled && fs_.ready(), allow_ota, allow_auto_update,
          allow_reboot, allow_poweroff, (int)persisted);
    sendJsonFrame(io, rtnp::CONFIG_ACK, f->sid, ack);
    if (auto_update_set && io) {
        // caps 里有 auto_update，通知 relay 更新快照；开启后立即问一次有没有新包
        sendSysinfo();
        if (allow_auto_update) sendOtaCheck();
    }
}

std::string AgentApp::ensureWebToken() {
    if (!web_token.empty()) return web_token;
    std::string dir = config_file;
    size_t sl = dir.find_last_of('/');
    if (sl == std::string::npos) dir = "/opt/data/etc";
    else if (sl > 0) dir.resize(sl);
    std::string path = dir + "/rtunnel-agent.web-token";
    FILE* fp = fopen(path.c_str(), "r");
    if (fp) {
        char buf[256] = {0};
        if (fgets(buf, sizeof(buf), fp)) {
            std::string t(buf);
            while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
            if (t.size() >= 16 && t.size() <= 128) {
                fclose(fp);
                web_token = t;
                return web_token;
            }
        }
        fclose(fp);
    }
    // 生成 32 位十六进制随机令牌并原子落盘 0600（只给 rtunnel 用户读）
    unsigned char raw[16];
    bool ok = false;
    FILE* rnd = fopen("/dev/urandom", "rb");
    if (rnd) {
        ok = fread(raw, 1, sizeof(raw), rnd) == sizeof(raw);
        fclose(rnd);
    }
    if (!ok) {
        for (size_t i = 0; i < sizeof(raw); ++i) raw[i] = (unsigned char)(rand() & 0xff);
    }
    static const char hex[] = "0123456789abcdef";
    std::string tok;
    for (unsigned char c : raw) {
        tok.push_back(hex[c >> 4]);
        tok.push_back(hex[c & 15]);
    }
    std::string tmp = path + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        std::string body = tok + "\n";
        ssize_t n = write(fd, body.data(), body.size());
        if (n == (ssize_t)body.size()) {
            fsync(fd);
            fchmod(fd, 0600);
            close(fd);
            rename(tmp.c_str(), path.c_str());
        } else {
            close(fd);
            unlink(tmp.c_str());
        }
    }
    logf_("[agent] local web token file %s (use ?token=... or X-Rtunnel-Token)", path.c_str());
    web_token = tok;
    return web_token;
}
