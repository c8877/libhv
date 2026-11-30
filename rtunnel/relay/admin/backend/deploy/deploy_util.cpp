// 部署模块的内部工具：参数校验、凭据落盘、SSH 执行封装、安装包扫描、作业日志。
//
// 拆自 api_deploy.cpp 的匿名 namespace；现在由 deploy_internal.hpp 声明，
// 接口侧（hosts / jobs）各自只保留 handler。
#include "deploy/deploy_internal.hpp"

#include "common/logging.hpp"
#include "cpputil/hstring.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <mutex>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;

// ---------------------------------------------------------------- 小工具

// 目标地址：字母数字和 . : _ -（IPv6 用冒号），不允许以 - 开头（避免被当成 ssh 选项）
bool dSafeHost(const std::string& s) {
    if (s.empty() || s.size() > 255 || s[0] == '-') return false;
    for (char c : s) {
        if (!isalnum((unsigned char)c) && c != '.' && c != ':' && c != '_' && c != '-') return false;
    }
    return true;
}

// 用户名/设备号/组件名这类单段标识
bool dSafeToken(const std::string& s, size_t maxlen) {
    if (s.empty() || s.size() > maxlen || s[0] == '-') return false;
    for (char c : s) {
        if (!isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

// 远端绝对路径：必须以 / 开头，不能有 ..，字符集收窄
bool dSafeAbsPath(const std::string& s) {
    if (s.empty() || s[0] != '/' || s.size() > 200) return false;
    if (s.find("..") != std::string::npos) return false;
    for (char c : s) {
        if (!isalnum((unsigned char)c) && c != '/' && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

// 端口列表 "22,8080,9000-9010"
bool dSafePorts(const std::string& s) {
    if (s.empty()) return true;
    if (s.size() > 200) return false;
    for (char c : s) {
        if (!isdigit((unsigned char)c) && c != ',' && c != '-') return false;
    }
    return true;
}

std::string dQuote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

std::string dBaseDir(const std::string& db_path) {
    size_t slash = db_path.find_last_of('/');
    std::string dir = (slash == std::string::npos) ? std::string(".") : db_path.substr(0, slash);
    return dir + "/deploy";
}

bool dEnsureDir(const std::string& path) {
    if (mkdir(path.c_str(), 0700) == 0) return true;
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool dWriteFile(const std::string& path, const std::string& data, mode_t mode) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        ssize_t w = write(fd, data.data() + off, data.size() - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    close(fd);
    return off == data.size();
}

bool dReadFile(const std::string& path, std::string& out) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return false;
    char buf[4096];
    size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f);
    return true;
}

std::string dNowStamp() {
    time_t now = time(nullptr);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmv);
    return std::string(buf);
}

// ---------------------------------------------------------------- 取消

// 请求取消的作业：接口线程写，执行线程在读循环里尽快看到。
static std::mutex          g_run_mu;
static std::set<long long> g_cancel;

void dCancelAdd(long long job_id) {
    std::lock_guard<std::mutex> lk(g_run_mu);
    g_cancel.insert(job_id);
}

void dCancelClear(long long job_id) {
    std::lock_guard<std::mutex> lk(g_run_mu);
    g_cancel.erase(job_id);
}

bool dCanceled(long long job_id) {
    std::lock_guard<std::mutex> lk(g_run_mu);
    return g_cancel.count(job_id) > 0;
}

// ---------------------------------------------------------------- 主机

void dFillHost(const std::string& db_path, const json& h, DeployHostCtx& out) {
    out.id = h.value("id", (long long)0);
    out.name = h.value("name", std::string());
    out.host = h.value("host", std::string());
    out.user = h.value("username", std::string());
    out.auth = h.value("auth", std::string("password"));
    out.note = h.value("note", std::string());
    out.port = h.value("port", 22);
    out.sudo = h.value("sudo", false);
    std::string base = dBaseDir(db_path);
    out.known_hosts = base + "/known_hosts";
    if (out.auth == "key") {
        std::string path = base + "/" + std::to_string(out.id) + ".key";
        dReadFile(path, out.secret);
        chmod(path.c_str(), 0600);
    } else {
        dReadFile(base + "/" + std::to_string(out.id) + ".secret", out.secret);
        while (!out.secret.empty() &&
               (out.secret.back() == '\n' || out.secret.back() == '\r'))
            out.secret.pop_back();
    }
}

std::string dSudoPrefix(const DeployHostCtx& h) {
    if (!h.sudo) return std::string();
    // 有密码时用 sudo -S 从 stdin 读；密钥登录一般已免密 sudo
    if (h.auth == "password") return "sudo -S -p '' ";
    return "sudo -n ";
}

StepOut dRemote(DeployConn& c, const std::string& cmd, int timeout_s, long long job_id) {
    StepOut r;
    std::string err;
    if (!c.ensure("连不上目标主机：", err)) {
        r.err = err;
        return r;
    }
    std::string stdin_data;
    if (c.h.sudo && c.h.auth == "password") stdin_data = c.h.secret + "\n";
    auto res = c.ssh.exec(cmd, stdin_data, timeout_s, [job_id] { return dCanceled(job_id); });
    r.out = res.out;
    if (res.ok) {
        r.ok = true;
        return r;
    }
    if (!res.err.empty()) {
        // 会话级错误（掉线/超时/取消）：下次调用重新连
        c.ready = false;
        c.ssh.close();
        r.err = res.err;
    } else {
        r.err = "退出码 " + std::to_string(res.status);
    }
    return r;
}

StepOut dUpload(DeployConn& c, const std::string& local, const std::string& remote,
                long long job_id) {
    StepOut r;
    std::string err;
    if (!c.ensure("连不上目标主机：", err)) {
        r.err = err;
        return r;
    }
    if (!c.ssh.upload(local, remote, 900, [job_id] { return dCanceled(job_id); }, err)) {
        if (!err.empty() && err != "已取消" && err != "上传超时") {
            c.ready = false;
            c.ssh.close();
        }
        r.err = err;
        return r;
    }
    r.ok = true;
    return r;
}

// ---------------------------------------------------------------- 安装包

// 包名约定：rtunnel-<component>[-<variant>]-<version>-<arch>.tar.gz
bool dParsePkg(const std::string& name, PkgInfo& p) {
    const std::string suffix = ".tar.gz";
    if (name.size() <= suffix.size() ||
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
        return false;
    std::string stem = name.substr(0, name.size() - suffix.size());
    if (stem.compare(0, 8, "rtunnel-") != 0) return false;
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= stem.size()) {
        size_t dash = stem.find('-', pos);
        parts.push_back(stem.substr(pos, (dash == std::string::npos ? stem.size() : dash) - pos));
        if (dash == std::string::npos) break;
        pos = dash + 1;
    }
    if (parts.size() < 4) return false;
    p.name = name;
    p.component = parts[1];
    if (p.component != "agent" && p.component != "relay" && p.component != "client") return false;
    p.arch = parts.back();
    p.version = parts[parts.size() - 2];
    if (p.component == "agent" && parts.size() >= 5) p.variant = parts[2];
    return true;
}

// 递归找 packages/ 下的安装包（布局与 publish.sh 一致，多深几层也能认出来）
void dWalkPackages(const std::string& dir, const std::string& rel, int depth,
                   std::vector<PkgInfo>& out) {
    if (depth > 3) return;
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        if (de->d_name[0] == '.') continue;
        std::string name = de->d_name;
        std::string child_rel = rel.empty() ? name : (rel + "/" + name);
        std::string full = dir + "/" + name;
        struct stat st{};
        if (lstat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            dWalkPackages(full, child_rel, depth + 1, out);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        PkgInfo p;
        if (!dParsePkg(name, p)) continue;
        p.path = "packages/" + child_rel;
        p.size = (long long)st.st_size;
        p.mtime_ms = (long long)st.st_mtime * 1000;
        out.push_back(p);
    }
    closedir(d);
}

bool dListPackages(const std::string& file_dir, std::vector<PkgInfo>& out) {
    std::string root = file_dir + "/packages";
    struct stat st{};
    if (stat(root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    dWalkPackages(root, std::string(), 0, out);
    std::sort(out.begin(), out.end(),
              [](const PkgInfo& a, const PkgInfo& b) { return a.mtime_ms > b.mtime_ms; });
    return true;
}

// 逐级建目录（上传时 packages/<组件>/<版本>/<架构> 可能还不存在）
bool dMkdirP(const std::string& path) {
    if (path.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= path.size()) {
        size_t slash = path.find('/', i);
        std::string part = path.substr(i, (slash == std::string::npos ? path.size() : slash) - i);
        if (!part.empty()) {
            if (cur.empty()) cur = part;
            else if (cur == "/") cur += part;
            else cur += "/" + part;
            if (!dEnsureDir(cur)) return false;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return true;
}

// ---------------------------------------------------------------- 作业日志

void dLog(AdminDb& db, long long job_id, const std::string& step, const std::string& line,
          const std::string& status, const std::string& error) {
    std::string add = "[" + dNowStamp() + "]" +
                      (step.empty() ? std::string(" ") : (" [" + step + "] ")) + line + "\n";
    db.deployJobUpdate(job_id, status.empty() ? "running" : status, step, error, add);
}
