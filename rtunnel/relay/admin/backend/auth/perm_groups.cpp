// 权限组与资源：初始化、资源字典、组 CRUD、组成员。
#include "auth/perm_internal.hpp"

#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

using nlohmann::json;

// ---------------------------------------------------------------- 资源权限

namespace {

struct PermResDef {
    const char* key;
    const char* cat;
    const char* name;
    const char* desc;
};

// 所有可授权的动作都在这里登记；新增接口时先加资源再加路由。
const PermResDef kPermRes[] = {
    {"device.view", "设备", "查看设备", "设备列表、详情、概览、指标曲线与会话"},
    {"device.terminal", "设备", "打开终端", "建立 Shell 会话"},
    {"device.svc", "设备", "服务管理", "查看与启停服务、修改 unit 文件"},
    {"device.port", "设备", "端口转发", "按权限组的端口范围建立 TCP 转发"},
    {"device.caps.write", "设备", "修改能力配置", "转发端口、Shell、文件与服务能力"},
    {"device.ota.write", "设备", "OTA 升级开关", "允许/禁止设备接收升级包"},
    {"device.tty.read", "设备", "查看串口", "串口配置、发现列表与日志"},
    {"device.tty.write", "设备", "修改串口", "串口配置与 allow_tty 白名单"},
    {"device.metrics.write", "设备", "修改采样", "采样指标、间隔与保留点数"},
    {"device.kick", "设备", "断开连接", "强制下线设备或结束会话"},
    {"device.rename", "设备", "设备命名", "修改设备列表里的显示名称"},
    {"device.power", "设备", "电源操作", "重启或关闭设备"},
    {"device.diag", "设备", "下载诊断包", "生成并下载设备诊断信息"},
    {"device.proc.read", "设备", "查看进程", "进程列表、资源占用与进程详情"},
    {"device.proc.signal", "设备", "管理进程", "结束进程或发送信号"},
    {"device.exec", "设备", "执行命令", "在设备上执行白名单内的命令（argv，不经过 shell）"},

    {"file.read", "文件", "查看文件", "仓库列表、下载、Hex 与尾部"},
    {"file.write", "文件", "写入文件", "上传、新建、编辑、移动"},
    {"file.delete", "文件", "删除文件", "删除文件或目录、打包下载"},

    {"repo.read", "文件", "查看仓库", "relay 本机文件仓库列表与下载（全局）"},
    {"repo.write", "文件", "写入仓库", "向仓库上传、编辑、移动，直推设备（全局）"},
    {"repo.delete", "文件", "删除仓库", "删除仓库文件或目录（全局）"},

    {"deploy.read", "部署", "查看部署", "目标主机列表、部署作业与执行日志"},
    {"deploy.write", "部署", "执行部署", "维护主机凭据，通过 SSH/SCP 安装 agent/relay/client"},

    {"dist.read", "分发", "查看任务", "分发与 OTA 任务列表、详情"},
    {"dist.write", "分发", "创建与调度", "创建、重试、取消、延长分发任务"},

    {"relay.read", "中继", "查看中继列表", "中继地址字典、下发列表与同步任务"},
    {"relay.write", "中继", "维护中继列表", "地址增删改、调整下发顺序、创建与调度同步任务"},

    {"dict.read", "权限", "查看字典", "资源/设备/端口/串口字典"},
    {"dict.write", "权限", "维护字典", "字典增删改、设备资源启停与改名"},

    {"group.read", "权限", "查看权限组", "权限组列表、详情、成员与授权对象"},
    {"group.write", "权限", "维护权限组", "创建、修改、删除权限组及其资源与设备范围"},
    {"group.member", "权限", "调整组成员", "添加或移除权限组成员、修改授权对象所属组"},

    {"account.read", "账号", "查看账号", "管理台账号与接入账号"},
    {"account.write", "账号", "修改账号", "新建、改角色/状态/密码、调整权限组"},
    {"account.delete", "账号", "删除账号", "删除管理台或接入账号"},

    {"token.read", "令牌", "查看 Token", "管理台 API Token 列表"},
    {"token.write", "令牌", "管理 Token", "创建、轮换、吊销 Token"},

    {"cert.read", "证书", "查看证书", "证书台账与到期状态"},
    {"cert.write", "证书", "签发证书", "签发、吊销、签署证书"},

    {"alert.read", "告警", "查看告警", "告警事件列表（设备离线、证书到期、任务失败等）"},
    {"alert.write", "告警", "确认告警", "确认单条或全部告警"},

    {"audit.read", "审计", "查看审计", "管理台操作审计日志"},
    {"op.approve", "运营", "审批操作作业", "批准或拒绝 risk ≥ 2 的设备写操作（不能批自己发起的）"},
    {"playbook.read", "运营", "查看自愈规则", "告警触发的自动应答规则与执行流水"},
    {"playbook.write", "运营", "管理自愈规则", "新建/修改/启停/删除自愈规则并手动触发"},
    {"ai.chat", "运营", "使用 AI 助手", "在「AI 助手」里对话，并配置本人账号的模型与密钥"},
    {"usage.read", "运营", "查看用量", "隧道流量、会话与设备在线用量报表（全局）"},
    {"tenant.read", "运营", "查看租户", "租户列表与设备/账号归属"},
    {"tenant.write", "运营", "管理租户", "新建、改名、启停租户"},
    {"billing.read", "运营", "查看费用", "按租户查看用量金额与价目表"},
    {"billing.write", "运营", "修改价目", "调整各指标计价单位与单价"},

    {"settings.read", "系统", "查看设置", "系统设置与告警状态"},
    {"settings.write", "系统", "修改设置", "系统设置与告警测试"},
    {"system.shutdown", "系统", "关闭 relay", "停止 relay 进程"},
};

struct PermGroupDef {
    const char* key;
    const char* name;
    const char* desc;
    int super;
};

// 预置权限组；builtin_key 与 users.role 对应，用于账号未入组时的兜底
const PermGroupDef kPermGroups[] = {
    {"admin", "超级管理员", "全部资源，含系统设置、证书与关机", 1},
    {"manager", "管理员", "日常运维：设备、文件、分发、权限字典、账号与令牌", 0},
    {"operator", "操作员", "查看设备、使用终端、上传文件、查看字典", 0},
    {"viewer", "观察者", "只读查看设备与设置", 0},
};

std::vector<std::string> presetResources(const std::string& builtin) {
    std::vector<std::string> out;
    for (const auto& r : kPermRes) {
        std::string k = r.key;
        bool allow = false;
        if (builtin == "admin") {
            allow = true;
        } else if (builtin == "manager") {
            allow =                     k != "settings.write" && k != "system.shutdown" && k != "cert.write" &&
                    k != "account.delete" && k != "billing.write";
        } else if (builtin == "operator") {
            allow = k == "device.view" || k == "device.terminal" || k == "device.port" ||
                    k == "device.svc" || k == "device.tty.read" || k == "device.tty.write" ||
                    k == "device.proc.read" || k == "device.proc.signal" ||
                    k == "device.exec" || k == "device.rename" ||
                    k == "file.read" || k == "file.write" || k == "dist.read" ||
                    k == "repo.read" || k == "repo.write" ||
                    k == "dict.read" || k == "account.read" || k == "settings.read" ||
                    k == "usage.read" || k == "alert.read";
        } else if (builtin == "viewer") {
            allow = k == "device.view" || k == "device.tty.read" || k == "device.proc.read" ||
                    k == "settings.read" || k == "alert.read";
        }
        if (allow) out.push_back(k);
    }
    return out;
}


}  // namespace

// 超级组必须至少保留一个账号成员：移除唯一成员会让所有人都进不了权限管理
bool superMembersExistLocked(sqlite3* db) {
    sqlite3_stmt* st = nullptr;
    bool ok = false;
    if (sqlite3_prepare_v2(db,
            "SELECT COUNT(*) FROM perm_group_members m JOIN perm_groups g ON g.id=m.group_id"
            " WHERE g.super=1 AND m.subject_type='user'", -1, &st, nullptr) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) ok = sqlite3_column_int64(st, 0) > 0;
    }
    sqlite3_finalize(st);
    return ok;
}

// 角色跟着内置组走：组成员变化后把 users.role 同步为最高的内置组
void syncUserRoleLocked(sqlite3* db, const std::string& sid) {
    std::string cur, best;
    int best_rank = 0;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT role FROM users WHERE id=?", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) cur = dbColText(st, 0);
    }
    sqlite3_finalize(st);
    st = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT g.builtin_key FROM perm_group_members m JOIN perm_groups g ON g.id=m.group_id"
            " WHERE m.subject_type='user' AND m.subject_id=? AND g.builtin_key<>''",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            std::string k = dbColText(st, 0);
            int r = k == "admin" ? 4 : k == "manager" ? 3 : k == "operator" ? 2 : k == "viewer" ? 1 : 0;
            if (r > best_rank) {
                best_rank = r;
                best = k;
            }
        }
    }
    sqlite3_finalize(st);
    // 没有任何内置组时退回最低角色：角色只是内置组的别名，不再保留历史角色
    if (best_rank == 0) best = "viewer";
    if (best == cur) return;
    if (sqlite3_prepare_v2(db, "UPDATE users SET role=? WHERE id=?", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, best.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, sid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
    }
    sqlite3_finalize(st);
}


bool AdminDb::permSeed() {
    std::lock_guard<std::mutex> lk(mu_);
    std::string e;
    if (!exec("BEGIN", e)) return false;

    // 1) 资源字典：只补新增资源，不覆盖管理员改过的名称与启用状态
    for (int i = 0; i < (int)(sizeof(kPermRes) / sizeof(kPermRes[0])); ++i) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO perm_resources(key,category,name,description,sort,enabled,updated_ms)"
                " VALUES(?,?,?,?,?,1,?)",
                -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            return false;
        }
        sqlite3_bind_text(st, 1, kPermRes[i].key, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, kPermRes[i].cat, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, kPermRes[i].name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, kPermRes[i].desc, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 5, i * 10);
        sqlite3_bind_int64(st, 6, nowMs());
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        bool inserted = ok && sqlite3_changes(db_) > 0;
        sqlite3_finalize(st);
        if (!ok) {
            exec("ROLLBACK", e);
            return false;
        }
        // 升级时新增的资源：按预置规则补进内置组，不影响管理员对旧资源的调整
        if (inserted) {
            for (const auto& g : kPermGroups) {
                if (g.super) continue;
                bool want = false;
                for (const auto& k : presetResources(g.key))
                    if (k == kPermRes[i].key) { want = true; break; }
                if (!want) continue;
                sqlite3_stmt* a = nullptr;
                if (sqlite3_prepare_v2(db_,
                        "INSERT OR IGNORE INTO perm_group_resources(group_id,resource_key,allowed)"
                        " SELECT id,?,1 FROM perm_groups WHERE builtin_key=?",
                        -1, &a, nullptr) == SQLITE_OK) {
                    sqlite3_bind_text(a, 1, kPermRes[i].key, -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(a, 2, g.key, -1, SQLITE_TRANSIENT);
                    sqlite3_step(a);
                }
                sqlite3_finalize(a);
            }
        }
    }

    // 2) 清理代码里已删除的资源键，避免旧库在下拉和矩阵里残留
    {
        std::vector<std::string> stale;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT key FROM perm_resources", -1, &st, nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                std::string k = dbColText(st, 0);
                bool known = false;
                for (int i = 0; i < (int)(sizeof(kPermRes) / sizeof(kPermRes[0])); ++i) {
                    if (k == kPermRes[i].key) {
                        known = true;
                        break;
                    }
                }
                if (!known) stale.push_back(k);
            }
        }
        sqlite3_finalize(st);
        for (const auto& k : stale) {
            st = nullptr;
            if (sqlite3_prepare_v2(db_, "DELETE FROM perm_group_resources WHERE resource_key=?", -1, &st,
                                   nullptr) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, k.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
            }
            sqlite3_finalize(st);
            st = nullptr;
            if (sqlite3_prepare_v2(db_, "DELETE FROM perm_resources WHERE key=?", -1, &st, nullptr) ==
                SQLITE_OK) {
                sqlite3_bind_text(st, 1, k.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
            }
            sqlite3_finalize(st);
        }
    }

    // 3) 预置权限组 + 组资源
    for (const auto& g : kPermGroups) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO perm_groups(name,description,builtin_key,super,global_scope,"
                "created_ms,updated_ms) VALUES(?,?,?,?,?,?,?)",
                -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            return false;
        }
        sqlite3_bind_text(st, 1, g.name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, g.desc, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, g.key, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 4, g.super);
        // 内置角色组保留传统语义：全局资源（仓库/设置/审计等）不因设备范围为空而失效
        sqlite3_bind_int(st, 5, 1);
        sqlite3_bind_int64(st, 6, nowMs());
        sqlite3_bind_int64(st, 7, nowMs());
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) {
            exec("ROLLBACK", e);
            return false;
        }
        long long gid = 0;
        st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT id FROM perm_groups WHERE builtin_key=?", -1, &st, nullptr) ==
            SQLITE_OK) {
            sqlite3_bind_text(st, 1, g.key, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) gid = sqlite3_column_int64(st, 0);
        }
        sqlite3_finalize(st);
        if (!gid) {
            // 同名组被手工建过：认领为内置组
            if (sqlite3_prepare_v2(db_,
                    "UPDATE perm_groups SET builtin_key=?,super=?,global_scope=1 WHERE name=?", -1, &st,
                    nullptr) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, g.key, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(st, 2, g.super);
                sqlite3_bind_text(st, 3, g.name, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
            }
            sqlite3_finalize(st);
            st = nullptr;
            if (sqlite3_prepare_v2(db_, "SELECT id FROM perm_groups WHERE name=?", -1, &st, nullptr) ==
                SQLITE_OK) {
                sqlite3_bind_text(st, 1, g.name, -1, SQLITE_TRANSIENT);
                if (sqlite3_step(st) == SQLITE_ROW) gid = sqlite3_column_int64(st, 0);
            }
            sqlite3_finalize(st);
        }
        if (!gid) {
            exec("ROLLBACK", e);
            return false;
        }
        int seeded = 0;
        st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT seeded FROM perm_groups WHERE id=?", -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, gid);
            if (sqlite3_step(st) == SQLITE_ROW) seeded = sqlite3_column_int(st, 0);
        }
        sqlite3_finalize(st);
        if (seeded) continue;   // 已初始化过，保留管理员的勾选结果
        if (g.super) {
            sqlite3_prepare_v2(db_, "UPDATE perm_groups SET seeded=1 WHERE id=?", -1, &st, nullptr);
            sqlite3_bind_int64(st, 1, gid);
            sqlite3_step(st);
            sqlite3_finalize(st);
            continue;
        }
        for (const auto& key : presetResources(g.key)) {
            if (sqlite3_prepare_v2(db_,
                    "INSERT OR IGNORE INTO perm_group_resources(group_id,resource_key,allowed) VALUES(?,?,1)",
                    -1, &st, nullptr) != SQLITE_OK) {
                exec("ROLLBACK", e);
                return false;
            }
            sqlite3_bind_int64(st, 1, gid);
            sqlite3_bind_text(st, 2, key.c_str(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(st) == SQLITE_DONE;
            sqlite3_finalize(st);
            if (!ok) {
                exec("ROLLBACK", e);
                return false;
            }
        }
        sqlite3_prepare_v2(db_, "UPDATE perm_groups SET seeded=1 WHERE id=?", -1, &st, nullptr);
        sqlite3_bind_int64(st, 1, gid);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }

    // 4) 账号权限只来自组成员关系；老库的角色组补齐在 open() 的迁移里完成

    exec("COMMIT", e);
    return true;
}

bool AdminDb::permResources(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT key,category,name,description,sort,enabled FROM perm_resources ORDER BY sort,key", -1, &st,
            nullptr) != SQLITE_OK)
        return false;
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j;
        j["key"] = dbColText(st, 0);
        j["category"] = dbColText(st, 1);
        j["name"] = dbColText(st, 2);
        j["description"] = dbColText(st, 3);
        j["sort"] = (int)sqlite3_column_int(st, 4);
        j["enabled"] = sqlite3_column_int(st, 5) != 0;
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::permResourceUpdate(const std::string& key, const std::string& name, const std::string& desc,
                                 int enabled, std::string& err) {
    if (key.empty()) {
        err = "bad resource";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "UPDATE perm_resources SET name=?,description=?,enabled=?,updated_ms=? WHERE key=?", -1, &st,
            nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, desc.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 3, enabled ? 1 : 0);
    sqlite3_bind_int64(st, 4, nowMs());
    sqlite3_bind_text(st, 5, key.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) err = sqlite3_errmsg(db_);
    else if (sqlite3_changes(db_) == 0) { err = "资源不存在"; ok = false; }
    return ok;
}

bool AdminDb::permGroups(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT id,name,description,builtin_key,super,all_devices,global_scope,ports,created_ms,updated_ms"
            " FROM perm_groups ORDER BY super DESC, id",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j;
        long long gid = sqlite3_column_int64(st, 0);
        j["id"] = gid;
        j["name"] = dbColText(st, 1);
        j["description"] = dbColText(st, 2);
        j["builtin_key"] = dbColText(st, 3);
        j["super"] = sqlite3_column_int(st, 4) != 0;
        j["all_devices"] = sqlite3_column_int(st, 5) != 0 || j["super"].get<bool>();
        j["global_scope"] = sqlite3_column_int(st, 6) != 0 || j["super"].get<bool>();
        j["ports"] = dbColText(st, 7);
        j["created_ms"] = (long long)sqlite3_column_int64(st, 8);
        j["updated_ms"] = (long long)sqlite3_column_int64(st, 9);
        {
            sqlite3_stmt* m = nullptr;
            int n = 0;
            if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM perm_group_members WHERE group_id=?", -1, &m,
                                   nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(m, 1, gid);
                if (sqlite3_step(m) == SQLITE_ROW) n = (int)sqlite3_column_int(m, 0);
            }
            sqlite3_finalize(m);
            j["member_count"] = n;
        }
        {
            sqlite3_stmt* d = nullptr;
            int n = 0;
            if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM perm_group_devices WHERE group_id=?", -1, &d,
                                   nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(d, 1, gid);
                if (sqlite3_step(d) == SQLITE_ROW) n = (int)sqlite3_column_int(d, 0);
            }
            sqlite3_finalize(d);
            j["device_count"] = n;
        }
        json list = json::array();
        {
            sqlite3_stmt* r = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "SELECT resource_key FROM perm_group_resources WHERE group_id=? AND allowed=1"
                    " ORDER BY resource_key",
                    -1, &r, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(r, 1, gid);
                while (sqlite3_step(r) == SQLITE_ROW) list.push_back(dbColText(r, 0));
            }
            sqlite3_finalize(r);
        }
        j["resources"] = list;
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::permGroupDetail(long long id, std::string& json_out, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT name,description,builtin_key,super,all_devices,global_scope,ports,created_ms,updated_ms"
            " FROM perm_groups WHERE id=?",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        err = "权限组不存在";
        return false;
    }
    json g;
    g["id"] = id;
    g["name"] = dbColText(st, 0);
    g["description"] = dbColText(st, 1);
    g["builtin_key"] = dbColText(st, 2);
    g["super"] = sqlite3_column_int(st, 3) != 0;
    g["all_devices"] = sqlite3_column_int(st, 4) != 0;
    g["global_scope"] = sqlite3_column_int(st, 5) != 0;
    g["ports"] = dbColText(st, 6);
    g["created_ms"] = (long long)sqlite3_column_int64(st, 7);
    g["updated_ms"] = (long long)sqlite3_column_int64(st, 8);
    sqlite3_finalize(st);

    json resources = json::array();
    st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT resource_key FROM perm_group_resources WHERE group_id=? AND allowed=1"
            " ORDER BY resource_key",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        while (sqlite3_step(st) == SQLITE_ROW) resources.push_back(dbColText(st, 0));
    }
    sqlite3_finalize(st);
    g["resources"] = resources;

    json devices = json::array();
    st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT g.devid FROM perm_group_devices g LEFT JOIN res_devices d ON d.devid=g.devid"
            " WHERE g.group_id=? ORDER BY g.devid",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        while (sqlite3_step(st) == SQLITE_ROW) devices.push_back(dbColText(st, 0));
    }
    sqlite3_finalize(st);
    g["devices"] = devices;

    json members = json::array();
    st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT subject_type,subject_id FROM perm_group_members WHERE group_id=?"
            " ORDER BY subject_type,subject_id",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        while (sqlite3_step(st) == SQLITE_ROW) {
            json m;
            m["type"] = dbColText(st, 0);
            m["id"] = dbColText(st, 1);
            members.push_back(m);
        }
    }
    sqlite3_finalize(st);
    g["members"] = members;
    json_out = g.dump();
    return true;
}

bool AdminDb::permGroupSaveAll(long long id, const std::string& name, const std::string& desc,
                               const std::vector<std::string>& resources,
                               const std::vector<std::string>& devices,
                               int all_devices, int global_scope, const std::string& ports, bool set_members,
                               const std::vector<std::pair<std::string, std::string>>& members,
                               long long& out_id, std::string& err) {
    if (name.empty() || name.size() > 64) {
        err = "权限组名称不能为空且不超过 64 字";
        return false;
    }
    if (ports.size() > 256) {
        err = "端口范围过长";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    std::string e;
    if (!exec("BEGIN", e)) {
        err = e;
        return false;
    }
    sqlite3_stmt* st = nullptr;
    if (id > 0) {
        if (sqlite3_prepare_v2(db_,
                "UPDATE perm_groups SET name=?,description=?,all_devices=?,global_scope=?,ports=?,"
                "updated_ms=? WHERE id=?",
                -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_text(st, 1, name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, desc.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 3, all_devices ? 1 : 0);
        sqlite3_bind_int(st, 4, global_scope ? 1 : 0);
        sqlite3_bind_text(st, 5, ports.empty() ? "*" : ports.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 6, nowMs());
        sqlite3_bind_int64(st, 7, id);
        int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE) {
            exec("ROLLBACK", e);
            err = (rc == SQLITE_CONSTRAINT) ? "权限组名称已存在" : sqlite3_errmsg(db_);
            return false;
        }
    } else {
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO perm_groups(name,description,builtin_key,super,seeded,all_devices,"
                "global_scope,ports,created_ms,updated_ms) VALUES(?,?,'',0,1,?,?,?,?,?)",
                -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_text(st, 1, name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, desc.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 3, all_devices ? 1 : 0);
        sqlite3_bind_int(st, 4, global_scope ? 1 : 0);
        sqlite3_bind_text(st, 5, ports.empty() ? "*" : ports.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 6, nowMs());
        sqlite3_bind_int64(st, 7, nowMs());
        int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE) {
            exec("ROLLBACK", e);
            err = (rc == SQLITE_CONSTRAINT) ? "权限组名称已存在" : sqlite3_errmsg(db_);
            return false;
        }
        id = sqlite3_last_insert_rowid(db_);
    }
    out_id = id;

    bool is_super = false;
    if (sqlite3_prepare_v2(db_, "SELECT super FROM perm_groups WHERE id=?", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW) is_super = sqlite3_column_int(st, 0) != 0;
    }
    sqlite3_finalize(st);

    if (!is_super) {
        // 功能资源：整组覆盖
        if (sqlite3_prepare_v2(db_, "DELETE FROM perm_group_resources WHERE group_id=?", -1, &st, nullptr) !=
            SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_int64(st, 1, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
        for (const auto& key : resources) {
            if (sqlite3_prepare_v2(db_,
                    "INSERT OR IGNORE INTO perm_group_resources(group_id,resource_key,allowed) VALUES(?,?,1)",
                    -1, &st, nullptr) != SQLITE_OK) {
                exec("ROLLBACK", e);
                err = sqlite3_errmsg(db_);
                return false;
            }
            sqlite3_bind_int64(st, 1, id);
            sqlite3_bind_text(st, 2, key.c_str(), -1, SQLITE_TRANSIENT);
            bool ok = sqlite3_step(st) == SQLITE_DONE;
            sqlite3_finalize(st);
            if (!ok) {
                exec("ROLLBACK", e);
                err = "写入资源失败";
                return false;
            }
        }
    }

    // 设备资源：整组覆盖（超级组忽略，因为默认全部设备）
    if (!is_super) {
        if (sqlite3_prepare_v2(db_, "DELETE FROM perm_group_devices WHERE group_id=?", -1, &st, nullptr) !=
            SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_int64(st, 1, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
        if (!all_devices) {
            for (const auto& devid : devices) {
                if (devid.empty() || devid.size() > 128) continue;
                if (sqlite3_prepare_v2(db_,
                        "INSERT OR IGNORE INTO perm_group_devices(group_id,devid,added_ms) VALUES(?,?,?)",
                        -1, &st, nullptr) != SQLITE_OK) {
                    exec("ROLLBACK", e);
                    err = sqlite3_errmsg(db_);
                    return false;
                }
                sqlite3_bind_int64(st, 1, id);
                sqlite3_bind_text(st, 2, devid.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(st, 3, nowMs());
                bool ok = sqlite3_step(st) == SQLITE_DONE;
                sqlite3_finalize(st);
                if (!ok) {
                    exec("ROLLBACK", e);
                    err = "写入设备失败";
                    return false;
                }
            }
        }
    }

    // 成员：调用方显式要求时才覆盖（空数组 = 清空）
    std::vector<std::string> role_users;
    if (set_members) {
        {
            sqlite3_stmt* q = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "SELECT subject_id FROM perm_group_members WHERE group_id=? AND subject_type='user'",
                    -1, &q, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(q, 1, id);
                while (sqlite3_step(q) == SQLITE_ROW) role_users.push_back(dbColText(q, 0));
            }
            sqlite3_finalize(q);
        }
        // 先标记现有成员：被移出组后不能回落到角色/归属账号的权限
        markGroupMembersExplicit(db_, id);
        if (sqlite3_prepare_v2(db_, "DELETE FROM perm_group_members WHERE group_id=?", -1, &st, nullptr) !=
            SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_int64(st, 1, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
        for (const auto& m : members) {
            if (m.first != "user" && m.first != "atk" && m.first != "client" && m.first != "rtk") continue;
            if (m.second.empty() || m.second.size() > 64) continue;
            if (m.first == "user" &&
                std::find(role_users.begin(), role_users.end(), m.second) == role_users.end())
                role_users.push_back(m.second);
            if (sqlite3_prepare_v2(db_,
                    "INSERT OR IGNORE INTO perm_group_members(group_id,subject_type,subject_id,added_ms)"
                    " VALUES(?,?,?,?)",
                    -1, &st, nullptr) != SQLITE_OK) {
                exec("ROLLBACK", e);
                err = sqlite3_errmsg(db_);
                return false;
            }
            sqlite3_bind_int64(st, 1, id);
            sqlite3_bind_text(st, 2, m.first.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, m.second.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 4, nowMs());
            bool ok = sqlite3_step(st) == SQLITE_DONE;
            sqlite3_finalize(st);
            if (!ok) {
                exec("ROLLBACK", e);
                err = "写入成员失败";
                return false;
            }
            // 令牌一进组就记为显式：被移出后保持零权限，不继承归属账号
            if (m.first == "atk" || m.first == "rtk") {
                const char* table = m.first == "atk" ? "admin_tokens" : "client_tokens";
                std::string sql = std::string("UPDATE ") + table + " SET groups_explicit=1 WHERE id=?";
                sqlite3_stmt* u = nullptr;
                if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &u, nullptr) == SQLITE_OK) {
                    sqlite3_bind_int64(u, 1, atoll(m.second.c_str()));
                    sqlite3_step(u);
                }
                sqlite3_finalize(u);
            }
        }
        for (const auto& sid : role_users) syncUserRoleLocked(db_, sid);
    }

    if (!superMembersExistLocked(db_)) {
        exec("ROLLBACK", e);
        err = "超级管理员组至少保留一个成员";
        return false;
    }
    exec("COMMIT", e);
    return true;
}

bool AdminDb::permGroupDelete(long long id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT builtin_key FROM perm_groups WHERE id=?", -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    bool found = sqlite3_step(st) == SQLITE_ROW;
    std::string builtin = found ? dbColText(st, 0) : "";
    sqlite3_finalize(st);
    if (!found) {
        err = "权限组不存在";
        return false;
    }
    if (!builtin.empty()) {
        err = "预置权限组不能删除";
        return false;
    }
    std::string e;
    if (!exec("BEGIN", e)) {
        err = e;
        return false;
    }
    // 删组前标记现有成员：之后保持零权限，不回落角色/归属账号
    markGroupMembersExplicit(db_, id);
    exec(("DELETE FROM perm_group_resources WHERE group_id=" + std::to_string(id)).c_str(), e);
    exec(("DELETE FROM perm_group_devices WHERE group_id=" + std::to_string(id)).c_str(), e);
    exec(("DELETE FROM perm_group_members WHERE group_id=" + std::to_string(id)).c_str(), e);
    exec(("DELETE FROM perm_groups WHERE id=" + std::to_string(id)).c_str(), e);
    exec("COMMIT", e);
    return true;
}

bool AdminDb::permGroupMembers(long long id, std::string& json_out, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT name FROM perm_groups WHERE id=?", -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    bool found = sqlite3_step(st) == SQLITE_ROW;
    std::string name = found ? dbColText(st, 0) : "";
    sqlite3_finalize(st);
    if (!found) {
        err = "权限组不存在";
        return false;
    }
    json out;
    out["id"] = id;
    out["name"] = name;
    out["members"] = json::parse(permMembersOfGroupLocked(id), nullptr, false);
    json_out = out.dump();
    return true;
}

bool AdminDb::permGroupMemberList(long long id, std::vector<std::pair<std::string, std::string>>& out) {
    out.clear();
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT subject_type,subject_id FROM perm_group_members WHERE group_id=?"
            " ORDER BY subject_type,subject_id",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, id);
    while (sqlite3_step(st) == SQLITE_ROW) out.emplace_back(dbColText(st, 0), dbColText(st, 1));
    sqlite3_finalize(st);
    return true;
}

// 组装权限组成员候选（4 类），返回 JSON 数组字符串；调用方需持锁
std::string AdminDb::permMembersOfGroupLocked(long long gid) {
    json arr = json::array();
    auto inGroup = [&](const char* type, const std::string& id) {
        sqlite3_stmt* st = nullptr;
        bool yes = false;
        if (sqlite3_prepare_v2(db_,
                "SELECT 1 FROM perm_group_members WHERE group_id=? AND subject_type=? AND subject_id=?",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, gid);
            sqlite3_bind_text(st, 2, type, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, id.c_str(), -1, SQLITE_TRANSIENT);
            yes = sqlite3_step(st) == SQLITE_ROW;
        }
        sqlite3_finalize(st);
        return yes;
    };
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT id,username,role,status FROM users ORDER BY id", -1, &st, nullptr) ==
            SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                std::string id = std::to_string((long long)sqlite3_column_int64(st, 0));
                json j;
                j["type"] = "user";
                j["id"] = id;
                j["name"] = dbColText(st, 1);
                j["detail"] = dbColText(st, 2);
                j["status"] = dbColText(st, 3);
                j["in_group"] = inGroup("user", id);
                arr.push_back(j);
            }
        }
        sqlite3_finalize(st);
    }
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT t.id,t.name,t.token_prefix,t.username,t.status FROM admin_tokens t"
                " ORDER BY t.id",
                -1, &st, nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                std::string id = std::to_string((long long)sqlite3_column_int64(st, 0));
                json j;
                j["type"] = "atk";
                j["id"] = id;
                j["name"] = dbColText(st, 1).empty() ? dbColText(st, 2) : dbColText(st, 1);
                j["detail"] = "归属 " + dbColText(st, 3);
                j["status"] = dbColText(st, 4);
                j["in_group"] = inGroup("atk", id);
                arr.push_back(j);
            }
        }
        sqlite3_finalize(st);
    }
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT id,username,display_name,status FROM client_accounts ORDER BY id",
                               -1, &st, nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                std::string id = std::to_string((long long)sqlite3_column_int64(st, 0));
                json j;
                j["type"] = "client";
                j["id"] = id;
                j["name"] = dbColText(st, 1);
                j["detail"] = dbColText(st, 2);
                j["status"] = dbColText(st, 3);
                j["in_group"] = inGroup("client", id);
                arr.push_back(j);
            }
        }
        sqlite3_finalize(st);
    }
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT t.id,t.name,t.token_prefix,a.username,t.status FROM client_tokens t"
                " JOIN client_accounts a ON a.id=t.account_id ORDER BY t.id",
                -1, &st, nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                std::string id = std::to_string((long long)sqlite3_column_int64(st, 0));
                json j;
                j["type"] = "rtk";
                j["id"] = id;
                j["name"] = dbColText(st, 1).empty() ? dbColText(st, 2) : dbColText(st, 1);
                j["detail"] = "归属 " + dbColText(st, 3);
                j["status"] = dbColText(st, 4);
                j["in_group"] = inGroup("rtk", id);
                arr.push_back(j);
            }
        }
        sqlite3_finalize(st);
    }
    return arr.dump();
}

bool AdminDb::permGroupSetMembers(long long id,
                                  const std::vector<std::pair<std::string, std::string>>& members,
                                  std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string e;
    if (!exec("BEGIN", e)) {
        err = e;
        return false;
    }
    // 先把现有令牌标记为显式：移出组后保持零权限，不回落归属账号
    {
        const char* marks[] = {
            "UPDATE admin_tokens SET groups_explicit=1 WHERE id IN (SELECT CAST(subject_id AS INTEGER)"
            " FROM perm_group_members WHERE group_id=? AND subject_type='atk')",
            "UPDATE client_tokens SET groups_explicit=1 WHERE id IN (SELECT CAST(subject_id AS INTEGER)"
            " FROM perm_group_members WHERE group_id=? AND subject_type='rtk')",
        };
        for (const char* sql : marks) {
            sqlite3_stmt* mk = nullptr;
            if (sqlite3_prepare_v2(db_, sql, -1, &mk, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(mk, 1, id);
                sqlite3_step(mk);
            }
            sqlite3_finalize(mk);
        }
    }
    std::vector<std::string> role_users;
    {
        sqlite3_stmt* q = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT subject_id FROM perm_group_members WHERE group_id=? AND subject_type='user'",
                -1, &q, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(q, 1, id);
            while (sqlite3_step(q) == SQLITE_ROW) role_users.push_back(dbColText(q, 0));
        }
        sqlite3_finalize(q);
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM perm_group_members WHERE group_id=?", -1, &st, nullptr) !=
        SQLITE_OK) {
        exec("ROLLBACK", e);
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    sqlite3_step(st);
    sqlite3_finalize(st);
    for (const auto& m : members) {
        if (m.first != "user" && m.first != "atk" && m.first != "client" && m.first != "rtk") continue;
        if (m.first == "user" &&
            std::find(role_users.begin(), role_users.end(), m.second) == role_users.end())
            role_users.push_back(m.second);
        if (m.second.empty() || m.second.size() > 64) continue;
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO perm_group_members(group_id,subject_type,subject_id,added_ms)"
                " VALUES(?,?,?,?)",
                -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_int64(st, 1, id);
        sqlite3_bind_text(st, 2, m.first.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, m.second.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 4, nowMs());
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) {
            exec("ROLLBACK", e);
            err = "写入成员失败";
            return false;
        }
        // 令牌一进组就记为显式，之后被移出时保持「无权限」而不是继承账号
        if (m.first == "atk" || m.first == "rtk") {
            const char* table = m.first == "atk" ? "admin_tokens" : "client_tokens";
            std::string sql = std::string("UPDATE ") + table + " SET groups_explicit=1 WHERE id=?";
            if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, atoll(m.second.c_str()));
                sqlite3_step(st);
            }
            sqlite3_finalize(st);
        }
    }
    if (!superMembersExistLocked(db_)) {
        exec("ROLLBACK", e);
        err = "超级管理员组至少保留一个成员";
        return false;
    }
    for (const auto& sid : role_users) syncUserRoleLocked(db_, sid);
    exec("COMMIT", e);
    return true;
}

bool AdminDb::permGroupsOfUser(long long user_id, std::vector<long long>& ids) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT group_id FROM perm_group_members WHERE subject_type='user' AND subject_id=? ORDER BY group_id",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    std::string sid = std::to_string(user_id);
    sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) ids.push_back(sqlite3_column_int64(st, 0));
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::permSetUserGroups(long long user_id, const std::vector<long long>& ids, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string e;
    if (!exec("BEGIN", e)) {
        err = e;
        return false;
    }
    std::string sid = std::to_string(user_id);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM perm_group_members WHERE subject_type='user' AND subject_id=?", -1, &st,
                           nullptr) != SQLITE_OK) {
        exec("ROLLBACK", e);
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);

    for (long long gid : ids) {
        if (sqlite3_prepare_v2(db_, "INSERT OR IGNORE INTO perm_group_members(group_id,subject_type,subject_id,added_ms)"
                                   " VALUES(?, 'user', ?, ?)",
                               -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_int64(st, 1, gid);
        sqlite3_bind_text(st, 2, sid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, nowMs());
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) {
            exec("ROLLBACK", e);
            err = "写入权限组失败";
            return false;
        }
    }
    syncUserRoleLocked(db_, sid);
    if (!superMembersExistLocked(db_)) {
        exec("ROLLBACK", e);
        err = "超级管理员组至少保留一个成员";
        return false;
    }
    exec("COMMIT", e);
    return true;
}

bool AdminDb::permResourcesPage(const std::string& q, int page, int page_size, std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 200) page_size = 200;
    std::lock_guard<std::mutex> lk(mu_);
    std::string where;
    if (!q.empty()) where = " WHERE key LIKE ? OR name LIKE ? OR description LIKE ?";

    long long total = 0;
    sqlite3_stmt* st = nullptr;
    std::string csql = "SELECT COUNT(*) FROM perm_resources" + where;
    if (sqlite3_prepare_v2(db_, csql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    if (!q.empty()) {
        std::string like = "%" + q + "%";
        sqlite3_bind_text(st, 1, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, like.c_str(), -1, SQLITE_TRANSIENT);
    }
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);

    std::string sql = "SELECT key,category,name,description,sort,enabled FROM perm_resources" + where +
                      " ORDER BY sort,key LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = 1;
    if (!q.empty()) {
        std::string like = "%" + q + "%";
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
    }
    sqlite3_bind_int(st, idx++, page_size);
    sqlite3_bind_int(st, idx++, (page - 1) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j;
        j["key"] = dbColText(st, 0);
        j["category"] = dbColText(st, 1);
        j["name"] = dbColText(st, 2);
        j["description"] = dbColText(st, 3);
        j["sort"] = (int)sqlite3_column_int(st, 4);
        j["enabled"] = sqlite3_column_int(st, 5) != 0;
        items.push_back(j);
    }
    sqlite3_finalize(st);

    json out;
    out["kind"] = "resources";
    out["page"] = page;
    out["page_size"] = page_size;
    out["total"] = total;
    out["items"] = items;
    json_out = out.dump();
    return true;
}

bool AdminDb::permGroupsOfClient(long long account_id, std::vector<long long>& ids) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT group_id FROM perm_group_members WHERE subject_type='client' AND subject_id=?"
            " ORDER BY group_id",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    std::string sid = std::to_string(account_id);
    sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) ids.push_back(sqlite3_column_int64(st, 0));
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::permSetClientGroups(long long account_id, const std::vector<long long>& ids, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string e;
    if (!exec("BEGIN", e)) { err = e; return false; }
    std::string sid = std::to_string(account_id);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "DELETE FROM perm_group_members WHERE subject_type='client' AND subject_id=?", -1, &st,
            nullptr) != SQLITE_OK) {
        exec("ROLLBACK", e);
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);
    for (long long gid : ids) {
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO perm_group_members(group_id,subject_type,subject_id,added_ms)"
                " VALUES(?,'client',?,?)",
                -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_int64(st, 1, gid);
        sqlite3_bind_text(st, 2, sid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, nowMs());
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) {
            exec("ROLLBACK", e);
            err = "写入权限组失败";
            return false;
        }
    }
    exec("COMMIT", e);
    return true;
}
