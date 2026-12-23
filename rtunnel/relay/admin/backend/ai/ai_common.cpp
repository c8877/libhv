// AI 助手公共部分：账号主体、密钥文件、模型配置读写、审计与权限快照。
#include "ai/ai_internal.hpp"

#include "common/logging.hpp"
#include "cpputil/hstring.h"

#include <cstdio>
#include <set>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using nlohmann::json;

std::string aiSubject(const AdminActor& a) {
    if (a.is_client && a.client_id > 0) return "c-" + std::to_string(a.client_id);
    if (a.id > 0) return "u-" + std::to_string(a.id);
    return std::string();
}

// 密钥文件与库同目录、按主体分文件：不进库，备份库不会带出密钥，
// 也不会被 --admin-file-dir 暴露给文件管理页
std::string aiKeyDir(const std::string& db_path) {
    std::string dir = db_path;
    size_t slash = dir.find_last_of('/');
    dir = (slash == std::string::npos) ? std::string(".") : dir.substr(0, slash);
    return dir + "/ai";
}

std::string aiKeyPath(const std::string& db_path, const std::string& subject) {
    return aiKeyDir(db_path) + "/" + subject + ".key";
}

// 目录不存在就建（0700），否则第一次写密钥会失败
bool ensureKeyDir(const std::string& dir) {
    if (dir.empty()) return false;
    if (mkdir(dir.c_str(), 0700) == 0) return true;
    return errno == EEXIST;
}

std::string readAiKey(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (f == nullptr) return std::string();
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return hv::trim(std::string(buf, n));
}

bool writeAiKey(const std::string& path, const std::string& key, std::string& err) {
    // 先写临时文件再 rename：避免写到一半留下空 key
    size_t slash = path.find_last_of('/');
    if (slash != std::string::npos && !ensureKeyDir(path.substr(0, slash))) {
        err = "无法创建密钥目录";
        return false;
    }
    std::string tmp = path + ".tmp";
    mode_t old = umask(0077);
    FILE* f = fopen(tmp.c_str(), "w");
    umask(old);
    if (f == nullptr) {
        err = "无法写入密钥文件";
        return false;
    }
    if (!key.empty()) fwrite(key.data(), 1, key.size(), f);
    fflush(f);
    fclose(f);
    chmod(tmp.c_str(), 0600);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        err = "无法替换密钥文件";
        return false;
    }
    return true;
}

bool aiCan(const AiActor& a, const char* key) {
    if (a.super) return true;
    return a.perms.count(key) > 0;
}

const ProviderDef kProviders[] = {
    {"deepseek", "DeepSeek", "https://api.deepseek.com/v1", "deepseek-chat",
     "官方直连；模型可填 deepseek-chat / deepseek-reasoner", "http", ""},
    {"moonshot", "Kimi（月之暗面）", "https://api.moonshot.cn/v1", "moonshot-v1-8k",
     "每月有免费额度，长文本便宜", "http", ""},
    {"openai", "OpenAI", "https://api.openai.com/v1", "gpt-4o-mini", "需要可访问 api.openai.com",
     "http", ""},
    {"qwen", "通义千问", "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen-plus",
     "阿里云百炼的 OpenAI 兼容地址", "http", ""},
    {"zhipu", "智谱 GLM", "https://open.bigmodel.cn/api/paas/v4", "glm-4-flash",
     "glm-4-flash 免费，适合日常问答", "http", ""},
    {"ollama", "本地 Ollama", "http://127.0.0.1:11434/v1", "qwen2.5:7b",
     "本机/内网跑模型，密钥随便填一个非空值", "http", ""},
    {"custom", "自定义 / 网关", "", "", "填完整的 .../v1 地址和模型名（如 deepseek-v4.1-flash）",
     "http", ""},
    {"cli-codebuddy", "CodeBuddy CLI（codebuddy-code）", "", "",
     "子进程调用本机 codebuddy-code --print 生成；不需要 API Key，可留空模型用 CLI 默认", "cli",
     "codebuddy-code"},
    {"cli-kimi", "Kimi CLI（kimi）", "", "",
     "子进程调用本机 kimi --prompt 生成；不需要 API Key，可留空模型用 CLI 默认", "cli", "kimi"},
    {"cli-deepseek", "DeepSeek Harness CLI", "", "",
     "子进程调用本机 deepseek-harness -p 生成；不需要 API Key", "cli", "deepseek-harness"},
    {"cli", "自定义 CLI", "", "",
     "endpoint 填可执行文件路径或命令名（PATH 里能找到），按 -p <prompt> 调用；可留空模型与 Key",
     "cli", ""},
    {"agent-plugin", "Agent 插件（设备端编程 CLI）", "", "",
     "经指定设备的 agent 插件执行编程 CLI（如 coding-agent 插件 run）；不用 API Key，可选填模型名",
     "agent", ""},
};

const ProviderDef* findProvider(const std::string& key) {
    for (const auto& p : kProviders)
        if (key == p.key) return &p;
    return nullptr;
}

json providerCatalog() {
    json arr = json::array();
    for (const auto& p : kProviders) {
        json o;
        o["key"] = p.key;
        o["label"] = p.label;
        o["endpoint"] = p.endpoint;
        o["model"] = p.model;
        o["hint"] = p.hint;
        o["kind"] = p.kind;
        o["command"] = p.command;
        o["requires_key"] = std::string(p.kind) == "http";
        arr.push_back(o);
    }
    return arr;
}



AiProfile loadAiProfile(AdminDb& db, const std::string& db_path, const std::string& subject) {
    AiProfile p;
    if (subject.empty()) return p;
    std::string js;
    if (!db.aiProfileGet(subject, js)) return p;
    json j = json::parse(js, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return p;
    p.saved = j.value("saved", false);
    p.provider = j.value("provider", std::string("deepseek"));
    p.endpoint = j.value("endpoint", std::string());
    p.model = j.value("model", std::string());
    p.key_hint = j.value("key_hint", std::string());
    p.key_updated_ms = j.value("key_updated_ms", (long long)0);
    if (j.contains("advanced") && j["advanced"].is_object()) {
        const json& adv = j["advanced"];
        p.insecure = adv.value("insecure", false);
        p.agent_devid = adv.value("agent_devid", std::string());
        p.agent_plugin = adv.value("agent_plugin", std::string());
        p.agent_op = adv.value("agent_op", std::string("run"));
        p.agent_write = adv.value("agent_write", true);
        if (p.agent_op.empty()) p.agent_op = "run";
    }

    const ProviderDef* def = findProvider(p.provider);
    if (def != nullptr && std::string(def->kind) == "agent") {
        p.is_agent = true;
        p.is_cli = false;
    }
    // CLI 提供方：endpoint 存可执行文件/命令覆盖，留空用服务商默认命令；不需要密钥
    if (def != nullptr && std::string(def->kind) == "cli") {
        p.is_cli = true;
        std::string cmd = hv::trim(p.endpoint);
        p.cli_command = cmd.empty() ? std::string(def->command) : cmd;
    }

    std::string kp = aiKeyPath(db_path, subject);
    p.key = readAiKey(kp);
    p.key_set = !p.key.empty();
    if (p.key_set && p.key_updated_ms == 0) {
        struct stat st;
        if (stat(kp.c_str(), &st) == 0) p.key_updated_ms = (long long)st.st_mtime * 1000;
    }
    return p;
}

// 密钥指纹：只留前 3 后 4，够本人确认是哪把，不至于泄露
std::string keyHint(const std::string& key) {
    if (key.size() <= 8) return std::string("已配置");
    return key.substr(0, 3) + "…" + key.substr(key.size() - 4);
}


// 对话跑在独立线程里，currentActorLabel() 在那里为空；审计必须显式带主体，
// 否则会写成一堆 anonymous，事后分不清是谁/哪个模型触发的。
void aiAudit(AuditLog& log, const std::string& actor, const std::string& action,
             const std::string& target_type, const std::string& target_id,
             const std::string& result, const std::string& detail, const std::string& op_id) {
    AuditEntry e;
    e.actor = actor.empty() ? "ai:assistant" : actor;
    e.action = action;
    e.target_type = target_type;
    e.target_id = target_id;
    e.result = result.empty() ? "ok" : result;
    e.detail = detail;
    e.op_id = op_id;
    log.writeEntry(e);
}

AiActor aiSnapshotIn(const AdminDeps& d) {
    AiActor a;
    AdminActor cur = currentActorSnapshot();
    a.is_client = cur.is_client;
    a.super = cur.super;
    a.all_devices = cur.all_devices;
    a.tenant_id = cur.tenant_id;
    a.devices = cur.devices;
    a.perms = cur.perms;
    a.label = currentActorLabel();
    if (a.label.empty()) a.label = "anonymous";
    return a;
}

std::string clampText(std::string s, size_t max_bytes) {
    if (s.size() > max_bytes) {
        size_t n = max_bytes;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
        s = s.substr(0, n) + "…";
    }
    return s;
}

// 字段 key 直接对应页面 v-model 上的名字，页面里有 argvText / usesPid 这种驼峰命名，
// 这里必须放行；否则这些字段会被静默丢掉——模型看不到、校验也不管，表现就是「AI 漏填」。
bool fieldKeyOk(const std::string& k) {
    if (k.empty() || k.size() > 40) return false;
    for (size_t i = 0; i < k.size(); ++i) {
        char c = k[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    }
    return true;
}
