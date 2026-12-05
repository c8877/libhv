#pragma once
// 设备侧「系统运维」只读查询。
//
// 设计要点：
//   - op 白名单，参数逐项校验（数字范围、枚举、字符集），argv 由本模块拼装，
//     不经过 shell，也不依赖启动参数里的 --allow-exec 白名单；
//   - 需要 root 的操作（strace 附加他人进程等）失败时返回可读原因，由界面提示；
//   - 结果统一裁到 32KB 帧上限以内，超出部分标 truncated。
#include "cpputil/json.hpp"

#include <string>

namespace rtsysop {

// 执行一次查询，永不抛异常：成功返回 {ok:true, op, data:{...}}，
// 参数不合法或工具缺失返回 {ok:false, op, error}。
nlohmann::json run(const std::string& op, const nlohmann::json& params);

// root 辅助进程（rtunnel-agent-root.service）：
// 主进程以 rtunnel 运行时，需要特权的 op 通过 unix socket 交给它以 root 执行。
// 辅助进程只认 sysop 的 op，不提供 shell / 文件 / 终端能力。
std::string defaultRootSocket();
int  runRootHelper(const std::string& socket_path);
bool rootHelperReady(std::string& err);
bool rootHelperProbe(std::string& err);
const char* rootHelperId();
bool inRootHelper();

} // namespace rtsysop
