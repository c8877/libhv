#pragma once
// 最小日志设施：级别 + 时间戳 + 整行一次写出（多线程下不交错）。
//
// 级别（数字越大越啰嗦）：RTLOG_ERROR < WARN < INFO < DEBUG < OFF，默认 INFO。
// 控制方式：
//   --log-level debug|info|warn|error|off   命令行（三端都支持）
//   RTUNNEL_LOG=debug|info|warn|error|off   环境变量，优先级低于命令行
//   --verbose                               等价于 --log-level debug
//   --log-file PATH [--log-max-mb N]        同时写文件，超过 N MB 轮转成 PATH.1（N=0 不轮转）
//   --log-json                              每行输出 {"ts":毫秒,"level":"INFO","msg":"..."}，便于采集
// 调用方按语义选：logf_e_（错误）、logf_w_（可恢复异常）、logf_（常规信息）、
// logf_d_（排查用明细，默认不打印）。行内的 [relay]/[agent]/[client] 前缀维持不变。

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <atomic>
#include <mutex>
#include <string>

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

// ---- 文件输出：默认只写 stderr，配置 --log-file 后同时写文件（stderr 保留给 journald）
struct LogFileSink {
    FILE*       fp = nullptr;
    std::string path;
    size_t      max_bytes = 0;   // 0 = 不轮转
    size_t      written = 0;
    bool        warned = false;
};

inline std::mutex& logMutexRef() {
    static std::mutex mu;
    return mu;
}

inline LogFileSink& logFileSinkRef() {
    static LogFileSink sink;
    return sink;
}

// 以下两个都要求已持有 logMutexRef()
inline void logReopenLocked(LogFileSink& sink) {
    if (sink.fp) {
        fclose(sink.fp);
        sink.fp = nullptr;
    }
    sink.written = 0;
    sink.fp = fopen(sink.path.c_str(), "a");
    if (!sink.fp) {
        if (!sink.warned) {
            sink.warned = true;
            fprintf(stderr, "[log] 无法打开日志文件: %s\n", sink.path.c_str());
        }
        return;
    }
    if (fseek(sink.fp, 0, SEEK_END) == 0) {
        long size = ftell(sink.fp);
        if (size > 0) sink.written = (size_t)size;
    }
}

inline void logRotateLocked(LogFileSink& sink) {
    if (sink.fp) {
        fclose(sink.fp);
        sink.fp = nullptr;
    }
    std::string backup = sink.path + ".1";
    ::remove(backup.c_str());
    if (::rename(sink.path.c_str(), backup.c_str()) != 0) {
        // 目录只读/文件被占用：继续写原文件，但别再每行重试轮转
        if (!sink.warned) {
            sink.warned = true;
            fprintf(stderr, "[log] 轮转失败，停止轮转: %s\n", sink.path.c_str());
        }
        sink.max_bytes = 0;
    }
    logReopenLocked(sink);
}

// max_mb = 0 表示不轮转；path 为空则关闭文件输出
inline void logSetFile(const char* path, unsigned max_mb) {
    std::lock_guard<std::mutex> lk(logMutexRef());
    LogFileSink& sink = logFileSinkRef();
    if (sink.fp) {
        fclose(sink.fp);
        sink.fp = nullptr;
    }
    sink.path = path ? path : "";
    sink.max_bytes = (size_t)max_mb * 1024 * 1024;
    sink.warned = false;
    if (sink.path.empty()) return;
    logReopenLocked(sink);
    if (sink.fp && sink.max_bytes && sink.written >= sink.max_bytes) logRotateLocked(sink);
}

inline bool& logJsonRef() {
    static bool enabled = false;
    return enabled;
}

inline void logSetJson(bool enabled) { logJsonRef() = enabled; }

// 单行 JSON：ts 用毫秒时间戳，省掉时区歧义；msg 做最小转义
inline int logJsonLine(char* out, size_t cap, long long ms, int level, const char* msg) {
    int n = snprintf(out, cap, "{\"ts\":%lld,\"level\":\"%s\",\"msg\":\"",
                     ms, logLevelName(level));
    if (n < 0) return 0;
    if ((size_t)n >= cap) return (int)cap - 1;
    for (const char* p = msg; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        const char* esc = nullptr;
        char uni[8];
        if (c == '"') esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\n') esc = "\\n";
        else if (c == '\r') esc = "\\r";
        else if (c == '\t') esc = "\\t";
        else if (c < 0x20) {
            snprintf(uni, sizeof(uni), "\\u%04x", c);
            esc = uni;
        }
        size_t need = esc ? strlen(esc) : 1;
        if ((size_t)n + need + 4 >= cap) break;   // 留出收尾
        if (esc) {
            memcpy(out + n, esc, need);
            n += (int)need;
        } else {
            out[n++] = (char)c;
        }
    }
    if ((size_t)n + 3 < cap) {
        memcpy(out + n, "\"}\n", 3);
        n += 3;
    }
    return n;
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

    char msg[2048];
    int mlen = vsnprintf(msg, sizeof(msg), fmt, ap);
    if (mlen < 0) mlen = 0;
    if (mlen >= (int)sizeof(msg)) mlen = (int)sizeof(msg) - 1;
    msg[mlen] = '\0';

    // 整行先拼进栈缓冲，再一次性写出：多线程下不会出现半行交错。
    char line[2048 + 128];
    int total = 0;
    if (logJsonRef()) {
        long long ms = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        total = logJsonLine(line, sizeof(line), ms, level, msg);
    } else {
        int n = snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d.%03ld [%-5.5s] ",
                         tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                         tm.tm_hour, tm.tm_min, tm.tm_sec,
                         ts.tv_nsec / 1000000L, logLevelName(level));
        if (n < 0) return;
        if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;
        int room = (int)sizeof(line) - n;
        int m = snprintf(line + n, (size_t)room, "%s", msg);
        if (m < 0) m = 0;
        if (m >= room) m = room - 1;
        total = n + m;
        line[total++] = '\n';
    }
    if (total <= 0) return;

    std::lock_guard<std::mutex> lk(logMutexRef());
    fwrite(line, 1, (size_t)total, stderr);

    LogFileSink& sink = logFileSinkRef();
    if (sink.fp) {
        if (sink.max_bytes && sink.written + (size_t)total > sink.max_bytes) {
            logRotateLocked(sink);
        }
        if (sink.fp) {
            size_t n = fwrite(line, 1, (size_t)total, sink.fp);
            sink.written += n;
            fflush(sink.fp);   // 现场排障要能看到最后一行
        }
    }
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
