#pragma once
// 告警采集/发送与自愈剧本的状态。
//
// 这些状态原本是 AdminServer 的成员，被 alert_notifier.cpp 与 api_playbooks.cpp
// 两个文件按名字直接访问。抽成两个纯数据对象后，两个模块只依赖 AdminDeps 里的指针，
// 不再需要看到 AdminServer 的私有字段。
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

struct AlertEvent {
    std::string key;        // 去重键（同键在冷却期内只发一次）
    std::string event;      // device.offline / device.online / cert.expiring / task.failed / test
    std::string level;      // info / warning / critical
    std::string title;
    std::string text;
    std::string details;    // JSON 对象字符串
    int         cooldown_s = 0;   // 0 = 用全局 alert.cooldown_s
};

// 告警队列与发送统计（一把锁保护全部字段）
struct AlertState {
    std::mutex                        mu;
    std::deque<AlertEvent>            q;
    std::map<std::string, long long>  last_sent;    // key -> ms
    std::map<std::string, long long>  agent_seen;   // devid -> 最后在线 ms
    std::map<std::string, int>        agent_online; // devid -> 1 在线
    std::map<std::string, int>        cert_level;   // san+expire+level -> 已发
    long long    last_ok_ms = 0;
    long long    last_try_ms = 0;
    long long    sent_total = 0;
    std::string  last_error;
    bool         baseline_done = false;
    // 管理台 TLS 证书路径（自签时为生成路径），证书到期检查会盯它；启动时写入
    std::string  admin_cert_path;
};

// 自愈剧本：匹配后入队，单个 worker 串行执行
struct PlaybookState {
    std::mutex                     mu;
    std::deque<long long>          jobs;
    std::map<long long, long long> last_fire_ms;   // 剧本 id -> 上次触发 ms（冷却）
    uint64_t                       dropped = 0;
};
