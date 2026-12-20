// ---------------------------------------------------------------- 变更

int Service::mkdir(const std::string& path, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!cfg_.rw) {
        err = "read-only";
        return FORBIDDEN;
    }
    int pfd = -1;
    std::string name;
    int rc = parentAt(path, pfd, name, err);
    if (rc != OK) return rc;
    if (::mkdirat(pfd, name.c_str(), 0755) != 0) {
        int e = errno;
        ::close(pfd);
        err = msg("mkdir " + path, e);
        return errCode(e);
    }
    ::close(pfd);
    return OK;
}

int Service::touch(const std::string& path, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!cfg_.rw) {
        err = "read-only";
        return FORBIDDEN;
    }
    int pfd = -1;
    std::string name;
    int rc = parentAt(path, pfd, name, err);
    if (rc != OK) return rc;
    int fd = ::openat(pfd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        int e = errno;
        ::close(pfd);
        err = msg("touch " + path, e);
        return errCode(e);
    }
    ::close(fd);
    ::close(pfd);
    return OK;
}

int Service::renameEntry(const std::string& path, const std::string& new_name, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!cfg_.rw) {
        err = "read-only";
        return FORBIDDEN;
    }
    if (!validName(new_name, err)) return BAD_REQUEST;
    int pfd = -1;
    std::string name;
    int rc = parentAt(path, pfd, name, err);
    if (rc != OK) return rc;
    struct stat st;
    if (::fstatat(pfd, new_name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        ::close(pfd);
        err = "target already exists";
        return CONFLICT;
    }
    if (::renameat(pfd, name.c_str(), pfd, new_name.c_str()) != 0) {
        int e = errno;
        ::close(pfd);
        err = msg("rename", e);
        return errCode(e);
    }
    ::close(pfd);
    return OK;
}

int Service::move(const std::string& path, const std::string& dest_dir, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!cfg_.rw) {
        err = "read-only";
        return FORBIDDEN;
    }
    int spfd = -1;
    std::string name;
    int rc = parentAt(path, spfd, name, err);
    if (rc != OK) return rc;
    int dfd = -1;
    rc = openAt(dest_dir, O_RDONLY | O_DIRECTORY, dfd, err);
    if (rc != OK) {
        ::close(spfd);
        return rc;
    }
    struct stat st;
    if (::fstatat(dfd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        ::close(spfd);
        ::close(dfd);
        err = "target already exists";
        return CONFLICT;
    }
    if (::renameat(spfd, name.c_str(), dfd, name.c_str()) != 0) {
        int e = errno;
        ::close(spfd);
        ::close(dfd);
        err = msg("move", e);
        return errCode(e);
    }
    ::close(spfd);
    ::close(dfd);
    return OK;
}

int Service::removeDir(int dfd, std::string& err) {
    DIR* d = ::fdopendir(::dup(dfd));
    if (d == nullptr) {
        err = msg("opendir", errno);
        return errCode(errno);
    }
    struct dirent* de;
    int rc = OK;
    while ((de = ::readdir(d)) != nullptr) {
        std::string name = de->d_name;
        if (name == "." || name == "..") continue;
        struct stat st;
        if (::fstatat(::dirfd(d), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            int sub = ::openat(::dirfd(d), name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub < 0) {
                rc = errCode(errno);
                err = msg("open " + name, errno);
                break;
            }
            rc = removeDir(sub, err);
            ::close(sub);
            if (rc != OK) break;
            if (::unlinkat(::dirfd(d), name.c_str(), AT_REMOVEDIR) != 0) {
                rc = errCode(errno);
                err = msg("rmdir " + name, errno);
                break;
            }
        }
        else {
            if (::unlinkat(::dirfd(d), name.c_str(), 0) != 0) {
                rc = errCode(errno);
                err = msg("unlink " + name, errno);
                break;
            }
        }
    }
    ::closedir(d);
    return rc;
}

int Service::remove(const std::string& path, bool recursive, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!cfg_.rw) {
        err = "read-only";
        return FORBIDDEN;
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
    if (S_ISDIR(st.st_mode)) {
        if (!recursive) {
            int rc2 = ::unlinkat(pfd, name.c_str(), AT_REMOVEDIR);
            int e = errno;
            ::close(pfd);
            if (rc2 == 0) return OK;
            err = msg("rmdir " + path, e);
            return errCode(e);
        }
        int dfd = ::openat(pfd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (dfd < 0) {
            int e = errno;
            ::close(pfd);
            err = msg("open dir " + path, e);
            return errCode(e);
        }
        rc = removeDir(dfd, err);
        ::close(dfd);
        if (rc != OK) {
            ::close(pfd);
            return rc;
        }
        if (::unlinkat(pfd, name.c_str(), AT_REMOVEDIR) != 0) {
            int e = errno;
            ::close(pfd);
            err = msg("rmdir " + path, e);
            return errCode(e);
        }
    }
    else {
        if (::unlinkat(pfd, name.c_str(), 0) != 0) {
            int e = errno;
            ::close(pfd);
            err = msg("unlink " + path, e);
            return errCode(e);
        }
    }
    ::close(pfd);
    return OK;
}
