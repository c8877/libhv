// 填表提示词库：把「表单 → 字段定义 + 提示词」放进 DB，页面只报 form_key。
//
// 为什么放 DB 而不是每个页面写死：同一个能力（按 URL/表单 id 取提示词）要覆盖几十张表单，
// 放代码里意味着每加一张表都要改后端、重新发版；放库里，新增/调优只是一行数据，
// 而且提示词可以按现场经验改，不用等发版。内置条目在 kFormSeeds 里，启动时补齐（不覆盖改动）。
#include "ai/ai_internal.hpp"

#include "core/api_reply.hpp"
#include "common/logging.hpp"

#include <mutex>
#include <sqlite3.h>
#include <string>

using nlohmann::json;

namespace {

struct FormSeed {
    const char* key;
    const char* page;
    const char* action;
    const char* route;
    const char* title;
    const char* prompt;
    const char* fields;
    const char* chips;
};

// fields 里的 key 必须和页面 v-model 上的字段名一致，apply 时按 key 直接写回表单。
// prompt 只写这张表独有的约束；通用规则（只输出 JSON、只能用给定 key）在 ai_assist 里。
const FormSeed kFormSeeds[] = {
    {
        "sysop.addr.add_addr",
        "sysop.addr", "add_addr", "#/agents/:devid",
        "网络 · 添加地址",
        R"TXT(给一个已在用的接口追加地址，不改默认路由、不改 DHCP。
- ifname 只能取自 context.interfaces 里已有的接口名，不要虚构。
- cidr 优先用该接口已有网段里的空闲地址，必须避开 context.neighbors、该接口现有 addresses 和网段网关。
- 这里不给网关和 DNS：它们属于「地址配置」表单，追加地址只加 IP。)TXT",
        R"TXT([{"key":"ifname","label":"接口","type":"text","hint":"context.interfaces 里的接口名","required":true},{"key":"cidr","label":"地址/前缀","type":"cidr","hint":"如 192.168.1.20/24","required":true}])TXT",
        R"TXT(["加到 eth0 同网段","用现有接口的网段给个空闲地址"])TXT",
    },
    {
        "sysop.network.net_static",
        "sysop.network", "net_static", "#/agents/:devid",
        "网络 · 静态地址",
        R"TXT(改的是设备正在使用的接口的持久配置，可能切断管理通道。
- cidr 必须与该接口现有网段一致，避开 context.neighbors、现有 addresses 和网段网关。
- gateway 只在设备还没有默认路由（context.default_routes 为空）或用户明确要换默认路由时给；
  否则留空，避免抢掉另一条链路的默认路由。
- dns 优先沿用 context.nameservers；要换就换公共 DNS，最多两个。
- 若该接口承载管理通道（其地址与当前访问来源同网段），不要建议 rollback=0。)TXT",
        R"TXT([{"key":"cidr","label":"地址/前缀","type":"cidr","hint":"CIDR，如 192.168.1.20/24","required":true},{"key":"gateway","label":"网关","type":"ip","hint":"可留空"},{"key":"dns","label":"DNS","type":"dns","hint":"多个用空格分隔"},{"key":"rollback","label":"回滚窗口","type":"int","hint":"0-900 秒，0 表示不回滚"}])TXT",
        R"TXT(["同网段找个没被占用的地址","按现有配置补全网关和 DNS","避开 DHCP 池"])TXT",
    },
    {
        "sysop.network.net_dhcp",
        "sysop.network", "net_dhcp", "#/agents/:devid",
        "网络 · 改为 DHCP",
        R"TXT(接口改为 DHCP，地址由上游分配，这张表只有回滚窗口可填。
- 若该接口承载管理通道（地址或默认路由指向它），建议 120-300 秒。
- 否则可以建议 0（不回滚）。
- 在 summary 里说明地址将由上游下发，避免用户以为填的值会生效。)TXT",
        R"TXT([{"key":"rollback","label":"回滚窗口","type":"int","hint":"0-900 秒"}])TXT",
        R"TXT(["管理通道，窗口给长一点","不是管理通道，可以关掉回滚"])TXT",
    },
    {
        "sysop.network.route_add",
        "sysop.network", "route_add", "#/agents/:devid",
        "网络 · 添加路由",
        R"TXT(添加的是临时路由，重启后失效。
- dst 是网段或 default；直连网段（与某接口地址同网段）不要给 via。
- dev 必须是 context.interfaces 里的接口名。
- dst=default 且已有默认路由时，必须在 warnings 里说明会替换现有默认路由；via 要落在 dev 的网段内。
- metric 可留空，只有同目标存在两条路由时才给具体值。)TXT",
        R"TXT([{"key":"dst","label":"目标","type":"text","hint":"default 或 10.0.0.0/8","required":true},{"key":"via","label":"网关","type":"ip","hint":"直连路由可留空"},{"key":"dev","label":"出口接口","type":"text","hint":"如 eth0"},{"key":"metric","label":"metric","type":"int","hint":"可留空"}])TXT",
        R"TXT(["加一条到 10.0.0.0/8 的内网路由","默认路由指到 eth1 的网关"])TXT",
    },
    {
        "sysop.network.iface_rename",
        "sysop.network", "iface_rename", "#/agents/:devid",
        "网络 · 接口改名",
        R"TXT(重命名接口会影响依赖旧名字的防火墙、DHCP、路由和脚本。
- name 最长 15 字符，只能用小写字母、数字、- 和 _，不能与 context.interfaces 里其它接口重名。
- 优先给能表达用途的名字（lan0/wan0/dmz0），不要大写、空格或中文。
- 必须在 warnings 里提示：依赖旧名的配置要同步改，接口启用状态下改名可能失败。)TXT",
        R"TXT([{"key":"ifname","label":"原接口","type":"text","hint":"如 eth0","required":true},{"key":"name","label":"新名称","type":"text","hint":"最长 15 字符","required":true}])TXT",
        R"TXT(["按用途改名，如 lan0","把 eth1 改成 wan0"])TXT",
    },
    {
        "sysop.core.core_pattern",
        "sysop.core", "core_pattern", "#/agents/:devid",
        "崩溃转储设置",
        R"TXT(只在用户明确要改崩溃转储位置时给值。
- pattern 保留 %e（进程名）和 %p（pid），便于区分。
- 以 | 开头表示交给管道程序，必须写完整可执行路径，且只能建议 context 里确认存在的程序；不确定就不要用管道形式。
- 不要建议写到 /tmp 或会被 tmpfs 清理的位置。
- usesPid=true 只在内核较老、pattern 里没有 %p 时才有必要。)TXT",
        R"TXT([{"key":"pattern","label":"core_pattern","type":"text","hint":"如 core.%e.%p","required":true},{"key":"usesPid","label":"core_uses_pid","type":"bool","hint":"true/false"}])TXT",
        R"TXT(["写本地 core 文件","交给 systemd-coredump"])TXT",
    },
    {
        "sysop.rlimit.rlimit_set",
        "sysop.rlimit", "rlimit_set", "#/agents/:devid",
        "资源限制",
        R"TXT(只对目标进程当前实例生效，重启后恢复。
- 值只能是数字或 unlimited；soft 不能大于 hard。
- 提高 hard 需要 CAP_SYS_RESOURCE；没有 root 时只能降不能升，这种情况写进 warnings。
- 没有明确需求时优先把 soft 提到 hard，而不是两个都给 unlimited。)TXT",
        R"TXT([{"key":"soft","label":"软限制","type":"text","hint":"数字或 unlimited"},{"key":"hard","label":"硬限制","type":"text","hint":"数字或 unlimited"}])TXT",
        R"TXT(["软限制提到硬限制","两个都给 unlimited"])TXT",
    },
    {
        "sysop.fw.fw_add",
        "sysop.fw", "fw_add", "#/agents/:devid",
        "防火墙 · 添加规则",
        R"TXT(添加一条防火墙规则，chain 必须取自 context.chains 里的 id（形如 table/chain）。
- spec 使用该后端的原生语法；只给最小必要的匹配和动作，不要建议 flush、删除整链或全量放行。
- 放行规则必须带来源限制（-s / ip saddr）；管理端口不要对 0.0.0.0/0 开放。
- 如果规则会切断当前管理通道（默认策略改 drop 且没放行 ssh/管理端口），写进 warnings。)TXT",
        R"TXT([{"key":"chain","label":"链","type":"text","hint":"context.chains 里的 id","required":true},{"key":"spec","label":"规则","type":"text","hint":"后端原生语法","required":true}])TXT",
        R"TXT(["放行 22 端口","只允许 192.168.1.0/24 访问管理端口"])TXT",
    },
    {
        "sysop.diag.diag_cmd",
        "sysop.diag", "diag_cmd", "#/agents/:devid",
        "系统诊断 · 选命令",
        R"TXT(用户说不清该怎么查，你要选一个诊断命令并补参数。
- cmd 只能从 context.commands 里的 id 里选，不要编造命令。
- host 只在命令需要目标时给（ping/dns/tcp 探测），用 context 里出现过的地址或用户提到的地址。
- ifname 只在按接口取数时给，必须是 context.interfaces 里的接口名。
- lines 按信息量给 100-500，不要给极端值。
- summary 用一句话说清「先看什么、什么算正常」。)TXT",
        R"TXT([{"key":"cmd","label":"项目","type":"text","hint":"context.commands 里的 id","required":true},{"key":"host","label":"目标","type":"text","hint":"IP 或域名"},{"key":"ifname","label":"接口","type":"text","hint":"如 eth0"},{"key":"lines","label":"行数","type":"int","hint":"10-2000"}])TXT",
        R"TXT(["设备上不了外网，该看什么","DNS 解析慢","某个端口连不上"])TXT",
    },
    {
        "sysop.diag.strace",
        "sysop.diag", "strace", "#/agents/:devid",
        "进程诊断 · strace",
        R"TXT(跟踪指定进程的系统调用，开销随调用量上升。
- pid 必须是 context.processes 里真实存在的进程号，不要猜。
- seconds 控制在 1-10；lines 200-400 足够定位。
- filter 用逗号分隔的 syscall 名（如 openat,connect,read），只在与问题相关时给；不确定就留空。
- 目标进程 CPU 很高或是关键服务时，在 warnings 里提示跟踪本身有开销。)TXT",
        R"TXT([{"key":"pid","label":"PID","type":"int","hint":"context.processes 里的 pid"},{"key":"seconds","label":"持续","type":"int","hint":"1-20 秒"},{"key":"lines","label":"行数","type":"int","hint":"20-800"},{"key":"filter","label":"syscall","type":"text","hint":"逗号分隔，留空=全部"}])TXT",
        R"TXT(["跟文件打开失败","看网络相关调用"])TXT",
    },
    {
        "certs.manual.issue",
        "certs.manual", "issue", "#/certs",
        "证书 · 签发",
        R"TXT(签发一张证书。
- cn 与用途匹配：设备证书用 devid，服务端证书用访问用的域名；不要放空格或中文。
- days 默认 365；内网自用最长 3650；要兼容 iOS/macOS 时不超过 825。
- key_type 默认 ec（曲线 P-256）；只有对端明确不支持 ECDSA 时才用 rsa。
- rsa 时 key_bits 用 2048 或 4096，不要给 1024。
- SAN 不在这几个字段里，需在页面上手工确认：用 IP 访问就必须有 IP SAN。)TXT",
        R"TXT([{"key":"cn","label":"CN（主题名）","type":"text","hint":"devid 或域名","required":true},{"key":"days","label":"有效期","type":"int","hint":"天，365 / 825 / 3650"},{"key":"key_type","label":"密钥算法","type":"enum","hint":"ec 或 rsa"},{"key":"key_bits","label":"密钥长度","type":"int","hint":"rsa 用 2048/4096"}])TXT",
        R"TXT(["给这台设备签一张一年的证书","内网服务，兼容老设备用 RSA"])TXT",
    },
};

const FormSeed* findSeed(const std::string& key) {
    for (const auto& s : kFormSeeds)
        if (key == s.key) return &s;
    return nullptr;
}

const char* kSelectCols =
    "SELECT form_key,page,action,route,title,prompt,fields,chips,enabled,builtin,updated_by,updated_ms"
    " FROM ai_form_prompts";

json rowJson(sqlite3_stmt* st) {
    auto text = [&](int i) {
        const unsigned char* p = sqlite3_column_text(st, i);
        return std::string(p ? (const char*)p : "");
    };
    json j;
    j["form_key"] = text(0);
    j["page"] = text(1);
    j["action"] = text(2);
    j["route"] = text(3);
    j["title"] = text(4);
    j["prompt"] = text(5);
    j["fields"] = json::parse(text(6), nullptr, false);
    if (!j["fields"].is_array()) j["fields"] = json::array();
    j["chips"] = json::parse(text(7), nullptr, false);
    if (!j["chips"].is_array()) j["chips"] = json::array();
    j["enabled"] = sqlite3_column_int(st, 8) != 0;
    j["builtin"] = sqlite3_column_int(st, 9) != 0;
    j["updated_by"] = text(10);
    j["updated_ms"] = (long long)sqlite3_column_int64(st, 11);
    j["has_builtin"] = findSeed(j["form_key"].get<std::string>()) != nullptr;
    return j;
}

bool keyOk(const std::string& k) {
    if (k.empty() || k.size() > 96) return false;
    for (char c : k) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')
            continue;
        return false;
    }
    return true;
}

std::string clampText(std::string s, size_t max_bytes) {
    if (s.size() > max_bytes) {
        size_t n = max_bytes;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
        s = s.substr(0, n) + "…";
    }
    return s;
}

// fields/chips 收窄成合法 JSON 数组；非法就给空数组，不写坏数据进库
json normArray(const json& in, size_t max_items) {
    if (!in.is_array()) return json::array();
    json out = json::array();
    for (auto& x : in) {
        if (out.size() >= max_items) break;
        out.push_back(x);
    }
    return out;
}

void sendRows(const HttpContextPtr& ctx, const json& rows) {
    json resp;
    resp["ok"] = true;
    resp["rows"] = rows;
    ctx->send(resp.dump(-1, ' ', false, json::error_handler_t::replace));
}

}  // namespace

// 启动时补齐内置条目：已有行（包括用户改过的）不动
bool AdminDb::aiFormSeed(std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "INSERT OR IGNORE INTO ai_form_prompts"
        "(form_key,page,action,route,title,prompt,fields,chips,enabled,builtin,updated_by,updated_ms)"
        " VALUES(?,?,?,?,?,?,?,?,1,1,'builtin',0)";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    for (const auto& s : kFormSeeds) {
        sqlite3_bind_text(st, 1, s.key, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, s.page, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 3, s.action, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 4, s.route, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 5, s.title, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 6, s.prompt, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 7, s.fields, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 8, s.chips, -1, SQLITE_STATIC);
        if (sqlite3_step(st) != SQLITE_DONE) {
            err = sqlite3_errmsg(db_);
            sqlite3_finalize(st);
            return false;
        }
        sqlite3_reset(st);
        sqlite3_clear_bindings(st);
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::aiFormList(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "SELECT f.form_key,f.page,f.action,f.route,f.title,f.prompt,f.fields,f.chips,"
        "f.enabled,f.builtin,f.updated_by,f.updated_ms,"
        " (SELECT COUNT(*) FROM ai_assist_log l WHERE l.form_key=f.form_key AND l.created_ms>=?),"
        " (SELECT COUNT(*) FROM ai_assist_log l WHERE l.form_key=f.form_key AND l.adopted_ms>0"
        "  AND l.created_ms>=?),"
        " (SELECT COUNT(*) FROM ai_assist_log l WHERE l.form_key=f.form_key AND l.checked_ms>0"
        "  AND l.created_ms>=?),"
        " (SELECT COUNT(*) FROM ai_assist_log l WHERE l.form_key=f.form_key AND l.checked_ms>0"
        "  AND l.changed<>'' AND l.created_ms>=?)"
        " FROM ai_form_prompts f ORDER BY f.page,f.action,f.form_key";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    const long long since = AdminDb::nowMs() - 30LL * 24 * 3600 * 1000;
    sqlite3_bind_int64(st, 1, since);
    sqlite3_bind_int64(st, 2, since);
    sqlite3_bind_int64(st, 3, since);
    sqlite3_bind_int64(st, 4, since);
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j = rowJson(st);
        j["assist_count"] = sqlite3_column_int64(st, 12);
        j["adopt_count"] = sqlite3_column_int64(st, 13);
        j["submit_count"] = sqlite3_column_int64(st, 14);
        j["edited_count"] = sqlite3_column_int64(st, 15);
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::aiFormGet(const std::string& form_key, std::string& json_out) {
    if (form_key.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    std::string sql = std::string(kSelectCols) + " WHERE form_key=?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    bool found = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        json_out = rowJson(st).dump();
        found = true;
    }
    sqlite3_finalize(st);
    return found;
}

bool AdminDb::aiFormUpsert(const std::string& form_key, const std::string& page,
                           const std::string& action, const std::string& route,
                           const std::string& title, const std::string& prompt,
                           const std::string& fields_json, const std::string& chips_json,
                           bool enabled, bool builtin, const std::string& who, std::string& err) {
    if (!keyOk(form_key)) {
        err = "form_key 只能是 a-z 0-9 . _ -，长度 1-96";
        return false;
    }
    // 先留上一版：改坏了能看出改之前是什么
    {
        std::string prev;
        if (aiFormGet(form_key, prev)) {
            json pj = json::parse(prev, nullptr, false);
            if (pj.is_object())
                aiFormVersionAdd(form_key, pj.value("title", std::string()),
                                 pj.value("prompt", std::string()), pj["fields"].dump(),
                                 pj["chips"].dump(), pj.value("enabled", true),
                                 pj.value("updated_by", std::string("builtin")));
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "INSERT INTO ai_form_prompts(form_key,page,action,route,title,prompt,fields,chips,"
        "enabled,builtin,updated_by,updated_ms) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)"
        " ON CONFLICT(form_key) DO UPDATE SET page=excluded.page,action=excluded.action,"
        "route=excluded.route,title=excluded.title,prompt=excluded.prompt,"
        "fields=excluded.fields,chips=excluded.chips,enabled=excluded.enabled,"
        "builtin=excluded.builtin,updated_by=excluded.updated_by,updated_ms=excluded.updated_ms";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, page.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, action.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, route.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, prompt.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 7, fields_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 8, chips_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 9, enabled ? 1 : 0);
    sqlite3_bind_int(st, 10, builtin ? 1 : 0);
    sqlite3_bind_text(st, 11, who.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 12, AdminDb::nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (!ok) err = sqlite3_errmsg(db_);
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::aiFormDelete(const std::string& form_key) {
    if (form_key.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM ai_form_prompts WHERE form_key=?", -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

// ---------------------------------------------------------------- 供 /ai/assist 取提示词

json aiFormResolve(AdminDb& db, const std::string& form_key) {
    if (!keyOk(form_key)) return json::object();
    std::string out;
    if (!db.aiFormGet(form_key, out)) return json::object();
    json j = json::parse(out, nullptr, false);
    return j.is_object() ? j : json::object();
}

// ---------------------------------------------------------------- handler

void handleAiForms(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string out;
    if (!d.db->aiFormList(out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取提示词库失败");
        return;
    }
    json arr = json::parse(out, nullptr, false);
    sendRows(ctx, arr.is_array() ? arr : json::array());
}

void handleAiFormGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string key = ctx->param("key");
    json row = aiFormResolve(*d.db, key);
    if (row.empty()) {
        apiNotFound(ctx, "没有这个表单的提示词");
        return;
    }
    json resp;
    resp["ok"] = true;
    resp["data"] = row;
    ctx->send(resp.dump(-1, ' ', false, json::error_handler_t::replace));
}

void handleAiFormPut(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string who = currentActorLabel();
    if (who.empty()) who = actor.username.empty() ? "anonymous" : actor.username;
    std::string key = clampText(ctx->param("key"), 96);
    if (!keyOk(key)) {
        apiBad(ctx, "form_key 只能是 a-z 0-9 . _ -");
        return;
    }
    json req = reqBodyObj(ctx);
    json fields = normArray(req.contains("fields") ? req["fields"] : json::array(), 16);
    json chips = normArray(req.contains("chips") ? req["chips"] : json::array(), 6);
    for (auto& f : fields) {
        if (!f.is_object() || !keyOk(f.value("key", std::string()))) {
            apiBad(ctx, "fields 里每项都要有合法的 key");
            return;
        }
    }

    std::string page = clampText(reqStr(req, "page"), 48);
    std::string action = clampText(reqStr(req, "action"), 32);
    std::string route = clampText(reqStr(req, "route"), 96);
    std::string title = clampText(reqStr(req, "title"), 48);
    std::string prompt = clampText(reqStr(req, "prompt"), 4000);

    std::string err;
    bool builtin = false;
    if (!d.db->aiFormUpsert(key, page, action, route, title, prompt, fields.dump(), chips.dump(),
                            reqBool(req, "enabled", true), builtin, who, err)) {
        apiBad(ctx, err.empty() ? "保存失败" : err);
        return;
    }
    aiAudit(*d.audit, "ai:assistant|" + who, "ai.form.save", "ai_form", key, "ok",
            "fields=" + std::to_string(fields.size()), std::string());
    apiOk(ctx);
}

// 恢复内置：把代码里的默认值写回去；代码里没有的（自定义 key）直接删除
void handleAiFormReset(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string who = currentActorLabel();
    if (who.empty()) who = actor.username.empty() ? "anonymous" : actor.username;
    std::string key = clampText(ctx->param("key"), 96);
    const FormSeed* s = findSeed(key);
    std::string err;
    if (s) {
        if (!d.db->aiFormUpsert(s->key, s->page, s->action, s->route, s->title, s->prompt,
                                s->fields, s->chips, true, true, who, err)) {
            apiBad(ctx, err.empty() ? "恢复失败" : err);
            return;
        }
    } else if (!d.db->aiFormDelete(key)) {
        apiBad(ctx, "删除失败");
        return;
    }
    aiAudit(*d.audit, "ai:assistant|" + who, "ai.form.reset", "ai_form", key, "ok",
            s ? "restore builtin" : "delete custom", std::string());
    apiOk(ctx);
}

// ---------------------------------------------------------------- 改动历史 / 采纳记录

bool AdminDb::aiFormVersionAdd(const std::string& form_key, const std::string& title,
                               const std::string& prompt, const std::string& fields_json,
                               const std::string& chips_json, bool enabled, const std::string& who) {
    if (form_key.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO ai_form_versions(form_key,title,prompt,fields,chips,enabled,saved_by,saved_ms)"
            " VALUES(?,?,?,?,?,?,?,?)", -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, prompt.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, fields_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, chips_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 6, enabled ? 1 : 0);
    sqlite3_bind_text(st, 7, who.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 8, AdminDb::nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) return false;
    // 只留最近 10 版，别让历史无限长
    sqlite3_stmt* del = nullptr;
    if (sqlite3_prepare_v2(db_,
            "DELETE FROM ai_form_versions WHERE form_key=? AND id NOT IN"
            " (SELECT id FROM ai_form_versions WHERE form_key=? ORDER BY id DESC LIMIT 10)",
            -1, &del, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(del, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(del, 2, form_key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(del);
        sqlite3_finalize(del);
    }
    return true;
}

bool AdminDb::aiFormVersionList(const std::string& form_key, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT id,form_key,title,prompt,fields,chips,enabled,saved_by,saved_ms"
            " FROM ai_form_versions WHERE form_key=? ORDER BY id DESC LIMIT 10", -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        auto text = [&](int i) {
            const unsigned char* p = sqlite3_column_text(st, i);
            return std::string(p ? (const char*)p : "");
        };
        json j;
        j["id"] = (long long)sqlite3_column_int64(st, 0);
        j["form_key"] = text(1);
        j["title"] = text(2);
        j["prompt"] = text(3);
        j["fields"] = json::parse(text(4), nullptr, false);
        if (!j["fields"].is_array()) j["fields"] = json::array();
        j["chips"] = json::parse(text(5), nullptr, false);
        if (!j["chips"].is_array()) j["chips"] = json::array();
        j["enabled"] = sqlite3_column_int(st, 6) != 0;
        j["saved_by"] = text(7);
        j["saved_ms"] = (long long)sqlite3_column_int64(st, 8);
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::aiFormVersionGet(long long id, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT id,form_key,title,prompt,fields,chips,enabled,saved_by,saved_ms"
            " FROM ai_form_versions WHERE id=?", -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bool found = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        auto text = [&](int i) {
            const unsigned char* p = sqlite3_column_text(st, i);
            return std::string(p ? (const char*)p : "");
        };
        json j;
        j["id"] = (long long)sqlite3_column_int64(st, 0);
        j["form_key"] = text(1);
        j["title"] = text(2);
        j["prompt"] = text(3);
        j["fields"] = json::parse(text(4), nullptr, false);
        if (!j["fields"].is_array()) j["fields"] = json::array();
        j["chips"] = json::parse(text(5), nullptr, false);
        if (!j["chips"].is_array()) j["chips"] = json::array();
        j["enabled"] = sqlite3_column_int(st, 6) != 0;
        j["saved_by"] = text(7);
        j["saved_ms"] = (long long)sqlite3_column_int64(st, 8);
        json_out = j.dump();
        found = true;
    }
    sqlite3_finalize(st);
    return found;
}

bool AdminDb::aiAssistLogAdd(const std::string& form_key, const std::string& subject,
                             const std::string& fields_json, const std::string& risk,
                             long long& out_id) {
    std::lock_guard<std::mutex> lk(mu_);
    // 顺手清 30 天前的记录：这张表只用来算采纳率，不需要长期留存
    sqlite3_stmt* del = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM ai_assist_log WHERE created_ms<?", -1, &del, nullptr) ==
        SQLITE_OK) {
        sqlite3_bind_int64(del, 1, AdminDb::nowMs() - 30LL * 24 * 3600 * 1000);
        sqlite3_step(del);
        sqlite3_finalize(del);
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO ai_assist_log(form_key,subject,fields,risk,created_ms,adopted_ms)"
            " VALUES(?,?,?,?,?,0)", -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, form_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, subject.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, fields_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, risk.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 5, AdminDb::nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (ok) out_id = sqlite3_last_insert_rowid(db_);
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::aiAssistEdited(long long id, const std::string& changed_json) {
    if (id <= 0) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // 同一份建议只回执一次，重复提交不重复计数
    if (sqlite3_prepare_v2(db_,
            "UPDATE ai_assist_log SET checked_ms=?,changed=? WHERE id=? AND checked_ms=0", -1, &st,
            nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, AdminDb::nowMs());
    sqlite3_bind_text(st, 2, changed_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::aiAssistAdopt(long long id, const std::string& subject) {
    if (id <= 0) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // 只记第一次采纳，重复点不重复计数
    if (sqlite3_prepare_v2(db_,
            "UPDATE ai_assist_log SET adopted_ms=? WHERE id=? AND adopted_ms=0", -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, AdminDb::nowMs());
    sqlite3_bind_int64(st, 2, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    (void)subject;
    return ok;
}

void handleAiFormVersions(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string key = clampText(ctx->param("key"), 96);
    if (!keyOk(key)) {
        apiBad(ctx, "form_key 不合法");
        return;
    }
    std::string out;
    if (!d.db->aiFormVersionList(key, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取改动历史失败");
        return;
    }
    json arr = json::parse(out, nullptr, false);
    sendRows(ctx, arr.is_array() ? arr : json::array());
}

// 把某一版写回当前提示词；历史本身不动（回滚也可再回滚）
void handleAiFormRestore(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string who = currentActorLabel();
    if (who.empty()) who = actor.username.empty() ? "anonymous" : actor.username;
    std::string key = clampText(ctx->param("key"), 96);
    long long vid = atoll(ctx->param("id").c_str());
    if (!keyOk(key) || vid <= 0) {
        apiBad(ctx, "参数不合法");
        return;
    }
    std::string out;
    if (!d.db->aiFormVersionGet(vid, out)) {
        apiNotFound(ctx, "没有这一版");
        return;
    }
    json v = json::parse(out, nullptr, false);
    if (!v.is_object() || v.value("form_key", std::string()) != key) {
        apiBad(ctx, "这一版不属于该表单");
        return;
    }
    // page/action/route 不随提示词改动，取当前行；表不存在时按 form_key 兜底
    json cur = aiFormResolve(*d.db, key);
    std::string page = cur.value("page", std::string());
    std::string action = cur.value("action", std::string());
    std::string route = cur.value("route", std::string());
    if (page.empty() && key.find('.') != std::string::npos) {
        page = key.substr(0, key.rfind('.'));
        action = key.substr(key.rfind('.') + 1);
    }
    std::string err;
    if (!d.db->aiFormUpsert(key, page, action, route, v.value("title", std::string()),
                            v.value("prompt", std::string()), v["fields"].dump(),
                            v["chips"].dump(), v.value("enabled", true), false, who, err)) {
        apiBad(ctx, err.empty() ? "回滚失败" : err);
        return;
    }
    aiAudit(*d.audit, "ai:assistant|" + who, "ai.form.restore", "ai_form", key, "ok",
            "version=" + std::to_string(vid), std::string());
    apiOk(ctx);
}

// 提交回执：用户点提交时，把这次提交里与建议不同的字段报上来（只记 key 不记值）
void handleAiAssistEdited(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    json req = reqBodyObj(ctx);
    long long id = reqInt(req, "id");
    if (id <= 0) {
        apiBad(ctx, "缺少建议 id");
        return;
    }
    json changed = json::array();
    if (req.contains("changed") && req["changed"].is_array()) {
        for (auto& k : req["changed"]) {
            if (!k.is_string()) continue;
            std::string s = clampText(k.get<std::string>(), 64);
            if (!s.empty() && changed.size() < 32) changed.push_back(s);
        }
    }
    if (!d.db->aiAssistEdited(id, changed.dump())) {
        apiBad(ctx, "记录失败");
        return;
    }
    (void)actor;
    apiOk(ctx);
}

// 采纳回执：前端点了「填入」才记，采纳率 = adopt / assist
void handleAiAssistAdopt(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    json req = reqBodyObj(ctx);
    long long id = reqInt(req, "id");
    if (id <= 0) {
        apiBad(ctx, "缺少建议 id");
        return;
    }
    std::string who = currentActorLabel();
    if (who.empty()) who = actor.username.empty() ? "anonymous" : actor.username;
    if (!d.db->aiAssistAdopt(id, who)) {
        apiBad(ctx, "记录失败");
        return;
    }
    apiOk(ctx);
}
