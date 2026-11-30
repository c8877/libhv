#pragma once
// 分发任务的「规划」：给定一台设备的事实，决定这一行插不插、插什么状态。
//
// 从 handleDistCreate 里抽出来的纯函数：不碰 DB、不碰 relay、不看 HTTP。
// 这样 OTA 冲突判定（版本相同 / 已升级过 / 另一个 OTA 在跑）和离线跳过规则
// 可以用单测覆盖（tests/dist_plan_test.cpp），而不是只能起进程看 e2e。
//
// 拆成两段的理由：事实（在线、设备接收目录、OTA 能力、是否已推过）需要跨线程
// 查 relay 和库，那部分留在 handler 里；只有「怎么判」是业务规则，放这里。

#include <string>

namespace distplan {

struct Params {
    std::string kind;      // "file" | "ota"
    std::string sub;       // 设备侧目标子目录（仓库路径前缀已被上层处理过）
    std::string version;   // ota 目标版本
    long long   start = 0; // 计划开始时间
    long long   now = 0;
    bool        force = false;
};

struct Facts {
    std::string devid;
    bool        online = false;
    std::string file_dir;         // relay 记录的设备接收目录，空表示根
    int         ota_cap = -1;     // -1 未知/离线，0 不支持，1 支持
    std::string agent_version;
    bool        ota_succeeded = false;  // 这个版本以前升过且成功
    bool        ota_active = false;     // 同一设备另有一个 OTA 在跑
    bool        file_pushed = false;    // 同一个 sha 已经推过
};

struct Row {
    bool        skip = false;   // 普通分发的离线设备：不插行
    std::string target;         // 设备侧落盘路径
    std::string status;         // queued / scheduled / conflict / unsupported
    std::string note;           // 非空时写进 error 列，说明为什么是这个状态
};

// 纯规则，无副作用。调用方负责按 kind 把需要的事实填好（不需要的留默认值）。
Row plan(const Params& p, const Facts& f);

// 设备侧落盘路径：设备上报的接收目录 + 子目录。两者都空时是 "/"。
std::string targetPath(const std::string& file_dir, const std::string& sub);

}  // namespace distplan
