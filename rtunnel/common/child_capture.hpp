// 子进程捕获：fork 到独立进程组，合并 stdout/stderr 走管道，读输出直到退出。
// 墙钟超时（或 cancel 置位）时 SIGKILL 整个进程组，避免 nmap / sh 留下子进程。
//
// 只依赖 POSIX 与 C++11：局域网插件不能链接 libhv，直接包含本头即可，
// net_scan（跑 nmap 命令）与 nmap_run（跑 argv）共用同一份等待/读取/杀组逻辑。
#pragma once

#include <atomic>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace rtchild {

struct Result {
    std::string out;
    int  exit_code = -1;
    bool timed_out = false;
    bool cancelled = false;
    bool spawn_failed = false;   // pipe/fork/空 argv 失败，未启动子进程
};

namespace detail {

inline void drain(int fd, std::string& out, size_t cap) {
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) break;
        if (out.size() < cap) {
            size_t left = cap - out.size();
            out.append(buf, (size_t)n < left ? (size_t)n : left);
        }
    }
}

inline Result waitCollect(pid_t pid, int fd, int timeout_s,
                          const std::atomic<bool>* cancel, size_t cap) {
    Result r;
    fcntl(fd, F_SETFL, O_NONBLOCK);
    const bool use_deadline = timeout_s > 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s > 0 ? timeout_s : 0);
    int status = 0;
    bool reaped = false;
    for (;;) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            reaped = true;
            break;
        }
        bool timeout = use_deadline && std::chrono::steady_clock::now() > deadline;
        bool cancel_hit = cancel && cancel->load();
        if (timeout || cancel_hit) {
            r.timed_out = timeout;
            r.cancelled = cancel_hit;
            // 子进程已 setpgid(0,0)：杀组带走它自己 fork 出来的孙进程；
            // 还没切组时按 pid 兜底。
            if (kill(-pid, SIGKILL) != 0) kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            reaped = true;
            break;
        }
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        if (poll(&pfd, 1, 100) > 0) drain(fd, r.out, cap);
    }
    drain(fd, r.out, cap);
    close(fd);
    r.exit_code = (reaped && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
    return r;
}

}  // namespace detail

// 跑 /bin/sh -c cmd（调用方自己保证 cmd 已转义/校验）
inline Result runShell(const std::string& cmd, int timeout_s, size_t cap) {
    Result r;
    int p[2];
    if (pipe(p) != 0) {
        r.spawn_failed = true;
        return r;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        r.spawn_failed = true;
        return r;
    }
    if (pid == 0) {
        setpgid(0, 0);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) {
            dup2(nul, 0);
            close(nul);
        }
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(p[0]);
        close(p[1]);
        execl("/bin/sh", "sh", "-c", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    close(p[1]);
    return detail::waitCollect(pid, p[0], timeout_s, nullptr, cap);
}

// 跑 argv（不经 shell，不经 PATH 查找）；cancel 非空时每 100ms 检查一次
inline Result runArgv(const std::vector<std::string>& argv, int timeout_s, size_t cap,
                      const std::atomic<bool>* cancel = nullptr) {
    Result r;
    if (argv.empty()) {
        r.spawn_failed = true;
        return r;
    }
    int p[2];
    if (pipe(p) != 0) {
        r.spawn_failed = true;
        return r;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        r.spawn_failed = true;
        return r;
    }
    if (pid == 0) {
        setpgid(0, 0);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) {
            dup2(nul, 0);
            close(nul);
        }
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(p[0]);
        close(p[1]);
        std::vector<char*> av;
        av.reserve(argv.size() + 1);
        for (auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        execv(av[0], av.data());
        _exit(127);
    }
    close(p[1]);
    return detail::waitCollect(pid, p[0], timeout_s, cancel, cap);
}

}  // namespace rtchild
