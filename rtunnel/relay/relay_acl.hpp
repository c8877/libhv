#pragma once
// 权限组求值：管理台把「账号/令牌 → 设备 → 端口/串口/shell/文件/服务」的规则表推给 relay，
// relay 在每次 AUTH/OPEN 时按它判定。只有规则和查表，不碰连接。
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

struct GroupAclRule {
    std::string user;
    std::string devid;
    std::string ports;
    std::string tty;         // 可读的串口（* = 全部）
    bool        tty_write = false; // 是否允许写串口 / 强制接管
    bool        shell = false;
    int         file = 0;    // 0 无 / 1 只读 / 2 读写
    bool        svc = false;
    long long   token_id = 0; // 0 = 账号级规则；>0 = 仅该 rtk 令牌
    long long   tenant_id = 1; // 只对本租户的设备生效
};

class GroupAcl {
public:
    // rules 为空 = 谁都不许（未分组等于无权限）
    void set(std::vector<GroupAclRule> rules, std::set<std::string> users,
             std::set<long long> scoped_tokens, std::map<std::string, long long> device_tenants);

    // 设备级：A 能不能给这台设备开流
    bool device(const char* user, long long token_id, const char* devid) const;

    // 能力级：端口 / shell / 串口（可写要 tty_write）/ 文件（fs_rw 要 file>=2）/ 服务
    bool check(const char* user, long long token_id, const char* devid, uint16_t port, int is_shell,
               const char* tty_path, int tty_write, int is_fs, int fs_rw, int is_svc) const;

    // 设备所属租户（未登记按 1）
    long long tenantOf(const char* devid) const;

    size_t ruleCount() const { return rules_.size(); }
    size_t userCount() const { return grouped_users_.size(); }
    size_t scopedTokenCount() const { return scoped_tokens_.size(); }

private:
    // 配了 rtk 权限组的令牌只认令牌级规则（哪怕规则为空 = 拒绝），
    // 未配组的令牌用账号级规则（token_id=0）
    bool applies(const GroupAclRule& r, const char* user, long long token_id) const;

    std::vector<GroupAclRule>        rules_;
    std::set<std::string>            grouped_users_;
    std::set<long long>              scoped_tokens_;   // 配了 rtk 权限组的令牌：只认令牌级规则
    std::map<std::string, long long> device_tenant_;   // devid -> 租户
};
