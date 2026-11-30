// 管理面请求参数校验单测：devids 解析上限、时间窗、重试次数。
//
// 这些规则被文件分发、OTA、中继下发共用，写错一处就是「越权下发」或者
// 「一次建十万行任务」。所以用单测盯住边界，不依赖 relay/DB。
#include <stdio.h>

#include <string>
#include <vector>

#include "core/api_input.hpp"
#include "cpputil/json.hpp"

using nlohmann::json;

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL %s\n", msg); ++failures; } \
    else { printf("PASS %s\n", msg); } \
} while (0)

static json body(std::initializer_list<std::pair<const char*, json>> kv) {
    json j = json::object();
    for (const auto& p : kv) j[p.first] = p.second;
    return j;
}

int main() {
    std::vector<std::string> devids;
    std::string err;

    // ---- devids：缺失 / 非数组 / 空 / 非字符串元素
    CHECK(!parseDevids(json::object(), devids, err) && err == "devids required",
          "缺 devids 被拒");
    CHECK(!parseDevids(body({{"devids", "dev1"}}), devids, err), "devids 不是数组被拒");
    CHECK(!parseDevids(body({{"devids", json::array()}}), devids, err), "空数组被拒");
    CHECK(!parseDevids(body({{"devids", json::array({1, 2})}}), devids, err),
          "全是非字符串元素被拒");

    // ---- devids：去重保序 + 跳过空串与非字符串
    devids.clear();
    CHECK(parseDevids(body({{"devids", json::array({"b", "a", "b", "", 3, "c"})}}), devids, err),
          "混合数组可解析");
    CHECK(devids.size() == 3 && devids[0] == "b" && devids[1] == "a" && devids[2] == "c",
          "去重保序、跳过空串与非字符串");

    // ---- devids：上限
    json many = json::array();
    for (int i = 0; i < kMaxDevidsPerTask + 1; ++i) many.push_back("d" + std::to_string(i));
    CHECK(!parseDevids(body({{"devids", many}}), devids, err), "超过上限被拒");
    many.erase(many.end() - 1);
    CHECK(parseDevids(body({{"devids", many}}), devids, err) &&
              (int)devids.size() == kMaxDevidsPerTask,
          "正好上限可接受");

    // ---- 时间窗：默认 24h
    long long now = 1700000000000LL;
    long long start = 0, deadline = 0;
    CHECK(parseTimeWindow(json::object(), now, start, deadline, err), "缺省时间窗可用");
    CHECK(start == now && deadline == now + 24LL * 3600 * 1000, "缺省 start=now / deadline=+24h");

    // ---- 时间窗：过去的 start 收敛到 now（不能让计划任务留一个历史时刻）
    start = deadline = 0;
    CHECK(parseTimeWindow(body({{"start_at_ms", now - 86400000LL}}), now, start, deadline, err),
          "过去的 start 可用");
    CHECK(start == now, "过去的 start 收敛到 now");

    // ---- 时间窗：60s 以内的小偏差不动（客户端时钟略慢是正常的）
    start = deadline = 0;
    CHECK(parseTimeWindow(body({{"start_at_ms", now - 30000LL}}), now, start, deadline, err),
          "30s 前的 start 不收敛");
    CHECK(start == now - 30000LL, "30s 前的 start 原样保留");

    // ---- 时间窗：deadline 不晚于 start
    start = deadline = 0;
    CHECK(!parseTimeWindow(body({{"start_at_ms", now}, {"deadline_at_ms", now}}), now, start,
                           deadline, err),
          "deadline == start 被拒");
    CHECK(!parseTimeWindow(body({{"start_at_ms", now}, {"deadline_at_ms", now - 1000}}), now, start,
                           deadline, err),
          "deadline 早于 start 被拒");

    // ---- 时间窗：跨度上限
    start = deadline = 0;
    CHECK(!parseTimeWindow(body({{"start_at_ms", now}, {"deadline_at_ms", now + kMaxTaskWindowMs + 1}}),
                           now, start, deadline, err),
          "超过 30 天被拒");
    CHECK(parseTimeWindow(body({{"start_at_ms", now}, {"deadline_at_ms", now + kMaxTaskWindowMs}}),
                          now, start, deadline, err),
          "正好 30 天可接受");

    // ---- 时间窗：最小窗口（中继下发要求至少 1 分钟）
    start = deadline = 0;
    CHECK(!parseTimeWindow(body({{"start_at_ms", now}, {"deadline_at_ms", now + 30000}}), now, start,
                           deadline, err, kMaxTaskWindowMs, 60000),
          "最小窗口 1 分钟：30s 被拒");
    CHECK(parseTimeWindow(body({{"start_at_ms", now}, {"deadline_at_ms", now + 60000}}), now, start,
                          deadline, err, kMaxTaskWindowMs, 60000),
          "最小窗口 1 分钟：正好 1 分钟可接受");

    // ---- 重试次数
    int retries = -1;
    CHECK(parseRetries(json::object(), retries, err) && retries == 3, "默认重试 3 次");
    CHECK(parseRetries(json::object(), retries, err, 1) && retries == 1, "默认值可覆盖");
    CHECK(!parseRetries(body({{"max_retries", -1}}), retries, err), "负重试被拒");
    CHECK(!parseRetries(body({{"max_retries", kMaxRetries + 1}}), retries, err),
          "超过上限的重试被拒");
    CHECK(parseRetries(body({{"max_retries", kMaxRetries}}), retries, err) &&
              retries == kMaxRetries,
          "正好上限可接受");

    if (failures == 0) printf("\nALL PASS\n");
    else printf("\n%d FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
