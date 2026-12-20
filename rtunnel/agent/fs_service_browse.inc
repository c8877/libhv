// ---------------------------------------------------------------- 浏览

int Service::list(const std::string& path, bool hidden, uint32_t offset, uint32_t limit, std::vector<Entry>& out, bool& has_more, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    out.clear();
    has_more = false;
    if (limit == 0 || limit > 500) limit = 500;
    int fd = -1;
    int rc = openAt(path, O_RDONLY | O_DIRECTORY, fd, err);
    if (rc != OK) return rc;
    DIR* d = ::fdopendir(fd);
    if (d == nullptr) {
        ::close(fd);
        err = msg("opendir", errno);
        return errCode(errno);
    }
    std::vector<Entry> all;
    struct dirent* de;
    while ((de = ::readdir(d)) != nullptr) {
        std::string name = de->d_name;
        if (name == "." || name == "..") continue;
        if (!hidden && !name.empty() && name[0] == '.') continue;
        struct stat st;
        if (::fstatat(::dirfd(d), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        Entry e;
        e.name = name;
        e.type = S_ISDIR(st.st_mode) ? 1 : S_ISLNK(st.st_mode) ? 2 : S_ISREG(st.st_mode) ? 0 : 3;
        e.size = S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
        e.mtime = (int64_t)st.st_mtime;
        e.mode = modeString(st.st_mode);
        e.is_link = S_ISLNK(st.st_mode);
        if (e.is_link) {
            char buf[1024];
            ssize_t n = ::readlinkat(::dirfd(d), name.c_str(), buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                e.target = buf;
            }
        }
        all.push_back(e);
    }
    ::closedir(d);

    std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) {
        if ((a.type == 1) != (b.type == 1)) return a.type == 1;
        return a.name < b.name;
    });
    size_t begin = offset < all.size() ? offset : all.size();
    size_t end = begin + limit;
    if (end > all.size()) end = all.size();
    out.assign(all.begin() + begin, all.begin() + end);
    has_more = end < all.size();
    return OK;
}

int Service::stat(const std::string& path, Entry& out, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string rel;
    if (!normalize(path, rel, err)) return BAD_REQUEST;
    if (rel == "/") {
        struct stat st;
        if (::fstat(root_fd_, &st) != 0) {
            err = msg("stat /", errno);
            return errCode(errno);
        }
        out = Entry{};
        out.name = "/";
        out.type = 1;
        out.mode = modeString(st.st_mode);
        out.mtime = (int64_t)st.st_mtime;
        return OK;
    }
    int pfd = -1;
    std::string name;
    int rc = parentAt(path, pfd, name, err);
    if (rc != OK) return rc;
    struct stat st;
    if (::fstatat(pfd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        int e = errno;
        ::close(pfd);
        err = msg("stat " + path, e);
        return errCode(e);
    }
    out = Entry{};
    out.name = name;
    out.type = S_ISDIR(st.st_mode) ? 1 : S_ISLNK(st.st_mode) ? 2 : S_ISREG(st.st_mode) ? 0 : 3;
    out.size = S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
    out.mtime = (int64_t)st.st_mtime;
    out.mode = modeString(st.st_mode);
    out.is_link = S_ISLNK(st.st_mode);
    if (out.is_link) {
        char buf[1024];
        ssize_t n = ::readlinkat(pfd, name.c_str(), buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            out.target = buf;
        }
    }
    ::close(pfd);
    return OK;
}

namespace {

struct SizeWalk {
    uint64_t bytes = 0;
    uint64_t files = 0;
    uint64_t dirs = 0;
    uint64_t budget = 200000; // 限制单次统计的目录项数，避免超大目录长时间占用 loop
    bool truncated = false;
    std::map<std::string, uint64_t> subdirs;  // 相对统计根："" = 根自身
};

// 返回该目录合计，并顺带记录每个子目录的合计（一次遍历，别让前端逐层再问）
uint64_t walkDirSize(int dfd, const std::string& rel, SizeWalk& w, int depth) {
    if (depth > 64 || w.budget == 0) {
        w.truncated = true;
        ::close(dfd);
        return 0;
    }
    DIR* d = ::fdopendir(dfd);
    if (d == nullptr) {
        ::close(dfd);
        return 0;
    }
    uint64_t total = 0;
    struct dirent* de;
    while ((de = ::readdir(d)) != nullptr) {
        std::string name = de->d_name;
        if (name == "." || name == "..") continue;
        if (w.budget == 0) {
            w.truncated = true;
            break;
        }
        --w.budget;
        struct stat st;
        if (::fstatat(::dirfd(d), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            total += (uint64_t)st.st_size;
            w.bytes += (uint64_t)st.st_size;
            ++w.files;
        }
        else if (S_ISDIR(st.st_mode)) {
            int cfd = ::openat(::dirfd(d), name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (cfd < 0) continue;
            ++w.dirs;
            std::string child = rel.empty() ? name : rel + "/" + name;
            total += walkDirSize(cfd, child, w, depth + 1);
        }
    }
    ::closedir(d);
    w.subdirs[rel] = total;
    return total;
}

} // namespace

int Service::dirSize(const std::string& path, uint64_t& bytes, uint64_t& files, uint64_t& dirs, bool& truncated,
                     std::map<std::string, uint64_t>& subdirs, std::string& err) {
    bytes = 0;
    files = 0;
    dirs = 0;
    truncated = false;
    subdirs.clear();
    int fd = -1;
    {
        std::lock_guard<std::mutex> lk(mu_);
        int rc = openAt(path, O_RDONLY | O_CLOEXEC, fd, err);
        if (rc != OK) return rc;
    }
    struct stat st;
    if (::fstat(fd, &st) != 0) {
        int e = errno;
        ::close(fd);
        err = msg("stat " + path, e);
        return errCode(e);
    }
    if (S_ISREG(st.st_mode)) {
        bytes = (uint64_t)st.st_size;
        files = 1;
        ::close(fd);
        return OK;
    }
    if (!S_ISDIR(st.st_mode)) {
        ::close(fd);
        err = "not a file or directory";
        return BAD_REQUEST;
    }
    SizeWalk w;
    uint64_t total = walkDirSize(fd, "", w, 0); // fd 交给 fdopendir 关闭
    bytes = total;
    files = w.files;
    dirs = w.dirs;
    truncated = w.truncated;
    // 转成绝对路径（以请求的 path 为前缀），和设备文件管理器的路径一致
    for (const auto& kv : w.subdirs) {
        std::string key = path;
        if (key.empty()) key = "/";
        if (key.back() == '/') key.pop_back();
        if (!kv.first.empty()) key += "/" + kv.first;
        if (key.empty()) key = "/";
        subdirs[key] = kv.second;
    }
    return OK;
}

Space Service::space() {
    std::lock_guard<std::mutex> lk(mu_);
    Space sp;
    if (root_fd_ < 0) return sp;
    struct statvfs vfs;
    if (::fstatvfs(root_fd_, &vfs) != 0) return sp;
    sp.free_kb = (uint64_t)vfs.f_bavail * vfs.f_frsize / 1024;
    sp.total_kb = (uint64_t)vfs.f_blocks * vfs.f_frsize / 1024;
    sp.ok = true;
    return sp;
}
