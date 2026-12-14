#pragma once
// 组件安装布局的唯一来源。
//
// 后端有几处在拼远端命令、判断「是不是系统前缀」、给用户提示路径；以前这些字符串
// 散在 api_deploy_jobs / api_deploy_hosts / api_install / install_acceptance 里，
// 改布局（例如 helper 换目录）要同时改 C++、shell、文档，漏一处就是「部署页显示成功、
// 服务却没起来」。
//
// 约定：
//   - 后端一律用这里的常量，不再手写 "/opt/rtunnel/..."；
//   - shell 侧由 install.sh 的 --prefix 决定，默认值与这里一致；
//   - 内嵌安装脚本（api_install.cpp 里的 raw string）在脚本开头定义 PREFIX/CONF_DIR，
//     脚本内部只引用变量——那条链路是远端 sh 执行的，注入不了 C++ 常量。
namespace rtlayout {

constexpr const char* kAgentPrefix     = "/opt/rtunnel/agent";
constexpr const char* kAgentRootPrefix = "/opt/rtunnel/agent-root";
constexpr const char* kRelayPrefix     = "/opt/rtunnel/relay";
constexpr const char* kClientPrefix    = "/opt/rtunnel/client";

// 设备侧可变数据在数据分区（重启/升级保留），relay/client 用 /etc。
constexpr const char* kAgentConfDir = "/opt/data/etc";
constexpr const char* kEtcConfDir   = "/etc/rtunnel";

// 组件名 → 默认安装前缀；未知组件返回 nullptr（调用方自己决定回落）。
inline const char* prefixOf(const char* component) {
    if (!component) return nullptr;
    std::string c(component);
    if (c == "agent") return kAgentPrefix;
    if (c == "relay") return kRelayPrefix;
    if (c == "client") return kClientPrefix;
    return nullptr;
}

// 该前缀是否属于「系统路径」：只有系统路径才需要 root，临时前缀安装不需要。
inline bool isSystemPrefix(const std::string& prefix) {
    return prefix == kAgentPrefix || prefix == kRelayPrefix || prefix == kClientPrefix;
}

}  // namespace rtlayout
