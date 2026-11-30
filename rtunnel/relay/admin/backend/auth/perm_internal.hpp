// 权限求值的内部接口：不要把 PortRange / *_Locked 这些实现细节放进 admin_db.hpp。
#pragma once

#include "core/admin_db.hpp"

#include "sqlite3.h"

#include <string>
#include <vector>

struct PortRange { int lo = 0; int hi = 0; };

std::vector<PortRange> parsePorts(const std::string& s);
std::string joinRanges(std::vector<PortRange> v);
// 账号/令牌是否显式配过组（显式配空组 = 零权限，不能被"没配"回落到角色）
bool tokenGroupsExplicitLocked(sqlite3* db, const char* table, long long id);
// 组成员写入后打标记，供「显式配过组」判断
void markGroupMembersExplicit(sqlite3* db, long long group_id);
// 全局资源键：不受设备范围约束
bool permIsGlobalKey(const std::string& key);
// 超级组必须至少保留一个账号成员
bool superMembersExistLocked(sqlite3* db);
// 角色跟着内置组走（组成员变化后同步 users.role）
void syncUserRoleLocked(sqlite3* db, const std::string& sid);

DbPermScope scopeIntersect(const DbPermScope& a, const DbPermScope& b);
void scopeFromGroupsLocked(sqlite3* db, const char* type, const std::string& id, DbPermScope& out);
std::string subjectPortsLocked(sqlite3* db, const char* type, const std::string& id);
