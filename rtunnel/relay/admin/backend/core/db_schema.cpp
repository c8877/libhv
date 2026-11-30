// 库结构与迁移：只做建表与增量补列/补数据，读写逻辑在 admin_db*.cpp 里。
#include "core/admin_db.hpp"

#include "cpputil/json.hpp"

#include "sqlite3.h"

#include <cstdio>
#include <string>

bool AdminDb::migrate(std::string& err) {
    if (!exec(
        "CREATE TABLE IF NOT EXISTS users("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " username TEXT NOT NULL UNIQUE,"
        " pass_hash TEXT NOT NULL,"
        " role TEXT NOT NULL,"
        " status TEXT NOT NULL DEFAULT 'active',"
        " created_ms INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS sessions("
        " sid_hash TEXT PRIMARY KEY,"
        " user_id INTEGER NOT NULL,"
        " expire_ms INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS settings("
        " key TEXT PRIMARY KEY,"
        " value TEXT NOT NULL DEFAULT '',"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " updated_by TEXT NOT NULL DEFAULT '');"
        "CREATE TABLE IF NOT EXISTS distribution_tasks("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " batch_id TEXT NOT NULL,"
        " devid TEXT NOT NULL,"
        " kind TEXT NOT NULL DEFAULT 'file',"
        " target_version TEXT NOT NULL DEFAULT '',"
        " file_name TEXT NOT NULL,"
        " file_size INTEGER NOT NULL,"
        " file_sha TEXT NOT NULL DEFAULT '',"
        " sub_dir TEXT NOT NULL DEFAULT '',"
        " target_path TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL DEFAULT 'scheduled',"
        " start_at_ms INTEGER NOT NULL DEFAULT 0,"
        " deadline_at_ms INTEGER NOT NULL DEFAULT 0,"
        " retry_count INTEGER NOT NULL DEFAULT 0,"
        " max_retries INTEGER NOT NULL DEFAULT 3,"
        " next_retry_ms INTEGER NOT NULL DEFAULT 0,"
        " extend_count INTEGER NOT NULL DEFAULT 0,"
        " sent INTEGER NOT NULL DEFAULT 0,"
        " error TEXT NOT NULL DEFAULT '',"
        " relay_tid INTEGER NOT NULL DEFAULT 0,"
        " actor TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " started_ms INTEGER NOT NULL DEFAULT 0,"
        " finished_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_dist_due ON distribution_tasks(status, start_at_ms);"
        "CREATE INDEX IF NOT EXISTS idx_dist_dead ON distribution_tasks(status, deadline_at_ms);"
        "CREATE TABLE IF NOT EXISTS file_meta("
        " name TEXT PRIMARY KEY,"
        " size INTEGER NOT NULL DEFAULT 0,"
        " mtime_ms INTEGER NOT NULL DEFAULT 0,"
        " sha256 TEXT NOT NULL DEFAULT '');"
        "CREATE TABLE IF NOT EXISTS metric_series_config("
        " devid TEXT NOT NULL,"
        " series TEXT NOT NULL,"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " interval_sec INTEGER NOT NULL DEFAULT 5,"
        " points INTEGER NOT NULL DEFAULT 720,"
        " revision INTEGER NOT NULL DEFAULT 0,"
        " sync_state INTEGER NOT NULL DEFAULT 0,"
        " updated_by TEXT NOT NULL DEFAULT '',"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " synced_ms INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(devid,series));"
        "CREATE TABLE IF NOT EXISTS metric_series_config("
        " devid TEXT NOT NULL,"
        " series TEXT NOT NULL,"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " interval_sec INTEGER NOT NULL DEFAULT 5,"
        " points INTEGER NOT NULL DEFAULT 720,"
        " revision INTEGER NOT NULL DEFAULT 0,"
        " sync_state INTEGER NOT NULL DEFAULT 0,"
        " updated_by TEXT NOT NULL DEFAULT '',"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " synced_ms INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(devid,series));"
        "CREATE TABLE IF NOT EXISTS tty_config("
        " devid TEXT NOT NULL,"
        " path TEXT NOT NULL,"
        " alias TEXT NOT NULL DEFAULT '',"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " source TEXT NOT NULL DEFAULT 'discovered',"
        " baud INTEGER NOT NULL DEFAULT 115200,"
        " data_bits INTEGER NOT NULL DEFAULT 8,"
        " parity TEXT NOT NULL DEFAULT 'N',"
        " stop_bits INTEGER NOT NULL DEFAULT 1,"
        " roles TEXT NOT NULL DEFAULT 'operator,manager,admin',"
        " updated_by TEXT NOT NULL DEFAULT '',"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(devid,path));"
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_tty_alias ON tty_config(devid,alias) WHERE alias != '';"
        "CREATE TABLE IF NOT EXISTS port_dict("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " port_start INTEGER NOT NULL,"
        " port_end INTEGER NOT NULL,"
        " name TEXT NOT NULL DEFAULT '',"
        " description TEXT NOT NULL DEFAULT '',"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL,"
        " UNIQUE(port_start, port_end));"
        "CREATE TABLE IF NOT EXISTS tty_dict("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " pattern TEXT NOT NULL UNIQUE,"
        " name TEXT NOT NULL DEFAULT '',"
        " description TEXT NOT NULL DEFAULT '',"
        " kind TEXT NOT NULL DEFAULT 'serial',"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL);"
        // 资源权限：资源字典 + 权限组 + 组成员。管理台所有动作按资源键鉴权。
        "CREATE TABLE IF NOT EXISTS perm_resources("
        " key TEXT PRIMARY KEY,"
        " category TEXT NOT NULL DEFAULT '',"
        " name TEXT NOT NULL DEFAULT '',"
        " description TEXT NOT NULL DEFAULT '',"
        " sort INTEGER NOT NULL DEFAULT 0,"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " updated_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS perm_groups("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " name TEXT NOT NULL UNIQUE,"
        " description TEXT NOT NULL DEFAULT '',"
        " builtin_key TEXT NOT NULL DEFAULT '',"
        " super INTEGER NOT NULL DEFAULT 0,"
        " seeded INTEGER NOT NULL DEFAULT 0,"
        " all_devices INTEGER NOT NULL DEFAULT 0,"
        " global_scope INTEGER NOT NULL DEFAULT 0,"
        " ports TEXT NOT NULL DEFAULT '*',"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS perm_group_resources("
        " group_id INTEGER NOT NULL,"
        " resource_key TEXT NOT NULL,"
        " allowed INTEGER NOT NULL DEFAULT 1,"
        " PRIMARY KEY(group_id,resource_key));"
        "CREATE TABLE IF NOT EXISTS perm_group_members("
        " group_id INTEGER NOT NULL,"
        " subject_type TEXT NOT NULL DEFAULT 'user',"
        " subject_id TEXT NOT NULL,"
        " added_ms INTEGER NOT NULL,"
        " PRIMARY KEY(group_id,subject_type,subject_id));"
        "CREATE INDEX IF NOT EXISTS idx_perm_member_subject ON perm_group_members(subject_type,subject_id);"
        // 设备资源：agent 上线时自动 upsert，权限组按 devid 授予
        "CREATE TABLE IF NOT EXISTS res_devices("
        " devid TEXT PRIMARY KEY,"
        " tenant_id INTEGER NOT NULL DEFAULT 1,"
        " name TEXT NOT NULL DEFAULT '',"
        " version TEXT NOT NULL DEFAULT '',"
        " online INTEGER NOT NULL DEFAULT 0,"
        " last_seen_ms INTEGER NOT NULL DEFAULT 0,"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " source TEXT NOT NULL DEFAULT 'agent',"
        " updated_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS perm_group_devices("
        " group_id INTEGER NOT NULL,"
        " devid TEXT NOT NULL,"
        " added_ms INTEGER NOT NULL,"
        " PRIMARY KEY(group_id,devid));"
        "CREATE INDEX IF NOT EXISTS idx_perm_gdev ON perm_group_devices(devid);"
        "CREATE TABLE IF NOT EXISTS user_prefs("
        " user_id INTEGER NOT NULL,"
        " key TEXT NOT NULL,"
        " value TEXT NOT NULL DEFAULT '',"
        " PRIMARY KEY(user_id,key));"
        // 接入账号（A 侧身份主体）与 Token（临时凭据，可独立限额）
        // 租户：计费与设备归属边界。默认租户 id=1，升级前的数据都归它
        "CREATE TABLE IF NOT EXISTS tenants("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " name TEXT NOT NULL UNIQUE,"
        " note TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL DEFAULT 'active',"
        // 套餐：0 表示不限。设备数按已登记设备计（默认租户不受限），
        // 并发与月流量由 relay 在数据面强制
        " max_devices INTEGER NOT NULL DEFAULT 0,"
        " max_sessions INTEGER NOT NULL DEFAULT 0,"
        " quota_bytes INTEGER NOT NULL DEFAULT 0,"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL);"
        "INSERT OR IGNORE INTO tenants(id,name,note,status,created_ms,updated_ms)"
        " VALUES(1,'默认租户','升级前已有的账号与设备','active',0,0);"
        "CREATE TABLE IF NOT EXISTS client_accounts("
        " tenant_id INTEGER NOT NULL DEFAULT 1,"
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " username TEXT NOT NULL UNIQUE,"
        " display_name TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL DEFAULT 'active',"
        " note TEXT NOT NULL DEFAULT '',"
        " created_by TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS client_tokens("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " account_id INTEGER NOT NULL,"
        " name TEXT NOT NULL DEFAULT '',"
        " token_hash TEXT NOT NULL UNIQUE,"
        " token_prefix TEXT NOT NULL,"
        " status TEXT NOT NULL DEFAULT 'active',"
        " expires_at_ms INTEGER NOT NULL DEFAULT 0,"
        " quota_bytes INTEGER NOT NULL DEFAULT 0,"
        " quota_period TEXT NOT NULL DEFAULT 'monthly',"
        " period_start_ms INTEGER NOT NULL DEFAULT 0,"
        " used_bytes INTEGER NOT NULL DEFAULT 0,"
        " rate_per_min INTEGER NOT NULL DEFAULT 0,"
        " burst INTEGER NOT NULL DEFAULT 0,"
        " max_sessions INTEGER NOT NULL DEFAULT 0,"
        " quota_action TEXT NOT NULL DEFAULT 'cut',"
        " rate_kbps INTEGER NOT NULL DEFAULT 0,"
        " groups_explicit INTEGER NOT NULL DEFAULT 0,"
        " created_by TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL,"
        " last_used_ms INTEGER NOT NULL DEFAULT 0,"
        " last_used_ip TEXT NOT NULL DEFAULT '',"
        " revoked_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_client_token_account ON client_tokens(account_id);"
        // 管理台账号 API Token（atk-）。归属账号，最终角色取 users.role；
        "CREATE TABLE IF NOT EXISTS admin_tokens("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " user_id INTEGER NOT NULL,"
        " username TEXT NOT NULL,"
        " name TEXT NOT NULL DEFAULT '',"
        " token_hash TEXT NOT NULL UNIQUE,"
        " token_prefix TEXT NOT NULL,"
        " status TEXT NOT NULL DEFAULT 'active',"
        " expires_at_ms INTEGER NOT NULL DEFAULT 0,"
        " created_by TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL,"
        " last_used_ms INTEGER NOT NULL DEFAULT 0,"
        " last_used_ip TEXT NOT NULL DEFAULT '',"
        " revoked_ms INTEGER NOT NULL DEFAULT 0,"
        " groups_explicit INTEGER NOT NULL DEFAULT 0,"
        // purpose='install' 是部署页发的一次性安装令牌：只能取安装脚本/安装包，
        // 不能调管理 API（adminTokenAuth 会拒绝），到期自动失效。
        " purpose TEXT NOT NULL DEFAULT '',"
        " variant TEXT NOT NULL DEFAULT '',"
        // 安装令牌绑定的设备令牌（purpose='device' 的 admin_tokens.id）；0=无
        " device_token_id INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_admin_token_user ON admin_tokens(user_id);"
        // 设备签到：每台设备必须绑定一个 dtk 与登记时的设备指纹，两者缺一不可。
        "CREATE TABLE IF NOT EXISTS device_creds("
        " devid TEXT PRIMARY KEY,"
        " dtk_id INTEGER NOT NULL,"
        " fingerprint TEXT NOT NULL DEFAULT '',"
        " arch TEXT NOT NULL DEFAULT '',"
        " hostname TEXT NOT NULL DEFAULT '',"
        " fp_source TEXT NOT NULL DEFAULT '',"
        " registered_ms INTEGER NOT NULL DEFAULT 0,"
        " bound_ms INTEGER NOT NULL DEFAULT 0,"
        " last_auth_ms INTEGER NOT NULL DEFAULT 0,"
        " last_ip TEXT NOT NULL DEFAULT '',"
        " fp_mismatch_ms INTEGER NOT NULL DEFAULT 0,"
        " fp_mismatch_count INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_device_creds_dtk ON device_creds(dtk_id);"
        // 用量流水：append-only，按事件落一行；day 是事件归属日（relay 本地时区）
        "CREATE TABLE IF NOT EXISTS usage_events("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " ts_ms INTEGER NOT NULL,"
        " tenant_id INTEGER NOT NULL DEFAULT 0,"
        " day TEXT NOT NULL,"
        " subject_type TEXT NOT NULL,"
        " subject_id TEXT NOT NULL,"
        " metric TEXT NOT NULL,"
        " qty INTEGER NOT NULL,"
        " meta TEXT NOT NULL DEFAULT '',"
        " source TEXT NOT NULL DEFAULT 'relay');"
        "CREATE INDEX IF NOT EXISTS idx_usage_events_ts ON usage_events(ts_ms);"
        "CREATE INDEX IF NOT EXISTS idx_usage_events_subject"
        " ON usage_events(subject_type,subject_id,metric,day);"
        // 日聚合：出账/报表直接查这张表，不扫流水
        "CREATE TABLE IF NOT EXISTS usage_daily("
        " day TEXT NOT NULL,"
        " tenant_id INTEGER NOT NULL DEFAULT 0,"
        " subject_type TEXT NOT NULL,"
        " subject_id TEXT NOT NULL,"
        " metric TEXT NOT NULL,"
        " qty INTEGER NOT NULL,"
        " events INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(day,subject_type,subject_id,metric));"
        "CREATE INDEX IF NOT EXISTS idx_usage_daily_metric ON usage_daily(metric,day);"
        "CREATE INDEX IF NOT EXISTS idx_usage_daily_tenant ON usage_daily(tenant_id,day);"
        "CREATE INDEX IF NOT EXISTS idx_usage_events_tenant ON usage_events(tenant_id,ts_ms);"
        // 价目：每个指标一个计价单位与单价（金额 1e-6 元）。默认 0 元，先试算不收费
        "CREATE TABLE IF NOT EXISTS price_rules("
        " metric TEXT PRIMARY KEY,"
        " unit_size INTEGER NOT NULL DEFAULT 1,"
        " price_micro INTEGER NOT NULL DEFAULT 0,"
        " currency TEXT NOT NULL DEFAULT 'CNY',"
        " updated_ms INTEGER NOT NULL DEFAULT 0);"
        "INSERT OR IGNORE INTO price_rules(metric,unit_size,price_micro,currency,updated_ms) VALUES"
        " ('bytes',1073741824,0,'CNY',0),"
        " ('sessions',1000,0,'CNY',0),"
        " ('session_seconds',3600,0,'CNY',0),"
        " ('online_seconds',86400,0,'CNY',0);"
        // 结算单：按账期冻结金额与明细，避免价目/用量变动影响已出账数据
        "CREATE TABLE IF NOT EXISTS billing_statements("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " tenant_id INTEGER NOT NULL,"
        " period TEXT NOT NULL,"
        " from_day TEXT NOT NULL,"
        " to_day TEXT NOT NULL,"
        " currency TEXT NOT NULL DEFAULT 'CNY',"
        " total_micro INTEGER NOT NULL DEFAULT 0,"
        " status TEXT NOT NULL DEFAULT 'draft',"
        " lines_json TEXT NOT NULL DEFAULT '[]',"
        " note TEXT NOT NULL DEFAULT '',"
        " created_by TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL,"
        " issued_ms INTEGER NOT NULL DEFAULT 0,"
        " paid_ms INTEGER NOT NULL DEFAULT 0,"
        " UNIQUE(tenant_id,period));"
        "CREATE INDEX IF NOT EXISTS idx_billing_stmt_period ON billing_statements(period,status);"
        // 操作作业：AI/人提交的可重放写动作，plan 冻结后 apply 才能执行
        "CREATE TABLE IF NOT EXISTS operations("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " actor TEXT NOT NULL,"
        " actor_type TEXT NOT NULL DEFAULT 'user',"
        " kind TEXT NOT NULL,"
        " target_type TEXT NOT NULL DEFAULT 'device',"
        " target_id TEXT NOT NULL,"
        " plan TEXT NOT NULL,"
        " plan_hash TEXT NOT NULL,"
        " risk INTEGER NOT NULL DEFAULT 1,"
        " idem_key TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL,"
        " approver TEXT NOT NULL DEFAULT '',"
        " approval_note TEXT NOT NULL DEFAULT '',"
        " approved_ms INTEGER NOT NULL DEFAULT 0,"
        " result TEXT NOT NULL DEFAULT '',"
        " error TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_operations_target ON operations(target_id,created_ms);"
        "CREATE INDEX IF NOT EXISTS idx_operations_status ON operations(status,risk);"
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_operations_idem ON operations(actor,idem_key)"
        " WHERE idem_key<>'';"
        // 分钟级设备指标（relay 每分钟采一条）：趋势、异常检测与容量预测的数据源。
        // 只留分钟点，原始采样不落库；默认保留 7 天（metrics.retention_days）。
        "CREATE TABLE IF NOT EXISTS metrics_minute("
        " devid TEXT NOT NULL,"
        " ts_min INTEGER NOT NULL,"
        " cpu REAL NOT NULL DEFAULT 0,"
        " mem INTEGER NOT NULL DEFAULT 0,"
        " mem_total INTEGER NOT NULL DEFAULT 0,"
        " load1 REAL NOT NULL DEFAULT 0,"
        " rx INTEGER NOT NULL DEFAULT 0,"
        " tx INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(devid,ts_min));"
        "CREATE INDEX IF NOT EXISTS idx_metrics_minute_ts ON metrics_minute(ts_min);"
        // 自愈/应答规则：告警匹配到就生成一个 operation（可带 verify 探针）。
        // 是否自动执行由「规则开关 + 全局风险上限」两把锁共同决定，见 §13.16。
        "CREATE TABLE IF NOT EXISTS playbooks("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " name TEXT NOT NULL UNIQUE,"
        " event TEXT NOT NULL,"
        " devid_glob TEXT NOT NULL DEFAULT '*',"
        " argv TEXT NOT NULL,"
        " verify_argv TEXT NOT NULL DEFAULT '',"
        " risk INTEGER NOT NULL DEFAULT 2,"
        " auto_apply INTEGER NOT NULL DEFAULT 0,"
        " cooldown_s INTEGER NOT NULL DEFAULT 300,"
        " max_per_hour INTEGER NOT NULL DEFAULT 6,"
        " note TEXT NOT NULL DEFAULT '',"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_playbooks_event ON playbooks(event,enabled);"
        // 每个账号自己的模型配置：provider + model + key 指纹（密钥本体在
        // <db 同目录>/ai/<subject>.key，0600，不入库）。subject = u-<users.id> / c-<client_accounts.id>
        "CREATE TABLE IF NOT EXISTS ai_profiles("
        " subject TEXT PRIMARY KEY,"
        " provider TEXT NOT NULL DEFAULT 'deepseek',"
        " endpoint TEXT NOT NULL DEFAULT '',"
        " model TEXT NOT NULL DEFAULT '',"
        " key_hint TEXT NOT NULL DEFAULT '',"
        " key_updated_ms INTEGER NOT NULL DEFAULT 0,"
        " advanced TEXT NOT NULL DEFAULT '',"
        " updated_ms INTEGER NOT NULL DEFAULT 0);"
        // AI 会话：按账号隔离，永久保留（没有过期/清理逻辑）。
        // 列表只取最近 N 个，但数据一直留着；会话内消息单独一张表，方便只取需要的。
        "CREATE TABLE IF NOT EXISTS ai_sessions("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " subject TEXT NOT NULL,"
        " title TEXT NOT NULL DEFAULT '',"
        " msg_count INTEGER NOT NULL DEFAULT 0,"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_ai_sessions_subject ON ai_sessions(subject,updated_ms);"
        "CREATE TABLE IF NOT EXISTS ai_messages("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " session_id INTEGER NOT NULL,"
        " role TEXT NOT NULL,"
        " content TEXT NOT NULL DEFAULT '',"
        " extra TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_ai_messages_session ON ai_messages(session_id,id);"
        // relay 地址字典 + 有序下发列表 + 同步任务（逐设备行复用 distribution_tasks）
        "CREATE TABLE IF NOT EXISTS relay_dict("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " host TEXT NOT NULL,"
        " port INTEGER NOT NULL,"
        " name TEXT NOT NULL DEFAULT '',"
        " description TEXT NOT NULL DEFAULT '',"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " created_ms INTEGER NOT NULL,"
        " updated_ms INTEGER NOT NULL,"
        " UNIQUE(host,port));"
        "CREATE TABLE IF NOT EXISTS relay_list("
        " position INTEGER PRIMARY KEY,"
        " endpoint_id INTEGER NOT NULL UNIQUE,"
        " added_by TEXT NOT NULL DEFAULT '',"
        " added_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS relay_sync_task("
        " batch_id TEXT PRIMARY KEY,"
        " name TEXT NOT NULL DEFAULT '',"
        " list_json TEXT NOT NULL DEFAULT '',"
        " list_rev INTEGER NOT NULL DEFAULT 0,"
        " allow_leave INTEGER NOT NULL DEFAULT 0,"
        " mode TEXT NOT NULL DEFAULT 'once',"
        " wave_size INTEGER NOT NULL DEFAULT 0,"
        " wave_interval_s INTEGER NOT NULL DEFAULT 0,"
        " fail_threshold_pct INTEGER NOT NULL DEFAULT 0,"
        " total_waves INTEGER NOT NULL DEFAULT 1,"
        " current_wave INTEGER NOT NULL DEFAULT 0,"
        " wave_done_ms INTEGER NOT NULL DEFAULT 0,"
        " status TEXT NOT NULL DEFAULT 'scheduled',"
        " start_at_ms INTEGER NOT NULL DEFAULT 0,"
        " deadline_at_ms INTEGER NOT NULL DEFAULT 0,"
        " max_retries INTEGER NOT NULL DEFAULT 3,"
        " actor TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " finished_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_relay_task_due ON relay_sync_task(status, start_at_ms);"
        // 告警事件：给人看与确认的队列，只留最近 2000 条（长期记录在审计文件）
        "CREATE TABLE IF NOT EXISTS alert_events("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " at_ms INTEGER NOT NULL DEFAULT 0,"
        " event TEXT NOT NULL DEFAULT '',"
        " level TEXT NOT NULL DEFAULT 'warning',"
        " title TEXT NOT NULL DEFAULT '',"
        " text TEXT NOT NULL DEFAULT '',"
        " detail TEXT NOT NULL DEFAULT '',"
        " acked_ms INTEGER NOT NULL DEFAULT 0,"
        " acked_by TEXT NOT NULL DEFAULT '');"
        "CREATE INDEX IF NOT EXISTS idx_alert_events_open ON alert_events(acked_ms,id);"
        // 部署：目标主机（SSH 凭据不入库，落 <db 同目录>/deploy/<id>.secret，0600）
        "CREATE TABLE IF NOT EXISTS deploy_hosts("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " name TEXT NOT NULL DEFAULT '',"
        " host TEXT NOT NULL,"
        " port INTEGER NOT NULL DEFAULT 22,"
        " username TEXT NOT NULL,"
        " auth TEXT NOT NULL DEFAULT 'password',"
        " sudo INTEGER NOT NULL DEFAULT 0,"
        " note TEXT NOT NULL DEFAULT '',"
        " secret_set INTEGER NOT NULL DEFAULT 0,"
        " last_status TEXT NOT NULL DEFAULT '',"
        " last_ms INTEGER NOT NULL DEFAULT 0,"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " updated_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_deploy_host_addr ON deploy_hosts(host,port,username);"
        // 部署作业：一条 = 一次把某个组件装到某台主机；日志不断追加（保留尾部 128KB）
        "CREATE TABLE IF NOT EXISTS deploy_jobs("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " host_id INTEGER NOT NULL DEFAULT 0,"
        " host TEXT NOT NULL DEFAULT '',"
        " username TEXT NOT NULL DEFAULT '',"
        " component TEXT NOT NULL DEFAULT '',"
        " version TEXT NOT NULL DEFAULT '',"
        " arch TEXT NOT NULL DEFAULT '',"
        " variant TEXT NOT NULL DEFAULT '',"
        " pkg TEXT NOT NULL DEFAULT '',"
        " prefix TEXT NOT NULL DEFAULT '',"
        " options TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL DEFAULT 'queued',"
        " step TEXT NOT NULL DEFAULT '',"
        " log TEXT NOT NULL DEFAULT '',"
        " error TEXT NOT NULL DEFAULT '',"
        " actor TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " started_ms INTEGER NOT NULL DEFAULT 0,"
        " finished_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_deploy_jobs_host ON deploy_jobs(host_id,id);"
        "CREATE INDEX IF NOT EXISTS idx_deploy_jobs_status ON deploy_jobs(status,id);"
        "UPDATE users SET role='admin' WHERE role='superadmin';"
        "UPDATE users SET role='viewer' WHERE role='user';",
        err)) return false;

    // 增量迁移：distribution_tasks 增加 OTA 字段（老库没有）
    auto hasColumn = [&](const char* table, const char* col) {
        std::string sql = std::string("PRAGMA table_info(") + table + ")";
        sqlite3_stmt* st = nullptr;
        bool found = false;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                const char* n = (const char*)sqlite3_column_text(st, 1);
                if (n && strcmp(n, col) == 0) { found = true; break; }
            }
            sqlite3_finalize(st);
        }
        return found;
    };
    if (!hasColumn("distribution_tasks", "kind")) {
        if (!exec("ALTER TABLE distribution_tasks ADD COLUMN kind TEXT NOT NULL DEFAULT 'file'", err)) return false;
    }
    if (!hasColumn("distribution_tasks", "target_version")) {
        if (!exec("ALTER TABLE distribution_tasks ADD COLUMN target_version TEXT NOT NULL DEFAULT ''", err)) return false;
    }
    // relay 同步任务：列表版本与灰度批次（老库没有）
    if (!hasColumn("distribution_tasks", "payload_rev")) {
        if (!exec("ALTER TABLE distribution_tasks ADD COLUMN payload_rev INTEGER NOT NULL DEFAULT 0", err)) return false;
    }
    if (!hasColumn("distribution_tasks", "wave")) {
        if (!exec("ALTER TABLE distribution_tasks ADD COLUMN wave INTEGER NOT NULL DEFAULT 0", err)) return false;
    }
    exec("CREATE INDEX IF NOT EXISTS idx_dist_kind ON distribution_tasks(kind, status)", err);
    // 任务详情/巡检都按 batch_id + kind + status 过滤
    exec("CREATE INDEX IF NOT EXISTS idx_dist_batch ON distribution_tasks(batch_id, kind, status)", err);
    // 角色不再直接授予权限：老库把「未显式分组」的账号补进对应内置组，再删掉旧标记。
    // 显式分过组（perm_explicit=1）但不属于任何组的账号保持零权限；
    // 例外：role=admin 的账号没有组时补进超级组，避免唯一管理员被锁在门外。
    if (hasColumn("users", "perm_explicit")) {
        if (!exec("INSERT OR IGNORE INTO perm_group_members(group_id,subject_type,subject_id,added_ms)"
                  " SELECT g.id,'user',CAST(u.id AS TEXT),CAST(strftime('%s','now') AS INTEGER)*1000"
                  " FROM users u JOIN perm_groups g ON g.builtin_key=u.role"
                  " WHERE (u.perm_explicit=0 OR u.role='admin') AND NOT EXISTS("
                  "  SELECT 1 FROM perm_group_members m WHERE m.subject_type='user'"
                  "  AND m.subject_id=CAST(u.id AS TEXT))",
                  err))
            return false;
        if (!exec("ALTER TABLE users DROP COLUMN perm_explicit", err)) return false;
    }
    // 令牌绑定过权限组 = 显式；显式但组为空是「无权限」，不再回落到归属账号
    if (!hasColumn("admin_tokens", "groups_explicit")) {
        if (!exec("ALTER TABLE admin_tokens ADD COLUMN groups_explicit INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    // 部署页的一键安装令牌：老库补列，默认空串表示普通 Token，行为不变
    if (!hasColumn("admin_tokens", "purpose")) {
        if (!exec("ALTER TABLE admin_tokens ADD COLUMN purpose TEXT NOT NULL DEFAULT ''", err))
            return false;
    }
    if (!hasColumn("admin_tokens", "variant")) {
        if (!exec("ALTER TABLE admin_tokens ADD COLUMN variant TEXT NOT NULL DEFAULT ''", err))
            return false;
    }
    // 早期版本允许 dtk_id=0（只记指纹不强制）的行，现在准入要求 dtk+指纹，清掉
    if (!exec("DELETE FROM device_creds WHERE dtk_id<=0", err)) return false;
    // 一键安装：安装令牌指向一个设备令牌（dtk），设备签到用
    if (!hasColumn("admin_tokens", "device_token_id")) {
        if (!exec("ALTER TABLE admin_tokens ADD COLUMN device_token_id INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    if (!hasColumn("client_tokens", "groups_explicit")) {
        if (!exec("ALTER TABLE client_tokens ADD COLUMN groups_explicit INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    exec("UPDATE admin_tokens SET groups_explicit=1 WHERE id IN ("
         "SELECT CAST(subject_id AS INTEGER) FROM perm_group_members WHERE subject_type='atk')", err);
    exec("UPDATE client_tokens SET groups_explicit=1 WHERE id IN ("
         "SELECT CAST(subject_id AS INTEGER) FROM perm_group_members WHERE subject_type='rtk')", err);
    if (!hasColumn("perm_groups", "seeded")) {
        if (!exec("ALTER TABLE perm_groups ADD COLUMN seeded INTEGER NOT NULL DEFAULT 0", err)) return false;
    }
    if (!hasColumn("perm_groups", "all_devices")) {
        if (!exec("ALTER TABLE perm_groups ADD COLUMN all_devices INTEGER NOT NULL DEFAULT 0", err)) return false;
    }
    if (!hasColumn("perm_groups", "global_scope")) {
        if (!exec("ALTER TABLE perm_groups ADD COLUMN global_scope INTEGER NOT NULL DEFAULT 0", err)) return false;
        // 老库的内置角色组按传统语义补上全局权限（设备范围仍由显式授权决定）
        exec("UPDATE perm_groups SET global_scope=1 WHERE builtin_key<>''", err);
    }
    if (!hasColumn("perm_groups", "ports")) {
        if (!exec("ALTER TABLE perm_groups ADD COLUMN ports TEXT NOT NULL DEFAULT '*'", err)) return false;
    }
    // 令牌带宽上限（kilobit/s，0 = 不限）：老库补列，默认不限，行为不变
    if (!hasColumn("client_tokens", "rate_kbps")) {
        if (!exec("ALTER TABLE client_tokens ADD COLUMN rate_kbps INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    // 多租户：老库补列。账号与设备归默认租户 1（升级前就是单租户）；
    // 用量行可能是本功能上线前产生的，没有归属，统一记 0（运营方自用/无法归属）。
    if (!hasColumn("client_accounts", "tenant_id")) {
        if (!exec("ALTER TABLE client_accounts ADD COLUMN tenant_id INTEGER NOT NULL DEFAULT 1", err))
            return false;
    }
    if (!hasColumn("res_devices", "tenant_id")) {
        if (!exec("ALTER TABLE res_devices ADD COLUMN tenant_id INTEGER NOT NULL DEFAULT 1", err))
            return false;
    }
    if (!hasColumn("tenants", "max_devices")) {
        if (!exec("ALTER TABLE tenants ADD COLUMN max_devices INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    if (!hasColumn("tenants", "max_sessions")) {
        if (!exec("ALTER TABLE tenants ADD COLUMN max_sessions INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    if (!hasColumn("tenants", "quota_bytes")) {
        if (!exec("ALTER TABLE tenants ADD COLUMN quota_bytes INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    if (!hasColumn("usage_events", "tenant_id")) {
        if (!exec("ALTER TABLE usage_events ADD COLUMN tenant_id INTEGER NOT NULL DEFAULT 0", err)) return false;
        exec("CREATE INDEX IF NOT EXISTS idx_usage_events_tenant ON usage_events(tenant_id,ts_ms)", err);
    }
    if (!hasColumn("usage_daily", "tenant_id")) {
        if (!exec("ALTER TABLE usage_daily ADD COLUMN tenant_id INTEGER NOT NULL DEFAULT 0", err)) return false;
        exec("CREATE INDEX IF NOT EXISTS idx_usage_daily_tenant ON usage_daily(tenant_id,day)", err);
    }
    // 审批闸门：老库里已完成/执行中的作业不需要审批，只有 planned 的需要补状态
    if (!hasColumn("operations", "approver")) {
        if (!exec("ALTER TABLE operations ADD COLUMN approver TEXT NOT NULL DEFAULT ''", err)) return false;
        if (!exec("ALTER TABLE operations ADD COLUMN approval_note TEXT NOT NULL DEFAULT ''", err))
            return false;
        if (!exec("ALTER TABLE operations ADD COLUMN approved_ms INTEGER NOT NULL DEFAULT 0", err))
            return false;
        exec("CREATE INDEX IF NOT EXISTS idx_operations_status ON operations(status,risk)", err);
    }
    // 模型配置改成按账号隔离：旧的全局 ai.* 设置与 ai.config 资源键不再有读取方，
    // 留着只会让权限页出现一个改了没任何作用的开关
    exec("DELETE FROM settings WHERE key LIKE 'ai.%'", err);
    exec("DELETE FROM perm_group_resources WHERE resource_key='ai.config'", err);
    exec("DELETE FROM perm_resources WHERE key='ai.config'", err);
    return true;
}
