// 安装验收（遥测侧）：设备上报的 sysinfo 快照是否证明「这次安装成功了」。
//
// 部署作业（SSH 直装）与分发/OTA 调度都用这一份判定，避免出现
// 「装成功了没有」有四个答案（见 docs/consistency.md A3）。
//
// 设备侧的本地验收在 install.sh --check（systemd 状态 + 运行身份 + helper 握手），
// 这里只判 relay 能看到的那部分：版本、helper 可用性、兼容标识、快照时间。
#pragma once

#include "cpputil/json.hpp"

#include <cstdint>
#include <string>

enum class AcceptIssue {
    Ok,
    NoReport,         // 还没拿到状态快照
    StaleReport,      // 快照早于安装开始，不能据此判成功
    VersionMismatch,  // 设备在跑别的版本
    HelperDown,       // priv 不是 helper：root 辅助服务没起来或不可达
    HelperIdBad,      // helper_id 缺失或不是 64 位
};

struct Acceptance {
    bool ok() const { return issue == AcceptIssue::Ok; }
    AcceptIssue issue = AcceptIssue::NoReport;
    std::string detail;  // 具体数值（版本号/时间），拼进日志
};

// sysinfo 为设备上报的 JSON；want_version 为空表示不校验版本；
// min_ts 非 0 时要求快照时间不早于它（OTA 用它排除安装前的旧快照）。
Acceptance checkInstalled(const nlohmann::json& sysinfo, const std::string& want_version,
                          uint64_t min_ts, uint64_t snapshot_ts);

// 统一的失败归因与下一步，别再各处写「重装 agent」。
std::string acceptanceHint(AcceptIssue issue);
