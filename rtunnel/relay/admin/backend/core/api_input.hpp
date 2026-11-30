#pragma once
// 请求参数的公共校验。
//
// 这些规则被多个入口共用（文件分发、OTA、中继列表下发，以后还有 AI 建任务），
// 所以只写一份：devids 的解析与上限、时间窗、重试次数。放在这里而不是各自的
// handler 里，是因为「最多 200 台」这类数字一旦写两份，迟早会不一致；而
// 「devids 必须逐个在权限范围内」漏一处就是越权。
//
// 只做纯校验，不碰 AdminDeps（设备范围由 ownsAllDevids 负责），
// 因此可以脱离 relay/DB 直接单测（tests/api_input_test.cpp）。
// 函数放全局作用域，与 core/api_reply.hpp 的 reqObj/reqInt 保持一致。

#include "cpputil/json.hpp"

#include <string>
#include <vector>

// 单次任务最多带多少台设备：一次建 200 条任务行，再多就分批，避免单请求锁库太久
const int kMaxDevidsPerTask = 200;
// 任务时间窗上限：超过一个月的「计划任务」实际没人维护，只会积压
const long long kMaxTaskWindowMs = 30LL * 86400 * 1000;
const int kMaxRetries = 10;

// 解析 devids：必须是字符串数组；去重但保留顺序（顺序决定分批）；长度 1..max_n。
// 失败时 err 填好可直接回给前端的中文原因。
inline bool parseDevids(const nlohmann::json& req, std::vector<std::string>& out,
                        std::string& err, int max_n = kMaxDevidsPerTask) {
    out.clear();
    if (!req.is_object() || !req.contains("devids") || !req["devids"].is_array()) {
        err = "devids required";
        return false;
    }
    for (const auto& v : req["devids"]) {
        if (!v.is_string()) continue;
        std::string one = v.get<std::string>();
        if (one.empty()) continue;
        bool dup = false;
        for (const auto& seen : out) {
            if (seen == one) { dup = true; break; }
        }
        if (!dup) out.push_back(one);
    }
    if (out.empty()) {
        err = "devids required (1-" + std::to_string(max_n) + ")";
        return false;
    }
    if ((int)out.size() > max_n) {
        err = "too many devids (max " + std::to_string(max_n) + ")";
        return false;
    }
    return true;
}

// 时间窗。start 早于 now-60s 时收敛到 now（计划任务不能「指过去」，那样等于立刻跑，
// 但库里会留下一个很奇怪的历史时刻）；deadline 必须晚于 start（中继下发还要求至少 1
// 分钟的窗口，否则批次还没起就过期），跨度不超过 max_window_ms。
inline bool parseTimeWindow(const nlohmann::json& req, long long now, long long& start,
                            long long& deadline, std::string& err,
                            long long max_window_ms = kMaxTaskWindowMs,
                            long long min_span_ms = 0) {
    const long long kDefaultSpan = 24LL * 3600 * 1000;
    start = req.is_object() ? req.value("start_at_ms", now) : now;
    if (start < now - 60000) start = now;
    // 默认 deadline 按「收敛后的 start」算，否则传一个很久以前的 start 时，
    // 默认窗口会整个落在过去，反而被下面的 deadline<=start 判成非法。
    deadline = req.is_object() ? req.value("deadline_at_ms", start + kDefaultSpan)
                               : start + kDefaultSpan;
    if (deadline <= start) {
        err = "deadline must be later than start";
        return false;
    }
    if (deadline - start < min_span_ms) {
        err = "deadline must be later than start";
        return false;
    }
    if (deadline - start > max_window_ms) {
        err = "bad time window (max 30 days)";
        return false;
    }
    return true;
}

// 重试次数：负数或过大都按非法处理（调用方用默认值兜底，不要静默截断）。
inline bool parseRetries(const nlohmann::json& req, int& out, std::string& err, int defv = 3,
                         int max_retries = kMaxRetries) {
    out = req.is_object() ? req.value("max_retries", defv) : defv;
    if (out < 0 || out > max_retries) {
        err = "max_retries 0-" + std::to_string(max_retries);
        return false;
    }
    return true;
}
