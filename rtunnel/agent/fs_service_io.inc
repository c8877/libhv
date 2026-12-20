// ---------------------------------------------------------------- 下载

int Service::openRead(const std::string& path, int& fd, uint64_t& size, int64_t& mtime, const std::string& name, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    int nfd = -1;
    int rc = openAt(path, O_RDONLY, nfd, err);
    if (rc != OK) return rc;
    struct stat st;
    if (::fstat(nfd, &st) != 0) {
        int e = errno;
        ::close(nfd);
        err = msg("stat " + path, e);
        return errCode(e);
    }
    if (!S_ISREG(st.st_mode)) {
        ::close(nfd);
        err = "not a regular file";
        return BAD_REQUEST;
    }
    fd = nfd;
    size = (uint64_t)st.st_size;
    mtime = (int64_t)st.st_mtime;
    (void)name;
    return OK;
}

int Service::openDir(const std::string& path, int& fd, std::string& name, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    int nfd = -1;
    int rc = openAt(path, O_RDONLY | O_DIRECTORY, nfd, err);
    if (rc != OK) return rc;
    struct stat st;
    if (::fstat(nfd, &st) != 0) {
        int e = errno;
        ::close(nfd);
        err = msg("stat " + path, e);
        return errCode(e);
    }
    if (!S_ISDIR(st.st_mode)) {
        ::close(nfd);
        err = "not a directory";
        return BAD_REQUEST;
    }
    std::string rel, nerr;
    if (!normalize(path, rel, nerr)) {
        ::close(nfd);
        err = nerr;
        return BAD_REQUEST;
    }
    std::string full = rel == "/" ? cfg_.root : rel;
    while (full.size() > 1 && full.back() == '/') full.pop_back();
    size_t p = full.find_last_of('/');
    name = p == std::string::npos ? full : full.substr(p + 1);
    if (name.empty() || name == "/") name = "root";
    fd = nfd;
    return OK;
}

int Service::preadAt(int fd, uint64_t offset, char* buf, size_t n, size_t& got, std::string& err) {
    got = 0;
    while (got < n) {
        ssize_t r = ::pread(fd, buf + got, n - got, (off_t)(offset + got));
        if (r < 0) {
            if (errno == EINTR) continue;
            err = msg("read", errno);
            return errCode(errno);
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    return OK;
}

void Service::closeFd(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

// ---------------------------------------------------------------- 上传

void Service::cleanupParts(int dfd, const std::string& dirname) {
    DIR* d = ::fdopendir(::dup(dfd));
    if (d == nullptr) return;
    time_t cutoff = time(nullptr) - 24 * 3600;
    struct dirent* de;
    while ((de = ::readdir(d)) != nullptr) {
        std::string name = de->d_name;
        if (name == "." || name == "..") continue;
        struct stat st;
        if (::fstatat(::dirfd(d), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (!S_ISREG(st.st_mode)) continue;
        if (st.st_mtime > cutoff) continue;
        ::unlinkat(::dirfd(d), (dirname + "/" + name).c_str(), 0);
    }
    ::closedir(d);
}

void Service::cleanupUploadsLocked() {
    time_t cutoff = time(nullptr) - 24 * 3600;
    for (auto it = uploads_.begin(); it != uploads_.end();) {
        if (it->second.started > cutoff) {
            ++it;
            continue;
        }
        if (it->second.fd >= 0) ::close(it->second.fd);
        if (it->second.dir_fd >= 0) {
            ::unlinkat(it->second.dir_fd, it->second.tmp.c_str(), 0);
            ::close(it->second.dir_fd);
        }
        it = uploads_.erase(it);
    }
}

int Service::uploadBegin(const std::string& dir, const std::string& name, uint64_t size, bool overwrite, const std::string& resume_id, std::string& upload_id,
                         uint64_t& offset, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    cleanupUploadsLocked();
    offset = 0;
    if (!cfg_.rw) {
        err = "read-only";
        return FORBIDDEN;
    }
    if (!validName(name, err)) return BAD_REQUEST;
    if (size > cfg_.max_upload) {
        err = "file too large";
        return TOO_LARGE;
    }
    int dfd = -1;
    int rc = openAt(dir.empty() ? "/" : dir, O_RDONLY | O_DIRECTORY, dfd, err);
    if (rc != OK) return rc;

    if (!resume_id.empty()) {
        auto it = uploads_.find(resume_id);
        if (it != uploads_.end() && it->second.name == name && it->second.size == size) {
            upload_id = resume_id;
            offset = it->second.offset;
            ::close(dfd);
            return OK;
        }
    }

    struct stat st;
    if (!overwrite && ::fstatat(dfd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        ::close(dfd);
        err = "target already exists";
        return CONFLICT;
    }
    struct statvfs vfs;
    if (::fstatvfs(dfd, &vfs) == 0) {
        uint64_t free_b = (uint64_t)vfs.f_bavail * vfs.f_frsize;
        if (free_b < size) {
            ::close(dfd);
            err = "no space left";
            return NO_SPACE;
        }
    }
    if (::mkdirat(dfd, ".rtunnel-upload", 0700) != 0 && errno != EEXIST) {
        int e = errno;
        ::close(dfd);
        err = msg("mkdir .rtunnel-upload", e);
        return errCode(e);
    }
    cleanupParts(dfd, ".rtunnel-upload");

    upload_id = randomId();
    Upload up;
    up.dir_fd = dfd;
    up.name = name;
    up.tmp = ".rtunnel-upload/" + upload_id + ".part";
    up.size = size;
    up.started = time(nullptr);
    int fd = ::openat(dfd, up.tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        int e = errno;
        ::close(dfd);
        err = msg("create temp file", e);
        return errCode(e);
    }
    up.fd = fd;
    uploads_[upload_id] = up;
    offset = 0;
    return OK;
}

int Service::uploadWrite(const std::string& upload_id, uint64_t offset, const char* data, size_t n, uint64_t& received, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = uploads_.find(upload_id);
    if (it == uploads_.end()) {
        err = "upload session not found";
        return NOT_FOUND;
    }
    Upload& up = it->second;
    received = up.offset;
    if (offset != up.offset) {
        err = "offset mismatch";
        return CONFLICT;
    }
    if (up.offset + n > up.size) {
        err = "write beyond declared size";
        return TOO_LARGE;
    }
    int fd = up.fd;
    if (fd < 0) {
        err = "upload session closed";
        return IO_ERROR;
    }
    size_t done = 0;
    while (done < n) {
        ssize_t w = ::pwrite(fd, data + done, n - done, (off_t)(offset + done));
        if (w < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            err = msg("write", e);
            return errCode(e);
        }
        done += (size_t)w;
    }
    up.offset += n;
    received = up.offset;
    return OK;
}

int Service::uploadStatus(const std::string& upload_id, uint64_t& offset, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = uploads_.find(upload_id);
    if (it == uploads_.end()) {
        err = "upload session not found";
        return NOT_FOUND;
    }
    offset = it->second.offset;
    return OK;
}

int Service::uploadFinish(const std::string& upload_id, uint64_t& size, int64_t& mtime, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = uploads_.find(upload_id);
    if (it == uploads_.end()) {
        err = "upload session not found";
        return NOT_FOUND;
    }
    Upload up = it->second;
    if (up.offset != up.size) {
        err = "upload incomplete";
        return CONFLICT;
    }
    int fd = up.fd;
    if (fd < 0) {
        err = "upload session closed";
        return IO_ERROR;
    }
    if (::fsync(fd) != 0) {
        int e = errno;
        err = msg("fsync", e);
        return errCode(e);
    }
    ::fchmod(fd, 0644);
    ::close(fd);
    up.fd = -1;
    it->second.fd = -1;
    if (::renameat(up.dir_fd, up.tmp.c_str(), up.dir_fd, up.name.c_str()) != 0) {
        int e = errno;
        ::unlinkat(up.dir_fd, up.tmp.c_str(), 0);
        ::close(up.dir_fd);
        uploads_.erase(it);
        err = msg("rename into place", e);
        return errCode(e);
    }
    ::fsync(up.dir_fd);
    struct stat st;
    if (::fstatat(up.dir_fd, up.name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        size = (uint64_t)st.st_size;
        mtime = (int64_t)st.st_mtime;
    }
    else {
        size = up.size;
        mtime = (int64_t)time(nullptr);
    }
    ::close(up.dir_fd);
    uploads_.erase(it);
    return OK;
}

int Service::uploadCancel(const std::string& upload_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = uploads_.find(upload_id);
    if (it == uploads_.end()) return NOT_FOUND;
    if (it->second.fd >= 0) {
        ::close(it->second.fd);
        it->second.fd = -1;
    }
    if (it->second.dir_fd >= 0) {
        ::unlinkat(it->second.dir_fd, it->second.tmp.c_str(), 0);
        ::close(it->second.dir_fd);
    }
    uploads_.erase(it);
    return OK;
}
