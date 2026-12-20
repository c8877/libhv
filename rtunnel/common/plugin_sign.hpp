#pragma once
// 插件包签名：Ed25519（OpenSSL EVP）。
//
// relay 用私钥对推送的 tar.gz 原始字节签名，签名放在部署任务的 plugin_install
// 参数里；设备端用安装期落盘的公钥校验签名，再继续校验 sha256。
// 这样即使 relay 仓库被替换或被中间人改包，只要设备信任的公钥没变就装不进去。
#include <string>

namespace rtutil {

// 生成 Ed25519 密钥对，输出 PEM 文本（私钥 PKCS#8、公钥 SPKI）。
bool ed25519Generate(std::string& priv_pem, std::string& pub_pem, std::string& err);

// 对原始数据签名，返回 hex（128 字符）。
bool ed25519SignHex(const std::string& priv_pem, const std::string& data,
                    std::string& sig_hex, std::string& err);

// 校验 hex 签名；pub_pem 为空视为调用方未配置信任公钥，由调用方决定是否跳过。
bool ed25519VerifyHex(const std::string& pub_pem, const std::string& sig_hex,
                      const std::string& data, std::string& err);

// 公钥 SPKI DER 的 SHA-256 指纹（hex），用于管理台展示与比对。不涉及私钥。
bool ed25519PubFingerprintHex(const std::string& pub_pem, std::string& hex, std::string& err);

} // namespace rtutil
