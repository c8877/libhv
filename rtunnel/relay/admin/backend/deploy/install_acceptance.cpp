#include "deploy/install_acceptance.hpp"
#include "deploy/install_layout.hpp"

using nlohmann::json;

Acceptance checkInstalled(const json& sysinfo, const std::string& want_version, uint64_t min_ts,
                          uint64_t snapshot_ts) {
    Acceptance a;
    if (!sysinfo.is_object() || sysinfo.empty()) {
        a.issue = AcceptIssue::NoReport;
        return a;
    }
    std::string got = sysinfo.value("version", std::string());
    if (got.empty()) {
        a.issue = AcceptIssue::NoReport;
        a.detail = "上报里没有 version 字段";
        return a;
    }
    if (min_ts != 0 && snapshot_ts < min_ts) {
        a.issue = AcceptIssue::StaleReport;
        return a;
    }
    if (!want_version.empty() && got != want_version) {
        a.issue = AcceptIssue::VersionMismatch;
        a.detail = "设备在跑 " + got + "，目标 " + want_version;
        return a;
    }
    if (!sysinfo.value("helper_ok", false)) {
        a.issue = AcceptIssue::HelperDown;
        return a;
    }
    auto it = sysinfo.find("helper_id");
    if (it == sysinfo.end() || !it->is_string() || it->get<std::string>().size() != 64) {
        a.issue = AcceptIssue::HelperIdBad;
        return a;
    }
    a.issue = AcceptIssue::Ok;
    return a;
}

std::string acceptanceHint(AcceptIssue issue) {
    switch (issue) {
        case AcceptIssue::Ok:
            return "";
        case AcceptIssue::NoReport:
            return "设备已上线但没有上报状态：稍等再看，或确认 agent 进程在跑"
                   "（systemctl status rtunnel-agent）";
        case AcceptIssue::StaleReport:
            return "收到的是安装前的状态快照，还不能判成功：等待下一次上报";
        case AcceptIssue::VersionMismatch:
            return std::string("设备还在跑旧版本：确认包里的二进制换上了（ls -l ") +
                   rtlayout::kAgentPrefix + "/bin/rtunnel-agent），"
                   "必要时重新安装；只重启不换文件不会变版本";
        case AcceptIssue::HelperDown:
            return "root 辅助服务不可用：systemctl status rtunnel-agent-root；"
                   "路径权限被改过时以 root 重装 agent，否则补插件的 helper 兼容标识解决不了";
        case AcceptIssue::HelperIdBad:
            return "主程序与 root 辅助的兼容标识不一致：两者必须来自同一个安装包，"
                   "重装 agent 才能对齐；单独换插件或只换其中一个二进制都不行";
    }
    return "未知状态";
}
