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
        // 任务：file/ota/relay/deploy 共用一张表。kind 之间的差异都在 payload/progress
        // 两个 JSON 里，不再给表加列；后面的 GENERATED 列只是给旧的读法留别名，
        // 写入仍然只写真实列（target/payload/progress/...），避免两处真相。
        "CREATE TABLE IF NOT EXISTS tasks("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " kind TEXT NOT NULL DEFAULT 'file',"
        " batch_id TEXT NOT NULL DEFAULT '',"
        " target TEXT NOT NULL DEFAULT '',"
        " payload TEXT NOT NULL DEFAULT '{}',"
        " progress TEXT NOT NULL DEFAULT '{}',"
        " status TEXT NOT NULL DEFAULT 'queued',"
        " attempt INTEGER NOT NULL DEFAULT 0,"
        " max_attempts INTEGER NOT NULL DEFAULT 3,"
        " next_run_ms INTEGER NOT NULL DEFAULT 0,"
        " deadline_ms INTEGER NOT NULL DEFAULT 0,"
        " error TEXT NOT NULL DEFAULT '',"
        " actor TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " started_ms INTEGER NOT NULL DEFAULT 0,"
        " finished_ms INTEGER NOT NULL DEFAULT 0,"
        " devid TEXT GENERATED ALWAYS AS (target) VIRTUAL,"
        " target_version TEXT GENERATED ALWAYS AS (json_extract(payload,'$.version')) VIRTUAL,"
        " file_name TEXT GENERATED ALWAYS AS (json_extract(payload,'$.file')) VIRTUAL,"
        " file_size INTEGER GENERATED ALWAYS AS (CAST(json_extract(payload,'$.size') AS INTEGER)) VIRTUAL,"
        " file_sha TEXT GENERATED ALWAYS AS (json_extract(payload,'$.sha')) VIRTUAL,"
        " sub_dir TEXT GENERATED ALWAYS AS (json_extract(payload,'$.sub')) VIRTUAL,"
        " target_path TEXT GENERATED ALWAYS AS (json_extract(payload,'$.dir')) VIRTUAL,"
        " payload_rev INTEGER GENERATED ALWAYS AS (CAST(json_extract(payload,'$.rev') AS INTEGER)) VIRTUAL,"
        " wave INTEGER GENERATED ALWAYS AS (CAST(json_extract(payload,'$.wave') AS INTEGER)) VIRTUAL,"
        " host_id INTEGER GENERATED ALWAYS AS (CAST(json_extract(payload,'$.host_id') AS INTEGER)) VIRTUAL,"
        " host TEXT GENERATED ALWAYS AS (target) VIRTUAL,"
        " username TEXT GENERATED ALWAYS AS (json_extract(payload,'$.user')) VIRTUAL,"
        " component TEXT GENERATED ALWAYS AS (json_extract(payload,'$.component')) VIRTUAL,"
        " version TEXT GENERATED ALWAYS AS (json_extract(payload,'$.version')) VIRTUAL,"
        " arch TEXT GENERATED ALWAYS AS (json_extract(payload,'$.arch')) VIRTUAL,"
        " variant TEXT GENERATED ALWAYS AS (json_extract(payload,'$.variant')) VIRTUAL,"
        " pkg TEXT GENERATED ALWAYS AS (json_extract(payload,'$.pkg')) VIRTUAL,"
        " prefix TEXT GENERATED ALWAYS AS (json_extract(payload,'$.prefix')) VIRTUAL,"
        " options TEXT GENERATED ALWAYS AS (json_extract(payload,'$.options')) VIRTUAL,"
        " step TEXT GENERATED ALWAYS AS (json_extract(progress,'$.step')) VIRTUAL,"
        " sent INTEGER GENERATED ALWAYS AS (CAST(json_extract(progress,'$.sent') AS INTEGER)) VIRTUAL,"
        " relay_tid INTEGER GENERATED ALWAYS AS (CAST(json_extract(progress,'$.relay_tid') AS INTEGER)) VIRTUAL,"
        " extend_count INTEGER GENERATED ALWAYS AS (CAST(json_extract(progress,'$.extend') AS INTEGER)) VIRTUAL,"
        " start_at_ms INTEGER GENERATED ALWAYS AS (next_run_ms) VIRTUAL,"
        " next_retry_ms INTEGER GENERATED ALWAYS AS (next_run_ms) VIRTUAL,"
        " deadline_at_ms INTEGER GENERATED ALWAYS AS (deadline_ms) VIRTUAL,"
        " retry_count INTEGER GENERATED ALWAYS AS (attempt) VIRTUAL,"
        " max_retries INTEGER GENERATED ALWAYS AS (max_attempts) VIRTUAL);"
        "CREATE INDEX IF NOT EXISTS idx_tasks_due ON tasks(kind, status, next_run_ms);"
        "CREATE INDEX IF NOT EXISTS idx_tasks_dead ON tasks(status, deadline_ms);"
        "CREATE INDEX IF NOT EXISTS idx_tasks_batch ON tasks(batch_id, kind, status);"
        "CREATE INDEX IF NOT EXISTS idx_tasks_target ON tasks(kind, target);"
        "CREATE INDEX IF NOT EXISTS idx_tasks_created ON tasks(created_ms);"
        // 事件：部署作业的 step log、OTA 的阶段历史都落这里，按 task_id 顺序回放
        "CREATE TABLE IF NOT EXISTS task_events("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " task_id INTEGER NOT NULL,"
        " ts_ms INTEGER NOT NULL DEFAULT 0,"
        " level TEXT NOT NULL DEFAULT 'info',"
        " step TEXT NOT NULL DEFAULT '',"
        " message TEXT NOT NULL DEFAULT '');"
        "CREATE INDEX IF NOT EXISTS idx_task_events_task ON task_events(task_id, id);"
        // 批次：任务集合。wave 释放、失败率闸门、批次收尾都挂在批次上
        "CREATE TABLE IF NOT EXISTS task_batches("
        " id TEXT PRIMARY KEY,"
        " kind TEXT NOT NULL DEFAULT 'relay',"
        " name TEXT NOT NULL DEFAULT '',"
        " payload TEXT NOT NULL DEFAULT '{}',"
        " status TEXT NOT NULL DEFAULT 'scheduled',"
        " wave_size INTEGER NOT NULL DEFAULT 0,"
        " wave_interval_s INTEGER NOT NULL DEFAULT 0,"
        " fail_threshold_pct INTEGER NOT NULL DEFAULT 0,"
        " current_wave INTEGER NOT NULL DEFAULT 0,"
        " total_waves INTEGER NOT NULL DEFAULT 1,"
        " start_at_ms INTEGER NOT NULL DEFAULT 0,"
        " deadline_ms INTEGER NOT NULL DEFAULT 0,"
        " wave_done_ms INTEGER NOT NULL DEFAULT 0,"
        " max_attempts INTEGER NOT NULL DEFAULT 3,"
        " actor TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " started_ms INTEGER NOT NULL DEFAULT 0,"
        " finished_ms INTEGER NOT NULL DEFAULT 0,"
        " list_rev INTEGER GENERATED ALWAYS AS (CAST(json_extract(payload,'$.rev') AS INTEGER)) VIRTUAL,"
        " allow_leave INTEGER GENERATED ALWAYS AS (CAST(json_extract(payload,'$.allow_leave') AS INTEGER)) VIRTUAL,"
        " mode TEXT GENERATED ALWAYS AS (json_extract(payload,'$.mode')) VIRTUAL,"
        " list_json TEXT GENERATED ALWAYS AS (json_extract(payload,'$.list')) VIRTUAL,"
        " deadline_at_ms INTEGER GENERATED ALWAYS AS (deadline_ms) VIRTUAL,"
        " max_retries INTEGER GENERATED ALWAYS AS (max_attempts) VIRTUAL);"
        "CREATE INDEX IF NOT EXISTS idx_task_batches_status ON task_batches(kind, status);"
        "CREATE TABLE IF NOT EXISTS file_meta("
        " name TEXT PRIMARY KEY,"
        " size INTEGER NOT NULL DEFAULT 0,"
        " mtime_ms INTEGER NOT NULL DEFAULT 0,"
        " sha256 TEXT NOT NULL DEFAULT '');"
        // 系统运维条目的显示名称与备注：只存在 relay，不写设备；条目按 scope+item_key 定位
        "CREATE TABLE IF NOT EXISTS plugin_meta("
        " devid TEXT NOT NULL,"
        " scope TEXT NOT NULL,"
        " item_key TEXT NOT NULL,"
        " name TEXT NOT NULL DEFAULT '',"
        " note TEXT NOT NULL DEFAULT '',"
        " updated_by TEXT NOT NULL DEFAULT '',"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(devid,scope,item_key));"
        "CREATE INDEX IF NOT EXISTS idx_plugin_meta_devid ON plugin_meta(devid);"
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
        " preset_rev INTEGER NOT NULL DEFAULT 0,"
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
        // 部署页「一次性下载」：URL 令牌只绑定一个安装包，600 秒到期，取一次即失效。
        "CREATE TABLE IF NOT EXISTS deploy_download_tokens("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " token_hash TEXT NOT NULL UNIQUE,"
        " file_path TEXT NOT NULL,"
        " file_name TEXT NOT NULL,"
        " expires_at_ms INTEGER NOT NULL,"
        " used_ms INTEGER NOT NULL DEFAULT 0,"
        " created_by TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_deploy_download_exp ON deploy_download_tokens(expires_at_ms);"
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
        // 表单辅助的提示词：按 form_key 检索，page/action 用于没有 form_key 时回退。
        // builtin=1 表示来自代码内置，可以 reset 回来；用户改过的行 builtin=0。
        "CREATE TABLE IF NOT EXISTS ai_form_prompts("
        " form_key TEXT PRIMARY KEY,"
        " page TEXT NOT NULL DEFAULT '',"
        " action TEXT NOT NULL DEFAULT '',"
        " route TEXT NOT NULL DEFAULT '',"
        " title TEXT NOT NULL DEFAULT '',"
        " prompt TEXT NOT NULL DEFAULT '',"
        " fields TEXT NOT NULL DEFAULT '[]',"
        " chips TEXT NOT NULL DEFAULT '[]',"
        " field_prompts TEXT NOT NULL DEFAULT '{}',"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " builtin INTEGER NOT NULL DEFAULT 1,"
        " updated_by TEXT NOT NULL DEFAULT '',"
        " updated_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_ai_form_prompts_page ON ai_form_prompts(page,action);"
        // 提示词改动历史：每次保存前把上一版记下来，出问题能看回滚到哪一版
        "CREATE TABLE IF NOT EXISTS ai_form_versions("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " form_key TEXT NOT NULL,"
        " title TEXT NOT NULL DEFAULT '',"
        " prompt TEXT NOT NULL DEFAULT '',"
        " fields TEXT NOT NULL DEFAULT '[]',"
        " chips TEXT NOT NULL DEFAULT '[]',"
        " field_prompts TEXT NOT NULL DEFAULT '{}',"
        " enabled INTEGER NOT NULL DEFAULT 1,"
        " saved_by TEXT NOT NULL DEFAULT '',"
        " saved_ms INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_ai_form_versions_key ON ai_form_versions(form_key,id);"
        // 建议的生成/采纳：只存字段与 key，不存上下文（可能含现场信息），30 天自动清
        "CREATE TABLE IF NOT EXISTS ai_assist_log("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " form_key TEXT NOT NULL DEFAULT '',"
        " subject TEXT NOT NULL DEFAULT '',"
        " fields TEXT NOT NULL DEFAULT '{}',"
        " risk TEXT NOT NULL DEFAULT 'normal',"
        " created_ms INTEGER NOT NULL,"
        " adopted_ms INTEGER NOT NULL DEFAULT 0,"
        " checked_ms INTEGER NOT NULL DEFAULT 0,"
        " changed TEXT NOT NULL DEFAULT '');"
        "CREATE INDEX IF NOT EXISTS idx_ai_assist_log_form ON ai_assist_log(form_key,created_ms);"
        // relay 地址字典 + 有序下发列表（同步任务在 task_batches/tasks，kind='relay'）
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
        // 插件开放平台：开发者/成员、档案、版本状态、评论、统计、日指标、字典、推荐位
        "CREATE TABLE IF NOT EXISTS plugin_developers("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " devkey TEXT NOT NULL UNIQUE,"
        " name TEXT NOT NULL DEFAULT '',"
        " bio TEXT NOT NULL DEFAULT '',"
        " contact TEXT NOT NULL DEFAULT '',"
        " homepage TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL DEFAULT 'active',"
        " verified INTEGER NOT NULL DEFAULT 0,"
        " auto_publish INTEGER NOT NULL DEFAULT 0,"
        " owner_user_id INTEGER NOT NULL DEFAULT 0,"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " verified_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS plugin_developer_members("
        " developer_id INTEGER NOT NULL,"
        " user_id INTEGER NOT NULL,"
        " role TEXT NOT NULL DEFAULT 'member',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(developer_id,user_id));"
        "CREATE TABLE IF NOT EXISTS plugin_profiles("
        " kind TEXT NOT NULL,"
        " plugin_id TEXT NOT NULL,"
        " developer_id INTEGER NOT NULL DEFAULT 0,"
        " type TEXT NOT NULL DEFAULT 'tool',"
        " category TEXT NOT NULL DEFAULT 'other',"
        " tags_json TEXT NOT NULL DEFAULT '[]',"
        " keywords_json TEXT NOT NULL DEFAULT '[]',"
        " license TEXT NOT NULL DEFAULT '',"
        " homepage TEXT NOT NULL DEFAULT '',"
        " repository TEXT NOT NULL DEFAULT '',"
        " state TEXT NOT NULL DEFAULT 'pending',"
        " featured INTEGER NOT NULL DEFAULT 0,"
        " latest_version TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(kind,plugin_id));"
        "CREATE TABLE IF NOT EXISTS plugin_versions("
        " kind TEXT NOT NULL,"
        " plugin_id TEXT NOT NULL,"
        " version TEXT NOT NULL,"
        " arch TEXT NOT NULL,"
        " state TEXT NOT NULL DEFAULT 'pending',"
        " changelog TEXT NOT NULL DEFAULT '',"
        " meta_json TEXT NOT NULL DEFAULT '{}',"
        " sha256 TEXT NOT NULL DEFAULT '',"
        " pkg_sha256 TEXT NOT NULL DEFAULT '',"
        " signature TEXT NOT NULL DEFAULT '',"
        " size INTEGER NOT NULL DEFAULT 0,"
        " pkg_size INTEGER NOT NULL DEFAULT 0,"
        " submitted_by INTEGER NOT NULL DEFAULT 0,"
        " submitted_ms INTEGER NOT NULL DEFAULT 0,"
        " reviewed_by INTEGER NOT NULL DEFAULT 0,"
        " reviewed_ms INTEGER NOT NULL DEFAULT 0,"
        " reject_reason TEXT NOT NULL DEFAULT '',"
        " published_ms INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(kind,plugin_id,version,arch));"
        "CREATE TABLE IF NOT EXISTS plugin_reviews("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " kind TEXT NOT NULL,"
        " plugin_id TEXT NOT NULL,"
        " user_id INTEGER NOT NULL,"
        " username TEXT NOT NULL DEFAULT '',"
        " score INTEGER NOT NULL,"
        " content TEXT NOT NULL DEFAULT '',"
        " version TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL DEFAULT 'visible',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " UNIQUE(kind,plugin_id,user_id));"
        "CREATE TABLE IF NOT EXISTS plugin_review_attachments("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " review_id INTEGER NOT NULL REFERENCES plugin_reviews(id) ON DELETE CASCADE,"
        " kind TEXT NOT NULL DEFAULT '',"
        " plugin_id TEXT NOT NULL DEFAULT '',"
        " user_id INTEGER NOT NULL DEFAULT 0,"
        " sha256 TEXT NOT NULL DEFAULT '',"
        " mime TEXT NOT NULL,"
        " width INTEGER NOT NULL,"
        " height INTEGER NOT NULL DEFAULT 0,"
        " size_bytes INTEGER NOT NULL DEFAULT 0,"
        " position INTEGER NOT NULL DEFAULT 0,"
        " storage_path TEXT NOT NULL DEFAULT '',"
        " thumb_path TEXT NOT NULL DEFAULT '',"
        " image BLOB NOT NULL,"
        " annotations_json TEXT NOT NULL,"
        " active INTEGER NOT NULL DEFAULT 1,"
        " created_ms INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_review_attachments_review ON plugin_review_attachments(review_id,created_ms);"
        "CREATE TABLE IF NOT EXISTS plugin_feedback_analyses("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " review_id INTEGER NOT NULL,"
        " job_id INTEGER NOT NULL DEFAULT 0,"
        " model TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL,"
        " input_json TEXT NOT NULL DEFAULT '{}',"
        " result_json TEXT NOT NULL DEFAULT '{}',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " finished_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS plugin_feedback_events("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " review_id INTEGER NOT NULL,"
        " job_id INTEGER NOT NULL DEFAULT 0,"
        " event_type TEXT NOT NULL,"
        " actor_id INTEGER NOT NULL DEFAULT 0,"
        " detail_json TEXT NOT NULL DEFAULT '{}',"
        " created_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_feedback_analyses_review ON plugin_feedback_analyses(review_id,id);"
        "CREATE TABLE IF NOT EXISTS plugin_feedback_confirmations("
        " id INTEGER PRIMARY KEY AUTOINCREMENT, review_id INTEGER NOT NULL, attachment_id INTEGER NOT NULL,"
        " analysis_id INTEGER NOT NULL, project_id INTEGER NOT NULL, user_id INTEGER NOT NULL,"
        " intent TEXT NOT NULL DEFAULT '', spec_sha256 TEXT NOT NULL DEFAULT '',"
        " review_updated_ms INTEGER NOT NULL DEFAULT 0, attachment_sha256 TEXT NOT NULL DEFAULT '',"
        " annotations_sha256 TEXT NOT NULL DEFAULT '', analysis_sha256 TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " UNIQUE(review_id,attachment_id,analysis_id,project_id,spec_sha256));"
        "CREATE INDEX IF NOT EXISTS idx_plugin_feedback_confirmations_review ON plugin_feedback_confirmations(review_id,id);"
        "CREATE TRIGGER IF NOT EXISTS plugin_review_cleanup AFTER DELETE ON plugin_reviews BEGIN"
        " DELETE FROM plugin_review_attachments WHERE review_id=OLD.id;"
        " DELETE FROM plugin_feedback_analyses WHERE review_id=OLD.id;"
        " DELETE FROM plugin_feedback_events WHERE review_id=OLD.id;"
        " DELETE FROM plugin_feedback_confirmations WHERE review_id=OLD.id; END;"
        "CREATE TABLE IF NOT EXISTS plugin_stats("
        " kind TEXT NOT NULL,"
        " plugin_id TEXT NOT NULL,"
        " rating_sum INTEGER NOT NULL DEFAULT 0,"
        " rating_count INTEGER NOT NULL DEFAULT 0,"
        " rating_avg REAL NOT NULL DEFAULT 0,"
        " ratings_json TEXT NOT NULL DEFAULT '[0,0,0,0,0]',"
        " review_count INTEGER NOT NULL DEFAULT 0,"
        " download_count INTEGER NOT NULL DEFAULT 0,"
        " install_count INTEGER NOT NULL DEFAULT 0,"
        " install_success_count INTEGER NOT NULL DEFAULT 0,"
        " view_count INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(kind,plugin_id));"
        "CREATE TABLE IF NOT EXISTS plugin_metric_daily("
        " day TEXT NOT NULL,"
        " kind TEXT NOT NULL,"
        " plugin_id TEXT NOT NULL,"
        " downloads INTEGER NOT NULL DEFAULT 0,"
        " installs INTEGER NOT NULL DEFAULT 0,"
        " install_fail INTEGER NOT NULL DEFAULT 0,"
        " views INTEGER NOT NULL DEFAULT 0,"
        " PRIMARY KEY(day,kind,plugin_id));"
        "CREATE TABLE IF NOT EXISTS plugin_types("
        " key TEXT PRIMARY KEY,"
        " name TEXT NOT NULL,"
        " description TEXT NOT NULL DEFAULT '',"
        " sort INTEGER NOT NULL DEFAULT 0,"
        " enabled INTEGER NOT NULL DEFAULT 1);"
        "CREATE TABLE IF NOT EXISTS plugin_categories("
        " key TEXT PRIMARY KEY,"
        " type_key TEXT NOT NULL,"
        " name TEXT NOT NULL,"
        " description TEXT NOT NULL DEFAULT '',"
        " sort INTEGER NOT NULL DEFAULT 0,"
        " enabled INTEGER NOT NULL DEFAULT 1);"
        "CREATE TABLE IF NOT EXISTS plugin_tags("
        " tag TEXT PRIMARY KEY,"
        " display TEXT NOT NULL DEFAULT '',"
        " usage_count INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS plugin_tag_aliases("
        " alias TEXT PRIMARY KEY,"
        " tag TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS plugin_recommendations("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " slot TEXT NOT NULL,"
        " kind TEXT NOT NULL DEFAULT '',"
        " plugin_id TEXT NOT NULL,"
        " sort INTEGER NOT NULL DEFAULT 0,"
        " start_ms INTEGER NOT NULL DEFAULT 0,"
        " end_ms INTEGER NOT NULL DEFAULT 0,"
        " remark TEXT NOT NULL DEFAULT '',"
        " created_by INTEGER NOT NULL DEFAULT 0,"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " UNIQUE(slot,kind,plugin_id));"
        "CREATE TABLE IF NOT EXISTS plugin_ide_projects("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " owner_user_id INTEGER NOT NULL DEFAULT 0,"
        " owner_username TEXT NOT NULL DEFAULT '',"
        " kind TEXT NOT NULL DEFAULT 'agent',"
        " plugin_id TEXT NOT NULL DEFAULT '',"
        " project_name TEXT NOT NULL DEFAULT '',"
        " spec_json TEXT NOT NULL DEFAULT '{}',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " updated_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_owner ON plugin_ide_projects(owner_user_id, updated_ms);"
        "CREATE TABLE IF NOT EXISTS plugin_ide_events("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " project_id INTEGER NOT NULL,"
        " seq INTEGER NOT NULL,"
        " ts_ms INTEGER NOT NULL,"
        " actor TEXT NOT NULL DEFAULT '',"
        " source TEXT NOT NULL DEFAULT 'ui',"
        " kind TEXT NOT NULL,"
        " title TEXT NOT NULL DEFAULT '',"
        " step INTEGER NOT NULL DEFAULT 0,"
        " detail_json TEXT NOT NULL DEFAULT '{}',"
        " snapshot_json TEXT,"
        " snapshot_hash TEXT NOT NULL DEFAULT '',"
        " diff_json TEXT NOT NULL DEFAULT '[]',"
        " UNIQUE(project_id, seq));"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_events_project ON plugin_ide_events(project_id, seq);"
        "CREATE TABLE IF NOT EXISTS plugin_ide_messages("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " project_id INTEGER NOT NULL,"
        " ts_ms INTEGER NOT NULL DEFAULT 0,"
        " actor_id INTEGER NOT NULL DEFAULT 0,"
        " role TEXT NOT NULL DEFAULT 'user',"
        " source TEXT NOT NULL DEFAULT 'ui',"
        " kind TEXT NOT NULL DEFAULT 'chat',"
        " text TEXT NOT NULL DEFAULT '',"
        " meta_json TEXT NOT NULL DEFAULT '{}');"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_messages_project ON plugin_ide_messages(project_id, id);"
        "CREATE TABLE IF NOT EXISTS plugin_ide_message_attachments("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " message_id INTEGER NOT NULL,"
        " position INTEGER NOT NULL DEFAULT 0,"
        " mime TEXT NOT NULL,"
        " width INTEGER NOT NULL DEFAULT 0,"
        " height INTEGER NOT NULL DEFAULT 0,"
        " sha256 TEXT NOT NULL,"
        " annotations_json TEXT NOT NULL DEFAULT '[]',"
        " image BLOB NOT NULL,"
        " UNIQUE(message_id, position), UNIQUE(message_id, sha256));"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_message_attachments_message ON plugin_ide_message_attachments(message_id, position);"
        "CREATE TRIGGER IF NOT EXISTS plugin_ide_project_conversation_delete AFTER DELETE ON plugin_ide_projects BEGIN "
        " DELETE FROM plugin_ide_message_attachments WHERE message_id IN (SELECT id FROM plugin_ide_messages WHERE project_id=OLD.id);"
        " DELETE FROM plugin_ide_messages WHERE project_id=OLD.id; END;"
        "CREATE TABLE IF NOT EXISTS plugin_ide_prompts("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " stage TEXT NOT NULL,"
        " name TEXT NOT NULL DEFAULT '',"
        " version INTEGER NOT NULL DEFAULT 1,"
        " status TEXT NOT NULL DEFAULT 'active',"
        " content TEXT NOT NULL DEFAULT '',"
        " description TEXT NOT NULL DEFAULT '',"
        " variables_json TEXT NOT NULL DEFAULT '[]',"
        " tags_json TEXT NOT NULL DEFAULT '[]',"
        " source TEXT NOT NULL DEFAULT 'builtin',"
        " parent_id INTEGER NOT NULL DEFAULT 0,"
        " use_count INTEGER NOT NULL DEFAULT 0,"
        " success_count INTEGER NOT NULL DEFAULT 0,"
        " fail_count INTEGER NOT NULL DEFAULT 0,"
        " avg_ms INTEGER NOT NULL DEFAULT 0,"
        " last_used_ms INTEGER NOT NULL DEFAULT 0,"
        " created_by TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " updated_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_prompts_stage ON plugin_ide_prompts(stage, status, updated_ms);"
        "CREATE TABLE IF NOT EXISTS plugin_ide_prompt_evaluations("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " prompt_id INTEGER NOT NULL,"
        " benchmark_id TEXT NOT NULL,"
        " status TEXT NOT NULL DEFAULT 'failed',"
        " report_json TEXT NOT NULL DEFAULT '{}',"
        " report_sha256 TEXT NOT NULL DEFAULT '',"
        " evaluation_job_id INTEGER NOT NULL DEFAULT 0,"
        " prompt_version INTEGER NOT NULL DEFAULT 0,"
        " prompt_sha256 TEXT NOT NULL DEFAULT '',"
        " device_id TEXT NOT NULL DEFAULT '',"
        " agent TEXT NOT NULL DEFAULT '',"
        " model TEXT NOT NULL DEFAULT '',"
        " working_mode TEXT NOT NULL DEFAULT '',"
        " permission_mode TEXT NOT NULL DEFAULT '',"
        " runner_version TEXT NOT NULL DEFAULT '',"
        " candidate_package_sha256 TEXT NOT NULL DEFAULT '',"
        " candidate_package_bytes INTEGER NOT NULL DEFAULT 0,"
        " candidate_so_sha256 TEXT NOT NULL DEFAULT '',"
        " baseline_artifact_json TEXT NOT NULL DEFAULT '{}',"
        " candidate_artifact_json TEXT NOT NULL DEFAULT '{}',"
        " created_by TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_prompt_evaluations_prompt ON plugin_ide_prompt_evaluations(prompt_id, created_ms);"
        "CREATE TABLE IF NOT EXISTS plugin_ide_prompt_runs("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " prompt_id INTEGER NOT NULL DEFAULT 0,"
        " prompt_version INTEGER NOT NULL DEFAULT 0,"
        " stage TEXT NOT NULL DEFAULT '',"
        " project_id INTEGER NOT NULL DEFAULT 0,"
        " devid TEXT NOT NULL DEFAULT '',"
        " agent TEXT NOT NULL DEFAULT '',"
        " model TEXT NOT NULL DEFAULT '',"
        " ok INTEGER NOT NULL DEFAULT 0,"
        " error TEXT NOT NULL DEFAULT '',"
        " duration_ms INTEGER NOT NULL DEFAULT 0,"
        " feedback INTEGER NOT NULL DEFAULT 0,"
        " notes TEXT NOT NULL DEFAULT '',"
        " created_by TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_prompt_runs_stage ON plugin_ide_prompt_runs(stage, created_ms);"
        "CREATE TABLE IF NOT EXISTS plugin_ide_jobs("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " project_id INTEGER NOT NULL,"
        " owner_user_id INTEGER NOT NULL DEFAULT 0,"
        " owner_username TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL DEFAULT 'queued',"
        " stage TEXT NOT NULL DEFAULT '',"
        " target_json TEXT NOT NULL DEFAULT '{}',"
        " intent TEXT NOT NULL DEFAULT '',"
        " stages_json TEXT NOT NULL DEFAULT '[]',"
        " result_json TEXT NOT NULL DEFAULT '{}',"
        " error TEXT NOT NULL DEFAULT '',"
        " created_ms INTEGER NOT NULL DEFAULT 0,"
        " updated_ms INTEGER NOT NULL DEFAULT 0,"
        " finished_ms INTEGER NOT NULL DEFAULT 0,"
        " device_id TEXT NOT NULL DEFAULT '',"
        " title TEXT NOT NULL DEFAULT '',"
        " progress_json TEXT NOT NULL DEFAULT '{}',"
        " cancel_requested INTEGER NOT NULL DEFAULT 0,"
        " heartbeat_ms INTEGER NOT NULL DEFAULT 0);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_jobs_project ON plugin_ide_jobs(project_id, id);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_jobs_status ON plugin_ide_jobs(status, updated_ms);"
        "CREATE INDEX IF NOT EXISTS idx_plugin_ide_jobs_owner ON plugin_ide_jobs(owner_user_id, id);"

        "UPDATE users SET role='admin' WHERE role='superadmin';"
        "UPDATE users SET role='viewer' WHERE role='user';",
        err)) return false;

    // 增量迁移：老库补列
    // 图片附件从文件路径迁移到数据库私有 BLOB；旧列仍保留以兼容已有数据库，新的读写只使用 BLOB。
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
    if (!hasColumn("plugin_review_attachments", "position") &&
        !exec("ALTER TABLE plugin_review_attachments ADD COLUMN position INTEGER NOT NULL DEFAULT 0", err)) return false;
    if (!hasColumn("plugin_review_attachments", "image") &&
        !exec("ALTER TABLE plugin_review_attachments ADD COLUMN image BLOB NOT NULL DEFAULT X''", err)) return false;
    if (!hasColumn("plugin_review_attachments", "annotations_json") &&
        !exec("ALTER TABLE plugin_review_attachments ADD COLUMN annotations_json TEXT NOT NULL DEFAULT '[]'", err)) return false;
    if (!hasColumn("plugin_review_attachments", "active") &&
        !exec("ALTER TABLE plugin_review_attachments ADD COLUMN active INTEGER NOT NULL DEFAULT 1", err)) return false;
    if (!hasColumn("plugin_versions", "ide_project_id") &&
        !exec("ALTER TABLE plugin_versions ADD COLUMN ide_project_id INTEGER NOT NULL DEFAULT 0", err)) return false;
    if (!hasColumn("plugin_versions", "ide_feedback_job_id") &&
        !exec("ALTER TABLE plugin_versions ADD COLUMN ide_feedback_job_id INTEGER NOT NULL DEFAULT 0", err)) return false;
    if (!hasColumn("plugin_versions", "ide_verification") &&
        !exec("ALTER TABLE plugin_versions ADD COLUMN ide_verification TEXT NOT NULL DEFAULT ''", err)) return false;
    if (!exec("CREATE INDEX IF NOT EXISTS idx_plugin_versions_ide_feedback ON plugin_versions(ide_feedback_job_id) WHERE ide_feedback_job_id>0;"
              "CREATE INDEX IF NOT EXISTS idx_plugin_ide_feedback ON plugin_ide_jobs(json_extract(target_json,'$.feedback.review_id')) "
              "WHERE json_type(target_json,'$.feedback')='object';"
              "CREATE TABLE IF NOT EXISTS plugin_ide_sessions("
              " project_id INTEGER NOT NULL, user_id INTEGER NOT NULL, token_id INTEGER NOT NULL,"
              " devid TEXT NOT NULL, agent TEXT NOT NULL, session_id TEXT NOT NULL,"
              " PRIMARY KEY(project_id,user_id,token_id,devid,agent));", err)) return false;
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
    // 预置组资源归属修订号：老库按修订增量补齐新归属（如 viewer 的 plugin.read）
    if (!hasColumn("perm_groups", "preset_rev")) {
        if (!exec("ALTER TABLE perm_groups ADD COLUMN preset_rev INTEGER NOT NULL DEFAULT 0", err)) return false;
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
    // 采纳回执的增量列：checked_ms=0 表示还没提交过这份建议，changed 是提交时与建议不同的字段
    if (!hasColumn("ai_assist_log", "checked_ms")) {
        if (!exec("ALTER TABLE ai_assist_log ADD COLUMN checked_ms INTEGER NOT NULL DEFAULT 0", err))
            return false;
        if (!exec("ALTER TABLE ai_assist_log ADD COLUMN changed TEXT NOT NULL DEFAULT ''", err))
            return false;
    }
    // 提示词库的增量列（表可能是上一版建的，只有 form_key..prompt）
    if (!hasColumn("ai_form_prompts", "route")) {
        if (!exec("ALTER TABLE ai_form_prompts ADD COLUMN route TEXT NOT NULL DEFAULT ''", err))
            return false;
    }
    if (!hasColumn("ai_form_prompts", "fields")) {
        if (!exec("ALTER TABLE ai_form_prompts ADD COLUMN fields TEXT NOT NULL DEFAULT '[]'", err))
            return false;
    }
    // 字段级提示词：单个 ✦ 用自己那段，不再复用整表提示词
    if (!hasColumn("ai_form_prompts", "field_prompts")) {
        if (!exec("ALTER TABLE ai_form_prompts ADD COLUMN field_prompts TEXT NOT NULL DEFAULT '{}'", err))
            return false;
    }
    if (!hasColumn("ai_form_versions", "field_prompts")) {
        if (!exec("ALTER TABLE ai_form_versions ADD COLUMN field_prompts TEXT NOT NULL DEFAULT '{}'", err))
            return false;
    }
    if (!hasColumn("ai_form_prompts", "chips")) {
        if (!exec("ALTER TABLE ai_form_prompts ADD COLUMN chips TEXT NOT NULL DEFAULT '[]'", err))
            return false;
    }
    // 提示词等效评测报告的运行元数据：老库逐列补齐，保证晋升证据可追溯。
    const char* eval_cols[] = {
        "evaluation_job_id INTEGER NOT NULL DEFAULT 0",
        "prompt_version INTEGER NOT NULL DEFAULT 0",
        "prompt_sha256 TEXT NOT NULL DEFAULT ''",
        "device_id TEXT NOT NULL DEFAULT ''",
        "agent TEXT NOT NULL DEFAULT ''",
        "model TEXT NOT NULL DEFAULT ''",
        "working_mode TEXT NOT NULL DEFAULT ''",
        "permission_mode TEXT NOT NULL DEFAULT ''",
        "runner_version TEXT NOT NULL DEFAULT ''",
        "candidate_package_sha256 TEXT NOT NULL DEFAULT ''",
        "candidate_package_bytes INTEGER NOT NULL DEFAULT 0",
        "candidate_so_sha256 TEXT NOT NULL DEFAULT ''",
        "baseline_artifact_json TEXT NOT NULL DEFAULT '{}'",
        "candidate_artifact_json TEXT NOT NULL DEFAULT '{}'"
    };
    const char* eval_names[] = {
        "evaluation_job_id", "prompt_version", "prompt_sha256", "device_id", "agent", "model",
        "working_mode", "permission_mode", "runner_version", "candidate_package_sha256",
        "candidate_package_bytes", "candidate_so_sha256", "baseline_artifact_json", "candidate_artifact_json"
    };
    for (size_t i = 0; i < sizeof(eval_cols) / sizeof(eval_cols[0]); ++i) {
        if (!hasColumn("plugin_ide_prompt_evaluations", eval_names[i])) {
            const std::string sql = std::string("ALTER TABLE plugin_ide_prompt_evaluations ADD COLUMN ") + eval_cols[i];
            if (!exec(sql.c_str(), err)) return false;
        }
    }
    // 插件 IDE 流水线异步化：老库补设备/标题/进展/取消/心跳列与调度 runtime 表
    if (!hasColumn("plugin_ide_jobs", "device_id")) {
        if (!exec("ALTER TABLE plugin_ide_jobs ADD COLUMN device_id TEXT NOT NULL DEFAULT ''", err))
            return false;
    }
    if (!hasColumn("plugin_ide_jobs", "title")) {
        if (!exec("ALTER TABLE plugin_ide_jobs ADD COLUMN title TEXT NOT NULL DEFAULT ''", err))
            return false;
    }
    if (!hasColumn("plugin_ide_jobs", "progress_json")) {
        if (!exec("ALTER TABLE plugin_ide_jobs ADD COLUMN progress_json TEXT NOT NULL DEFAULT '{}'", err))
            return false;
    }
    if (!hasColumn("plugin_ide_jobs", "cancel_requested")) {
        if (!exec("ALTER TABLE plugin_ide_jobs ADD COLUMN cancel_requested INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    if (!hasColumn("plugin_ide_jobs", "heartbeat_ms")) {
        if (!exec("ALTER TABLE plugin_ide_jobs ADD COLUMN heartbeat_ms INTEGER NOT NULL DEFAULT 0", err))
            return false;
    }
    if (!exec("CREATE INDEX IF NOT EXISTS idx_plugin_ide_jobs_device ON plugin_ide_jobs(device_id, id)", err))
        return false;
    if (!exec("CREATE TABLE IF NOT EXISTS plugin_ide_job_runtime("
              " job_id INTEGER PRIMARY KEY,"
              " state_json TEXT NOT NULL DEFAULT '{}',"
              " updated_ms INTEGER NOT NULL DEFAULT 0)",
              err))
        return false;
    // 内置条目：只补缺失的（INSERT OR IGNORE），用户改过或删掉的不动
    if (!aiFormSeed(err)) return false;
    // 插件开放平台字典与官方开发者种子（幂等）
    if (!pluginPlatformSeed(err)) return false;

    // 模型配置改成按账号隔离：旧的全局 ai.* 设置与 ai.config 资源键不再有读取方，
    // 留着只会让权限页出现一个改了没任何作用的开关
    exec("DELETE FROM settings WHERE key LIKE 'ai.%'", err);
    exec("DELETE FROM perm_group_resources WHERE resource_key='ai.config'", err);
    exec("DELETE FROM perm_resources WHERE key='ai.config'", err);
    // 老库的 OTA 阶段还写在 status 上（verifying/installing/confirming），
    // 统一搬进 progress.phase，status 回到 running；幂等，没有这类行时是空操作。
    if (!exec("UPDATE tasks SET progress=json_set(progress,'$.phase',status), status='running'"
              " WHERE status IN ('verifying','installing','confirming')",
              err))
        return false;
    // 三张旧任务表（distribution_tasks / relay_sync_task / deploy_jobs）迁到
    // tasks / task_batches / task_events，迁完校验行数并删旧表。幂等：标记位 + 行数。
    if (!taskMigrateLegacy(err)) return false;
    return true;
}