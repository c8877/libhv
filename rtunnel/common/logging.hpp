#pragma once
// 日志适配层：格式化、级别过滤、按天分文件、超限截断、保留天数全部交给 libhv 的 hlog，
// 这里只保留 rtunnel 特有的三件事：
//   1. 级别名映射（RTLOG_* 语义不变，调用方不用改）
//   2. stderr 与文件双写（--log-file）
//   3. --log-json 的单行 JSON 外壳
//
// 级别（数字越大越啰嗦）：RTLOG_ERROR < WARN < INFO < DEBUG < OFF，默认 INFO。
// 控制方式：
//   --log-level debug|info|warn|error|off   命令行（三端都支持）
//   RTUNNEL_LOG=debug|info|warn|error|off   环境变量，优先级低于命令行
//   --verbose                               等价于 --log-level debug
//   --log-file PREFIX [--log-max-mb N]      PREFIX 作为文件前缀，实际写 PREFIX.YYYYMMDD.log，
//                                           按天分、保留 7 天；单文件超过 N MB 由 hlog 丢弃最早的
//                                           九成内容（N=0 不限）。stderr 始终保留给 journald。
//   --log-json                              每行输出 {"ts":毫秒,"level":"INFO","msg":"..."}
// 调用方按语义选：logf_e_（错误）、logf_w_（可恢复异常）、logf_（常规信息）、
// logf_d_（排查用明细，默认不打印）。行内的 [relay]/[agent]/[client] 前缀维持不变。

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <string>

#include "hlog.h"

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

// hlog 的级别是「越大越严重」，和 RTLOG_* 相反，只在这里换算一次。
inline int logToHlogLevel(int level) {
    switch (level) {
    case RTLOG_ERROR: return LOG_LEVEL_ERROR;
    case RTLOG_WARN:  return LOG_LEVEL_WARN;
    case RTLOG_INFO:  return LOG_LEVEL_INFO;
    case RTLOG_DEBUG: return LOG_LEVEL_DEBUG;
    default:          return LOG_LEVEL_SILENT;
    }
}

inline const char* logHlogLevelName(int level) {
    switch (level) {
    case LOG_LEVEL_DEBUG: return "DEBUG";
    case LOG_LEVEL_INFO:  return "INFO";
    case LOG_LEVEL_WARN:  return "WARN";
    case LOG_LEVEL_ERROR: return "ERROR";
    case LOG_LEVEL_FATAL: return "FATAL";
    default:              return "VERBOSE";
    }
}

// 首次使用时读 RTUNNEL_LOG，之后由命令行覆盖。
inline int logDefaultLevel() {
    const char* env = getenv("RTUNNEL_LOG");
    int parsed = env ? logParseLevel(env) : -1;
    return parsed >= 0 ? parsed : (int)RTLOG_INFO;
}

#define RTLOG_TEXT_FORMAT "%y-%m-%d %H:%M:%S.%z [%L] %s"
#define RTLOG_JSON_FORMAT "%s"
#define RTLOG_KEEP_DAYS   7
// hlog 在超限时保留尾部 (1 - truncate_percent)，0.1 即丢掉最早的九成
#define RTLOG_TRUNCATE_PERCENT 0.1f

namespace rtlog_detail {

// 单行 JSON：ts 用毫秒时间戳，省掉时区歧义；msg 做最小转义。
inline std::string jsonLine(long long ms, const char* level_name, const char* msg) {
    char head[96];
    int n = snprintf(head, sizeof(head), "{\"ts\":%lld,\"level\":\"%s\",\"msg\":\"", ms, level_name);
    std::string out(head, n > 0 ? (size_t)n : 0);
    for (const char* p = msg; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (c < 0x20) {
                char uni[8];
                snprintf(uni, sizeof(uni), "\\u%04x", c);
                out += uni;
            } else {
                out += (char)c;
            }
        }
        if (out.size() > 4096) { out += "..."; break; }   // 超长时截断，仍是合法 JSON
    }
    out += "\"}";
    return out;
}

inline long long nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// 目录是否可写：hlog 打开文件失败是静默的，这里提前告警一次。
inline bool dirWritable(const char* path) {
    std::string p(path);
    size_t slash = p.find_last_of('/');
    std::string dir = (slash == std::string::npos) ? std::string(".") : p.substr(0, slash);
    if (dir.empty()) dir = "/";
    return access(dir.c_str(), W_OK) == 0;
}

// libhv 内部（HttpClient/hevent 等）用默认 logger 打日志。JSON 模式下它们的行
// 也要是合法 JSON，所以默认 logger 的 handler 指向这里：收到裸消息后自己套外壳。
inline void hvJsonHandler(int level, const char* buf, int len) {
    std::string msg(buf, (size_t)(len > 0 ? len : 0));
    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
    fprintf(stderr, "%s\n", jsonLine(nowMs(), logHlogLevelName(level), msg.c_str()).c_str());
}

} // namespace rtlog_detail

struct LogState {
    logger_t*  err      = nullptr;   // stderr sink
    logger_t*  file     = nullptr;   // 文件 sink（不设 handler，hlog 自己落盘与轮转）
    std::atomic<int> level{RTLOG_INFO};   // logEnabled 走无锁读
    bool       json     = false;
    bool       has_file = false;
    bool       inited   = false;
    bool       warned   = false;
    std::mutex mu;
};

inline LogState& logState() {
    static LogState st;
    return st;
}

// 要求已持有 st.mu
inline void logInitLocked(LogState& st) {
    if (st.inited) return;
    st.inited = true;
    st.level.store(logDefaultLevel());

    st.err = logger_create();
    logger_set_handler(st.err, stderr_logger);
    logger_enable_color(st.err, 0);
    logger_set_format(st.err, RTLOG_TEXT_FORMAT);
    logger_set_max_bufsize(st.err, 4096);
    logger_set_level(st.err, logToHlogLevel(st.level.load()));

    st.file = logger_create();
    logger_enable_color(st.file, 0);
    logger_set_format(st.file, RTLOG_TEXT_FORMAT);
    logger_set_max_bufsize(st.file, 4096);
    logger_set_truncate_percent(st.file, RTLOG_TRUNCATE_PERCENT);
    logger_set_remain_days(st.file, RTLOG_KEEP_DAYS);
    logger_enable_fsync(st.file, 1);
    // 没有 handler 时 hlog 走自己的文件写入，文件路径由 logSetFile 指定
    logger_set_level(st.file, LOG_LEVEL_SILENT);

    // 默认 logger 只做 stderr：libhv 内部日志跟着 rtunnel 的格式和级别走，
    // 也避免 hlog 在工作目录里默认建 libhv.YYYYMMDD.log。
    logger_t* hv = hv_default_logger();
    logger_set_handler(hv, stderr_logger);
    logger_enable_color(hv, 0);
    logger_set_format(hv, RTLOG_TEXT_FORMAT);
    logger_set_max_bufsize(hv, 4096);
    logger_set_level(hv, logToHlogLevel(st.level));
}

inline void logSetLevel(int level) {
    LogState& st = logState();
    std::lock_guard<std::mutex> lk(st.mu);
    logInitLocked(st);
    st.level.store(level);
    logger_set_level(st.err, logToHlogLevel(level));
    logger_set_level(st.file, st.has_file ? logToHlogLevel(level) : LOG_LEVEL_SILENT);
    logger_set_level(hv_default_logger(), logToHlogLevel(level));
}

inline int  logLevel() { return logState().level.load(std::memory_order_relaxed); }
inline bool logEnabled(int level) {
    int current = logLevel();
    return current != RTLOG_OFF && level <= current;
}

// json 开关要在 logSetFile 之前或之后都生效：三个 sink 的格式一起切。
inline void logSetJson(bool enabled) {
    LogState& st = logState();
    std::lock_guard<std::mutex> lk(st.mu);
    logInitLocked(st);
    st.json = enabled;
    const char* fmt = enabled ? RTLOG_JSON_FORMAT : RTLOG_TEXT_FORMAT;
    logger_set_format(st.err, fmt);
    logger_set_format(st.file, fmt);
    logger_t* hv = hv_default_logger();
    logger_set_format(hv, fmt);
    logger_set_handler(hv, enabled ? rtlog_detail::hvJsonHandler : stderr_logger);
}

// prefix 为文件前缀，实际文件是 prefix.YYYYMMDD.log；max_mb = 0 表示不限大小。
inline void logSetFile(const char* prefix, unsigned max_mb) {
    LogState& st = logState();
    std::lock_guard<std::mutex> lk(st.mu);
    logInitLocked(st);
    if (!prefix || !*prefix) {
        st.has_file = false;
        logger_set_level(st.file, LOG_LEVEL_SILENT);
        return;
    }
    if (!st.warned && !rtlog_detail::dirWritable(prefix)) {
        st.warned = true;
        if (st.json) {
            fprintf(stderr, "%s\n", rtlog_detail::jsonLine(rtlog_detail::nowMs(), "WARN",
                                                           (std::string("[log] 日志目录不可写: ") + prefix).c_str()).c_str());
        } else {
            fprintf(stderr, "[log] 日志目录不可写: %s\n", prefix);
        }
    }
    logger_set_file(st.file, prefix);
    logger_set_max_filesize(st.file, max_mb ? (unsigned long long)max_mb * 1024ULL * 1024ULL
                                            : (unsigned long long)-1);
    logger_set_level(st.file, logToHlogLevel(st.level.load()));
    st.has_file = true;
}

inline void logEmit(int level, const char* fmt, va_list ap) {
    if (!logEnabled(level)) return;

    // 先自己格式化：hlog 的 %s 不做长度夹紧，长消息会越界写自己的缓冲。
    char msg[2048];
    int mlen = vsnprintf(msg, sizeof(msg), fmt, ap);
    if (mlen < 0) mlen = 0;
    if (mlen >= (int)sizeof(msg)) mlen = (int)sizeof(msg) - 1;
    msg[mlen] = '\0';

    LogState& st = logState();
    std::lock_guard<std::mutex> lk(st.mu);   // 两个 sink 的行序保持一致
    logInitLocked(st);

    int hl = logToHlogLevel(level);
    if (st.json) {
        std::string line = rtlog_detail::jsonLine(rtlog_detail::nowMs(), logLevelName(level), msg);
        logger_print(st.err, hl, "%s", line.c_str());
        if (st.has_file) logger_print(st.file, hl, "%s", line.c_str());
    } else {
        logger_print(st.err, hl, "%s", msg);
        if (st.has_file) logger_print(st.file, hl, "%s", msg);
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
