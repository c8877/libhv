#include "fs_service.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

// openat2 的内核 ABI；即使头文件里没有也可以手写。
#if defined(__linux__) && (defined(SYS_openat2) || defined(__NR_openat2))
#define RTFS_HAVE_OPENAT2 1
#ifndef SYS_openat2
#define SYS_openat2 __NR_openat2
#endif
#ifndef RESOLVE_BENEATH
#define RESOLVE_BENEATH 0x08
#endif
#ifndef RESOLVE_NO_MAGICLINKS
#define RESOLVE_NO_MAGICLINKS 0x02
#endif
struct rtfs_open_how {
    uint64_t flags;
    uint64_t mode;
    uint64_t resolve;
};
#endif

namespace rtfs {

namespace {

int errCode(int e) {
    switch (e) {
    case 0: return OK;
    case ENOENT: return NOT_FOUND;
    case EACCES:
    case EPERM:
    case ELOOP:
    case EXDEV: return FORBIDDEN;
    case EEXIST:
    case ENOTEMPTY:
    case EISDIR: return CONFLICT;
    case ENOSPC: return NO_SPACE;
    case EFBIG: return TOO_LARGE;
    case ENOTDIR:
    case ENAMETOOLONG:
    case EINVAL: return BAD_REQUEST;
    default: return IO_ERROR;
    }
}

std::string msg(const std::string& what, int e) {
    return what + ": " + strerror(e);
}

// 统一路径格式：必须以 / 开头，拒绝 "." / ".." / 空组件。
bool normalize(const std::string& in, std::string& out, std::string& err) {
    if (in.empty() || in[0] != '/') {
        err = "path must be absolute";
        return false;
    }
    if (in.size() > 4096) {
        err = "path too long";
        return false;
    }
    std::string s;
    size_t i = 1;
    while (i <= in.size()) {
        size_t j = in.find('/', i);
        std::string part = in.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (!part.empty()) {
            if (part == "." || part == "..") {
                err = "path may not contain . or ..";
                return false;
            }
            if (part.find('\0') != std::string::npos || part.size() > 255) {
                err = "invalid path component";
                return false;
            }
            s += '/';
            s += part;
        }
        if (j == std::string::npos) break;
        i = j + 1;
    }
    out = s.empty() ? "/" : s;
    return true;
}

bool validName(const std::string& name, std::string& err) {
    if (name.empty() || name == "." || name == "..") {
        err = "invalid name";
        return false;
    }
    if (name.size() > 255 || name.find('/') != std::string::npos || name.find('\0') != std::string::npos) {
        err = "invalid name";
        return false;
    }
    return true;
}

std::string modeString(mode_t m) {
    char s[11];
    s[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b' : S_ISFIFO(m) ? 'p' : S_ISSOCK(m) ? 's' : '-';
    const char* rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; ++i) s[1 + i] = (m & (1 << (8 - i))) ? rwx[i] : '-';
    s[10] = '\0';
    return std::string(s);
}

std::string randomId() {
    unsigned char b[12];
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    if (fd >= 0) {
        got = (size_t)::read(fd, b, sizeof(b));
        ::close(fd);
    }
    if (got != sizeof(b)) {
        uint64_t seed = (uint64_t)time(nullptr) ^ ((uint64_t)getpid() << 32);
        for (size_t i = 0; i < sizeof(b); ++i) {
            seed = seed * 6364136223846793005ull + 1;
            b[i] = (unsigned char)(seed >> 33);
        }
    }
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(sizeof(b) * 2);
    for (size_t i = 0; i < sizeof(b); ++i) {
        out.push_back(hex[b[i] >> 4]);
        out.push_back(hex[b[i] & 15]);
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------- 生命周期

int Service::open(const Config& cfg, std::string& err) {
    Config nc = cfg;
    if (nc.root.empty() || nc.root[0] != '/') {
        err = "file root must be absolute";
        return BAD_REQUEST;
    }
    if (nc.chunk < 4096) nc.chunk = 4096;
    if (nc.chunk > 30 * 1024) nc.chunk = 30 * 1024;

    // 先打开新根目录再切换，失败时保留原配置（运行期改配置不中断现有服务）。
    int fd = ::open(nc.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT && nc.rw) {
        // 默认根目录不存在时按需创建；父目录不存在则仍失败
        if (::mkdir(nc.root.c_str(), 0755) == 0) {
            fd = ::open(nc.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        }
    }
    if (fd < 0) {
        err = msg("open root " + nc.root, errno);
        return errCode(errno);
    }
    std::string real = nc.root;
    char buf[4096];
    if (::realpath(nc.root.c_str(), buf) != nullptr) real = buf;
    while (real.size() > 1 && real.back() == '/') real.pop_back();

    std::lock_guard<std::mutex> lk(mu_);
    closeLocked();
    cfg_ = nc;
    root_fd_ = fd;
    root_real_ = real;
    return OK;
}

void Service::close() {
    std::lock_guard<std::mutex> lk(mu_);
    closeLocked();
}

void Service::closeLocked() {
    for (auto& kv : uploads_) {
        if (kv.second.fd >= 0) ::close(kv.second.fd);
        if (kv.second.dir_fd >= 0) {
            if (!kv.second.tmp.empty()) ::unlinkat(kv.second.dir_fd, kv.second.tmp.c_str(), 0);
            ::close(kv.second.dir_fd);
        }
    }
    uploads_.clear();
    if (root_fd_ >= 0) {
        ::close(root_fd_);
        root_fd_ = -1;
    }
    root_real_.clear();
}

bool Service::checkToken(const std::string& token) const {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_.token.empty() || token == cfg_.token;
}

std::string Service::realPath(const std::string& path) {
    std::string full = root_real_;
    if (path != "/" && !path.empty()) full += path;
    char buf[4096];
    if (::realpath(full.c_str(), buf) == nullptr) return std::string();
    return std::string(buf);
}

bool Service::beneathRoot(const std::string& real) const {
    if (real.empty()) return false;
    if (real == root_real_) return true;
    if (root_real_ == "/") return real.size() > 1 && real[0] == '/';
    return real.size() > root_real_.size() && real.compare(0, root_real_.size(), root_real_) == 0 && real[root_real_.size()] == '/';
}

// ---------------------------------------------------------------- 路径解析

int Service::openAt(const std::string& path, int flags, int& fd, std::string& err) {
    std::string rel;
    if (!normalize(path, rel, err)) return BAD_REQUEST;
    if (root_fd_ < 0) {
        err = "file service not ready";
        return IO_ERROR;
    }
    // 根目录挂到 / 时，拒绝伪文件系统和设备节点。
    if (root_real_ == "/" && rel.size() > 1) {
        static const char* deny[] = {"/proc", "/sys", "/dev"};
        for (auto d : deny) {
            size_t n = strlen(d);
            if (rel.compare(0, n, d) == 0 && (rel.size() == n || rel[n] == '/')) {
                err = "path is not allowed";
                return FORBIDDEN;
            }
        }
    }
    const char* r = rel == "/" ? "." : rel.c_str() + 1;

#ifdef RTFS_HAVE_OPENAT2
    {
        rtfs_open_how how;
        how.flags = (uint64_t)(flags | O_CLOEXEC);
        how.mode = 0;
        how.resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS;
        long nfd = ::syscall(SYS_openat2, root_fd_, r, &how, sizeof(how));
        if (nfd >= 0) {
            fd = (int)nfd;
            return OK;
        }
        if (errno != ENOSYS && errno != EINVAL) {
            err = msg("open " + path, errno);
            return errCode(errno);
        }
    }
#endif
    // 回退：realpath 前缀校验。只在没有 openat2 的内核上使用。
    std::string real = realPath(rel);
    if (real.empty()) {
        err = msg("open " + path, errno);
        return errCode(errno);
    }
    if (!beneathRoot(real)) {
        err = "path escapes file root";
        return FORBIDDEN;
    }
    int nfd = ::open(real.c_str(), flags | O_CLOEXEC);
    if (nfd < 0) {
        err = msg("open " + path, errno);
        return errCode(errno);
    }
    fd = nfd;
    return OK;
}

int Service::parentAt(const std::string& path, int& pfd, std::string& name, std::string& err) {
    std::string rel;
    if (!normalize(path, rel, err)) return BAD_REQUEST;
    if (rel == "/") {
        err = "root directory cannot be modified";
        return FORBIDDEN;
    }
    size_t slash = rel.find_last_of('/');
    std::string parent = slash == 0 ? "/" : rel.substr(0, slash);
    name = rel.substr(slash + 1);
    if (!validName(name, err)) return BAD_REQUEST;
    int fd = -1;
    int rc = openAt(parent, O_RDONLY | O_DIRECTORY, fd, err);
    if (rc != OK) return rc;
    pfd = fd;
    return OK;
}

// 浏览 / 变更 / 下载与上传三段实现分别放在 .inc，按顺序包含在本命名空间里。
#include "fs_service_browse.inc"
#include "fs_service_write.inc"
#include "fs_service_io.inc"

} // namespace rtfs
