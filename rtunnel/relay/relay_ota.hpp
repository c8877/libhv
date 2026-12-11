#pragma once
// agent OTA 安装跟踪：文件已由分发通道落到设备 file_dir，relay 只下发安装指令、记录阶段。
// 只维护状态，不碰连接；要发帧时由 RelayServer 按返回的 devid 找连接。
#include <cstdint>
#include <string>
#include <unordered_map>

struct OtaApply {
    std::string devid;
    std::string version;
    std::string phase;      // verifying / installing / installed
    std::string error;
    int         done = 0;
    int         ok = 0;
    uint64_t    ts = 0;
};

class OtaTracker {
public:
    // 同一设备同时只允许一次安装；done 的旧记录在超过 512 条时清掉
    bool begin(const char* devid, const std::string& version, uint32_t& tid, std::string& err);

    // 解析设备的 OTA_APPLY_ACK（坏 JSON 视为安装失败）
    void ack(uint32_t tid, const std::string& json);

    // 设备掉线：该设备未完成的安装立即失败，已安装（等重启重连）的结果保留
    void failDevice(const char* devid, const std::string& err);

    // 设备重连并上报目标版本：即使「installed」ACK 在重启时丢了，也认这次安装成功。
    // 只看版本号，不看 ACK，因为 ACK 是尽力送达，而版本是设备真实状态。
    bool resolveInstalled(const char* devid, const std::string& version);

    // 取消：返回需要通知的设备，空表示没有可取消的安装
    std::string cancel(uint32_t tid);

    // {"found","done","ok","phase","error"}，管理台轮询用
    std::string progress(uint32_t tid) const;

private:
    std::unordered_map<uint32_t, OtaApply> applies_;
    uint32_t seq_ = 0;
};
