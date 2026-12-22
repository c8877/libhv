// 资源字典：权限点定义、初始化种子、资源列表与改名。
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
    {"device.port", "设备", "端口转发", "按权限组的端口范围建立 TCP 转发"},
    {"device.caps.write", "设备", "修改能力配置", "转发端口、Shell、文件与服务能力"},
    {"device.ota.write", "设备", "OTA 升级开关", "允许/禁止设备接收升级包"},
    {"device.tty.read", "设备", "查看串口", "客户端串口访问（只读）"},
    {"device.tty.write", "设备", "修改串口", "客户端串口访问（读写）与 allow_tty 白名单"},
    {"device.metrics.write", "设备", "修改采样", "采样指标、间隔与保留点数"},
    {"device.kick", "设备", "断开连接", "强制下线设备或结束会话"},
    {"device.rename", "设备", "设备命名", "修改设备列表里的显示名称"},
    {"device.power", "设备", "电源操作", "重启或关闭设备"},
    {"device.diag", "设备", "下载诊断包", "生成并下载设备诊断信息"},
    {"device.proc.read", "设备", "查看进程", "进程列表、资源占用与进程详情"},
    {"device.proc.signal", "设备", "管理进程", "结束进程或发送信号"},
    {"device.exec", "设备", "执行命令", "在设备上执行白名单内的命令（argv，不经过 shell）"},
    {"device.plugin.read", "设备", "查看插件", "插件列表、界面 schema、只读调用与条目名称备注"},
    {"device.plugin.write", "设备", "管理插件",
     "安装/加载/卸载/重载/删除插件、插件写操作（服务、网络、账号、外设等）与备注维护"},

    {"plugin.read", "插件", "查看插件仓库", "插件包列表、版本、Markdown 说明与下载（全局）"},
    {"plugin.write", "插件", "管理插件仓库", "上传/删除插件包、批量安装与回滚（全局）"},
    {"plugin.publish", "插件", "发布插件", "向插件中心提交自己名下开发者的插件版本（全局）"},
    {"plugin.review", "插件", "审核插件", "审核队列、通过/驳回、上下架、废弃与隐藏评论（全局）"},
    {"plugin.developer", "插件", "管理开发者", "开发者主体创建/验证/停用与成员维护（全局）"},
    {"plugin.moderate", "插件", "运营插件中心", "类型/功能分类/标签字典、推荐位与榜单权重（全局）"},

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
    {"system.update", "系统", "更新 relay", "从仓库安装新版本 relay 并自动重启"},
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
    {"developer", "插件开发者", "发布自己名下开发者的插件（插件中心与发布接口）", 0},
};

// 内置组后续新增的预置资源归属。老库按 preset_rev 增量补 INSERT OR IGNORE，
// 不重排或删除管理员改过的旧资源（已有 allowed=0 的显式拒绝也保留）。
struct PermPresetChange {
    int rev;
    const char* builtin;
    const char* resource;
};
const PermPresetChange kPermPresetChanges[] = {
    {1, "viewer", "plugin.read"},   // P1 开放平台：观察者可见插件仓库/评分
};
const int kPermPresetRev = 1;

std::vector<std::string> presetResources(const std::string& builtin) {
    std::vector<std::string> out;
    for (const auto& r : kPermRes) {
        std::string k = r.key;
        bool allow = false;
        if (builtin == "admin") {
            allow = true;
        } else if (builtin == "manager") {
            allow =                     k != "settings.write" && k != "system.shutdown" && k != "system.update" && k != "cert.write" &&
                    k != "account.delete" && k != "billing.write";
        } else if (builtin == "operator") {
            allow = k == "device.view" || k == "device.terminal" || k == "device.port" ||
                    k == "device.tty.read" || k == "device.tty.write" ||
                    k == "device.proc.read" || k == "device.proc.signal" ||
                    k == "device.exec" || k == "device.rename" || k == "device.plugin.read" ||
                    k == "plugin.read" ||
                    k == "file.read" || k == "file.write" || k == "dist.read" ||
                    k == "repo.read" || k == "repo.write" ||
                    k == "dict.read" || k == "account.read" || k == "settings.read" ||
                    k == "usage.read" || k == "alert.read";
        } else if (builtin == "viewer") {
            allow = k == "device.view" || k == "device.tty.read" || k == "device.proc.read" ||
                    k == "device.plugin.read" || k == "plugin.read" || k == "settings.read" ||
                    k == "alert.read";
        } else if (builtin == "developer") {
            allow = k == "plugin.read" || k == "plugin.publish" || k == "device.plugin.read";
        }
        if (allow) out.push_back(k);
    }
    return out;
}


}  // namespace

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
        int seeded = 0, preset_rev = 0;
        st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT seeded,preset_rev FROM perm_groups WHERE id=?", -1, &st,
                               nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, gid);
            if (sqlite3_step(st) == SQLITE_ROW) {
                seeded = sqlite3_column_int(st, 0);
                preset_rev = sqlite3_column_int(st, 1);
            }
        }
        sqlite3_finalize(st);
        if (seeded) {   // 已初始化过：保留管理员的勾选结果，只补新版新增的归属
            if (!g.super && preset_rev < kPermPresetRev) {
                for (const auto& ch : kPermPresetChanges) {
                    if (ch.rev <= preset_rev || g.key != ch.builtin) continue;
                    st = nullptr;
                    if (sqlite3_prepare_v2(db_,
                            "INSERT OR IGNORE INTO perm_group_resources(group_id,resource_key,allowed)"
                            " VALUES(?,?,1)", -1, &st, nullptr) != SQLITE_OK) {
                        exec("ROLLBACK", e);
                        return false;
                    }
                    sqlite3_bind_int64(st, 1, gid);
                    sqlite3_bind_text(st, 2, ch.resource, -1, SQLITE_TRANSIENT);
                    bool rok = sqlite3_step(st) == SQLITE_DONE;
                    sqlite3_finalize(st);
                    if (!rok) {
                        exec("ROLLBACK", e);
                        return false;
                    }
                }
                sqlite3_prepare_v2(db_, "UPDATE perm_groups SET preset_rev=? WHERE id=?", -1, &st, nullptr);
                sqlite3_bind_int(st, 1, kPermPresetRev);
                sqlite3_bind_int64(st, 2, gid);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            continue;
        }
        if (g.super) {
            sqlite3_prepare_v2(db_, "UPDATE perm_groups SET seeded=1,preset_rev=? WHERE id=?", -1, &st,
                               nullptr);
            sqlite3_bind_int(st, 1, kPermPresetRev);
            sqlite3_bind_int64(st, 2, gid);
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
        sqlite3_prepare_v2(db_, "UPDATE perm_groups SET seeded=1,preset_rev=? WHERE id=?", -1, &st,
                           nullptr);
        sqlite3_bind_int(st, 1, kPermPresetRev);
        sqlite3_bind_int64(st, 2, gid);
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

