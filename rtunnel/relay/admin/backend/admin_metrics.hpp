#pragma once
// 管理面 HTTP 统计：请求数、耗时、状态码分桶、在飞与慢请求。
//
// 写入方是 pre/postprocessor（每个请求两次），读取方是 /metrics。
// 之前这六七个原子变量是 AdminServer 的成员，跨模块按名字读；抽成对象后
// 采集侧（admin_routes）与展示侧（api_streams）都只依赖它。
#include <atomic>
#include <cstdint>

struct RequestStats {
    std::atomic<uint64_t> total{0};
    std::atomic<uint64_t> us_total{0};
    std::atomic<uint64_t> c2xx{0};
    std::atomic<uint64_t> c4xx{0};
    std::atomic<uint64_t> c5xx{0};
    std::atomic<uint64_t> slow{0};      // 单请求 >= 1s
    std::atomic<int64_t>  inflight{0};

    void begin() {
        total.fetch_add(1, std::memory_order_relaxed);
        inflight.fetch_add(1, std::memory_order_relaxed);
    }

    // us：本次 handler 派发耗时
    void end(long long us, int code) {
        if (us > 0) {
            us_total.fetch_add((uint64_t)us, std::memory_order_relaxed);
            if (us >= 1000000) slow.fetch_add(1, std::memory_order_relaxed);
        }
        inflight.fetch_sub(1, std::memory_order_relaxed);
        if (code >= 500) c5xx.fetch_add(1, std::memory_order_relaxed);
        else if (code >= 400) c4xx.fetch_add(1, std::memory_order_relaxed);
        else c2xx.fetch_add(1, std::memory_order_relaxed);
    }

    // 设备代理的响应由数据面线程写、状态码也在那边设置，这里不读状态码
    void endDeviceProxy(long long us) {
        if (us > 0) {
            us_total.fetch_add((uint64_t)us, std::memory_order_relaxed);
            if (us >= 1000000) slow.fetch_add(1, std::memory_order_relaxed);
        }
        inflight.fetch_sub(1, std::memory_order_relaxed);
        c2xx.fetch_add(1, std::memory_order_relaxed);
    }
};
