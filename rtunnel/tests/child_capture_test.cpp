// 子进程捕获（common/child_capture.hpp）：正常输出、输出上限、超时杀组、取消、启动失败
#include "common/child_capture.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

static int g_fail = 0;

static void check(const char* what, bool ok, const std::string& detail = "") {
    if (!ok) {
        printf("FAIL: %s %s\n", what, detail.c_str());
        g_fail++;
    }
}

int main() {
    // 1) shell 正常输出与退出码
    {
        auto r = rtchild::runShell("printf 'hello\\n'", 5, 1024);
        check("shell output", r.out == "hello\n", r.out);
        check("shell exit 0", !r.spawn_failed && r.exit_code == 0,
              std::to_string(r.exit_code));
    }
    // 2) 输出上限：只保留前 cap 字节，但仍读完避免子进程阻塞
    {
        auto r = rtchild::runShell("printf '0123456789'", 5, 4);
        check("shell cap", r.out == "0123", r.out);
        check("shell cap exit 0", r.exit_code == 0, std::to_string(r.exit_code));
    }
    // 3) 退出码透传
    {
        auto r = rtchild::runShell("exit 3", 5, 1024);
        check("shell exit code", r.exit_code == 3, std::to_string(r.exit_code));
    }
    // 4) 超时：杀进程组并快速返回，不等 sleep 结束
    {
        auto t0 = std::chrono::steady_clock::now();
        auto r = rtchild::runShell("sleep 5", 1, 1024);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0).count();
        check("shell timeout flag", r.timed_out);
        check("shell timeout quick", ms < 3000, std::to_string(ms) + "ms");
    }
    // 5) argv 正常输出
    {
        auto r = rtchild::runArgv({"/bin/sh", "-c", "printf 'abc'"}, 5, 1024);
        check("argv output", r.out == "abc", r.out);
        check("argv exit 0", r.exit_code == 0, std::to_string(r.exit_code));
    }
    // 6) cancel 置位：杀掉长命令并标记 cancelled
    {
        std::atomic<bool> cancel{false};
        std::thread setter([&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            cancel.store(true);
        });
        auto t0 = std::chrono::steady_clock::now();
        auto r = rtchild::runArgv({"/bin/sleep", "5"}, 10, 1024, &cancel);
        setter.join();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0).count();
        check("cancel flag", r.cancelled);
        check("cancel quick", ms < 3000, std::to_string(ms) + "ms");
    }
    // 7) 启动失败：空 argv 直接标记，不创建子进程
    {
        std::vector<std::string> empty;
        auto r = rtchild::runArgv(empty, 1, 1024);
        check("empty argv spawn_failed", r.spawn_failed);
    }
    // 8) 不存在可执行文件：子进程 _exit(127)
    {
        auto r = rtchild::runArgv({"/nonexistent-rtunnel-test"}, 2, 1024);
        check("missing exe exit 127", r.exit_code == 127, std::to_string(r.exit_code));
    }

    if (g_fail) {
        printf("\n%d FAILED\n", g_fail);
        return 1;
    }
    printf("\nall passed\n");
    return 0;
}
