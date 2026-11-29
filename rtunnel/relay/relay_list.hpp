#pragma once
// 下发给 agent 的 relay 地址列表：规范化、版本号、设备回报的采纳情况。
//
// 只管「期望状态 + 回执」，不碰连接：什么时候下发、发给谁由 RelayServer 决定
// （设备上线 AUTH_OK 后对齐、同步任务按批次推）。状态只在 relay 线程读写。
#include <cstdint>
#include <map>
#include <string>
#include <vector>

class RelayList {
public:
    struct Ack {
        std::string json;   // 设备回的原始 JSON（含它采纳的地址与 rev）
        uint64_t    ts = 0; // relay 收到的时间（ms）
    };

    // spec: "host:port,host2:port2"；空串表示停用下发。
    // 内容变化时更新 rev 并清空旧 ACK；只改期望状态，不触发发送。
    bool set(const std::string& spec, bool allow_leave, std::string& err);

    bool               enabled() const { return !json_.empty(); }
    const std::string& payload() const { return json_; }     // 下发给设备的 JSON，空 = 不下发
    const std::string& servers() const { return servers_; }  // 规范化后的 "h:p,..."
    bool               allowLeave() const { return allow_leave_; }
    uint32_t           rev() const { return rev_; }

    void ack(const std::string& devid, const std::string& json, uint64_t ts);
    // 断线后旧 ACK 不再可信（设备可能重装/换机），重连 AUTH_OK 会重新下发并 ACK
    void forget(const std::string& devid);
    const Ack* ackOf(const std::string& devid) const;
    std::string acksJson() const;   // devid -> {...,"ts"}

    // 配置 + 每台在线设备的采纳情况（pending 表示还没收到 ACK）
    std::string status(const std::vector<std::string>& online_devids) const;

private:
    std::string servers_;
    bool        allow_leave_ = false;
    uint32_t    rev_ = 0;
    std::string json_;
    std::map<std::string, Ack> acks_;
};
