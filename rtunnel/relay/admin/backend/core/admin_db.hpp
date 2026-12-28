#pragma once
// 管理台账号/会话/设备归属（SQLite）。仅供 admin worker 线程访问，内部加锁。
#include <string>
#include <vector>
#include <map>
#include <set>
#include <mutex>
#include <atomic>

#include "cpputil/json.hpp"

struct sqlite3;
struct sqlite3_stmt;

// SQLite 列读取（定义在 admin_db.cpp）：NULL 文本按空串处理。
std::string dbColText(sqlite3_stmt* st, int col);
long long   dbColInt(sqlite3_stmt* st, int col);
// 严格 YYYY-MM-DD（只校验形状，不校验日历合法性）
bool        dbIsDay(const std::string& s);

// 端口范围包含判断：target 的每个端口都必须被 allowed 覆盖（"*" 覆盖全部）。
bool adminPortsCovered(const std::string& allowed, const std::string& target);

// 全局资源键（relay/dict/权限组/账号/令牌/证书/审计/设置/仓库）：
// 不受设备范围约束，只有 all_devices 或 super 才能生效和授予。
bool permIsGlobal(const std::string& key);

struct DbGroupAclRule {
    std::string user;
    std::string devid;
    bool view = false;      // device.view：只读可见；没有它也没有任何能力位的是显式拒绝规则
    std::string ports;
    std::string tty;        // 可读的串口（* = 全部）
    bool tty_write = false; // 是否允许写串口 / 强制接管
    bool shell = false;
    int  file = 0;      // 0 无 / 1 只读 / 2 读写
    long long token_id = 0;  // 0 = 账号级；>0 = 仅该 rtk 令牌
    long long tenant_id = 1; // 只对同租户设备生效（数据面强制）
};

// 一次请求的有效授权：功能资源 + 设备范围
struct DbPermScope {
    bool super = false;         // 超级组：全部资源、全部设备
    bool all_devices = false;   // 组勾了「全部设备」
    bool global_scope = false;  // 组勾了「全局权限」：全局资源键（仓库/设置/审计等）生效
    bool has_groups = false;    // 是否加入过权限组
    bool token_groups = false;   // 令牌自身是否配置了权限组（true 时取交集）
    std::set<std::string> resources;
    std::set<std::string> devices;
    std::string ports;           // 组级端口范围（逗号分隔，空 = 无端口权限）
};

// a 的权限是否覆盖 b（资源/设备/端口都不小于 b）；用于判断变更是否收窄
bool dbPermCovers(const DbPermScope& a, const DbPermScope& b);

// Token 的可配置限额（创建与更新共用）
struct DbTokenSpec {
    std::string name;
    long long   expires_at_ms = 0;      // 0 = 永久
    long long   quota_bytes = 0;        // 0 = 不限
    std::string quota_period = "monthly";
    int         rate_per_min = 0;
    int         burst = 0;
    int         max_sessions = 0;
    std::string quota_action = "cut";
    int         rate_kbps = 0;          // 带宽上限，kilobit/s；0 = 不限
};

struct DbUser {
    long long   id = 0;
    std::string username;
    std::string role;        // superadmin / admin / user
    std::string status;      // active / disabled
    long long   created_ms = 0;
};

// SQLite 语句执行统计（sqlite3_profile 回调），供 /metrics 使用
struct DbStats {
    unsigned long long queries = 0;
    unsigned long long total_us = 0;
    unsigned long long max_us = 0;
    unsigned long long slow_queries = 0;   // >= 100ms
};

// 设备资源表的一行。列表页只需要「展示与排序用得到」的字段，
// 以前是整表转 JSON 再解析回来（10 万行 369ms），这里直接填结构体。
struct DeviceMeta {
    std::string devid;
    std::string name;
    std::string version;
    long long   last_seen_ms = 0;
    bool        online = false;
    bool        enabled = true;
    bool        online_now = false;   // 本次请求里是否出现在在线集合（列表合并用，不落库）
};

// 任务列表的查询条件。条件项已经不少，收成结构体，避免十几个位置参数。
struct TaskQuery {
    std::vector<std::string> kinds;   // 可读 kind；空 = 一个都不可读（返回空）
    std::string status;               // 具体状态，或分组 active / done / failed_group
    std::string q;                    // 目标 / 文件名 / 组件
    std::string batch;                // 批次过滤
    std::string sort;                 // id / target / status / file_name / file_size / created_ms / finished_ms / deadline_ms
    int         dir = -1;             // 1 升序，-1 降序
    std::vector<std::string> devids;  // 受限账号可见的设备
    bool        dev_scoped = false;   // 是否套设备范围（部署作业不受限）
};

class AdminDb {
public:
    ~AdminDb();

    bool open(const std::string& path, std::string& err);
    bool ok() const { return db_ != nullptr; }

    bool getSettings(std::map<std::string, std::string>& out);
    bool setSetting(const std::string& key, const std::string& value, const std::string& by);
    bool getUserPrefs(long long uid, std::map<std::string, std::string>& out);
    bool setUserPref(long long uid, const std::string& key, const std::string& value);
    bool initialized();                       // users 非空
    bool createUser(const std::string& user, const std::string& pass,
                    const std::string& role, std::string& err, long long* out_id = nullptr);
    bool findUser(const std::string& name, DbUser& out, std::string* pass_hash = nullptr);
    bool findUserById(long long id, DbUser& out);
    bool listUsers(std::vector<DbUser>& out, const std::string& only_role = "");
    bool countUsers(int& n);
    bool setPassword(long long id, const std::string& pass, std::string& err);
    bool setStatus(long long id, const std::string& status);
    bool setRole(long long id, const std::string& role);
    bool removeUser(long long id);

    bool createSession(const std::string& sid_hash, long long user_id, long long expire_ms);
    bool getSession(const std::string& sid_hash, DbUser& out, long long now_ms);
    bool dropSession(const std::string& sid_hash);
    bool dropUserSessions(long long user_id);
    bool purgeExpiredSessions(long long now_ms);
    bool distInsert(const std::string& batch, const std::string& devid, const std::string& file,
                    long long size, const std::string& sha, const std::string& sub,
                    const std::string& target, const std::string& status,
                    long long start_ms, long long deadline_ms, int max_retries,
                    const std::string& actor, const std::string& kind,
                    const std::string& version, long long* id);
    bool distUpdate(long long id, const std::string& status, const std::string& error,
                    long long sent, long long relay_tid, long long finished_ms,
                    long long next_retry_ms, int retry_count);
    bool distProgress(long long id, long long sent);
    bool distExtend(long long id, long long deadline_ms);
    // devids 为空表示不按设备过滤；受限账号必须传入自己的设备集
    bool distList(const std::string& status, const std::string& q, const std::string& batch,
                  const std::string& kind, const std::vector<std::string>& devids,
                  const std::string& sort, int dir,
                  int page, int per_page, std::string& json_out, int& total);
    bool distGet(long long id, std::string& json_out);
    bool distDue(std::string& json_out);   // status/start/deadline/retry 字段列表
    bool distSummary(const std::vector<std::string>& devids, std::string& json_out);
    bool fileMetaGet(const std::string& name, long long size, long long mtime_ms, std::string& sha);
    bool fileMetaPut(const std::string& name, long long size, long long mtime_ms, const std::string& sha);
    bool distAlreadyPushed(const std::string& devid, const std::string& sha);
    bool distSetPhase(long long id, const std::string& status, const std::string& error,
                      long long sent, long long relay_tid, long long started_ms);
    bool distOtaActive(const std::string& devid);
    bool distOtaLatest(const std::string& devid, std::string& json_out);
    bool distOtaSucceeded(const std::string& devid, const std::string& version);
    bool distRecover();   // relay 重启后把中断的传输/安装阶段重新入队

    // ---- 插件批量部署（kind='plugin'，逐设备一行）----
    // payload: {plugin,version,arch,action,file,size,sha,sub,dir}
    bool pluginInsert(const std::string& batch, const std::string& devid, const std::string& plugin,
                      const std::string& version, const std::string& arch, const std::string& action,
                      const std::string& file, long long size, const std::string& sha,
                      const std::string& sub, const std::string& dir, long long deadline_ms,
                      long long* id);
    bool pluginDue(std::string& json_out);
    bool pluginSetPhase(long long id, const std::string& status, const std::string& phase,
                        long long relay_tid, const std::string& error, long long started_ms);
    // 推送阶段的百分比（0-100），只落在 progress.pct；前端按行显示进度条
    bool pluginSetPct(long long id, int pct);
    bool pluginFinish(long long id, const std::string& status, const std::string& error,
                      long long finished_ms);
    // 批次视图：batch 为空时返回最近 200 条；summary 按状态计数。
    bool pluginJobs(const std::string& batch, const std::vector<std::string>& devids,
                    std::string& json_out);

    // 统一任务视图（ops/task_store.cpp）：跨 kind 的列表/详情/事件，给 /api/v1/tasks 用。
    // 逐 kind 的读写仍走各自的适配函数，这里只做「一张表里怎么读」。
    // kinds 为空表示「没有任何可读的 kind」；dev_scoped 时只对设备类任务套设备范围，
    // 部署作业是主机维度，不参与设备过滤（见 rtunnel/docs/design/tasks.md §7）。
    bool taskList(const TaskQuery& q, int page, int per_page, std::string& json_out, int& total);
    bool taskSummary(const std::vector<std::string>& kinds, const std::vector<std::string>& devids,
                     bool dev_scoped, std::string& json_out);
    bool taskGet(long long id, std::string& json_out);
    bool taskEvents(long long id, int limit, std::string& json_out);
    bool taskEventAdd(long long id, const std::string& level, const std::string& step,
                      const std::string& message);

    // 单行取消的唯一入口：分发/OTA/中继行的取消都走这里，保留 progress 里的进度。
    bool taskSetCanceled(long long id, const std::string& error);

    // ---- 资源权限：资源字典 + 权限组 ----
    bool permSeed();                        // 幂等：补资源、预置权限组
    // 数据面规则：账号规则 + 令牌级收窄规则
    bool permClientRules(std::vector<DbGroupAclRule>& out, std::set<std::string>& users,
                         std::set<long long>& scoped_tokens);
    bool permEffectiveClient(const std::string& user, std::string& json_out, std::string& err);
    bool permResources(std::string& json_out);
    bool permResourceUpdate(const std::string& key, const std::string& name,
                            const std::string& desc, int enabled, std::string& err);
    bool permGroups(std::string& json_out);
    bool permGroupDetail(long long id, std::string& json_out, std::string& err);
    // 组的授权面（不含成员），用于服务端校验「只能授予自己权限的子集」；
    // 组不存在返回 false。
    bool permGroupScope(long long id, DbPermScope& out);
    // 角色对应内置组的授权面（角色只是内置组的别名）
    bool permRoleScope(const std::string& role, DbPermScope& out);
    // 组的 builtin_key（非内置组返回空），用于保护内置角色组
    bool permGroupBuiltin(long long id, std::string& key);
    // resources/devices/all_devices/ports 任一为空表示不改；members 为空表示不改成员
    bool permGroupSaveAll(long long id, const std::string& name, const std::string& desc,
                          const std::vector<std::string>& resources,
                          const std::vector<std::string>& devices,
                          int all_devices, int global_scope, const std::string& ports, bool set_members,
                          const std::vector<std::pair<std::string, std::string>>& members,
                          long long& out_id, std::string& err);
    bool permGroupDelete(long long id, std::string& err);
    bool permGroupMembers(long long id, std::string& json_out, std::string& err);
    // 只列组内实际成员（type,id），用于管辖范围校验与撤权踢线
    bool permGroupMemberList(long long id, std::vector<std::pair<std::string, std::string>>& out);
    bool permGroupSetMembers(long long id,
                             const std::vector<std::pair<std::string, std::string>>& members,
                             std::string& err);
    bool permGroupsOfUser(long long user_id, std::vector<long long>& ids);
    bool permGroupsOfSubject(const std::string& type, const std::string& id, std::vector<long long>& ids);
    bool permSetSubjectGroups(const std::string& type, const std::string& id,
                              const std::vector<long long>& ids, std::string& err);
    // 接入账号（subject_type='client'）的权限组
    bool permGroupsOfClient(long long account_id, std::vector<long long>& ids);
    bool permSetClientGroups(long long account_id, const std::vector<long long>& ids, std::string& err);
    bool permSetUserGroups(long long user_id, const std::vector<long long>& ids, std::string& err);
    // 有效授权：账号只由组成员关系求值，角色不参与
    bool permScopeOfUser(long long user_id, DbPermScope& out);
    // 令牌：归属主体授权 ∩ 令牌组授权（令牌组只能收窄）
    bool permScopeOfAdminToken(long long token_id, long long user_id, DbPermScope& out);
    bool permScopeOfClientToken(long long token_id, long long account_id, DbPermScope& out);
    bool permScopeOfClient(long long account_id, DbPermScope& out);
    // 字典/授权对象页面用
    bool permResourcesPage(const std::string& q, int page, int page_size, std::string& json_out);
    bool resDevicesPage(const std::string& q, int page, int page_size, std::string& json_out);
    bool resDeviceUpdate(const std::string& devid, const std::string& name, int enabled, std::string& err);
    // 设备列表用：全部已知设备的名字/版本/在线/停用，一次查完
    bool resDevicesMetaList(std::vector<DeviceMeta>& out);
    // 单台设备的元信息（离线设备详情页用）
    bool resDeviceGet(const std::string& devid, std::string& json_out);
    // 只改显示名，不动 enabled/source（设备页重命名）
    bool resDeviceRename(const std::string& devid, const std::string& name, std::string& err);
    bool resDeviceSync(const std::string& devid, const std::string& name, const std::string& version,
                       int online, long long seen_ms);
    // 设备列表刷新：一次把「当前在线集合」写进 res_devices 并把不在集合里的置离线。
    // 单事务 + 临时表，避免每台设备一次提交；也不能用 NOT IN (?,?,...) ——
    // SQLite 的绑定变量有上限，10 万台时那条语句根本 prepare 不出来。
    bool resDevicesSyncOnline(const std::vector<std::pair<std::string, std::string>>& online,
                              long long seen_ms);
    // 在线集合没变时只需把 last_seen 推到当前（10 万行 ~14ms，完整同步 ~90ms）
    bool resDevicesRefreshSeen(long long seen_ms);
    bool permSubjects(std::string& json_out);
    std::string permMembersOfGroupLocked(long long gid);

    bool dictPorts(const std::string& q, std::string& json_out);
    bool dictPortAdd(const std::string& value, const std::string& name, const std::string& desc,
                     long long& out_id, std::string& err);
    // 接入账号与 Token
    bool clientAccountList(const std::string& q, std::string& json_out);
    bool clientAccountGet(long long id, std::string& json_out, std::string& err);
    bool clientAccountCreate(const std::string& username, const std::string& display_name,
                             const std::string& note, long long tenant_id, const std::string& by,
                             long long& out_id, std::string& err);
    bool clientAccountUpdate(long long id, const std::string& display_name, const std::string& note,
                             const std::string& status, long long tenant_id, std::string& err);
    bool clientAccountDelete(long long id, std::string& err);
    bool clientTokenList(long long account_id, std::string& json_out, std::string& err);
    bool clientTokenCreate(long long account_id, const DbTokenSpec& spec, const std::string& by,
                           int max_per_account, std::string& plain_out, std::string& json_out,
                           std::string& err);
    bool clientTokenSpec(long long id, DbTokenSpec& spec, long long& account_id,
                         std::string* status, std::string& err);
    bool clientTokenUpdate(long long id, const DbTokenSpec& spec, const std::string& status,
                           std::string& err);
    bool clientTokenRotate(long long id, std::string& plain_out, std::string& json_out,
                           std::string& err);
    bool clientTokenDelete(long long id, std::string& err);
    // 推给 relay 的认证策略：账号状态 + 全部未吊销 Token
    bool clientAuthPolicies(std::string& json_out);
    // relay 用量快照落库，period_start_ms 作为乐观锁
    bool clientTokenUsageApply(const std::string& json, std::string& err);

    // 用量流水：events 为 JSON 数组 [{ts_ms,day,subject_type,subject_id,metric,qty,meta}]，
    // 同一事务内写 usage_events 并累加 usage_daily。
    bool usageAppend(const std::string& events_json, std::string& err);
    // 查询日聚合；from/to 为 YYYY-MM-DD（空表示不限），total=true 时按主体+指标汇总
    bool usageQuery(const std::string& from, const std::string& to,
                    const std::string& subject_type, const std::string& subject_id,
                    const std::string& metric, long long tenant_id, bool total,
                    std::string& json_out, std::string& err);
    // 清理早于 before_ms 的流水（日聚合保留）
    bool usagePrune(long long before_ms, int& n);

    // 操作作业：plan 冻结 →（必要时审批）→ apply 执行 → verify 复核。
    // idem_key 非空时 (actor,idem_key) 唯一，重复提交返回已有作业。
    // need_approval 决定初始状态是 planned 还是 pending_approval。
    bool opsCreate(const std::string& actor, const std::string& actor_type, const std::string& kind,
                   const std::string& target_type, const std::string& target_id,
                   const std::string& plan_json, const std::string& plan_hash, int risk,
                   bool need_approval, const std::string& idem_key, long long& out_id,
                   std::string& err);
    bool opsGet(long long id, std::string& json_out);
    bool opsList(const std::string& devid, const std::string& status, int limit, std::string& json_out);
    bool opsSetStatus(long long id, const std::string& status, const std::string& result,
                      const std::string& error);
    bool opsFindByIdem(const std::string& actor, const std::string& idem_key, std::string& json_out);
    // 审批：只允许 pending_approval → approved/rejected，且 approver 由调用方保证不是发起人
    bool opsSetApproval(long long id, const std::string& status, const std::string& approver,
                        const std::string& note, std::string& err);
    // 最近 since_ms 以来已执行（含 running）的作业数，用于配额；actor/devid 为空表示不限维度
    long long opsCountRecent(const std::string& actor, const std::string& devid, long long since_ms);

    // 授权对象是否存在：user/atk/rtk/client 的 id 都是数字串，写进组之前必须校验，
    // 否则传用户名之类会静默写入一条永远匹配不上的成员，管理员以为授权生效了。
    bool permSubjectExists(const std::string& type, const std::string& id);

    // 价目与费用试算：用量 × 单价（金额单位 1e-6 元）
    bool billingPrices(std::string& json_out);
    bool billingPriceSet(const std::string& metric, long long unit_size, long long price_micro,
                         const std::string& currency, std::string& err);
    bool billingSummary(const std::string& from, const std::string& to, long long tenant_id,
                        std::string& json_out, std::string& err);

    // 结算单：按账期冻结费用快照（draft → issued → paid，可作废）
    bool billingStatementGenerate(const std::string& period, long long tenant_id,
                                  const std::string& by, std::string& json_out, std::string& err);
    bool billingStatementList(const std::string& period, long long tenant_id,
                              const std::string& status, std::string& json_out);
    bool billingStatementGet(long long id, std::string& json_out, std::string& err);
    bool billingStatementSetStatus(long long id, const std::string& status,
                                   const std::string& note, bool set_note,
                                   std::string& json_out, std::string& err);
    bool billingStatementCsv(long long id, std::string& csv_out, std::string& err);

    // 账号级模型配置（每个账号一份，密钥本体在文件里，这里只存指纹）
    bool aiProfileGet(const std::string& subject, std::string& json_out);
    bool aiProfileSave(const std::string& subject, const std::string& provider,
                       const std::string& endpoint, const std::string& model,
                       const std::string& advanced, std::string& err);
    bool aiProfileSetKey(const std::string& subject, const std::string& hint, long long updated_ms,
                         std::string& err);

    // AI 会话记录：按账号隔离、永久保留。列表按 updated_ms 倒序分页
    // （before_ms 传上一页最后一条的 updated_ms，0 表示从头），会话内消息按 id 升序。
    bool aiSessionCreate(const std::string& subject, const std::string& title, long long& out_id,
                         std::string& err);
    // 一轮问答：一次事务写 user + assistant，顺带更新计数/时间，并在标题为空时用问句生成
    bool aiSessionAddTurn(long long session_id, const std::string& subject,
                          const std::string& user_content, const std::string& reply,
                          const std::string& extra, std::string& err);
    bool aiSessionList(const std::string& subject, int limit, long long before_ms,
                       long long before_id, std::string& json_out);
    bool aiSessionGet(long long id, const std::string& subject, std::string& json_out);
    bool aiSessionRename(long long id, const std::string& subject, const std::string& title,
                         std::string& err);
    bool aiSessionDelete(long long id, const std::string& subject, std::string& err);

    // 表单辅助提示词：按 form_key 检索；page+action 作为没有 key 时的回退。
    // list 返回全部行（含 prompt），量很小；get 找不到时 ok=false。
    bool aiFormList(std::string& json_out);
    bool aiFormGet(const std::string& form_key, std::string& json_out);
    bool aiFormUpsert(const std::string& form_key, const std::string& page, const std::string& action,
                      const std::string& route, const std::string& title, const std::string& prompt,
                      const std::string& fields_json, const std::string& chips_json,
                      const std::string& field_prompts_json, bool enabled, bool builtin,
                      const std::string& who, std::string& err);
    // 删掉用户改过的行；内置条目下次启动（或 reset 调用）会重新补回默认值
    bool aiFormDelete(const std::string& form_key);
    // 改动历史：保存前存上一版，每张表只留最近 10 版
    bool aiFormVersionAdd(const std::string& form_key, const std::string& title,
                          const std::string& prompt, const std::string& fields_json,
                          const std::string& chips_json, const std::string& field_prompts_json,
                          bool enabled, const std::string& who);
    bool aiFormVersionList(const std::string& form_key, std::string& json_out);
    bool aiFormVersionGet(long long id, std::string& json_out);
    // 建议生成/采纳（采纳率 = 采纳 / 生成），30 天自动清
    bool aiAssistLogAdd(const std::string& form_key, const std::string& subject,
                        const std::string& fields_json, const std::string& risk,
                        long long& out_id);
    bool aiAssistAdopt(long long id, const std::string& subject);
    // 提交回执：记下这次提交与建议不同的字段（只记 key，不记值）
    bool aiAssistEdited(long long id, const std::string& changed_json);
    // 补内置条目：INSERT OR IGNORE，幂等，用户的修改不会被覆盖
    bool aiFormSeed(std::string& err);

    // 自愈规则（playbook）：告警匹配后生成 operation
    bool playbookList(std::string& json_out);
    bool playbookGet(long long id, std::string& json_out);
    // id=0 新建，否则更新；name 唯一
    bool playbookSave(long long id, const std::string& name, const std::string& event,
                      const std::string& devid_glob, const std::string& argv_json,
                      const std::string& verify_json, int risk, bool auto_apply, int cooldown_s,
                      int max_per_hour, const std::string& note, bool enabled, long long& out_id,
                      std::string& err);
    bool playbookDelete(long long id);
    bool playbookSetEnabled(long long id, bool enabled);
    // 某规则在 since_ms 之后真正执行过的次数（含 failed，防止故障时反复重试）
    long long playbookCountRecent(long long id, long long since_ms);
    // 全规则合计：全局每小时上限用
    long long playbookCountRecentAll(long long since_ms);
    // 自愈触发的作业流水（actor_type=playbook），最近的在前
    bool playbookFires(int limit, std::string& json_out);

    // 租户：计费与设备归属边界（默认租户 id=1）
    bool tenantList(std::string& json_out);
    bool tenantCreate(const std::string& name, const std::string& note, const std::string& by,
                      long long& id, std::string& err);
    bool tenantUpdate(long long id, const std::string& name, const std::string& note,
                      const std::string& status, int max_devices, int max_sessions,
                      long long quota_bytes, std::string& err);
    bool tenantExists(long long id);
    bool tenantOfClient(long long account_id, long long& out);
    bool tenantDevices(long long tenant_id, std::vector<std::string>& out);
    bool deviceTenants(std::map<std::string, long long>& out);
    bool deviceTenant(const std::string& devid, long long& out);
    bool setDeviceTenant(const std::string& devid, long long tenant_id, std::string& err);
    // 预检：该设备能否划入租户（设备数上限），不改数据
    bool tenantDeviceFit(const std::string& devid, long long tenant_id, std::string& err);

    // 管理台账号 API Token（atk-）
    bool adminTokenList(long long user_id, const std::string& q, std::string& json_out);
    bool adminTokenCreate(long long user_id, const std::string& username, const DbTokenSpec& spec,
                          const std::string& by, int max_per_user, std::string& plain_out,
                          std::string& json_out, std::string& err);
    bool adminTokenSpec(long long id, DbTokenSpec& spec, long long& user_id, std::string& username,
                        std::string* status, std::string& err);
    bool adminTokenUpdate(long long id, const DbTokenSpec& spec, const std::string& status,
                          std::string& err);
    bool adminTokenRotate(long long id, std::string& plain_out, std::string& json_out,
                          std::string& err);
    bool adminTokenDelete(long long id, std::string& err);
    // Bearer atk- 鉴权：校验 Token + 归属账号状态，更新最近使用。
    // purpose='install' 的临时安装令牌不在这里通过，只能走 adminTokenInstallAuth。
    bool adminTokenAuth(const std::string& hash, long long now_ms, const std::string& ip,
                        DbUser& user, long long& token_id, std::string& err);
    // 部署页一键安装：签发只用于下载安装包的临时 atk（带 variant，到期失效）
    bool adminTokenCreateInstall(long long user_id, const std::string& username,
                                 const std::string& name, const std::string& variant,
                                 long long expires_at_ms, const std::string& by,
                                 std::string& plain_out, std::string& dtk_out,
                                 std::string& json_out, std::string& err);
    // 安装令牌鉴权：只认 purpose='install'，返回绑定的 variant 与设备令牌 id
    bool adminTokenInstallAuth(const std::string& hash, long long now_ms, std::string& variant,
                               long long& token_id, long long& device_token_id, std::string& err);
    // 安装命令里带来的 dtk 是否就是该设备令牌（只比对哈希）
    bool adminTokenDeviceMatches(long long device_token_id, const std::string& hash);
    // 设备签到：devid + dtk + 指纹分量 JSON，三者缺一不可。
    // 设备必须先登记（一键安装的 register，或部署作业内部登记），
    // dtk 必须与登记值一致、指纹必须一致，设备被停用时直接拒绝。
    // allow_anonymous=true（准入等级 0）跳过令牌/指纹校验，只保留停用检查。
    bool deviceAuth(const std::string& devid, const std::string& dtk, const std::string& fp_json,
                    const std::string& peer_ip, bool allow_anonymous, std::string& err);
    // 一键安装的登记：把 devid 与安装令牌绑定的 dtk、现场指纹写进 device_creds
    bool deviceInstallRegister(const std::string& devid, long long install_token_id,
                               const std::string& fp_json, const std::string& arch,
                               const std::string& hostname, const std::string& fp_source,
                               std::string& fp_out, std::string& err);
    // 直接用一个已知的设备令牌登记（SSH 部署作业内部签发 dtk 时用）
    bool deviceRegisterWithToken(const std::string& devid, long long dtk_id,
                                 const std::string& fp_json, const std::string& arch,
                                 const std::string& hostname, const std::string& fp_source,
                                 std::string& fp_out, std::string& err);
    // 单独签发一个设备令牌（部署作业用；不产生安装令牌）
    bool adminTokenCreateDevice(long long user_id, const std::string& name,
                                const std::string& variant, const std::string& by,
                                std::string& plain_out, long long& id_out, std::string& err);
    // 设备详情：指纹/绑定时间/最近校验失败
    bool deviceCredGet(const std::string& devid, std::string& json_out);
    // 某个 dtk 当前绑定到哪些设备（删/停/轮换令牌后要把它们踢下线）
    bool deviceDevidsForDtk(long long dtk_id, std::vector<std::string>& out);
    // 清掉已过期的安装令牌（签发时顺手做，避免越积越多）
    void adminTokenPurgeExpiredInstall(long long now_ms);
    // 部署页一次性下载：只存令牌哈希与文件路径；同一管理员新建时会清掉自己未用的旧令牌。
    bool downloadTokenCreate(const std::string& hash, const std::string& file_path,
                             const std::string& file_name, long long expires_at_ms,
                             const std::string& created_by, std::string& err);
    // 首次取用：校验过期/未使用，成功后立即置 used_ms；返回文件路径与文件名。
    bool downloadTokenUse(const std::string& hash, long long now_ms, long long expires_at_ms,
                          std::string& file_path, std::string& file_name, std::string& err);
    void downloadTokenPurgeExpired(long long now_ms);
    // Bearer rtk_ 鉴权：接入账号 Token，返回账号与 Token id
    bool clientTokenAuth(const std::string& hash, long long now_ms, const std::string& ip,
                         long long& account_id, std::string& username, long long& token_id,
                         std::string& err);
    bool dictTtys(const std::string& q, std::string& json_out);
    // 字典分页：kind = ports | ttys
    bool dictPage(const std::string& kind, const std::string& q, int page, int page_size,
                  std::string& json_out);
    bool dictTtyAdd(const std::string& pattern, const std::string& name, const std::string& desc,
                    long long& out_id, std::string& err);
    bool dictBatchAdd(const std::string& kind, const std::vector<std::string>& values,
                      const std::string& name_prefix, std::string& json_out, std::string& err);
    bool dictUpdate(const std::string& kind, long long id, const std::string& name,
                    const std::string& desc, int enabled, std::string& err);
    bool dictDelete(const std::string& kind, long long id, std::string& err);
    bool dictBatchDelete(const std::string& kind, const std::vector<long long>& ids,
                         std::string& json_out);

    // ---- 告警事件（alertEnqueue 落库，供「告警」页查看与确认） ----
    bool alertInsert(long long at_ms, const std::string& event, const std::string& level,
                     const std::string& title, const std::string& text,
                     const std::string& detail);
    bool alertList(const std::string& state, int limit, std::string& json_out);
    bool alertAck(long long id, const std::string& actor, bool& found);
    bool alertAckAll(const std::string& actor, int& acked);

    // ---- 部署（SSH 到目标主机装 agent/relay/client） ----
    // 凭据不入库：secret 文件在 <db 同目录>/deploy/<id>.secret，0600
    bool deployHostList(std::string& json_out);
    bool deployHostGet(long long id, std::string& json_out);
    bool deployHostSave(long long id, const std::string& name, const std::string& host, int port,
                        const std::string& user, const std::string& auth, bool sudo,
                        const std::string& note, long long& out_id, std::string& err);
    bool deployHostSetSecret(long long id, bool set);
    bool deployHostDelete(long long id);
    bool deployHostMark(long long id, const std::string& status);
    bool deployJobCreate(long long host_id, const std::string& host, const std::string& user,
                         const std::string& component, const std::string& version,
                         const std::string& arch, const std::string& variant, const std::string& pkg,
                         const std::string& prefix, const std::string& options,
                         const std::string& actor, long long& out_id, std::string& err);
    bool deployJobUpdate(long long id, const std::string& status, const std::string& step,
                         const std::string& error, const std::string& log_add);
    bool deployJobRunningForHost(long long host_id);
    bool deployJobGet(long long id, std::string& json_out);
    bool deployJobList(int limit, std::string& json_out);

    // ---- relay 地址字典与下发列表 ----
    bool relayDictPage(const std::string& q, int page, int page_size, std::string& json_out, int& total);
    bool relayDictAdd(const std::string& host, int port, const std::string& name,
                      const std::string& desc, long long& out_id, std::string& err);
    bool relayDictUpdate(long long id, const std::string& host, int port, const std::string& name,
                         const std::string& desc, int enabled, std::string& err);
    bool relayDictDelete(long long id, std::string& err);   // 被下发列表引用时拒绝
    // 有序下发列表：[{position,endpoint_id,host,port,name,enabled}]
    bool relayListJson(std::string& json_out);
    bool relayListSet(const std::vector<long long>& ids, const std::string& by, std::string& err);
    // 同步任务（批次 meta 在 task_batches，逐设备行在 tasks，kind='relay'）
    bool relayTaskCreate(const std::string& batch, const std::string& name,
                         const std::string& list_json, long long list_rev, int allow_leave,
                         const std::string& mode, int wave_size, int wave_interval_s,
                         int fail_threshold_pct, const std::vector<std::string>& devids,
                         long long start_ms, long long deadline_ms, int max_retries,
                         const std::string& actor, std::string& err);
    bool relayTaskActive(std::string& json_out);   // scheduled/running 的任务
    bool relayTaskList(const std::string& status, const std::string& q, int page, int page_size,
                       const std::vector<std::string>& devids, bool scoped, std::string& json_out,
                       int& total);
    bool relayTaskGet(const std::string& batch, std::string& json_out, std::string& err);
    bool relayTaskItems(const std::string& batch, std::string& json_out);
    bool relayTaskDue(std::string& json_out);   // 待执行的逐设备行
    bool relayTaskPayload(const std::string& batch, std::string& json_out, long long& rev);
    bool relayTaskSetStatus(const std::string& batch, const std::string& status, long long finished_ms);
    bool relayTaskPauseStale(long long rev, int& n);   // 列表已变更：暂停快照过期的任务
    bool relayTaskSetWave(const std::string& batch, int wave, long long wave_done_ms);
    bool relayTaskReleaseWave(const std::string& batch, int wave, long long now_ms, std::string& err);
    bool relayTaskWaveStats(const std::string& batch, int wave, int& success, int& failed,
                            int& timeout, int& pending, int& active, int& total);
    bool relayTaskOverall(const std::string& batch, int& success, int& failed, int& timeout,
                          int& pending, int& active, int& total);
    bool relayTaskCancelPending(const std::string& batch, int& n);
    bool relayTaskRetryFailed(const std::string& batch, int& n, int& min_wave);
    bool relayItemMarkRunning(long long id, long long started_ms);




    // 系统运维条目的显示名称与备注（relay 侧元数据）；name/note 都为空时删除该行
    bool pluginMetaList(const std::string& devid, std::string& json_out);
    bool pluginMetaSet(const std::string& devid, const std::string& scope, const std::string& item_key,
                      const std::string& name, const std::string& note,
                      const std::string& by, long long now_ms, std::string& err);

    bool deviceList(std::vector<std::string>& out);

    // ---- 插件开放平台（开发者/元数据/版本状态/评论指标/推荐/字典）----
    bool pluginPlatformSeed(std::string& err);
    bool pluginTaxonomyJson(std::string& json_out);
    bool pluginTaxonomyUpsertType(const std::string& key, const std::string& name,
                                  const std::string& desc, int sort, int enabled, std::string& err);
    bool pluginTaxonomyUpsertCategory(const std::string& key, const std::string& type_key,
                                      const std::string& name, const std::string& desc, int sort,
                                      int enabled, std::string& err);
    bool pluginTagAliasAdd(const std::string& alias, const std::string& tag, std::string& err);
    bool pluginTagAliasDelete(const std::string& alias, std::string& err);
    bool pluginTagMerge(const std::string& from, const std::string& to, std::string& err);
    bool pluginTagAliasesJson(std::string& json_out);

    bool pluginDevList(const std::string& q, long long member_user_id, std::string& json_out);
    bool pluginDevCreate(const std::string& devkey, const std::string& name, const std::string& bio,
                         const std::string& contact, const std::string& homepage,
                         long long owner_user_id, long long& out_id, std::string& err);
    bool pluginDevGet(long long id, std::string& json_out, std::string& err);
    bool pluginDevGetByDevkey(const std::string& devkey, long long& out_id, std::string& err);
    bool pluginDevInfo(long long id, std::string& devkey, long long& owner_user_id, int& verified,
                       int& auto_publish, std::string& status, std::string& name, std::string& bio,
                       std::string& contact, std::string& homepage, std::string& err);
    bool pluginDevUpdate(long long id, const std::string& name, const std::string& bio,
                         const std::string& contact, const std::string& homepage,
                         const std::string& status, int verified, int auto_publish, std::string& err);
    bool pluginDevMemberRole(long long dev_id, long long user_id, std::string& role, std::string& err);
    bool pluginDevMembershipList(long long user_id, std::string& json_out);
    bool pluginDevAddMember(long long dev_id, long long user_id, const std::string& role,
                            std::string& err);
    bool pluginDevRemoveMember(long long dev_id, long long user_id, std::string& err);
    bool pluginDevOwnerCount(long long dev_id, int& n, std::string& err);

    bool pluginVersionState(const std::string& kind, const std::string& id, const std::string& version,
                            const std::string& arch, std::string& state);
    bool pluginVersionMaxPublished(const std::string& kind, const std::string& id, std::string& version);
    bool pluginVersionMaxPublishedChangelog(const std::string& kind, const std::string& id,
                                           std::string& changelog);
    bool pluginProfileOwner(const std::string& kind, const std::string& id, long long& developer_id,
                            bool& exists);
    bool pluginVersionBackfill(const std::string& kind, const std::string& id, const std::string& version,
                               const std::string& arch, const std::string& name,
                               const std::string& description, const std::string& changelog,
                               long long mtime_ms, long long size, const std::string& meta_json);
    bool pluginVersionSave(const std::string& kind, const std::string& id, const std::string& version,
                           const std::string& arch, const std::string& state,
                           const nlohmann::json& meta, const std::string& changelog,
                           const std::string& sha256, const std::string& pkg_sha256,
                           const std::string& signature, long long size, long long pkg_size,
                           long long submitted_by, long long developer_id, std::string& err,
                           long long ide_project_id = 0, long long ide_feedback_job_id = 0,
                           const std::string& ide_verification = {});
    bool pluginVersionSetState(const std::string& kind, const std::string& id,
                               const std::string& version, const std::string& arch,
                               const std::string& new_state, long long reviewer,
                               const std::string& reason, bool whole_plugin, int& changed,
                               std::string& err);
    bool pluginPlatformSnapshot(std::string& json_out);

    enum : int { kReviewImageCount = 6, kReviewImageBytes = 8 * 1024 * 1024, kReviewTotalBytes = 16 * 1024 * 1024 };
    struct ReviewImage {
        long long id = 0;
        std::string mime, bytes;
        int width = 0, height = 0;
        nlohmann::json annotations;
    };
    bool pluginReviewUpsert(const std::string& kind, const std::string& id, long long user_id,
                            const std::string& username, int score, const std::string& content,
                            const std::string& version, std::string& err, long long& review_id,
                            const std::vector<ReviewImage>* images);
    bool pluginReviewAttachmentGet(const std::string& kind, const std::string& id, long long review_id,
                                   long long attachment_id, long long viewer_user_id, bool moderate,
                                   bool history_access, std::string& mime, std::string& bytes);
    bool pluginReviewAttachmentSave(long long review_id, const std::string& kind, const std::string& id,
                                    long long user_id, const std::string& mime, int width, int height,
                                    const std::string& bytes, const nlohmann::json& annotations,
                                    long long& attachment_id, std::string& err);
    bool pluginFeedbackAnalysisSave(long long review_id, long long job_id, const std::string& model,
                                    const std::string& status, const nlohmann::json& input,
                                    const nlohmann::json& result, long long finished_ms,
                                    long long& analysis_id, std::string& err);
    bool pluginFeedbackAnalysisGet(long long review_id, long long analysis_id, nlohmann::json& out);
    bool pluginFeedbackEventAdd(long long review_id, long long job_id, const std::string& event_type,
                                long long actor_id, const nlohmann::json& detail, std::string& err);
    bool pluginFeedbackVersionEventAdd(const std::string& kind, const std::string& id,
                                       const std::string& version, const std::string& arch,
                                       const std::string& event_type, long long actor_id,
                                       const nlohmann::json& detail, std::string& err);
    bool pluginReviewAnalysisInput(const std::string& kind, const std::string& id, long long review_id,
                                   nlohmann::json& input, std::vector<ReviewImage>& images);
    bool pluginFeedbackConfirmationCreate(const std::string& kind, const std::string& id,
                                          long long review_id, long long attachment_id,
                                          long long analysis_id, long long project_id,
                                          long long user_id, const std::string& intent,
                                          const std::string& spec_sha256, long long& confirmation_id,
                                          nlohmann::json& out, std::string& err);
    bool pluginFeedbackConfirmationGet(long long confirmation_id, const std::string& kind,
                                       const std::string& id, long long review_id,
                                       long long project_id, const std::string& intent,
                                       const std::string& spec_sha256, nlohmann::json& out);
    bool pluginFeedbackHistory(const std::string& kind, const std::string& id, long long review_id,
                               bool moderate, nlohmann::json& out);
    bool pluginReviewDeleteMine(const std::string& kind, const std::string& id, long long user_id,
                                std::string& err);
    bool pluginReviewSetStatus(const std::string& kind, const std::string& id, long long review_id,
                               const std::string& status, std::string& err);
    bool pluginIdeFeedbackRelease(long long job_id, std::string& state);
    bool pluginIdeFeedbackReview(const std::string& kind, const std::string& id, long long review_id,
                                 nlohmann::json& review);
    bool pluginIdeFeedbackProjects(const std::string& kind, const std::string& id, long long owner,
                                   long long user, long long token, nlohmann::json& projects);
    bool pluginIdeSessionGet(long long project, long long user, long long token, const std::string& devid,
                             const std::string& agent, std::string& session);
    bool pluginIdeSessionSet(long long project, long long user, long long token, const std::string& devid,
                             const std::string& agent, const std::string& session);
    bool pluginReviewsList(const std::string& kind, const std::string& id, int page, int page_size,
                           bool include_hidden, long long viewer_user_id, std::string& json_out,
                           long long review_id = 0);
    bool pluginRecordMetric(const std::string& kind, const std::string& id, const std::string& event);

    bool pluginRecommendationsList(const std::string& slot, const std::string& kind, bool admin_view,
                                   std::string& json_out);
    bool pluginRecommendationActive(const std::string& slot, const std::string& kind, long long now_ms,
                                    std::string& json_out);
    bool pluginRecommendationAdd(const std::string& slot, const std::string& kind,
                                 const std::string& plugin_id, long long sort, long long start_ms,
                                 long long end_ms, const std::string& remark, long long created_by,
                                 long long& out_id, std::string& err);
    bool pluginRecommendationUpdate(long long id, long long sort, long long start_ms,
                                    long long end_ms, const std::string& remark, std::string& err);
    bool pluginRecommendationDelete(long long id, std::string& err);

    // 插件 IDE 项目（只存 spec_json）：列表/创建/读取/更新/删除。
    bool pluginIdeProjectList(const std::string& q, const std::string& kind, long long owner_user_id,
                              int page, int page_size, std::string& json_out);
    bool pluginIdeProjectGet(long long id, std::string& json_out, bool& found);
    bool pluginIdeProjectCreate(long long owner_user_id, const std::string& owner_username,
                                const std::string& kind, const std::string& plugin_id,
                                const std::string& project_name, const std::string& spec_json,
                                long long& out_id, std::string& err);
    bool pluginIdeProjectUpdate(long long id, const std::string& kind, const std::string& plugin_id,
                                const std::string& project_name, const std::string& spec_json,
                                std::string& err, bool from_pipeline = false);
    bool pluginIdeProjectDelete(long long id, std::string& err);
    // 插件 IDE 开发历史事件（按项目 seq 递增）：列表/详情/追加/计数，删除项目级联清理。
    bool pluginIdeEventList(long long project_id, int page, int page_size, bool order_asc,
                            std::string& json_out);
    bool pluginIdeEventGet(long long project_id, long long event_id, std::string& json_out,
                           bool& found);
    bool pluginIdeEventAppend(long long project_id, const std::string& actor,
                              const std::string& source, const std::string& kind,
                              const std::string& title, int step, const std::string& detail_json,
                              const std::string& snapshot_json, std::string& json_out,
                              std::string& err);
    bool pluginIdeEventCount(long long project_id, long long& out);
    bool pluginIdeMessageList(long long project_id, int page, int page_size, bool latest_first, std::string& json_out);
    bool pluginIdeMessageImages(long long project_id, long long message_id, long long actor_id,
                                const char* source, bool read_bytes, std::vector<ReviewImage>& images);
    bool pluginIdeMessageAppend(long long project_id, long long actor_id, const std::string& role,
                                const std::string& source, const std::string& kind,
                                const std::string& text, const nlohmann::json& meta,
                                const std::vector<ReviewImage>* images, std::string& json_out,
                                std::string& err);
    bool pluginIdeMessageAttachmentGet(long long project_id, long long message_id, long long attachment_id,
                                       long long viewer_user_id, bool manager, std::string& mime,
                                       std::string& bytes);
    // 插件 IDE 提示词库 / 运行记录 / 流水线作业。
    bool pluginIdePromptList(const std::string& stage, const std::string& status, int page,
                             int page_size, std::string& json_out);
    bool pluginIdePromptGet(long long id, std::string& json_out, bool& found);
    bool pluginIdePromptCreate(const std::string& stage, const std::string& name,
                               const std::string& content, const std::string& description,
                               const std::string& variables_json, const std::string& tags_json,
                               const std::string& source, long long parent_id,
                               const std::string& status, const std::string& actor,
                               long long& out_id, std::string& err);
    bool pluginIdePromptUpdate(long long id, bool set_content, const std::string& content,
                               bool set_name, const std::string& name, bool set_description,
                               const std::string& description, bool set_status,
                               const std::string& status, std::string& err);
    bool pluginIdePromptActivate(long long id, std::string& stage_out, std::string& err);
    bool pluginIdePromptPromotionCheck(long long id, std::string& err);
    bool pluginIdePromptDelete(long long id, std::string& err);
    bool pluginIdePromptEvaluationRecordInternal(long long prompt_id, const std::string& benchmark_id,
                                                 const std::string& report_json, const std::string& actor,
                                                 long long& out_id, std::string& err);
    bool pluginIdePromptEvaluations(long long prompt_id, int page, int page_size,
                                    std::string& json_out);
    bool pluginIdePromptActive(const std::string& stage, std::string& json_out, bool& found);
    bool pluginIdePromptRecordRun(long long prompt_id, const std::string& stage, long long project_id,
                                  const std::string& devid, const std::string& agent,
                                  const std::string& model, bool ok, const std::string& error,
                                  long long duration_ms, const std::string& notes,
                                  const std::string& actor, long long& run_id, std::string& err);
    bool pluginIdePromptRuns(const std::string& stage, long long project_id, int page,
                             int page_size, std::string& json_out);
    bool pluginIdeJobCreate(long long& project_id, long long owner_user_id,
                            const std::string& owner_username, const std::string& target_json,
                            const std::string& intent, const std::string& stages_json,
                            const std::string& state_json, long long& out_id, std::string& err);
    bool pluginIdeJobProgress(long long id, const std::string& status, const std::string& stage,
                              const std::string& result_json, const std::string& error,
                              long long finished_ms, const std::string& progress_json,
                              long long heartbeat_ms, const std::string& state_json, std::string& err);
    bool pluginIdeJobRequestCancel(long long id, bool& changed, std::string& err);
    bool pluginIdeJobGet(long long id, std::string& json_out, bool& found);
    bool pluginIdeJobRuntimeGet(long long id, std::string& json_out, bool& found);
    bool pluginIdeActiveIds(std::vector<long long>& ids);
    bool pluginIdeJobList(long long project_id, int page, int page_size, std::string& json_out);
    bool pluginIdeJobListAll(const std::string& status, const std::string& devid,
                             long long project_id, long long owner_user_id,
                             int page, int page_size, std::string& json_out);
    // 开发者发布令牌（purpose=plugin_publish）：成员账号签发，仅显示一次明文。
    bool pluginDevTokenCreate(long long dev_id, long long user_id, const std::string& name,
                              long long expires_at_ms, const std::string& by,
                              std::string& plain_out, std::string& json_out, std::string& err);
    // 删除某版本 DB 记录并重算档案/标签。
    bool pluginVersionDelete(const std::string& kind, const std::string& id, const std::string& version,
                             const std::string& arch, std::string& err);


    // 工具
    static std::string hashPassword(const std::string& pass, std::string& err);
    static bool verifyPassword(const std::string& pass, const std::string& stored);
    static std::string randomHex(int bytes);
    static std::string sha256Hex(const std::string& data);
    static long long nowMs();

    // sqlite3_profile 回调入口 + 快照
    void recordQuery(unsigned long long ns);
    void stats(DbStats& out) const;

private:
    bool putIdeRuntimeLocked(long long id, const std::string& state_json, std::string& err);
    bool exec(const char* sql, std::string& err);
    bool migrate(std::string& err);
    bool taskMigrateLegacy(std::string& err);   // 三张旧任务表 -> tasks/task_batches

    sqlite3*   db_ = nullptr;
    std::mutex mu_;
    std::string path_;
    std::atomic<unsigned long long> q_total_{0};
    std::atomic<unsigned long long> q_us_{0};
    std::atomic<unsigned long long> q_max_us_{0};
    std::atomic<unsigned long long> q_slow_{0};
};
