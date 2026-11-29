#pragma once
// 最小日志设施：级别 + 时间戳 + 整行一次写出（多线程下不交错）。
//
// 级别（数字越大越啰嗦）：RTLOG_ERROR < WARN < INFO < DEBUG < OFF，默认 INFO。
// 控制方式：
//   --log-level debug|info|warn|error|off   命令行（三端都支持）
//   RTUNNEL_LOG=debug|info|warn|error|off   环境变量，优先级低于命令行
//   --verbose                               等价于 --log-level debug
// 调用方按语义选：logf_e_（错误）、logf_w_（可恢复异常）、logf_（常规信息）、
// logf_d_（排查用明细，默认不打印）。行内的 [relay]/[agent]/[client] 前缀维持不变。

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <time.h>

#include <atomic>
#include <mutex>

enum {
    RTLOG_ERROR = 0,
    RTLOG_WARN  = 1,
    RTLOG_INFO  = 2,
    RTLOG_DEBUG = 3,
    RTLOG_OFF   = 4,
};

// 解析级别名；无法识别返回 -1（调用方按用法错误处理）。
inline int logParseLevel(const char* s) {
    if (!s || !*s) return -1;
    if (!strcasecmp(s, "error")) return RTLOG_ERROR;
    if (!strcasecmp(s, "warn") || !strcasecmp(s, "warning")) return RTLOG_WARN;
    if (!strcasecmp(s, "info")) return RTLOG_INFO;
    if (!strcasecmp(s, "debug") || !strcasecmp(s, "verbose")) return RTLOG_DEBUG;
    if (!strcasecmp(s, "off") || !strcasecmp(s, "none") || !strcasecmp(s, "silent")) return RTLOG_OFF;
    return -1;
}

inline const char* logLevelName(int level) {
    switch (level) {
    case RTLOG_ERROR: return "ERROR";
    case RTLOG_WARN:  return "WARN";
    case RTLOG_INFO:  return "INFO";
    case RTLOG_DEBUG: return "DEBUG";
    default:          return "?";
    }
}

// 首次使用时读 RTUNNEL_LOG，之后由命令行覆盖。
inline int logDefaultLevel() {
    const char* env = getenv("RTUNNEL_LOG");
    int parsed = env ? logParseLevel(env) : -1;
    return parsed >= 0 ? parsed : (int)RTLOG_INFO;
}

inline std::atomic<int>& logLevelRef() {
    static std::atomic<int> level(logDefaultLevel());
    return level;
}

inline void   logSetLevel(int level) { logLevelRef().store(level, std::memory_order_relaxed); }
inline int    logLevel() { return logLevelRef().load(std::memory_order_relaxed); }
inline bool   logEnabled(int level) {
    int current = logLevel();
    return current != RTLOG_OFF && level <= current;
}

inline void logEmit(int level, const char* fmt, va_list ap) {
    if (!logEnabled(level)) return;

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);

    // 整行先拼进栈缓冲，再一次性写出：多线程下不会出现半行交错。
    char line[2048 + 96];
    int n = snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d.%03ld [%-5.5s] ",
                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                     tm.tm_hour, tm.tm_min, tm.tm_sec,
                     ts.tv_nsec / 1000000L, logLevelName(level));
    if (n < 0) return;
    if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;

    int room = (int)sizeof(line) - n;
    int m = vsnprintf(line + n, (size_t)room, fmt, ap);
    if (m < 0) m = 0;
    if (m >= room) m = room - 1;   // 超长时截断，保留结尾换行
    int total = n + m;

    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    line[total++] = '\n';
    fwrite(line, 1, (size_t)total, stderr);
}

inline void logf_(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    logEmit(RTLOG_INFO, fmt, ap);
    va_end(ap);
}

inline void logf_d_(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    logEmit(RTLOG_DEBUG, fmt, ap);
    va_end(ap);
}

inline void logf_w_(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    logEmit(RTLOG_WARN, fmt, ap);
    va_end(ap);
}

inline void logf_e_(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    logEmit(RTLOG_ERROR, fmt, ap);
    va_end(ap);
}
