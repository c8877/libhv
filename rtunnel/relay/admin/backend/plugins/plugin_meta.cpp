#include "plugins/plugin_meta.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

using nlohmann::json;

namespace pluginplatform {
namespace {

bool isAllDigits(const std::string& s) {
    if (s.empty()) return false;
    for (unsigned char c : s)
        if (!std::isdigit(c)) return false;
    return true;
}

bool isSemverCore(const std::string& c) {
    // MAJOR.MINOR.PATCH，每段纯数字（不允许前导零除非为 0）
    size_t a = c.find('.');
    if (a == std::string::npos) return false;
    size_t b = c.find('.', a + 1);
    if (b == std::string::npos || c.find('.', b + 1) != std::string::npos) return false;
    std::string p[3] = {c.substr(0, a), c.substr(a + 1, b - a - 1), c.substr(b + 1)};
    for (auto& x : p) {
        if (!isAllDigits(x)) return false;
        if (x.size() > 1 && x[0] == '0') return false;
    }
    return true;
}

bool cleanText(const std::string& s) {
    for (unsigned char c : s)
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') return false;
    return true;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

} // namespace

const std::vector<TypeSeed>& defaultTypes() {
    static const std::vector<TypeSeed> v = {
        {"ops", "运维管理", "服务、进程、文件、网络配置等设备/主机运维"},
        {"observability", "观测采集", "指标、日志、存储、网络等只读采集"},
        {"network", "网络诊断", "探测、扫描、连通性、链路与端口诊断"},
        {"security", "安全合规", "主机安全基线、账号/权限检查、合规项"},
        {"integration", "集成通道", "告警通知、外部系统对接、数据外送"},
        {"automation", "自动化", "巡检、作业、自愈动作、批量编排"},
        {"tool", "通用工具", "其他不归类的实用工具"},
    };
    return v;
}

const std::vector<CategorySeed>& defaultCategories() {
    static const std::vector<CategorySeed> v = {
        {"service", "ops", "服务管理"},
        {"process", "ops", "进程管理"},
        {"files", "ops", "文件管理"},
        {"system", "ops", "系统配置"},
        {"peripherals", "ops", "外设/总线"},
        {"metrics", "observability", "指标监控"},
        {"storage", "observability", "存储/目录统计"},
        {"log", "observability", "日志采集"},
        {"tcp", "network", "端口/连通探测"},
        {"dns", "network", "DNS 解析"},
        {"scan", "network", "网络扫描"},
        {"account", "security", "账号与权限检查"},
        {"alert", "integration", "告警通知"},
        {"http", "integration", "HTTP/Webhook 集成"},
        {"inspection", "automation", "巡检作业"},
        {"other", "tool", "其他"},
    };
    return v;
}

bool validState(const std::string& s) {
    return s == kStatePending || s == kStatePublished || s == kStateRejected ||
           s == kStateUnlisted || s == kStateDeprecated;
}

bool validStateIcon(const std::string& s) {
    (void)s;
    return true;
}

bool validDevkey(const std::string& s) {
    if (s.size() < 2 || s.size() > 24) return false;
    if (!(s[0] >= 'a' && s[0] <= 'z')) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    return true;
}

bool validSemver(const std::string& v) {
    if (v.empty() || v.size() > 40) return false;
    std::string core = v;
    size_t plus = v.find('+');
    if (plus != std::string::npos) {
        std::string build = v.substr(plus + 1);
        if (build.empty()) return false;
        for (char c : build)
            if (!(std::isalnum((unsigned char)c) || c == '-' || c == '.')) return false;
        core = v.substr(0, plus);
    }
    size_t dash = core.find('-');
    if (dash != std::string::npos) {
        std::string pre = core.substr(dash + 1);
        if (pre.empty()) return false;
        for (char c : pre)
            if (!(std::isalnum((unsigned char)c) || c == '-' || c == '.')) return false;
        core = core.substr(0, dash);
    }
    return isSemverCore(core);
}

int compareSemver(const std::string& a, const std::string& b) {
    auto coreOf = [](const std::string& v) {
        size_t end = v.find_first_of("-+");
        return end == std::string::npos ? v : v.substr(0, end);
    };
    auto preOf = [](const std::string& v) {
        size_t dash = v.find('-');
        if (dash == std::string::npos) return std::string();
        size_t plus = v.find('+', dash);
        return v.substr(dash + 1, plus == std::string::npos ? std::string::npos : plus - dash - 1);
    };
    auto parts = [](const std::string& core) {
        std::vector<std::string> out;
        size_t s = 0;
        while (s <= core.size()) {
            size_t d = core.find('.', s);
            out.push_back(core.substr(s, d == std::string::npos ? std::string::npos : d - s));
            if (d == std::string::npos) break;
            s = d + 1;
        }
        return out;
    };
    auto pa = parts(coreOf(a)), pb = parts(coreOf(b));
    for (size_t i = 0; i < 3; ++i) {
        long long x = i < pa.size() ? atoll(pa[i].c_str()) : 0;
        long long y = i < pb.size() ? atoll(pb[i].c_str()) : 0;
        if (x != y) return x < y ? -1 : 1;
    }
    std::string pra = preOf(a), prb = preOf(b);
    if (pra.empty() && prb.empty()) return 0;
    if (pra.empty()) return 1;   // 正式版 > 预发布
    if (prb.empty()) return -1;
    return pra < prb ? -1 : (pra > prb ? 1 : 0);
}

bool validUrl(const std::string& url) {
    if (url.size() > 300) return false;
    for (unsigned char c : url)
        if (c <= 0x20) return false;
    return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
}

bool normalizeTag(const std::string& raw, std::string& out) {
    std::string s = trim(raw);
    if (s.empty() || !cleanText(s)) return false;
    std::string o;
    bool prev_dash = false;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '_' || c == '-') {
            if (!o.empty() && !prev_dash) { o.push_back('-'); prev_dash = true; }
            ++i;
            continue;
        }
        if (c < 0x80) {
            if (!(std::isalnum(c) || c == '.')) return false;
            o.push_back((char)std::tolower(c));
            prev_dash = false;
            ++i;
            continue;
        }
        // 保留 UTF-8 多字节（中文等），拒绝控制符/孤立字节
        size_t len = (c >= 0xF0) ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 0));
        if (len == 0 || i + len > s.size()) return false;
        for (size_t k = 1; k < len; ++k)
            if (((unsigned char)s[i + k] & 0xC0) != 0x80) return false;
        o.append(s, i, len);
        prev_dash = false;
        i += len;
    }
    while (!o.empty() && o.back() == '-') o.pop_back();
    if (o.size() < 2 || o.size() > 20) return false;
    out = o;
    return true;
}

bool normalizeTagList(const json& arr, size_t max_n, json& out, std::string& err) {
    out = json::array();
    if (arr.is_null()) return true;
    if (!arr.is_array()) {
        err = "tags/keywords 必须是字符串数组";
        return false;
    }
    if (arr.size() > max_n) {
        err = "标签数量过多（最多 " + std::to_string(max_n) + " 个）";
        return false;
    }
    std::set<std::string> seen;
    for (auto& it : arr) {
        if (!it.is_string()) {
            err = "tags/keywords 必须是字符串数组";
            return false;
        }
        std::string norm;
        if (!normalizeTag(it.get<std::string>(), norm)) {
            err = "标签不合法（2-20 字符，允许小写字母/数字/中文/.-）: " + it.get<std::string>();
            return false;
        }
        if (seen.insert(norm).second) out.push_back(norm);
    }
    return true;
}

bool validateReadme(const std::string& doc, bool has_ops, std::string& err) {
    if (doc.empty()) {
        err = "README.md 不能为空";
        return false;
    }
    if (doc.size() > 256 * 1024) {
        err = "README.md 超过 256KB";
        return false;
    }
    bool title = false;
    int sections = 0;
    bool op_sec = false;
    size_t pos = 0;
    while (pos <= doc.size()) {
        size_t nl = doc.find('\n', pos);
        std::string line = doc.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("# ", 0) == 0) title = true;
        if (line.rfind("## ", 0) == 0) {
            sections++;
            std::string lower;
            for (char c : line) lower.push_back((char)std::tolower((unsigned char)c));
            if (lower.find("操作") != std::string::npos || lower.find("op") != std::string::npos)
                op_sec = true;
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    if (!title) {
        err = "README.md 缺少一级标题（# 插件名）";
        return false;
    }
    if (sections < 2) {
        err = "README.md 至少需要两个 ## 分节（功能/操作/权限等）";
        return false;
    }
    if (has_ops && !op_sec) {
        err = "README.md 缺少操作说明章节（## 操作 / ## op）";
        return false;
    }
    return true;
}

bool prepareMeta(json& mf, const Taxonomy& tax, bool require_changelog, std::string& err) {
    if (!mf.is_object()) {
        err = "plugin.json 必须是对象";
        return false;
    }
    int schema = 0;
    if (mf.contains("schema")) {
        if (mf["schema"].is_number_integer()) schema = mf["schema"].get<int>();
        else if (mf["schema"].is_string()) schema = atoi(mf["schema"].get<std::string>().c_str());
    }
    if (schema < 2) {
        err = "plugin.json 缺少 schema（平台要求 schema=2）";
        return false;
    }
    mf["schema"] = 2;
    auto getStr = [&](const char* k, std::string& out) {
        if (!mf.contains(k) || !mf[k].is_string()) return false;
        out = mf[k].get<std::string>();
        return true;
    };
    std::string id, kind, name, version, arch, description;
    if (!getStr("id", id) || id.empty()) { err = "plugin.json 缺少 id"; return false; }
    if (!getStr("kind", kind) || kind.empty()) { err = "plugin.json 缺少 kind"; return false; }
    if (!getStr("name", name) || name.empty()) { err = "plugin.json 缺少 name"; return false; }
    if (!getStr("version", version) || version.empty()) { err = "plugin.json 缺少 version"; return false; }
    if (!getStr("arch", arch) || arch.empty()) { err = "plugin.json 缺少 arch"; return false; }
    if (!getStr("description", description) || description.empty()) {
        err = "plugin.json 缺少 description";
        return false;
    }
    if (name.size() > 100 || description.size() > 500) {
        err = "name/description 过长（name<=100, description<=500）";
        return false;
    }
    if (!cleanText(name) || !cleanText(description)) {
        err = "name/description 含控制字符";
        return false;
    }
    if (!validSemver(version)) {
        err = "version 不符合 SemVer（MAJOR.MINOR.PATCH）: " + version;
        return false;
    }
    std::string publisher;
    if (!getStr("publisher", publisher) || publisher.empty()) {
        err = "plugin.json 缺少 publisher（开发者 devkey）";
        return false;
    }
    if (!validDevkey(publisher)) {
        err = "publisher 不是合法 devkey（2-24 位小写字母/数字/-）";
        return false;
    }
    std::string type, category;
    if (!getStr("type", type) || type.empty()) { err = "plugin.json 缺少 type（插件类型）"; return false; }
    if (!getStr("category", category) || category.empty()) {
        err = "plugin.json 缺少 category（功能分类）";
        return false;
    }
    bool type_ok = false;
    for (auto& t : tax.types)
        if (t == type) type_ok = true;
    if (!type_ok) {
        err = "未知的插件类型 type=" + type + "（需为平台字典中的类型）";
        return false;
    }
    auto cit = tax.cat_type.find(category);
    if (cit == tax.cat_type.end()) {
        err = "未知的功能分类 category=" + category;
        return false;
    }
    if (cit->second != type) {
        err = "功能分类 category=" + category + " 不属于类型 type=" + type + "（应为 " + cit->second + "）";
        return false;
    }
    std::string license;
    if (!getStr("license", license) || license.empty()) {
        err = "plugin.json 缺少 license";
        return false;
    }
    if (license.size() > 40 || !cleanText(license)) {
        err = "license 不合法";
        return false;
    }
    std::string host_min = "1.5.0";
    if (mf.contains("host_min")) {
        if (!mf["host_min"].is_string()) { err = "host_min 必须是字符串"; return false; }
        host_min = mf["host_min"].get<std::string>();
    }
    if (host_min.empty() || host_min.size() > 40) {
        err = "host_min 不合法";
        return false;
    }
    mf["host_min"] = host_min;
    if (mf.contains("homepage") && mf["homepage"].is_string() && !mf["homepage"].get<std::string>().empty()) {
        if (!validUrl(mf["homepage"].get<std::string>())) {
            err = "homepage 只允许 http:// 或 https:// 链接";
            return false;
        }
    }
    if (mf.contains("repository") && mf["repository"].is_string() && !mf["repository"].get<std::string>().empty()) {
        if (!validUrl(mf["repository"].get<std::string>())) {
            err = "repository 只允许 http:// 或 https:// 链接";
            return false;
        }
    }
    json tags, keywords;
    std::string nerr;
    if (!normalizeTagList(mf.value("tags", json::array()), 8, tags, nerr)) {
        err = "tags: " + nerr;
        return false;
    }
    if (!normalizeTagList(mf.value("keywords", json::array()), 16, keywords, nerr)) {
        err = "keywords: " + nerr;
        return false;
    }
    mf["tags"] = tags;
    mf["keywords"] = keywords;
    if (tags.dump().size() + keywords.dump().size() > 4000) {
        err = "tags/keywords 总长度超过 4000";
        return false;
    }
    std::string changelog;
    if (!getStr("changelog", changelog)) changelog.clear();
    if (changelog.size() > 2000) {
        err = "changelog 超过 2000 字";
        return false;
    }
    if (cleanText(changelog) == false) {
        err = "changelog 含控制字符";
        return false;
    }
    if (require_changelog && trim(changelog).empty()) {
        err = "plugin.json 缺少 changelog（新版本必须写明变更）";
        return false;
    }
    if (!mf.contains("default_enabled")) mf["default_enabled"] = false;
    return true;
}

} // namespace pluginplatform
