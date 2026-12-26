#include "relay_update.hpp"

#include "agent/ota_pkg.hpp"
#include "common/fs_util.hpp"
#include "common/gzip_util.hpp"
#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "cpputil/json.hpp"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <dirent.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace {

const size_t kMaxPkgBytes = 128ULL * 1024 * 1024;
const char* kSlotA = "rtunnel-relay-a";
const char* kSlotB = "rtunnel-relay-b";
const char* kLinkName = "rtunnel-relay";

std::atomic<bool> g_update_exit{false};

std::string baseName(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string dirName(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? std::string() : p.substr(0, s);
}

bool regularFile(const std::string& p) {
    struct stat st {};
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool readFileLimited(const std::string& path, size_t max_bytes, std::string& out, std::string& err) {
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        err = "打开安装包失败: " + std::string(strerror(errno));
        return false;
    }
    struct stat st {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > max_bytes) {
        close(fd);
        err = "安装包大小不合法";
        return false;
    }
    out.resize((size_t)st.st_size);
    size_t off = 0;
    while (off < out.size()) {
        ssize_t n = read(fd, &out[off], out.size() - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            close(fd);
            err = "读取安装包失败";
            return false;
        }
        off += (size_t)n;
    }
    close(fd);
    return true;
}

// 把一个普通文件完整复制到同目录临时文件再 rename；避免覆盖正在执行的 inode。
bool copyFileAtomic(const std::string& src, const std::string& dest, mode_t mode,
                    const std::string& tmp_prefix, std::string& err) {
    std::string tmp = tmp_prefix + "." + std::to_string((long)getpid());
    unlink(tmp.c_str());
    int in = open(src.c_str(), O_RDONLY);
    if (in < 0) {
        err = "打开新版本可执行文件失败: " + std::string(strerror(errno));
        return false;
    }
    int out = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL, mode);
    if (out < 0) {
        err = "创建槽位文件失败: " + std::string(strerror(errno));
        close(in);
        return false;
    }
    fchmod(out, mode);
    char buf[64 * 1024];
    bool ok = true;
    while (ok) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            off += w;
        }
    }
    close(in);
    if (ok && fsync(out) != 0) ok = false;
    if (close(out) != 0) ok = false;
    if (!ok) {
        err = "复制新版本到槽位失败: " + std::string(strerror(errno));
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), dest.c_str()) != 0) {
        err = "替换槽位文件失败: " + std::string(strerror(errno));
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool copyTreeFiles(const std::string& src, const std::string& dst, std::string& err) {
    struct stat st {};
    if (lstat(src.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        err = "更新资源目录不存在: " + src;
        return false;
    }
    if (!rtfs::mkdirs(dst)) {
        err = "创建更新资源目录失败: " + dst;
        return false;
    }
    DIR* dir = opendir(src.c_str());
    if (!dir) {
        err = "打开更新资源目录失败: " + src;
        return false;
    }
    bool ok = true;
    while (dirent* ent = readdir(dir)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        const std::string from = src + "/" + name;
        const std::string to = dst + "/" + name;
        struct stat child {};
        if (lstat(from.c_str(), &child) != 0) {
            err = "读取更新资源失败: " + from;
            ok = false;
            break;
        }
        if (S_ISDIR(child.st_mode)) {
            ok = copyTreeFiles(from, to, err);
        } else if (S_ISREG(child.st_mode)) {
            ok = copyFileAtomic(from, to, child.st_mode & 0777, to + ".tmp", err);
        } else {
            err = "更新资源包含不支持的文件类型: " + from;
            ok = false;
        }
        if (!ok) break;
    }
    closedir(dir);
    return ok;
}

// 跑 <new-binary> --version，2s 超时；输出必须与目标版本完全一致
bool probeVersion(const std::string& path, const std::string& expect, std::string& got) {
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
    ssize_t rd = read(pfd[0], buf, sizeof(buf) - 1);
    close(pfd[0]);
    if (!exited) return false;
    if (rd > 0) {
        n = (size_t)rd;
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
            buf[--n] = '\0';
        got.assign(buf, n);
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return false;
    return got == expect;
}

std::string pickStageBase(const std::string& prefix) {
    std::string state = prefix + "/state";
    if (access(state.c_str(), W_OK | X_OK) == 0) return state;
    if (access(prefix.c_str(), W_OK | X_OK) == 0) return prefix;
    return "/tmp";
}

// 原子切换软链：先建临时软链再 rename 覆盖，任何时刻 rtunnel-relay 都指向完整目标。
bool switchLinkAtomic(const std::string& bin, const std::string& target, std::string& err) {
    std::string link = bin + "/" + kLinkName;
    std::string tmp = bin + "/." + kLinkName + ".tmp." + std::to_string((long)getpid());
    unlink(tmp.c_str());
    if (symlink(target.c_str(), tmp.c_str()) != 0) {
        err = "创建软链失败: " + std::string(strerror(errno));
        return false;
    }
    if (rename(tmp.c_str(), link.c_str()) != 0) {
        err = "切换软链失败: " + std::string(strerror(errno));
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

void recordPrevious(const std::string& prefix, const std::string& prev) {
    std::string state = prefix + "/state";
    mkdir(state.c_str(), 0750);
    std::string pending = state + "/pending";
    unlink(pending.c_str());
    std::string prevf = state + "/previous";
    if (prev.empty()) {
        unlink(prevf.c_str());
        return;
    }
    std::string tmp = prevf + ".tmp." + std::to_string((long)getpid());
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) return;
    fprintf(f, "%s\trtunnel-relay.service\n", prev.c_str());
    fclose(f);
    rename(tmp.c_str(), prevf.c_str());
}

}  // namespace

std::string relayHostArch() {
    struct utsname u {};
    if (uname(&u) == 0 && u.machine[0]) return u.machine;
    return std::string();
}

std::string relaySelfPrefix() {
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return std::string();
    buf[n] = '\0';
    std::string exe(buf);
    std::string name = baseName(exe);
    // 安装布局里运行的是槽位实体（rtunnel-relay-a/b）或旧版版本化实体。
    if (name.compare(0, 14, "rtunnel-relay-") != 0) return std::string();
    if (name == "rtunnel-relay-embedded") return std::string();
    std::string bin = dirName(exe);
    if (baseName(bin) != "bin") return std::string();
    std::string prefix = dirName(bin);
    if (prefix.empty() || !regularFile(prefix + "/install.sh")) return std::string();
    return prefix;
}

bool relaySelfWritable(const std::string& prefix, std::string& err) {
    if (prefix.empty()) {
        err = "当前进程不是按安装布局启动的（不是从 bin/rtunnel-relay-a|b 软链运行），无法自更新";
        return false;
    }
    std::string bin = prefix + "/bin";
    if (access(bin.c_str(), W_OK | X_OK) != 0) {
        err = "relay 运行用户对 " + bin + " 没有写权限；请先用 root 重装一次 relay（新安装器会把 bin 目录交给 rtunnel）";
        return false;
    }
    return true;
}

bool relayInstallSelf(const std::string& pkg_abs, const std::string& version,
                      const std::string& prefix, std::string& installed_out,
                      std::string& err) {
    if (!regularFile(pkg_abs)) {
        err = "安装包不存在";
        return false;
    }
    // 自更新包必须有 .sha256 旁车文件并严格核对：缺失或格式不对都拒绝，
    // 避免仓库里的损坏/被替换二进制直接重启生效。
    std::string sidecar = pkg_abs + ".sha256";
    if (!regularFile(sidecar)) {
        err = "安装包缺少 .sha256 校验文件，拒绝自更新";
        return false;
    }
    std::string sc;
    if (!readFileLimited(sidecar, 4096, sc, err)) return false;
    size_t b = 0, e = 0;
    while (b < sc.size() && isspace((unsigned char)sc[b])) ++b;
    e = b;
    while (e < sc.size() && isxdigit((unsigned char)sc[e])) ++e;
    std::string want = sc.substr(b, e - b);
    if (want.size() != 64) {
        err = "安装包 .sha256 文件格式不对，拒绝自更新";
        return false;
    }
    {
        std::string got = rtutil::sha256File(pkg_abs);
        if (got != want) {
            err = "安装包 sha256 校验失败";
            return false;
        }
    }

    std::string gz;
    if (!readFileLimited(pkg_abs, kMaxPkgBytes, gz, err)) return false;
    std::string raw;
    if (!gzipDecompress(gz.data(), gz.size(), raw, 256ULL * 1024 * 1024) || raw.empty()) {
        err = "解压安装包失败";
        return false;
    }
    if (!rtopkg::isTar(raw)) {
        err = "安装包不是 tar.gz";
        return false;
    }
    struct timespec ts {};
    clock_gettime(CLOCK_REALTIME, &ts);
    std::string staging = pickStageBase(prefix) + "/.self-update-" + std::to_string((long)getpid()) +
                          "-" + std::to_string((long long)ts.tv_sec) + "-" +
                          std::to_string(ts.tv_nsec / 1000);
    rtfs::removeTree(staging);
    struct StageGuard {
        std::string p;
        ~StageGuard() { if (!p.empty()) rtfs::removeTree(p); }
    } guard{staging};

    if (!rtopkg::extract(raw, staging, err)) {
        err = "解包失败: " + err;
        return false;
    }
    std::string pkgroot;
    if (!rtopkg::resolveRoot(staging, pkgroot, err)) {
        err = "安装包目录不合法: " + err;
        return false;
    }
    rtopkg::Manifest m;
    if (!rtopkg::readManifest(pkgroot, m, err)) {
        err = "manifest 不合法: " + err;
        return false;
    }
    if (m.name != "rtunnel-relay") {
        err = "安装包组件不是 rtunnel-relay: " + m.name;
        return false;
    }
    if (m.version != version) {
        err = "安装包版本与目标不一致: 包 " + m.version + "，目标 " + version;
        return false;
    }
    if (m.arch != relayHostArch()) {
        err = "架构不匹配: 包 " + m.arch + "，本机 " + relayHostArch();
        return false;
    }
    std::string pkgbin = pkgroot + "/" + m.binary;
    if (m.binary.empty() || m.binary.find("..") != std::string::npos || !regularFile(pkgbin)) {
        err = "安装包里缺少可执行文件";
        return false;
    }
    chmod(pkgbin.c_str(), 0755);
    std::string probe_got;
    if (!probeVersion(pkgbin, version, probe_got)) {
        err = "版本自检失败: 期望 " + version + "，实际 " + (probe_got.empty() ? "无法执行" : probe_got);
        return false;
    }

    std::string bin = prefix + "/bin";
    std::string link = bin + "/" + kLinkName;
    char target[PATH_MAX];
    ssize_t tn = readlink(link.c_str(), target, sizeof(target) - 1);
    std::string cur;
    if (tn > 0) {
        target[tn] = '\0';
        cur = baseName(std::string(target));
    }
    // 当前指向 a 就写 b，指向 b（或旧版本化实体/无软链）就写 a
    std::string next_slot = (cur == kSlotA) ? kSlotB : kSlotA;

    std::string dest = bin + "/" + next_slot;
    if (!copyFileAtomic(pkgbin, dest, 0755, bin + "/." + next_slot + ".tmp", err)) return false;
    // 动态链接包带 lib/libhv.so：先原子替换 prefix/lib/libhv.so 再切软链。
    // 正在运行的进程已映射旧 inode，不受覆盖影响；新槽位起来时按 $ORIGIN/../lib 加载新库。
    std::string pkg_lib = pkgroot + "/lib/libhv.so";
    if (regularFile(pkg_lib)) {
        std::string libdir = prefix + "/lib";
        if (!rtfs::mkdirs(libdir)) {
            err = "创建 lib 目录失败: " + libdir;
            return false;
        }
        if (!copyFileAtomic(pkg_lib, libdir + "/libhv.so", 0755, libdir + "/.libhv.so.tmp", err))
            return false;
    }
    // 自更新也同步包内运行时资源，避免新加入的 benchmark/夹具只存在于暂存目录。
    const std::string pkg_benchmarks = pkgroot + "/benchmarks";
    if (access(pkg_benchmarks.c_str(), F_OK) == 0 &&
        !copyTreeFiles(pkg_benchmarks, prefix + "/benchmarks", err)) {
        return false;
    }
    if (!switchLinkAtomic(bin, next_slot, err)) return false;

    recordPrevious(prefix, cur);
    logf_("[relay] self-update slot %s -> %s (version %s)", cur.empty() ? "?" : cur.c_str(),
          next_slot.c_str(), version.c_str());
    installed_out = dest;
    return true;
}

void relayMarkUpdateExit() {
    g_update_exit.store(true);
}

bool relayUpdateExitRequested() {
    return g_update_exit.load();
}
