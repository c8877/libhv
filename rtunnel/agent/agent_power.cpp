// 电源与诊断：重启/关机、root 口令校验、诊断包生成。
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
#include <signal.h>
#include <sys/wait.h>
#include <pty.h>

// 诊断命令与落盘（定义在文件末尾，生成诊断包时用）
static std::string diagRun(const std::string& cmd, size_t cap);
static bool diagWrite(const std::string& path, const std::string& data);

namespace {
struct PowerAction {
    hevent_t ev;
    AgentApp* app = nullptr;
    std::string action;
};

// 跑一个命令并把 data 写进它的 stdin，返回退出码（超时/启动失败返回 -1）。
// 用于非 root 时把密码喂给 sudo -S：不用临时文件，也不进命令行参数。
int runWithStdin(const char* const argv[], const std::string& data, int timeout_ms) {
    int in[2];
    if (pipe(in) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(in[0]);
        close(in[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(in[0], STDIN_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) dup2(devnull, STDERR_FILENO);
        close(in[0]);
        close(in[1]);
        execvp(argv[0], const_cast<char* const*>(argv));
        _exit(127);
    }
    close(in[0]);
    ssize_t w = write(in[1], data.data(), data.size());
    (void)w;
    close(in[1]);

    int waited = 0;
    int status = 0;
    while (waited < timeout_ms) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (r < 0) return -1;
        usleep(20 * 1000);
        waited += 20;
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return -1;
}

// 不带 stdin 的版本（走 sudo 时间戳，不需要再喂密码）
int runWait(const char* const argv[], int timeout_ms) {
    return runWithStdin(argv, std::string(), timeout_ms);
}

} // namespace

// 电源动作延迟执行：先把 ACK 发出去，再重启/关机，避免调用方只看到断连。
void AgentApp::powerTimerCb(htimer_t* t) {
    PowerAction* p = static_cast<PowerAction*>(hevent_userdata(t));
    std::string action = p ? p->action : std::string();
    delete p;
    if (action == "poweroff")
        logf_("[agent] poweroff requested via relay");
    else
        logf_("[agent] reboot requested via relay");
    // systemctl 会正常停服务；没有 systemd 时退回 syscall（只有 root 能调）
    int rc = 0;
    if (geteuid() == 0) {
        rc = system(action == "poweroff" ? "systemctl --no-block poweroff" : "systemctl --no-block reboot");
        if (rc != 0) {
            sync();
            reboot(action == "poweroff" ? RB_POWER_OFF : RB_AUTOBOOT);
        }
    } else {
        // 降权运行：密码已在 ACK 前用 `sudo -v` 校验过，这里借用 sudo 时间戳。
        // sudoers 里 reboot/poweroff 不带 NOPASSWD，所以没有时间戳就会被拒。
        const char* argv[] = {"sudo",          "-n",   "systemctl", "--no-block",
                              action == "poweroff" ? "poweroff" : "reboot", nullptr};
        rc = runWait(argv, 10000);
        if (rc != 0) {
            logf_("[agent] power %s failed: sudo 白名单缺失或时间戳过期 (rc=%d)",
                  action.c_str(), rc);
        }
    }
}

// 校验本机 root 密码。用 /etc/shadow 的哈希 + crypt_r，不依赖 PAM，
// 这样静态/裁剪镜像也能用；密码只在内存里存在，不写日志。
bool AgentApp::verifyRootPassword(const std::string& password, std::string& err) {
    // 降权运行：读不到 /etc/shadow，改用 sudo 校验同一个密码。
    // sudoers 里 reboot/poweroff 故意不带 NOPASSWD，所以 -v 会真的验证密码；
    // -k 先清掉时间戳，避免上一次成功让这次空过（否则输错密码也能重启）。
    if (geteuid() != 0) {
        const char* argv[] = {"sudo", "-S", "-k", "-v", nullptr};
        int rc = runWithStdin(argv, password + "\n", 8000);
        if (rc == 0) return true;
        err = rc == -1 ? "sudo 校验超时" : "密码错误（或该账号没有重启/关机权限）";
        return false;
    }
    struct spwd spbuf;
    struct spwd* sp = nullptr;
    char buf[4096];
    if (getspnam_r("root", &spbuf, buf, sizeof buf, &sp) != 0 || !sp) {
        err = "无法读取 root 账户";
        return false;
    }
    std::string hash = sp->sp_pwdp ? sp->sp_pwdp : "";
    if (hash.empty()) {
        err = "设备未设置 root 密码，无法远程重启/关机";
        return false;
    }
    if (hash[0] == '!' || hash[0] == '*') {
        err = "root 账户已锁定";
        return false;
    }
    struct crypt_data data;
    memset(&data, 0, sizeof data);
    char* enc = crypt_r(password.c_str(), hash.c_str(), &data);
    if (!enc) {
        err = "密码校验失败";
        return false;
    }
    if (hash != enc) {
        err = "root 密码错误";
        return false;
    }
    return true;
}

void AgentApp::handlePowerReq(const rtnp::Frame* f) {
    using nlohmann::json;
    json rj = json::object();
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        std::string req = r.strBytes();
        if (!r.err) {
            auto j = json::parse(req, nullptr, false);
            if (!j.is_discarded() && j.is_object()) rj = j;
        }
    }
    std::string action = rj.value("action", std::string());
    std::string password = rj.value("password", std::string());
    long long delay = rj.value("delay_ms", 1000LL);
    if (delay < 0) delay = 0;
    if (delay > 600000) delay = 600000;

    json ack;
    ack["action"] = action;
    ack["delay_ms"] = delay;
    uint64_t now = wallMs();
    if (action != "reboot" && action != "poweroff") {
        ack["ok"] = false;
        ack["error"] = "action must be reboot or poweroff";
    }
    else if (action == "reboot" ? !allow_reboot : !allow_poweroff) {
        ack["ok"] = false;
        ack["error"] = action == "reboot" ? "reboot disabled" : "poweroff disabled";
    }
    else if (now < power_lock_until_ms_) {
        ack["ok"] = false;
        ack["error"] = "too many password failures, retry later";
        ack["retry_ms"] = (long long)(power_lock_until_ms_ - now);
    }
    else if (password.empty() || password.size() > 256) {
        ack["ok"] = false;
        ack["error"] = "root password required";
    }
    else {
        std::string verr;
        if (!verifyRootPassword(password, verr)) {
            // 连续 5 次失败冷却 5 分钟，避免把接口当成在线爆破入口
            if (++power_fail_ >= 5) {
                power_fail_ = 0;
                power_lock_until_ms_ = now + 300000;
            }
            ack["ok"] = false;
            ack["error"] = verr;
        }
        else {
            power_fail_ = 0;
            ack["ok"] = true;
            PowerAction* p = new PowerAction;
            memset(&p->ev, 0, sizeof p->ev);
            p->app = this;
            p->action = action;
            htimer_t* t = htimer_add(loop, powerTimerCb, (uint32_t)delay, 1);
            hevent_set_userdata(t, p);
            logf_("[agent] power %s scheduled in %lldms", action.c_str(), delay);
        }
    }
    sendJsonFrame(io, rtnp::POWER_ACK, f->sid, ack);
}

// 诊断包：系统信息 + 内核日志 + journal + 网络 + 服务 + 进程 + 配置。
// 输出 tar.gz，大小上限 8MB；整个过程在工作线程执行，不阻塞 loop。
std::string AgentApp::buildDiagBundle(const nlohmann::json& req, std::string& name, std::string& sha,
                                      std::string& err) {
    int max_mb = req.value("max_mb", 8);
    if (max_mb <= 0 || max_mb > 32) max_mb = 8;
    char tmpl[] = "/tmp/rtunnel-diag.XXXXXX";
    char* dir = mkdtemp(tmpl);
    if (!dir) {
        err = "mkdtemp failed";
        return std::string();
    }
    std::string d(dir);
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char stamp[32];
    snprintf(stamp, sizeof stamp, "%04d%02d%02d-%02d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1,
             tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    name = std::string("diag-") + devid + "-" + stamp + ".tar.gz";

    diagWrite(d + "/version.txt",
              std::string("version: ") + hv_version() + "\nargs: " + args_line + "\ndevid: " + devid + "\n");
    diagWrite(d + "/sysinfo.json", webSnapshot());
    diagWrite(d + "/dmesg.txt", diagRun("timeout 5 dmesg 2>/dev/null | tail -n 300", 1 << 20));
    diagWrite(d + "/journal.txt",
              diagRun("timeout 10 journalctl -n 500 --no-pager 2>/dev/null", 3 << 20));
    diagWrite(d + "/network.txt",
              diagRun("timeout 5 sh -c 'ip addr 2>&1; echo; ip route 2>&1; echo; ss -s 2>&1'", 1 << 20));
    diagWrite(d + "/services.txt",
              diagRun("timeout 10 systemctl list-units --type=service --all --no-pager 2>/dev/null", 1 << 20));
    if (!config_file.empty()) {
        std::ifstream cf(config_file);
        if (cf) {
            std::string cfg((std::istreambuf_iterator<char>(cf)), std::istreambuf_iterator<char>());
            diagWrite(d + "/agent.json", cfg);
        }
    }
    {
        nlohmann::json q;
        q["sort"] = "cpu";
        q["page"] = 1;
        q["page_size"] = 30;
        q["kernel"] = false;
        q["refresh"] = true;
        diagWrite(d + "/procs.json", procsListJson(q));
    }
    {
        nlohmann::json q;
        q["scope"] = "all";
        q["proc"] = true;
        q["page"] = 1;
        q["page_size"] = 50;
        q["refresh"] = true;
        diagWrite(d + "/net.json", netSnapshotJson(q));
    }

    std::string out = d + "/../" + name;
    std::string cmd = "timeout 30 tar -czf '" + out + "' -C '" + d + "' . 2>/dev/null";
    int rc = system(cmd.c_str());
    if (rc != 0) {
        err = "tar failed";
        cmd = "rm -rf '" + d + "'";
        if (system(cmd.c_str()) != 0) { /* 清理失败不影响结果 */ }
        return std::string();
    }

    std::string body;
    {
        std::ifstream f(out, std::ios::binary);
        if (!f) {
            err = "open bundle failed";
        }
        else {
            f.seekg(0, std::ios::end);
            std::streamoff sz = f.tellg();
            f.seekg(0, std::ios::beg);
            if (sz <= 0) err = "empty bundle";
            else if (sz > (std::streamoff)max_mb * 1024 * 1024) err = "bundle too large";
            else {
                body.resize((size_t)sz);
                f.read(&body[0], sz);
                if (!f) {
                    body.clear();
                    err = "read bundle failed";
                }
            }
        }
    }
    if (!body.empty()) sha = sha256File(out);
    unlink(out.c_str());
    cmd = "rm -rf '" + d + "'";
    if (system(cmd.c_str()) != 0) { /* 清理失败不影响结果 */ }
    return body;
}

void AgentApp::handleDiagReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint32_t sid = f->sid;
    json rj = json::object();
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        std::string req = r.strBytes();
        auto j = json::parse(req, nullptr, false);
        if (!j.is_discarded() && j.is_object()) rj = j;
    }
    if (!querySubmit([this, sid, rj]() {
            std::string name, sha, err;
            std::string body = buildDiagBundle(rj, name, sha, err);
            ChunkPost* p = new ChunkPost;
            memset(&p->ev, 0, sizeof p->ev);
            p->ev.cb = chunkPostCb;
            p->ev.userdata = p;
            p->app = this;
            p->sid = sid;
            p->info_type = rtnp::DIAG_INFO;
            p->data_type = rtnp::DIAG_DATA;
            p->end_type = rtnp::DIAG_END;
            json meta;
            if (body.empty()) {
                meta["ok"] = false;
                meta["error"] = err.empty() ? std::string("diag failed") : err;
                p->ok = false;
            }
            else {
                meta["ok"] = true;
                meta["name"] = name;
                meta["size"] = (long long)body.size();
                meta["sha256"] = sha;
                p->ok = true;
                p->body = std::move(body);
            }
            p->meta = meta.dump();
            json end;
            end["ok"] = p->ok;
            end["size"] = (long long)p->body.size();
            end["sha256"] = sha;
            if (!p->ok) end["error"] = meta["error"];
            p->end = end.dump();
            hloop_post_event(loop, &p->ev);
        })) {
        json e;
        e["ok"] = false;
        e["error"] = "busy";
        sendJsonFrame(io, rtnp::DIAG_INFO, sid, e);
        sendJsonFrame(io, rtnp::DIAG_END, sid, e);
    }
}

static std::string diagRun(const std::string& cmd, size_t cap) {
    std::string out;
    FILE* fp = popen(cmd.c_str(), "r");
    if (!fp) return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        if (out.size() >= cap) continue;
        size_t left = cap - out.size();
        out.append(buf, n < left ? n : left);
    }
    pclose(fp);
    return out;
}

static bool diagWrite(const std::string& path, const std::string& data) {
    FILE* fp = fopen(path.c_str(), "w");
    if (!fp) return false;
    size_t n = fwrite(data.data(), 1, data.size(), fp);
    fclose(fp);
    return n == data.size();
}

