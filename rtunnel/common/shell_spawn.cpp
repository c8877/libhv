#include "shell_spawn.hpp"

#include <pty.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

hio_t* shellSpawnPty(hloop_t* loop, void* ctx, hread_cb read_cb, hclose_cb close_cb,
                     pid_t* out_pid) {
    struct winsize wsz = {24, 80, 0, 0};
    int master = -1;
    pid_t pid = forkpty(&master, NULL, NULL, &wsz);
    if (pid < 0) return NULL;
    if (pid == 0) {
        // 全屏程序（top/htop/vi）需要 TERM；与前端 xterm.js 对齐
        setenv("TERM", "xterm", 1);
        execl("/bin/sh", "sh", "-i", (char*)NULL);
        _exit(127);
    }
    if (out_pid) *out_pid = pid;
    fcntl(master, F_SETFL, O_NONBLOCK);
    hio_t* io = hio_get(loop, master);
    if (io == NULL) {
        close(master);
        return NULL;
    }
    // 标成流类型：libhv 在 read 返回 0/EIO 时才会走 close 路径；
    // 否则 pty 子进程退出后 agent 收不到 EOF，CLOSE 永远不发。
    hio_set_type(io, HIO_TYPE_SOCK_STREAM);
    hio_set_context(io, ctx);
    hio_setcb_read(io, read_cb);
    hio_setcb_close(io, close_cb);
    hio_set_max_write_bufsize(io, rtnp::CONN_INFLIGHT + rtnp::MAX_PAYLOAD);
    hio_read(io);
    return io;
}

hio_t* cmdSpawnPipe(hloop_t* loop, void* ctx, const std::vector<std::string>& argv,
                    hread_cb read_cb, hclose_cb close_cb, pid_t* out_pid) {
    if (argv.empty()) return NULL;
    int p[2];
    if (pipe(p) != 0) return NULL;
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return NULL;
    }
    if (pid == 0) {
        // 独立进程组：关闭会话时按组发信号，能带走 journalctl 这类自己 fork 的子进程
        setsid();
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, 0);
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(p[0]);
        close(p[1]);
        if (devnull >= 0) close(devnull);
        std::vector<char*> args;
        args.reserve(argv.size() + 1);
        for (size_t i = 0; i < argv.size(); ++i) args.push_back(const_cast<char*>(argv[i].c_str()));
        args.push_back(NULL);
        execvp(args[0], args.data());
        _exit(127);
    }
    close(p[1]);
    if (out_pid) *out_pid = pid;
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    hio_t* io = hio_get(loop, p[0]);
    if (io == NULL) {
        close(p[0]);
        return NULL;
    }
    // 与 pty 同理：必须标成流类型，读端返回 0 时 libhv 才会走 close 回调
    hio_set_type(io, HIO_TYPE_SOCK_STREAM);
    hio_set_context(io, ctx);
    hio_setcb_read(io, read_cb);
    hio_setcb_close(io, close_cb);
    hio_set_max_write_bufsize(io, rtnp::CONN_INFLIGHT + rtnp::MAX_PAYLOAD);
    hio_read(io);
    return io;
}
