#include "storage_file_ops.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <unordered_map>
#include <fcntl.h>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

using nlohmann::json;

namespace rtstorage {

namespace {

constexpr size_t kMaxListEntries = 2000;
constexpr size_t kMaxReadBytes = 65536;
constexpr size_t kMaxReadLimit = 1024 * 1024;


std::string errnoText(int e) {
    switch (e) {
    case EACCES:
    case EPERM:
        return "权限不足";
    case ENOENT:
        return "路径不存在";
    case EEXIST:
        return "已存在同名对象";
    case ENOTDIR:
        return "不是目录或路径中间项不是目录";
    case EISDIR:
        return "目标是目录";
    case ENOTEMPTY:
        return "目录非空";
    case ENOSPC:
        return "磁盘空间不足";
    case EROFS:
        return "只读文件系统";
    case ENAMETOOLONG:
        return "路径过长";
    case ELOOP:
        return "符号链接过多";
    case EXDEV:
        return "不能跨文件系统";
    case EBUSY:
        return "目标正在被使用";
    case EINVAL:
        return "参数无效";
    default:
        return std::string(strerror(e)) + " (" + std::to_string(e) + ")";
    }
}

json fail(const std::string& msg) {
    return json{{"ok", false}, {"error", msg}};
}

json okData(json data) {
    return json{{"ok", true}, {"data", std::move(data)}};
}

json failWithErrno(const std::string& action, int e) {
    return fail(action + "：" + errnoText(e));
}

// 合法路径必须以 / 开头，拒绝 . / .. / 空组件与 NUL；规范化掉重复斜杠。
bool normalize(const std::string& in, std::string& out, std::string& err) {
    if (in.empty() || in[0] != '/') {
        err = "路径必须是绝对路径";
        return false;
    }
    if (in.size() > 4096) {
        err = "路径过长";
        return false;
    }
    std::string s;
    size_t i = 1;
    while (i <= in.size()) {
        size_t j = in.find('/', i);
        std::string part = in.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (!part.empty()) {
            if (part == "." || part == "..") {
                err = "路径不能包含 . 或 ..";
                return false;
            }
            if (part.find('\0') != std::string::npos || part.size() > 255) {
                err = "路径片段非法";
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

bool validPath(const json& p, const char* key, std::string& path, std::string& err) {
    if (!p.contains(key) || !p[key].is_string()) {
        err = std::string("缺少参数 ") + key;
        return false;
    }
    return normalize(p[key].get<std::string>(), path, err);
}

json normalizeOrFail(const json& p, const char* key, std::string& path) {
    std::string err;
    if (!validPath(p, key, path, err)) return fail(err);
    return json::object();
}

std::string joinPath(const std::string& dir, const std::string& name) {
    if (dir == "/") return "/" + name;
    return dir + "/" + name;
}


std::string baseName(const std::string& path) {
    if (path == "/") return "/";
    size_t pos = path.rfind('/');
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

bool pseudoPath(const std::string& path) {
    static const char* kDeny[] = {"/proc", "/sys", "/dev"};
    for (const char* p : kDeny) {
        size_t n = strlen(p);
        if (path == p || (path.size() > n && path.compare(0, n, p) == 0 && path[n] == '/')) return true;
    }
    return false;
}

bool protectedSource(const std::string& path) {
    return path == "/" || pseudoPath(path);
}

bool writableTarget(const std::string& path) {
    return !pseudoPath(path);
}

std::string typeName(mode_t mode) {
    if (S_ISDIR(mode)) return "dir";
    if (S_ISREG(mode)) return "file";
    if (S_ISLNK(mode)) return "link";
    if (S_ISFIFO(mode)) return "fifo";
    if (S_ISSOCK(mode)) return "socket";
    if (S_ISCHR(mode)) return "char";
    if (S_ISBLK(mode)) return "block";
    return "other";
}

std::string modeString(mode_t m) {
    char s[11];
    s[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b' :
           S_ISFIFO(m) ? 'p' : S_ISSOCK(m) ? 's' : '-';
    const char* rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; ++i) s[1 + i] = (m & (1 << (8 - i))) ? rwx[i] : '-';
    s[10] = '\0';
    return std::string(s);
}

long long mtimeMs(const struct stat& st) {
#if defined(__linux__) || defined(__ANDROID__)
    return (long long)st.st_mtim.tv_sec * 1000 + st.st_mtim.tv_nsec / 1000000;
#else
    return (long long)st.st_mtime * 1000;
#endif
}

long long atimeMs(const struct stat& st) {
#if defined(__linux__) || defined(__ANDROID__)
    return (long long)st.st_atim.tv_sec * 1000 + st.st_atim.tv_nsec / 1000000;
#else
    return (long long)st.st_atime * 1000;
#endif
}

long long ctimeMs(const struct stat& st) {
#if defined(__linux__) || defined(__ANDROID__)
    return (long long)st.st_ctim.tv_sec * 1000 + st.st_ctim.tv_nsec / 1000000;
#else
    return (long long)st.st_ctime * 1000;
#endif
}

json makeEntry(const std::string& path, const std::string& name, const struct stat& st) {
    json e;
    e["name"] = name;
    e["path"] = path;
    e["type"] = typeName(st.st_mode);
    e["is_dir"] = S_ISDIR(st.st_mode);
    e["is_link"] = S_ISLNK(st.st_mode);
    e["size"] = (long long)st.st_size;
    e["mode"] = (long long)(st.st_mode & 07777);
    e["mode_str"] = modeString(st.st_mode);
    e["uid"] = (long long)st.st_uid;
    e["gid"] = (long long)st.st_gid;
    e["nlink"] = (long long)st.st_nlink;
    e["ino"] = (long long)st.st_ino;
    e["blocks"] = (long long)st.st_blocks;
    e["mtime_ms"] = mtimeMs(st);
    e["atime_ms"] = atimeMs(st);
    e["ctime_ms"] = ctimeMs(st);
    return e;
}

json statObject(const std::string& path, const std::string& name) {
    struct stat st{};
    if (lstat(path.c_str(), &st) != 0) return failWithErrno("读取属性失败", errno);
    json e = makeEntry(path, name, st);
    if (S_ISLNK(st.st_mode)) {
        char buf[4096];
        ssize_t n = readlink(path.c_str(), buf, sizeof(buf) - 1);
        if (n >= 0) {
            buf[n] = '\0';
            e["target"] = std::string(buf);
        }
    }
    char real[4096];
    if (realpath(path.c_str(), real) != nullptr) e["real_path"] = std::string(real);
    return e;
}

bool isUtf8Cont(unsigned char c) {
    return (c & 0xC0) == 0x80;
}

// 文本预览必须输出合法 UTF-8：非法字节与不可打印控制字符统一替换，避免 JSON dump 抛错。
std::string sanitizeText(const std::string& raw) {
    static const char kRep[] = "\xEF\xBF\xBD";
    std::string out;
    out.reserve(raw.size());
    size_t i = 0;
    while (i < raw.size()) {
        unsigned char c = (unsigned char)raw[i];
        size_t len = 0;
        if (c < 0x80) {
            len = 1;
        }
        else if ((c & 0xE0) == 0xC0) {
            len = 2;
            if (i + 1 < raw.size() && isUtf8Cont((unsigned char)raw[i + 1]) && c >= 0xC2) len = 2;
            else len = 0;
        }
        else if ((c & 0xF0) == 0xE0) {
            if (i + 2 < raw.size() && isUtf8Cont((unsigned char)raw[i + 1]) && isUtf8Cont((unsigned char)raw[i + 2])) {
                len = 3;
                unsigned char c1 = (unsigned char)raw[i + 1];
                if (c == 0xE0 && c1 < 0xA0) len = 0;
                if (c == 0xED && c1 >= 0xA0) len = 0;
            }
        }
        else if ((c & 0xF8) == 0xF0) {
            if (i + 3 < raw.size() && isUtf8Cont((unsigned char)raw[i + 1]) &&
                isUtf8Cont((unsigned char)raw[i + 2]) && isUtf8Cont((unsigned char)raw[i + 3])) {
                len = 4;
                unsigned char c1 = (unsigned char)raw[i + 1];
                if (c == 0xF0 && c1 < 0x90) len = 0;
                if (c > 0xF4 || (c == 0xF4 && c1 >= 0x90)) len = 0;
            }
        }
        if (len == 0) {
            out.append(kRep);
            ++i;
            continue;
        }
        if (len == 1) {
            if (c == '\0') {
                out.push_back(' ');
            }
            else if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') {
                out.push_back(' ');
            }
            else {
                out.push_back((char)c);
            }
        }
        else {
            out.append(raw, i, len);
        }
        i += len;
    }
    return out;
}

bool looksBinary(const std::string& raw) {
    if (raw.empty()) return false;
    size_t bad = 0;
    for (unsigned char c : raw) {
        if (c == 0) return true;
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') bad++;
    }
    return bad * 10 > raw.size() * 2;
}

std::string hexEncode(const std::string& raw) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(kHex[c >> 4]);
        out.push_back(kHex[c & 15]);
    }
    return out;
}

bool removeRecursive(const std::string& path, std::string& err) {
    struct stat st{};
    if (lstat(path.c_str(), &st) != 0) {
        err = errnoText(errno);
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        if (unlink(path.c_str()) != 0) {
            err = errnoText(errno);
            return false;
        }
        return true;
    }
    DIR* d = opendir(path.c_str());
    if (d == nullptr) {
        err = errnoText(errno);
        return false;
    }
    std::vector<std::string> names;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        names.push_back(ent->d_name);
    }
    closedir(d);
    for (const auto& n : names) {
        if (!removeRecursive(joinPath(path, n), err)) return false;
    }
    if (rmdir(path.c_str()) != 0) {
        err = errnoText(errno);
        return false;
    }
    return true;
}

struct UsageCacheItem {
    long long ts_ms = 0;
    json item;
};
std::mutex gUsageMu;
std::unordered_map<std::string, UsageCacheItem> gUsageCache;
const long long kUsageTtlMs = 20000;
long long wallMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}
void clearUsageCache() {
    std::lock_guard<std::mutex> lk(gUsageMu);
    gUsageCache.clear();
}

struct UsageAcc {
    unsigned long long disk = 0;
    unsigned long long apparent = 0;
    long long files = 0;
    long long dirs = 0;
    long long entries = 0;
    bool truncated = false;
    bool exhausted = false; // 只表示到达时间/条目上限；权限读不到的子项只标 partial，不中断兄弟项
    std::set<std::pair<unsigned long long, unsigned long long>> seen;
};

// 递归统计目录占用：按块计、不跨挂载点、硬链接只算一次、不跟随符号链接，并设时间与条目上限。
// 读不动/没权限的子项跳过，只把结果标成 truncated，页面会显示「≥」提示。
void walkUsage(const std::string& path, dev_t rootDev, UsageAcc& acc,
               const std::chrono::steady_clock::time_point& deadline, bool isRoot) {
    struct stat st {};
    if (lstat(path.c_str(), &st) != 0) return;
    if (isRoot && S_ISLNK(st.st_mode)) {
        if (stat(path.c_str(), &st) != 0) return;
    }
    if (!isRoot && (S_ISLNK(st.st_mode))) return;
    if (st.st_dev != rootDev) return;
    if (acc.exhausted) return;
    if (++acc.entries > 200000 || std::chrono::steady_clock::now() > deadline) {
        acc.truncated = true;
        acc.exhausted = true;
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        if (!isRoot) ++acc.dirs;
        DIR* d = opendir(path.c_str());
        if (d != nullptr) {
            struct dirent* ent;
            while ((ent = readdir(d)) != nullptr) {
                if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
                walkUsage(joinPath(path, ent->d_name), rootDev, acc, deadline, false);
                if (acc.exhausted) break;
            }
            closedir(d);
        }
        else {
            acc.truncated = true;
        }
        acc.disk += (unsigned long long)st.st_blocks * 512ULL;
    }
    else if (S_ISREG(st.st_mode)) {
        if (st.st_nlink > 1) {
            auto key = std::make_pair((unsigned long long)st.st_dev, (unsigned long long)st.st_ino);
            if (!acc.seen.insert(key).second) return;
        }
        ++acc.files;
        acc.apparent += (unsigned long long)st.st_size;
        acc.disk += (unsigned long long)st.st_blocks * 512ULL;
    }
    else {
        acc.apparent += (unsigned long long)st.st_size;
        acc.disk += (unsigned long long)st.st_blocks * 512ULL;
    }
}

std::vector<std::string> uniqueTopPaths(const json& p, bool& allOk, json& failOut) {
    std::vector<std::string> out;
    json paths = p.contains("paths") ? p["paths"] : json::array();
    if (!paths.is_array()) {
        allOk = false;
        failOut = fail("paths 必须是数组");
        return out;
    }
    if (paths.size() > 1000) {
        allOk = false;
        failOut = fail("一次最多操作 1000 个路径");
        return out;
    }
    std::vector<std::string> norm;
    for (const auto& item : paths) {
        if (!item.is_string()) {
            allOk = false;
            failOut = fail("paths 包含非字符串");
            return out;
        }
        std::string path, err;
        if (!normalize(item.get<std::string>(), path, err)) {
            allOk = false;
            failOut = fail(err);
            return out;
        }
        norm.push_back(path);
    }
    std::sort(norm.begin(), norm.end());
    norm.erase(std::unique(norm.begin(), norm.end()), norm.end());
    std::sort(norm.begin(), norm.end(), [](const std::string& a, const std::string& b) {
        return a.size() < b.size();
    });
    for (const auto& path : norm) {
        bool covered = false;
        for (const auto& top : out) {
            if (path.size() > top.size() && path.compare(0, top.size(), top) == 0 &&
                (top == "/" || path[top.size()] == '/')) {
                covered = true;
                break;
            }
        }
        if (!covered) out.push_back(path);
    }
    allOk = true;
    return out;
}

} // namespace


nlohmann::json fileList(const nlohmann::json& p) {
    std::string path;
    json nerr = normalizeOrFail(p, "path", path);
    if (!nerr.empty()) return nerr;
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return failWithErrno("读取目录失败", errno);
    if (!S_ISDIR(st.st_mode)) return fail("不是目录");
    DIR* d = opendir(path.c_str());
    if (d == nullptr) return failWithErrno("读取目录失败", errno);
    std::vector<json> entries;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        std::string full = joinPath(path, ent->d_name);
        struct stat cst{};
        if (lstat(full.c_str(), &cst) != 0) continue;
        entries.push_back(makeEntry(full, ent->d_name, cst));
        if (entries.size() >= kMaxListEntries + 1) break;
    }
    closedir(d);
    bool truncated = entries.size() > kMaxListEntries;
    size_t total = entries.size();
    if (truncated) entries.resize(kMaxListEntries);
    std::sort(entries.begin(), entries.end(), [](const json& a, const json& b) {
        bool ad = a.value("is_dir", false);
        bool bd = b.value("is_dir", false);
        if (ad != bd) return ad > bd;
        return a.value("name", std::string()) < b.value("name", std::string());
    });
    json data;
    data["path"] = path;
    data["entries"] = entries;
    data["total"] = (long long)total;
    data["truncated"] = truncated;
    return okData(data);
}

nlohmann::json fileStat(const nlohmann::json& p) {
    std::string path;
    json nerr = normalizeOrFail(p, "path", path);
    if (!nerr.empty()) return nerr;
    std::string name = p.contains("name") && p["name"].is_string() ? p["name"].get<std::string>() : baseName(path);
    json st = statObject(path, name);
    if (!st.contains("ok")) return okData(st);
    return st;
}

nlohmann::json fileRead(const nlohmann::json& p) {
    std::string path;
    json nerr = normalizeOrFail(p, "path", path);
    if (!nerr.empty()) return nerr;
    std::string mode = p.value("mode", std::string("txt"));
    if (mode != "txt" && mode != "hex" && mode != "tail") return fail("不支持的打开方式: " + mode);
    size_t maxBytes = kMaxReadBytes;
    if (p.contains("max_bytes") && p["max_bytes"].is_number_integer()) {
        long long v = p["max_bytes"].get<long long>();
        if (v > 0) maxBytes = (size_t)std::min<long long>(v, (long long)kMaxReadLimit);
    }
    if (maxBytes < 256) maxBytes = 256;

    struct stat before{};
    if (lstat(path.c_str(), &before) != 0) return failWithErrno("打开文件失败", errno);
    if (S_ISDIR(before.st_mode)) return fail("目标是目录，不能按文件打开");
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return failWithErrno("打开文件失败", errno);
    struct stat st{};
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        return failWithErrno("读取文件信息失败", e);
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        return fail("只支持读取普通文件");
    }
    uint64_t size = (uint64_t)st.st_size;
    uint64_t offset = 0;
    if (mode == "tail" && size > maxBytes) offset = size - maxBytes;
    size_t want = (size_t)std::min<uint64_t>(maxBytes, size > offset ? size - offset : 0);
    std::string raw;
    raw.resize(want);
    size_t got = 0;
    while (got < want) {
        ssize_t n = pread(fd, &raw[got], want - got, (off_t)(offset + got));
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            return failWithErrno("读取文件失败", e);
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    close(fd);
    raw.resize(got);
    if (mode == "tail" && offset > 0) {
        size_t nl = raw.find('\n');
        if (nl != std::string::npos && nl + 1 < raw.size()) {
            offset += nl + 1;
            raw.erase(0, nl + 1);
        }
    }
    json data;
    data["path"] = path;
    data["mode"] = mode;
    data["size"] = (long long)size;
    data["offset"] = (long long)offset;
    data["read_bytes"] = (long long)raw.size();
    data["truncated"] = offset > 0 || offset + raw.size() < size;
    data["mtime_ms"] = mtimeMs(st);
    if (mode == "hex") {
        data["hex"] = hexEncode(raw);
    }
    else {
        data["text"] = sanitizeText(raw);
        data["binary"] = looksBinary(raw);
    }
    return okData(data);
}

nlohmann::json fileMkdir(const nlohmann::json& p) {
    clearUsageCache();
    std::string path;
    json nerr = normalizeOrFail(p, "path", path);
    if (!nerr.empty()) return nerr;
    if (!writableTarget(path)) return fail("不能在该路径下创建目录");
    if (path == "/") return fail("目录已存在");
    if (mkdir(path.c_str(), 0755) != 0) return failWithErrno("创建目录失败", errno);
    return okData(json{{"path", path}, {"name", baseName(path)}});
}

nlohmann::json fileCreate(const nlohmann::json& p) {
    clearUsageCache();
    std::string path;
    json nerr = normalizeOrFail(p, "path", path);
    if (!nerr.empty()) return nerr;
    if (!writableTarget(path)) return fail("不能在该路径下创建文件");
    if (path == "/") return fail("不能把根目录当作文件");
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return failWithErrno("创建文件失败", errno);
    std::string content = p.value("content", std::string());
    size_t off = 0;
    int werr = 0;
    while (off < content.size()) {
        ssize_t n = write(fd, content.data() + off, content.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            werr = errno;
            break;
        }
        off += (size_t)n;
    }
    close(fd);
    if (werr != 0) {
        unlink(path.c_str());
        return failWithErrno("写入文件失败", werr);
    }
    json data{{"path", path}, {"name", baseName(path)}, {"size", (long long)content.size()}};
    return okData(data);
}

nlohmann::json fileDelete(const nlohmann::json& p) {
    clearUsageCache();
    bool ok = false;
    json early;
    std::vector<std::string> paths = uniqueTopPaths(p, ok, early);
    if (!ok) return early;
    json deleted = json::array();
    json failed = json::array();
    for (const auto& path : paths) {
        if (protectedSource(path)) {
            failed.push_back(json{{"path", path}, {"error", path == "/" ? "不能删除根目录" : "系统伪文件系统不允许删除"}});
            continue;
        }
        std::string err;
        if (!removeRecursive(path, err)) {
            failed.push_back(json{{"path", path}, {"error", err}});
            continue;
        }
        deleted.push_back(path);
    }
    json data;
    data["deleted"] = deleted;
    data["failed"] = failed;
    return okData(data);
}

nlohmann::json fileMove(const nlohmann::json& p) {
    clearUsageCache();
    std::string dest;
    json nerr = normalizeOrFail(p, "dest", dest);
    if (!nerr.empty()) return nerr;
    if (!writableTarget(dest)) return fail("不能移动到系统伪文件系统");
    struct stat dst{};
    if (stat(dest.c_str(), &dst) != 0) return failWithErrno("目标目录不存在", errno);
    if (!S_ISDIR(dst.st_mode)) return fail("目标路径不是目录");

    bool ok = false;
    json early;
    std::vector<std::string> paths = uniqueTopPaths(p, ok, early);
    if (!ok) return early;

    json moved = json::array();
    json failed = json::array();
    for (const auto& path : paths) {
        if (protectedSource(path)) {
            failed.push_back(json{{"path", path}, {"error", path == "/" ? "不能移动根目录" : "系统伪文件系统不允许移动"}});
            continue;
        }
        struct stat src{};
        if (lstat(path.c_str(), &src) != 0) {
            failed.push_back(json{{"path", path}, {"error", errnoText(errno)}});
            continue;
        }
        if (dest == path || (dest.size() > path.size() && dest.compare(0, path.size(), path) == 0 &&
                             (path == "/" || dest[path.size()] == '/'))) {
            failed.push_back(json{{"path", path}, {"error", "不能移动到自身或其子目录"}});
            continue;
        }
        std::string target = joinPath(dest, baseName(path));
        if (target == path) {
            failed.push_back(json{{"path", path}, {"error", "已经在目标目录中"}});
            continue;
        }
        struct stat existing{};
        if (lstat(target.c_str(), &existing) == 0) {
            failed.push_back(json{{"path", path}, {"error", "目标位置已存在同名对象"}});
            continue;
        }
        if (rename(path.c_str(), target.c_str()) != 0) {
            failed.push_back(json{{"path", path}, {"error", errnoText(errno)}});
            continue;
        }
        moved.push_back(json{{"from", path}, {"to", target}});
    }
    json data;
    data["dest"] = dest;
    data["moved"] = moved;
    data["failed"] = failed;
    return okData(data);
}

nlohmann::json fileUsage(const json& p) {
    json paths = p.contains("paths") ? p["paths"] : json::array();
    if (!paths.is_array()) return fail("paths 必须是数组");
    if (paths.size() > 200) return fail("一次最多统计 200 个路径");
    bool refresh = p.value("refresh", false);
    json items = json::array();
    long long budgetMs = 6000;
    if (p.contains("max_ms") && p["max_ms"].is_number_integer()) {
        budgetMs = std::max<long long>(200, std::min<long long>(20000, p["max_ms"].get<long long>()));
    }
    const auto totalDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budgetMs);
    const long long now = wallMs();
    size_t remainingPaths = paths.size();
    for (const auto& raw : paths) {
        if (!raw.is_string()) return fail("paths 包含非字符串");
        std::string path, err;
        if (!normalize(raw.get<std::string>(), path, err)) return fail(err);
        bool cached = false;
        if (!refresh) {
            std::lock_guard<std::mutex> lk(gUsageMu);
            auto it = gUsageCache.find(path);
            if (it != gUsageCache.end() && now - it->second.ts_ms < kUsageTtlMs) {
                items.push_back(it->second.item);
                cached = true;
            }
        }
        if (cached) {
            if (remainingPaths > 0) --remainingPaths;
            continue;
        }
        // 多个路径共享总时间预算：按剩余路径数均分，避免前面的目录吃掉全部时间
        const auto nowSteady = std::chrono::steady_clock::now();
        long long leftMs = std::chrono::duration_cast<std::chrono::milliseconds>(totalDeadline - nowSteady).count();
        if (leftMs < 0) leftMs = 0;
        long long shareMs = remainingPaths > 0 ? leftMs / (long long)remainingPaths : leftMs;
        if (shareMs < 200) shareMs = 200;
        if (shareMs > leftMs && leftMs > 0) shareMs = leftMs;
        const auto deadline = nowSteady + std::chrono::milliseconds(shareMs);
        if (remainingPaths > 0) --remainingPaths;
        struct stat st {};
        if (lstat(path.c_str(), &st) != 0) {
            json item{{"path", path}, {"ok", false}, {"error", errnoText(errno)}};
            items.push_back(item);
            continue;
        }
        UsageAcc acc;
        if (S_ISDIR(st.st_mode)) {
            if (std::chrono::steady_clock::now() > deadline) {
                acc.truncated = true;
                acc.exhausted = true;
            }
            else {
                walkUsage(path, st.st_dev, acc, deadline, true);
            }
        }
        else {
            acc.apparent = (unsigned long long)st.st_size;
            acc.disk = (unsigned long long)st.st_blocks * 512ULL;
            if (!S_ISDIR(st.st_mode)) acc.files = S_ISREG(st.st_mode) ? 1 : 0;
        }
        json item;
        item["path"] = path;
        item["ok"] = true;
        item["is_dir"] = S_ISDIR(st.st_mode);
        item["disk_bytes"] = (long long)acc.disk;
        item["apparent_bytes"] = (long long)acc.apparent;
        item["files"] = acc.files;
        item["dirs"] = acc.dirs;
        item["truncated"] = acc.truncated;
        {
            std::lock_guard<std::mutex> lk(gUsageMu);
            UsageCacheItem ci;
            ci.ts_ms = now;
            ci.item = item;
            gUsageCache[path] = ci;
        }
        items.push_back(item);
    }
    json data;
    data["items"] = items;
    return okData(data);
}

} // namespace rtstorage
