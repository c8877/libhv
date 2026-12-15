// 文件系统小工具：递归建目录、递归删除（不跟随符号链接）。
// 只依赖 POSIX + C++11，header-only：relay、agent 与插件目标都能直接包含。
#pragma once

#include <dirent.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

namespace rtfs {

// 等价 mkdir -p；已存在视为成功。err 非空时写入失败原因（mkdir 那条路径）。
inline bool mkdirs(const std::string& path, mode_t mode = 0755, std::string* err = nullptr) {
    if (path.empty()) {
        if (err) *err = "empty directory";
        return false;
    }
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= path.size()) {
        size_t slash = path.find('/', i);
        std::string part = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (!part.empty()) {
            if (!cur.empty() && cur.back() != '/') cur += '/';
            cur += part;
            if (mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) {
                if (err) *err = "mkdir " + cur + ": " + strerror(errno);
                return false;
            }
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return true;
}

// 递归删除文件或目录；lstat 判断类型，遇到符号链接只删链接本身。
inline bool removeTree(const std::string& path) {
    struct stat st {};
    if (lstat(path.c_str(), &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return unlink(path.c_str()) == 0;
    DIR* d = opendir(path.c_str());
    if (!d) return false;
    struct dirent* de;
    bool ok = true;
    while ((de = readdir(d)) != nullptr) {
        std::string n = de->d_name;
        if (n == "." || n == "..") continue;
        if (!removeTree(path + "/" + n)) ok = false;
    }
    closedir(d);
    if (!ok) return false;
    return rmdir(path.c_str()) == 0;
}

}  // namespace rtfs
