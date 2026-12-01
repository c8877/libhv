#pragma once
// 设备指纹：用稳定的硬件/系统标识拼出一个可复现的摘要，
// 供 relay 在设备签到（AUTH）时核对身份。
//
// 参与计算的分量都来自本机、且在同一台机器上稳定：
//   /etc/machine-id、DMI product_uuid、board_serial、product_serial、第一块物理网卡 MAC
// 主机名、架构只做展示，不参与摘要（改名/换内核不应该导致设备认不出来）。
// 摘要只在两端各自计算，网络上只传分量，不传哈希。
#include <string>

namespace rtfp {

struct DeviceFp {
    std::string machine_id;
    std::string product_uuid;
    std::string board_serial;
    std::string product_serial;
    std::string mac;       // aa:bb:cc:dd:ee:ff
    std::string arch;
    std::string hostname;
    std::string hash;      // 64 位小写十六进制；没有可用分量时为空
    std::string source;    // 实际参与计算的分量名，如 machine-id+dmi+mac

    bool empty() const { return hash.empty(); }
    // 只带分量，AUTH / 登记接口用；不含 hash
    std::string json() const;
};

// 采集本机指纹（不访问网络，失败的分量留空）
DeviceFp collect();

// 指纹落盘：安装期以 root 采集一次（此时能读 0400 的 DMI），运行时只读文件。
// 这样 agent 降权到普通用户后仍算出同一个摘要 —— 否则装的时候有 DMI、跑的时候
// 没有，AUTH 会一直不匹配。
bool saveTo(const DeviceFp& fp, const std::string& path);

// 从落盘文件还原（多余字段忽略，摘要按分量重算）。文件缺失/损坏返回 false。
bool loadFrom(const std::string& path, DeviceFp& out);

// 运行时用：优先落盘文件，没有就现场采集。arch/hostname 始终用实时值（只做展示）。
DeviceFp collectPersistent(const std::string& path);

// 把分量规范化后算摘要；规则必须与安装脚本一致：
//   - 只保留 [A-Za-z0-9._:/-]，转小写，最长 128 字节
//   - 摘要输入固定为 fp1 + 各行 "name=value"，空值也占一行
std::string hashOf(const std::string& machine_id, const std::string& product_uuid,
                   const std::string& board_serial, const std::string& product_serial,
                   const std::string& mac);

// 从 AUTH/登记接口的 JSON 里取分量后算摘要；解析失败返回空
std::string hashOfJson(const std::string& json);

std::string normalize(const std::string& value);

// 第一块非虚拟网卡的 MAC（小写、带冒号）；没有时为空
std::string firstMac(std::string* name = nullptr);

}  // namespace rtfp
