#pragma once
// relay 侧插件签名密钥：Ed25519 密钥对保存在 admin sqlite 同目录
// （plugin-signing.key 0600 / plugin-signing.pub 0644），首次使用时生成。
// 公钥会写进一键安装脚本并由设备落盘为信任锚；私钥只在 relay 上。
#include "core/admin_types.hpp"

#include <string>

namespace pluginsign {

// 读取（必要时生成）插件签名公钥 PEM。
bool publicKey(const AdminConfig& cfg, std::string& pub_pem, std::string& err);

// 公钥文件路径（admin sqlite 同目录的 plugin-signing.pub）。
std::string publicKeyPath(const AdminConfig& cfg);

// 对插件包原始字节签名，返回 hex 签名（128 字符）。
bool signPackage(const AdminConfig& cfg, const std::string& data,
                 std::string& sig_hex, std::string& err);

} // namespace pluginsign
