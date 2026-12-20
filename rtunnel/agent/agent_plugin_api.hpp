#pragma once
// 插件相关的 sysop op：插件列表、schema、调用、安装与生命周期。
//
// 走现有的 SYSOP 通道是为了复用 relay 的转发、超时和前端调用方式；
// 插件文件本身不塞进 32KB 的帧，安装接口只接受设备本地路径（先通过文件
// 服务上传到 file_dir，再调用 plugin_install）。
#include "cpputil/json.hpp"

#include <string>
#include <vector>

namespace rtplugapi {

// staging_roots：允许作为 plugin_install 来源的目录（file_dir、/tmp 等）。
// verify_pubkey：插件包签名信任公钥 PEM（空表示未配置，只做 sha256 校验）。
nlohmann::json handle(const std::string& op, const nlohmann::json& params,
                      const std::vector<std::string>& staging_roots, bool local,
                      const std::string& verify_pubkey = std::string());

bool isPluginOp(const std::string& op);

} // namespace rtplugapi
