#include "plugins/plugin_ide_history.hpp"

#include <algorithm>
#include <set>
#include <vector>

namespace pluginide {
namespace {

const size_t kMaxChanges = 200;

std::string utf8Cut(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    size_t n = maxBytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
    return s.substr(0, n);
}

std::string previewStr(const nlohmann::json& v, size_t maxValue) {
    if (v.is_string()) {
        std::string s = v.get<std::string>();
        if (s.size() > maxValue) {
            size_t orig = s.size();
            s = utf8Cut(s, maxValue) + "…（" + std::to_string(orig) + " 字符）";
        }
        return s;
    }
    if (v.is_object() || v.is_array()) {
        std::string s = v.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        if (s.size() > maxValue) {
            size_t orig = s.size();
            s = utf8Cut(s, maxValue) + "…（" + std::to_string(orig) + " 字节）";
        }
        return s;
    }
    if (v.is_null()) return "null";
    return v.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

nlohmann::json previewValue(const nlohmann::json& v, size_t maxValue) {
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        if (s.size() > maxValue) return previewStr(v, maxValue);
        return v;
    }
    if (v.is_number() || v.is_boolean()) return v;
    return previewStr(v, maxValue);
}

bool arrayIdentity(const nlohmann::json& arr, std::string& keyOut) {
    if (!arr.is_array() || arr.empty()) return false;
    static const char* kKeys[] = {"id", "name", "key", "label"};
    for (const char* k : kKeys) {
        bool all = true;
        for (const auto& e : arr) {
            if (!e.is_object()) { all = false; break; }
            auto it = e.find(k);
            if (it == e.end() || !(it->is_string() || it->is_number())) { all = false; break; }
            std::string val = it->is_string() ? it->get<std::string>() : it->dump();
            if (val.empty()) { all = false; break; }
        }
        if (all) { keyOut = k; return true; }
    }
    return false;
}

std::string idOf(const nlohmann::json& obj, const std::string& key) {
    auto it = obj.find(key);
    if (it == obj.end()) return std::string();
    if (it->is_string()) return it->get<std::string>();
    return it->dump();
}

std::string joinPath(const std::string& base, const std::string& key) {
    if (base.empty()) return key;
    return base + "." + key;
}

std::string idxPath(const std::string& base, const std::string& key) {
    return base + "[" + key + "]";
}

void addChange(nlohmann::json& out, const std::string& path, const char* op,
               const nlohmann::json* before, const nlohmann::json* after, size_t maxValue) {
    if (out.size() >= kMaxChanges) return;
    nlohmann::json c{{"path", path}, {"op", op}};
    if (before) c["before"] = previewValue(*before, maxValue);
    if (after) c["after"] = previewValue(*after, maxValue);
    out.push_back(std::move(c));
}

void diffRec(const nlohmann::json& before, const nlohmann::json& after,
             const std::string& path, size_t maxValue, nlohmann::json& out) {
    if (out.size() >= kMaxChanges) return;
    if (before.is_object() && after.is_object()) {
        std::set<std::string> keys;
        for (auto it = before.begin(); it != before.end(); ++it) keys.insert(it.key());
        for (auto it = after.begin(); it != after.end(); ++it) keys.insert(it.key());
        for (const auto& k : keys) {
            auto ib = before.find(k);
            auto ia = after.find(k);
            std::string p = joinPath(path, k);
            if (ib == before.end()) addChange(out, p, "add", nullptr, &ia.value(), maxValue);
            else if (ia == after.end()) addChange(out, p, "remove", &ib.value(), nullptr, maxValue);
            else diffRec(ib.value(), ia.value(), p, maxValue, out);
        }
        return;
    }
    if (before.is_array() && after.is_array()) {
        std::string bk, ak;
        bool ident = arrayIdentity(before, bk) && arrayIdentity(after, ak) && bk == ak;
        if (ident) {
            std::set<std::string> matched;
            for (size_t i = 0; i < before.size(); ++i) {
                std::string id = idOf(before[i], bk);
                auto it = std::find_if(after.begin(), after.end(),
                                       [&](const nlohmann::json& e) { return idOf(e, ak) == id; });
                if (it == after.end()) {
                    addChange(out, idxPath(path, id), "remove", &before[i], nullptr, maxValue);
                } else {
                    matched.insert(id);
                    diffRec(before[i], *it, idxPath(path, id), maxValue, out);
                }
            }
            for (size_t i = 0; i < after.size(); ++i) {
                std::string id = idOf(after[i], ak);
                if (matched.count(id)) continue;
                addChange(out, idxPath(path, id), "add", nullptr, &after[i], maxValue);
            }
            return;
        }
        size_t n = std::max(before.size(), after.size());
        for (size_t i = 0; i < n; ++i) {
            std::string p = idxPath(path, std::to_string(i));
            if (i >= before.size()) addChange(out, p, "add", nullptr, &after[i], maxValue);
            else if (i >= after.size()) addChange(out, p, "remove", &before[i], nullptr, maxValue);
            else diffRec(before[i], after[i], p, maxValue, out);
        }
        return;
    }
    if (before == after) return;
    addChange(out, path.empty() ? std::string("$") : path, "set", &before, &after, maxValue);
}

} // namespace

nlohmann::json diffJson(const nlohmann::json& before, const nlohmann::json& after, size_t maxValue) {
    nlohmann::json out = nlohmann::json::array();
    if (!before.is_object() && !before.is_array() && before.is_null()) return out;
    diffRec(before, after, std::string(), maxValue, out);
    return out;
}

std::string autoTitle(const nlohmann::json& diff) {
    if (!diff.is_array() || diff.empty()) return "无变化";
    std::vector<std::string> prim;
    auto pathStr = [](const nlohmann::json& c) { return c.value("path", std::string()); };
    auto opStr = [](const nlohmann::json& c) { return c.value("op", std::string()); };
    auto suffixId = [](const std::string& p, const std::string& needle) -> std::string {
        size_t pos = p.rfind(needle);
        if (pos == std::string::npos) return std::string();
        size_t start = pos + needle.size();
        if (start >= p.size() || p.back() != ']') return std::string();
        if (p.find('.', start) != std::string::npos) return std::string();
        std::string id = p.substr(start, p.size() - start - 1);
        if (id.empty() || id.find('[') != std::string::npos) return std::string();
        return id;
    };
    struct Rule { const char* needle; const char* addLabel; const char* delLabel; };
    static const Rule kRules[] = {
        {"ops[", "新增操作 ", "删除操作 "},
        {".cards[", "新增卡片 ", "删除卡片 "},
        {"ui.cards[", "新增卡片 ", "删除卡片 "},
        {".nav[", "新增页签 ", "删除页签 "},
        {".columns[", "新增列 ", "删除列 "},
        {".fields[", "新增字段 ", "删除字段 "},
        {".actions[", "新增动作 ", "删除动作 "},
        {".items[", "新增展示项 ", "删除展示项 "},
        {".presets[", "新增预设 ", "删除预设 "},
        {".params[", "新增参数 ", "删除参数 "},
        {".returns[", "新增返回字段 ", "删除返回字段 "},
    };
    for (const auto& c : diff) {
        if (!c.is_object()) continue;
        std::string p = pathStr(c);
        std::string op = opStr(c);
        if (op != "add" && op != "remove") continue;
        bool added = op == "add";
        bool hit = false;
        for (const auto& r : kRules) {
            std::string id = suffixId(p, r.needle);
            if (!id.empty()) {
                prim.push_back(std::string(added ? r.addLabel : r.delLabel) + id);
                hit = true;
                break;
            }
        }
        if (!hit && p == "source") prim.push_back(added ? "填写实现源码" : "清空实现源码");
    }
    std::vector<std::string> uniq;
    for (const auto& s : prim) {
        if (std::find(uniq.begin(), uniq.end(), s) == uniq.end()) uniq.push_back(s);
    }
    if (!uniq.empty()) {
        std::string t = uniq[0];
        if (uniq.size() > 1) t += " 等 " + std::to_string(uniq.size()) + " 项";
        if (diff.size() > 1) t += "（共 " + std::to_string(diff.size()) + " 处改动）";
        return t;
    }
    std::vector<std::string> secs;
    for (const auto& c : diff) {
        if (!c.is_object()) continue;
        std::string p = pathStr(c);
        size_t cut = p.find_first_of(".[");
        std::string top = cut == std::string::npos ? p : p.substr(0, cut);
        std::string label = "表单";
        if (top == "plugin") label = "元数据";
        else if (top == "requirements") label = "需求";
        else if (top == "ops") label = "操作";
        else if (top == "capabilities") label = "能力";
        else if (top == "ui") label = "界面";
        else if (top == "source") label = "实现源码";
        else if (top == "verification") label = "验证";
        if (std::find(secs.begin(), secs.end(), label) == secs.end()) secs.push_back(label);
    }
    std::string t = "编辑表单：";
    for (size_t i = 0; i < secs.size() && i < 4; ++i) {
        if (i) t += "、";
        t += secs[i];
    }
    t += "（" + std::to_string(diff.size()) + " 处）";
    return t;
}

} // namespace pluginide
