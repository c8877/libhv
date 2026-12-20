// OTA 安装（见 agent_app.hpp 的 AgentApp::handleOtaApply）。
#include "agent_app.hpp"
#include "ota_internal.hpp"
#include "sysop_service.hpp"

#include "common/gzip_util.hpp"
#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "hversion.h"
#include "ota_pkg.hpp"

#include "cpputil/json.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dirent.h>

// ---------------------------------------------------------------- OTA 安装
// 部署包：gzip(tar)，内含 manifest.json + install.sh + bin + service + etc。

static bool otaVersionOk(const std::string& v) {
    if (v.empty() || v.size() > 40) return false;
    for (char c : v) {
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == '+')) return false;
    }
    return true;
}

// 跑 <new-binary> --version，2s 超时；输出需与目标版本完全一致
bool AgentApp::otaProbe(const std::string& path, const std::string& expect, std::string& out) {
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 1);
        dup2(pfd[1], 2);
        close(pfd[1]);
        execl(path.c_str(), path.c_str(), "--version", (char*)NULL);
        _exit(127);
    }
    close(pfd[1]);
    char buf[256] = {0};
    size_t n = 0;
    int status = 0;
    bool exited = false;
    for (int i = 0; i < 200; ++i) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            exited = true;
            break;
        }
        if (r < 0) break;
        usleep(10000);
    }
    if (!exited) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    // 先杀再读：不合作的子进程会一直占着写端，read 会阻塞
    ssize_t got = read(pfd[0], buf, sizeof(buf) - 1);
    close(pfd[0]);
    if (!exited) return false;
    if (got > 0) {
        n = (size_t)got;
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) buf[--n] = '\0';
        out.assign(buf, n);
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return false;
    return out == expect;
}

// 读入整个升级包（上限 64MB，与 relay 侧一致）
static bool otaReadFile(const std::string& path, std::string& out) {
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    struct stat st {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > 64LL * 1024 * 1024) {
        close(fd);
        return false;
    }
    out.resize((size_t)st.st_size);
    size_t off = 0;
    while (off < out.size()) {
        ssize_t n = read(fd, &out[off], out.size() - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            close(fd);
            return false;
        }
        off += (size_t)n;
    }
    close(fd);
    return true;
}

static std::string otaBaseName(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

bool otaUnderSystemd() {
    const char* inv = getenv("INVOCATION_ID");
    return inv && inv[0] && access("/run/systemd/system", F_OK) == 0;
}

std::string otaHostArch() {
    struct utsname u {};
    if (uname(&u) == 0 && u.machine[0]) return u.machine;
    return std::string();
}

static std::string otaTail(const std::string& path, size_t max) {
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return std::string();
    off_t sz = lseek(fd, 0, SEEK_END);
    if (sz < 0) {
        close(fd);
        return std::string();
    }
    off_t start = sz > (off_t)max ? sz - (off_t)max : 0;
    if (lseek(fd, start, SEEK_SET) < 0) {
        close(fd);
        return std::string();
    }
    std::string s;
    char buf[1024];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) s.append(buf, (size_t)n);
    close(fd);
    for (auto& c : s) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

// 运行 install.sh；stdout/stderr 落日志，60s 超时。
// 返回进程退出码；-1 启动失败，-2 超时
static int otaRunInstaller(const std::string& prefix, const std::string& pkgdir,
                           const std::string& variant, const std::string& version, bool units,
                           std::string& out) {
    std::string script = pkgdir + "/install.sh";
    std::string log = pkgdir + "/install.log";
    int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(fd);
        return -1;
    }
    if (pid == 0) {
        dup2(fd, 1);
        dup2(fd, 2);
        close(fd);
        if (units) {
            execl("/bin/sh", "sh", script.c_str(), "--pkg-dir", pkgdir.c_str(), "--variant", variant.c_str(),
                  "--version", version.c_str(), "--prefix", prefix.c_str(), (char*)NULL);
        }
        else {
            execl("/bin/sh", "sh", script.c_str(), "--pkg-dir", pkgdir.c_str(), "--variant", variant.c_str(),
                  "--version", version.c_str(), "--prefix", prefix.c_str(), "--no-units", (char*)NULL);
        }
        _exit(127);
    }
    close(fd);
    int status = 0;
    bool done = false;
    for (int i = 0; i < 600; ++i) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            done = true;
            break;
        }
        if (r < 0) break;
        usleep(100000);
    }
    if (!done) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    out = otaTail(log, 1200);
    if (!done) return -2;
    if (!WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}

// 本次 OTA 安装包路径记在 state/ota-pkg：新版本确认生效后删除，避免每次升级都在
// 设备上留下一份完整的升级包（历史版本还会越积越多）。
static std::string otaStatePath(const std::string& prefix) {
    return prefix + "/state/ota-pkg";
}

static std::string otaReadPackagePath(const std::string& prefix) {
    std::string p = otaStatePath(prefix);
    FILE* fp = fopen(p.c_str(), "r");
    if (!fp) return std::string();
    char line[1024] = {0};
    bool got = fgets(line, sizeof(line), fp) != NULL;
    fclose(fp);
    if (!got) return std::string();
    std::string s(line);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

static void otaRecordPackagePath(const std::string& prefix, const std::string& path) {
    std::string p = otaStatePath(prefix);
    std::string tmp = p + ".tmp";
    FILE* fp = fopen(tmp.c_str(), "w");
    if (!fp) return;
    bool ok = fprintf(fp, "%s\n", path.c_str()) > 0 && fflush(fp) == 0 && fsync(fileno(fp)) == 0;
    if (fclose(fp) != 0) ok = false;
    if (!ok) {
        unlink(tmp.c_str());
        return;
    }
    if (rename(tmp.c_str(), p.c_str()) != 0) unlink(tmp.c_str());
}

static bool otaPathUnder(const std::string& path, const std::string& root) {
    if (root.empty()) return false;
    std::string r = root;
    while (r.size() > 1 && r.back() == '/') r.pop_back();
    if (path.size() <= r.size() || path.compare(0, r.size(), r) != 0) return false;
    return path[r.size()] == '/';
}

// 删除一个 OTA 包文件，并清掉变空的 <arch>/<version> 目录（不删 packages/agent 本身）。
static void otaRemovePackageFile(const std::string& path, const std::string& file_dir) {
    if (path.empty() || !otaPathUnder(path, file_dir)) return;
    unlink(path.c_str());
    std::string stop = file_dir;
    while (stop.size() > 1 && stop.back() == '/') stop.pop_back();
    stop += "/packages/agent";
    std::string cur = path;
    for (int i = 0; i < 2; ++i) {
        size_t sl = cur.find_last_of('/');
        if (sl == std::string::npos) break;
        cur.resize(sl);
        if (cur.size() <= stop.size()) break;
        if (rmdir(cur.c_str()) != 0) break;
    }
}

// 清理 file_dir/packages/agent 下历史 OTA 包：只保留 keep_path 所在版本目录（尚未确认的本次包）。
static void otaPrunePackages(const std::string& file_dir, const std::string& keep_path) {
    std::string root = file_dir;
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    std::string dir = root + "/packages/agent";
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    std::string keep_name;
    if (otaPathUnder(keep_path, dir)) {
        std::string rest = keep_path.substr(dir.size() + 1);
        size_t sl = rest.find('/');
        keep_name = sl == std::string::npos ? rest : rest.substr(0, sl);
    }
    int removed = 0;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        std::string n = de->d_name;
        if (n == "." || n == "..") continue;
        if (!keep_name.empty() && n == keep_name) continue;
        rtopkg::removeTree(dir + "/" + n);
        ++removed;
    }
    closedir(d);
    if (removed > 0) logf_("[agent] ota: cleaned %d old package(s) under %s", removed, dir.c_str());
}

bool AgentApp::hasOtaPending() {
    if (app_prefix_.empty()) return false;
    return access((app_prefix_ + "/state/pending").c_str(), F_OK) == 0;
}

void AgentApp::clearOtaPending() {
    if (app_prefix_.empty()) return;
    std::string p = app_prefix_ + "/state/pending";
    FILE* fp = fopen(p.c_str(), "r");
    if (!fp) return;
    char line[512] = {0};
    bool got = fgets(line, sizeof(line), fp) != NULL;
    fclose(fp);
    if (!got) return;
    // prev\tnew\ttries\tlast-start
    std::string s(line);
    size_t t1 = s.find('\t');
    size_t t2 = (t1 == std::string::npos) ? std::string::npos : s.find('\t', t1 + 1);
    std::string target = (t1 != std::string::npos && t2 != std::string::npos) ? s.substr(t1 + 1, t2 - t1 - 1) : std::string();
    // 只有当前进程就是 pending 里的新版本才清；回滚后的旧进程要留给 boot-check 判断
    if (target.empty() || otaBaseName(self_path) != target) return;
    if (unlink(p.c_str()) == 0) {
        logf_("[agent] ota pending cleared (%s)", target.c_str());
        // 新版本已确认生效（helper 握手通过并连上 relay）：本次 OTA 包不再需要，
        // 保留它只会让设备每次升级多占一份 2-3MB。回退靠 A/B 槽里的旧二进制，不靠包。
        std::string pkg = otaReadPackagePath(app_prefix_);
        if (!pkg.empty()) {
            otaRemovePackageFile(pkg, file_dir);
            unlink(otaStatePath(app_prefix_).c_str());
            logf_("[agent] ota: removed package %s", pkg.c_str());
        }
    }
}

void AgentApp::cleanupOtaPackages() {
    if (file_dir.empty()) return;
    std::string keep;
    // 还在待确认/回滚状态时保留本次包，避免重试时重新传输；确认后全部清掉。
    if (hasOtaPending()) keep = otaReadPackagePath(app_prefix_);
    otaPrunePackages(file_dir, keep);
}

void AgentApp::onReady() {
    // 只有主程序和 root 辅助进程都健康、兼容时才清除升级待确认标记。
    // 失败就保留 pending 并退出，让 boot-check 的启动计数执行主进程回滚。
    if (hasOtaPending() && otaUnderSystemd()) {
        std::string err;
        if (!rtsysop::rootHelperProbe(err)) {
            logf_e_("[agent] ota: helper confirmation failed: %s", err.c_str());
            _exit(1);
        }
    }
    ota_connected_ = true;
    clearOtaPending();
    cleanupOtaPackages();
    sendSysinfo();
    // 自更新：开启 auto_update 时上线立即检查一次，之后每 10 分钟再问一次；
    // relay 匹配仓库新包后仍走标准 OTA 任务下发，失败由 boot-check 回滚。
    sendOtaCheck();
}

void AgentApp::sendOtaCheck() {
    if (!allow_ota || !allow_auto_update) return;
    if (strncmp(devid, "a:", 2) == 0) return;   // 按需 agent 不支持 OTA
    if (!ota_check_timer_) {
        ota_check_timer_ = htimer_add(
            loop,
            [](htimer_t* t) {
                auto* app = (AgentApp*)hevent_userdata(t);
                if (app && app->ready()) app->sendOtaCheck();
            },
            10 * 60 * 1000, INFINITE);
        if (ota_check_timer_) hevent_set_userdata(ota_check_timer_, this);
    }
    if (!io) return;
    rtnp::send(io, rtnp::OTA_CHECK, 0, NULL, 0);
    logf_("[agent] ota auto-check sent");
}

void AgentApp::scheduleAgentRestart(uint32_t sid, const std::string& installed) {
    ota_restart_sid_ = sid;
    ota_installed_path_ = installed;
    ota_flush_ticks_ = 0;
    htimer_t* t = htimer_add(
        loop,
        [](htimer_t* tm) {
            auto* app = (AgentApp*)hevent_userdata(tm);
            // ACK 还在用户态缓冲就退出会丢帧；最多等 2s。
            // 连接已断开时 io 为空，直接重启（relay 会按超时处理）。
            if (app->io != NULL && !hio_write_is_complete(app->io) && ++app->ota_flush_ticks_ < 40) return;
            app->restartAgentNow();
        },
        50, INFINITE);
    hevent_set_userdata(t, this);
}

void AgentApp::restartAgentNow() {
    // 新进程要重新建立 relay 连接，不能继承旧 socket
    for (int fd = 3; fd < 1024; ++fd) fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (otaUnderSystemd()) {
        // unit 配置 Restart=always：直接退出，让 systemd 重新执行软链与 ExecStartPre
        // 的启动计数。目标设备不一定安装 sudo；不向低权限账号授予重启服务权限。
        logf_("[agent] ota restart via systemd Restart=always");
        _exit(0);
    }
    std::vector<char*> av;
    for (auto& s : saved_argv) av.push_back(const_cast<char*>(s.c_str()));
    av.push_back(NULL);
    execv(ota_installed_path_.c_str(), av.data());
    int e = errno;
    logf_("[agent] ota restart failed: %s", strerror(e));
    // 非 systemd 布局：把软链切回上一个版本，避免下次启动继续跑坏文件
    std::string prev;
    {
        FILE* fp = fopen((app_prefix_ + "/state/previous").c_str(), "r");
        if (fp) {
            char line[512] = {0};
            if (fgets(line, sizeof(line), fp)) {
                std::string s(line);
                size_t t = s.find('\t');
                prev = s.substr(0, t == std::string::npos ? s.size() : t);
                while (!prev.empty() && (prev.back() == '\n' || prev.back() == '\r')) prev.pop_back();
            }
            fclose(fp);
        }
    }
    std::string link = app_prefix_ + "/bin/rtunnel-agent";
    if (!prev.empty() && access((app_prefix_ + "/bin/" + prev).c_str(), F_OK) == 0) {
        std::string tmp = link + ".tmp." + std::to_string((long)getpid());
        unlink(tmp.c_str());
        if (symlink(prev.c_str(), tmp.c_str()) == 0) rename(tmp.c_str(), link.c_str());
        logf_("[agent] ota rolled back to %s", prev.c_str());
    }
    nlohmann::json rj;
    rj["ok"] = false;
    rj["phase"] = "installed";
    rj["error"] = std::string("restart failed: ") + strerror(e);
    std::string s = rj.dump();
    rtnp::Writer w;
    w.str(s.c_str());
    if (io != NULL) rtnp::send(io, rtnp::OTA_APPLY_ACK, ota_restart_sid_, w.data, (uint16_t)w.len);
}

void AgentApp::handleOtaApply(const rtnp::Frame* f) {
    auto ack = [&](bool ok, const char* phase, const std::string& err) {
        nlohmann::json j;
        j["ok"] = ok;
        if (phase && phase[0]) j["phase"] = phase;
        if (!err.empty()) j["error"] = err.size() > 600 ? err.substr(0, 600) + "..." : err;
        if (!ok) logf_e_("[agent] ota: %s", err.c_str());
        std::string s = j.dump();
        rtnp::Writer w;
        w.str(s.c_str());
        rtnp::send(io, rtnp::OTA_APPLY_ACK, f->sid, w.data, (uint16_t)w.len);
    };

    if (f->type == rtnp::OTA_CANCEL) return; // 安装在同步流程里完成，收到时已无法中止
    if (!allow_ota) {
        ack(false, NULL, "ota disabled");
        return;
    }
    if (strncmp(devid, "a:", 2) == 0) {
        ack(false, NULL, "on-demand agent");
        return;
    }

    rtnp::Reader r(f->payload, f->len);
    static char body[4096];
    r.str(body, sizeof(body));
    auto j = nlohmann::json::parse(r.err ? std::string() : std::string(body), nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        ack(false, NULL, "bad json");
        return;
    }
    std::string path = j.value("path", "");
    std::string version = j.value("version", "");
    uint64_t size = j.value("size", (uint64_t)0);
    std::string sha = j.value("sha256", "");
    if (!otaVersionOk(version) || size == 0 || size > 64ULL * 1024 * 1024 || sha.size() != 64) {
        ack(false, NULL, "bad params");
        return;
    }
    std::string base = file_dir;
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    if (path.size() <= base.size() || path.compare(0, base.size(), base) != 0 || path[base.size()] != '/' || path.find("..") != std::string::npos) {
        ack(false, NULL, "path outside file_dir");
        return;
    }
    struct stat st {};
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size != size) {
        ack(false, NULL, "file missing or size mismatch");
        return;
    }
    if (self_path.empty()) {
        ack(false, NULL, "self path unknown");
        return;
    }
    // 分发通道落盘是 0644，自检前先补可执行位
    if (chmod(path.c_str(), 0755) != 0) {
        ack(false, NULL, "chmod failed");
        return;
    }

    std::string sha_got = sha256File(path);
    if (sha_got.empty() || sha_got != sha) {
        ack(false, NULL, "sha256 mismatch");
        return;
    }

    std::string raw;
    if (path.size() < 8 || path.compare(path.size() - 7, 7, ".tar.gz") != 0) {
        ack(false, NULL, "not a .tar.gz package");
        return;
    }
    {
        std::string buf;
        if (!otaReadFile(path, buf)) {
            ack(false, NULL, "read package failed");
            return;
        }
        if (!gzipDecompress(buf.data(), buf.size(), raw, 128ULL * 1024 * 1024) || raw.empty()) {
            ack(false, NULL, "gunzip failed");
            return;
        }
        logf_("[agent] ota: gunzip %s -> %zu bytes", path.c_str(), raw.size());
    }
    if (!rtopkg::isTar(raw)) {
        ack(false, NULL, "package is not a tar archive");
        return;
    }

    {
        if (app_prefix_.empty()) {
            ack(false, NULL, "unexpected install layout");
            return;
        }
        std::string staging = app_prefix_ + "/.ota/" + std::to_string((long)getpid());
        rtopkg::removeTree(staging);
        std::string err;
        if (!rtopkg::extract(raw, staging, err)) {
            ack(false, NULL, "unpack: " + err);
            return;
        }
        struct StageGuard {
            std::string p;
            ~StageGuard() { if (!p.empty()) rtopkg::removeTree(p); }
        } stage_guard{staging};

        std::string pkgroot;
        if (!rtopkg::resolveRoot(staging, pkgroot, err)) {
            ack(false, NULL, "package: " + err);
            return;
        }
        rtopkg::Manifest m;
        if (!rtopkg::readManifest(pkgroot, m, err)) {
            ack(false, NULL, "manifest: " + err);
            return;
        }
        if (m.version != version) {
            ack(false, NULL, "manifest version mismatch");
            return;
        }
        if (m.arch != otaHostArch()) {
            ack(false, NULL, "arch mismatch: package " + m.arch + ", host " + otaHostArch());
            return;
        }
        std::string pkgbin = pkgroot + "/" + m.binary;
        if (stat(pkgbin.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            ack(false, NULL, "package binary missing");
            return;
        }
        chmod(pkgbin.c_str(), 0755);

        std::string probe;
        if (!otaProbe(pkgbin, version, probe)) {
            std::string e = "version probe failed";
            if (!probe.empty()) e += ": " + probe;
            ack(false, NULL, e);
            return;
        }
        ack(true, "verified", "");
        // 先记下包路径：新版本确认后据此删除本次升级包（重启后由新进程读）。
        otaRecordPackagePath(app_prefix_, path);

        std::string log;
        int rc = otaRunInstaller(app_prefix_, pkgroot, m.variant, version, otaUnderSystemd(), log);
        if (rc != 0) {
            std::string e = (rc == -2) ? "install timeout" : "install failed";
            if (rc > 0) e += " (" + std::to_string(rc) + ")";
            if (!log.empty()) e += ": " + log;
            ack(false, NULL, e);
            return;
        }
        // A/B 槽位布局下目标以 install.sh 的 INSTALLED= 为准；兜底走当前软链
        std::string installed = app_prefix_ + "/bin/rtunnel-agent";
        size_t ip = log.find("INSTALLED=");
        if (ip != std::string::npos) {
            size_t start = ip + 10;
            size_t end = log.find(' ', start);
            std::string v = log.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!v.empty() && v[0] == '/') installed = v;
        }
        logf_("[agent] ota installed %s -> %s", version.c_str(), installed.c_str());
        ack(true, "installed", "");
        scheduleAgentRestart(f->sid, installed);
        return;
    }
}
