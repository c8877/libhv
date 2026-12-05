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
    bool        view = false;   // device.view：能看见设备（只有这个位也算有效授权）
    std::string ports;
    std::string tty;         // 可读的串口（* = 全部）
    bool        tty_write = false; // 是否允许写串口 / 强制接管
    bool        shell = false;
    int         file = 0;    // 0 无 / 1 只读 / 2 读写
    bool        svc = false;
    long long   token_id = 0; // 0 = 账号级规则；>0 = 仅该 rtk 令牌
    long long   tenant_id = 1; // 只对本租户的设备生效
};

// 一个用户（或令牌）对单台设备实际拿到的授权。
// 同一 (user, token) 下多条命中规则取并集：端口/串口拼接，布尔位或，文件权限取最大。
struct GroupAclGrant {
    bool        device = false;
    bool        view = false;
    std::string ports;
    std::string tty;
    bool        tty_write = false;
    bool        shell = false;
    int         file = 0;
    bool        svc = false;
};

class GroupAcl {
public:
    // rules 为空 = 谁都不许（未分组等于无权限）
    void set(std::vector<GroupAclRule> rules, std::set<std::string> users,
             std::set<long long> scoped_tokens, std::map<std::string, long long> device_tenants);

    // 设备级：A 能不能给这台设备开流
    bool device(const char* user, long long token_id, const char* devid) const;

    // 设备列表/详情用：这台设备上该用户能做什么（为空表示不可见）
    GroupAclGrant grantOf(const char* user, long long token_id, const char* devid) const;

    // 当前生效的规则（按 user/token 过滤，且剔除「全空」的显式拒绝规则）。
    // 设备列表先拿它按设备模式批量匹配，避免对每台设备都重新扫全表。
    std::vector<const GroupAclRule*> rulesFor(const char* user, long long token_id) const;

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
