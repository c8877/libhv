// 插件 IDE：宿主目录、表单规格校验/功能建模、文档与模板源码生成。
#include "plugins/plugin_ide.hpp"
#include "plugins/plugin_repo.hpp"

#include "cpputil/json.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;

namespace pluginide {
namespace {

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

std::string cleanText(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') continue;
        if (c == '\r') continue;
        out.push_back((char)c);
    }
    return trim(out);
}

size_t utf8Length(const std::string& s) {
    return std::count_if(s.begin(), s.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; });
}

bool strField(const json& obj, const char* key, std::string& out) {
    if (!obj.is_object()) return false;
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return false;
    out = it->get<std::string>();
    return true;
}

std::string jstr(const json& obj, const char* key, const std::string& def = std::string()) {
    std::string s;
    return strField(obj, key, s) ? s : def;
}

bool jbool(const json& obj, const char* key, bool def = false) {
    if (!obj.is_object()) return def;
    auto it = obj.find(key);
    if (it == obj.end()) return def;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number()) return it->get<double>() != 0;
    return def;
}

int jint(const json& obj, const char* key, int def = 0) {
    if (!obj.is_object()) return def;
    auto it = obj.find(key);
    if (it == obj.end()) return def;
    if (it->is_number_integer()) return (int)it->get<long long>();
    if (it->is_number_unsigned()) return (int)it->get<unsigned long long>();
    if (it->is_number_float()) return (int)it->get<double>();
    if (it->is_string()) return atoi(it->get<std::string>().c_str());
    return def;
}

std::string jdump(const json& j, int indent = -1) {
    return j.dump(indent, ' ', false, json::error_handler_t::replace);
}

std::string lowerAscii(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool validOpName(const std::string& s) {
    if (s.empty() || s.size() > 40) return false;
    if (!(s[0] >= 'a' && s[0] <= 'z')) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

bool validCardId(const std::string& s) {
    if (s.empty() || s.size() > 40) return false;
    if (!(s[0] >= 'a' && s[0] <= 'z')) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    return true;
}

bool validFieldKey(const std::string& s) {
    if (s.empty() || s.size() > 40) return false;
    if (!(s[0] >= 'a' && s[0] <= 'z')) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.')) return false;
    return true;
}

bool scalarValue(const json& v) {
    return v.is_string() || v.is_number() || v.is_boolean() || v.is_null();
}

std::string mdCell(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '|') out += "\\|";
        else if (c == '\n' || c == '\r') out += "<br>";
        else out.push_back(c);
    }
    return out.empty() ? "-" : out;
}

std::string opNamesText(const std::vector<std::string>& names) {
    std::string s;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i) s += "、";
        s += names[i];
    }
    return s;
}

std::string cppEscaped(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\x%02x", c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
        }
    }
    return out;
}

// 优先用自定义 raw string 保留 JSON 可读性；正文含结束分隔符时退化为转义字面量。
std::string cppStringLiteral(const std::string& s) {
    const std::string tag = "RTIDE";
    if (s.find(")" + tag + "\"") == std::string::npos)
        return "R\"" + tag + "(\n" + s + "\n)" + tag + "\"";
    std::string out = "\"";
    for (size_t i = 0; i < s.size(); i += 400) {
        if (i) out += "\" \"";
        out += cppEscaped(s.substr(i, 400));
    }
    out += "\"";
    return out;
}

struct OpInfo {
    std::string name;
    std::string title;
    std::string desc;
    bool write = false;
    int timeout_ms = 9000;
    OpInfo() = default;
    OpInfo(const std::string& n, const std::string& t, const std::string& d, bool w, int tm)
        : name(n), title(t), desc(d), write(w), timeout_ms(tm) {}
};

void normalizeStringList(const json& raw, const char* key, int max_items, int max_len,
                         json& out, std::string& err, const std::string& label) {
    out = json::array();
    if (!raw.is_object() || !raw.contains(key) || raw[key].is_null()) return;
    if (!raw[key].is_array()) {
        err = label + " 必须是字符串数组";
        return;
    }
    if ((int)raw[key].size() > max_items) {
        err = label + " 最多 " + std::to_string(max_items) + " 项";
        return;
    }
    for (const auto& v : raw[key]) {
        if (!v.is_string()) {
            err = label + " 每项必须是字符串";
            return;
        }
        std::string s = cleanText(v.get<std::string>());
        if (s.empty()) continue;
        if ((int)s.size() > max_len) {
            err = label + " 单项最多 " + std::to_string(max_len) + " 字";
            return;
        }
        out.push_back(s);
    }
}

bool normalizeOps(const json& raw, json& out, std::vector<OpInfo>& ops, std::string& err) {
    if (!raw.is_array()) {
        err = "ops 必须是数组";
        return false;
    }
    if (raw.empty()) {
        err = "至少需要 1 个操作（ops），例如 list_items";
        return false;
    }
    if (raw.size() > 20) {
        err = "操作最多 20 个";
        return false;
    }
    out = json::array();
    std::set<std::string> names;
    const std::vector<std::string> types = {"string", "number", "boolean", "select", "array", "object"};
    for (size_t i = 0; i < raw.size(); ++i) {
        const json& r = raw[i];
        std::string tag = "第 " + std::to_string(i + 1) + " 个操作";
        if (!r.is_object()) {
            err = tag + " 必须是对象";
            return false;
        }
        std::string name = trim(jstr(r, "name"));
        if (!validOpName(name)) {
            err = tag + " 的 name 不合法（小写字母开头，a-z0-9_，最多 40 位）";
            return false;
        }
        if (names.count(name)) {
            err = "操作名重复: " + name;
            return false;
        }
        names.insert(name);
        std::string title = cleanText(jstr(r, "title", name));
        if (title.empty()) title = name;
        if (utf8Length(title) > 80) {
            err = "操作 " + name + " 的 title 最多 80 字";
            return false;
        }
        std::string desc = cleanText(jstr(r, "description"));
        if (utf8Length(desc) > 500) {
            err = "操作 " + name + " 的 description 最多 500 字";
            return false;
        }
        int timeout_ms = jint(r, "timeout_ms", 9000);
        if (timeout_ms == 0) timeout_ms = 9000;
        if (timeout_ms < 100 || timeout_ms > 120000) {
            err = "操作 " + name + " 的 timeout_ms 需在 100-120000 之间";
            return false;
        }
        bool write = jbool(r, "write", false);
        json params = json::array();
        std::set<std::string> pnames;
        if (r.contains("params") && !r["params"].is_null()) {
            if (!r["params"].is_array()) {
                err = "操作 " + name + " 的 params 必须是数组";
                return false;
            }
            if (r["params"].size() > 20) {
                err = "操作 " + name + " 最多 20 个参数";
                return false;
            }
            for (size_t k = 0; k < r["params"].size(); ++k) {
                const json& p = r["params"][k];
                if (!p.is_object()) {
                    err = "操作 " + name + " 的参数项必须是对象";
                    return false;
                }
                std::string pn = trim(jstr(p, "name"));
                if (!validFieldKey(pn)) {
                    err = "操作 " + name + " 的参数名不合法: " + pn;
                    return false;
                }
                if (pnames.count(pn)) {
                    err = "操作 " + name + " 参数名重复: " + pn;
                    return false;
                }
                pnames.insert(pn);
                std::string pt = lowerAscii(trim(jstr(p, "type", "string")));
                if (std::find(types.begin(), types.end(), pt) == types.end()) {
                    err = "操作 " + name + " 参数 " + pn + " 类型不支持: " + pt;
                    return false;
                }
                std::string pdesc = cleanText(jstr(p, "desc", jstr(p, "description")));
                if (utf8Length(pdesc) > 200) {
                    err = "操作 " + name + " 参数 " + pn + " 说明最多 200 字";
                    return false;
                }
                json np = json{{"name", pn}, {"type", pt}, {"required", jbool(p, "required", false)},
                               {"desc", pdesc}};
                if (p.contains("default")) {
                    if (!scalarValue(p["default"])) {
                        err = "操作 " + name + " 参数 " + pn + " 的 default 只能是字符串/数字/布尔";
                        return false;
                    }
                    np["default"] = p["default"];
                }
                if (pt == "select" && p.contains("options") && p["options"].is_array()) {
                    json opts = json::array();
                    for (const auto& o : p["options"]) {
                        if (!o.is_object()) continue;
                        json no = json{{"label", cleanText(jstr(o, "label"))}, {"value", jstr(o, "value")}};
                        if (no["label"].get<std::string>().empty()) no["label"] = jstr(o, "value");
                        if (!jstr(o, "value").empty()) opts.push_back(no);
                    }
                    if (!opts.empty()) np["options"] = opts;
                }
                params.push_back(np);
            }
        }
        json returns = json::array();
        if (r.contains("returns") && !r["returns"].is_null()) {
            if (!r["returns"].is_array()) {
                err = "操作 " + name + " 的 returns 必须是数组";
                return false;
            }
            if (r["returns"].size() > 20) {
                err = "操作 " + name + " 最多 20 个返回字段";
                return false;
            }
            for (const auto& ret : r["returns"]) {
                if (!ret.is_object()) {
                    err = "操作 " + name + " 的返回项必须是对象";
                    return false;
                }
                std::string rk = trim(jstr(ret, "key"));
                if (!validFieldKey(rk)) {
                    err = "操作 " + name + " 的返回字段名不合法: " + rk;
                    return false;
                }
                std::string rt = lowerAscii(trim(jstr(ret, "type", "string")));
                if (std::find(types.begin(), types.end(), rt) == types.end()) {
                    err = "操作 " + name + " 返回字段 " + rk + " 类型不支持: " + rt;
                    return false;
                }
                std::string rdesc = cleanText(jstr(ret, "desc", jstr(ret, "description")));
                if (utf8Length(rdesc) > 200) {
                    err = "操作 " + name + " 返回字段 " + rk + " 说明最多 200 字";
                    return false;
                }
                returns.push_back(json{{"key", rk}, {"type", rt}, {"desc", rdesc}});
            }
        }
        out.push_back(json{{"name", name}, {"title", title}, {"description", desc},
                           {"write", write}, {"timeout_ms", timeout_ms},
                           {"params", params}, {"returns", returns}});
        ops.push_back(OpInfo{name, title, desc, write, timeout_ms});
    }
    return true;
}

bool normalizeFields(const json& raw, const std::string& tag, json& out, std::string& err) {
    out = json::array();
    if (raw.is_null()) return true;
    if (!raw.is_array()) {
        err = tag + " 必须是数组";
        return false;
    }
    if (raw.size() > 30) {
        err = tag + " 最多 30 项";
        return false;
    }
    std::set<std::string> keys;
    for (const auto& f : raw) {
        if (!f.is_object()) {
            err = tag + " 每项必须是对象";
            return false;
        }
        std::string key = trim(jstr(f, "key"));
        if (!validFieldKey(key)) {
            err = tag + " 的 key 不合法: " + key;
            return false;
        }
        if (keys.count(key)) {
            err = tag + " key 重复: " + key;
            return false;
        }
        keys.insert(key);
        std::string label = cleanText(jstr(f, "label", key));
        if (label.empty()) label = key;
        if (label.size() > 80) {
            err = tag + " 字段 " + key + " 的 label 最多 80 字";
            return false;
        }
        std::string type = lowerAscii(trim(jstr(f, "type", "text")));
        static const std::vector<std::string> ftypes = {
            "text", "textarea", "number", "switch", "select", "radio", "checkbox", "date", "time"};
        if (std::find(ftypes.begin(), ftypes.end(), type) == ftypes.end()) type = "text";
        json nf = json{{"key", key}, {"label", label}, {"type", type},
                       {"required", jbool(f, "required", false)}};
        std::string ph = cleanText(jstr(f, "placeholder"));
        std::string hint = cleanText(jstr(f, "hint"));
        if (ph.size() > 200 || hint.size() > 200) {
            err = tag + " 字段 " + key + " 的 placeholder/hint 最多 200 字";
            return false;
        }
        if (!ph.empty()) nf["placeholder"] = ph;
        if (!hint.empty()) nf["hint"] = hint;
        if (f.contains("default") && scalarValue(f["default"])) nf["default"] = f["default"];
        if (f.contains("min") && f["min"].is_number()) nf["min"] = f["min"];
        if (f.contains("max") && f["max"].is_number()) nf["max"] = f["max"];
        if (type == "select" || type == "radio") {
            if (f.contains("options") && f["options"].is_array()) {
                json opts = json::array();
                for (const auto& o : f["options"]) {
                    if (!o.is_object()) continue;
                    std::string val = jstr(o, "value");
                    if (val.empty()) continue;
                    std::string lab = cleanText(jstr(o, "label", val));
                    opts.push_back(json{{"label", lab.empty() ? val : lab}, {"value", val}});
                }
                if (!opts.empty()) nf["options"] = opts;
            }
        }
        out.push_back(nf);
    }
    return true;
}

bool normalizeColumns(const json& raw, const std::string& tag, json& out, std::string& err) {
    out = json::array();
    if (!raw.is_array() || raw.empty()) {
        err = tag + " 至少需要 1 列";
        return false;
    }
    if (raw.size() > 20) {
        err = tag + " 最多 20 列";
        return false;
    }
    for (const auto& c : raw) {
        if (!c.is_object()) {
            err = tag + " 每列必须是对象";
            return false;
        }
        std::string key = trim(jstr(c, "key"));
        if (key.empty() || key.size() > 60) {
            err = tag + " 列 key 不合法";
            return false;
        }
        std::string label = cleanText(jstr(c, "label", key));
        if (label.empty()) label = key;
        if (label.size() > 80) {
            err = tag + " 列 " + key + " 的 label 最多 80 字";
            return false;
        }
        json nc = json{{"key", key}, {"label", label}};
        int width = jint(c, "width", 0);
        int min_width = jint(c, "min_width", 0);
        if (width > 0) nc["width"] = std::min(width, 600);
        if (min_width > 0) nc["min_width"] = std::min(min_width, 600);
        std::string fmt = trim(jstr(c, "format"));
        static const std::vector<std::string> fmts = {"mono", "tag", "bytes", "kbytes", "duration",
                                                       "bool", "percent", "progress", "ms", "time"};
        if (!fmt.empty() && std::find(fmts.begin(), fmts.end(), fmt) != fmts.end()) nc["format"] = fmt;
        if (c.contains("warn_at") && c["warn_at"].is_number()) {
            int w = jint(c, "warn_at", -1);
            if (w >= 0 && w <= 100) nc["warn_at"] = w;
        }
        if (c.contains("danger_at") && c["danger_at"].is_number()) {
            int d = jint(c, "danger_at", -1);
            if (d >= 0 && d <= 100) nc["danger_at"] = d;
        }
        std::string align = lowerAscii(trim(jstr(c, "align")));
        if (align == "left" || align == "center" || align == "right") nc["align"] = align;
        if (jbool(c, "sortable", false)) nc["sortable"] = true;
        if (jbool(c, "phone_hide", false)) nc["phone_hide"] = true;
        if (c.contains("phone_width") && c["phone_width"].is_number()) {
            int pw = jint(c, "phone_width", 0);
            if (pw > 0) nc["phone_width"] = std::min(pw, 400);
        }
        if (jbool(c, "filler", false)) nc["filler"] = true;
        out.push_back(nc);
    }
    return true;
}

bool normalizeCard(const json& rc, const std::string& tag, const json& ops,
                   const std::map<std::string, const json*>& op_map, std::set<std::string>& ids,
                   json& nc, std::string& err) {
    (void)ops;
    if (!rc.is_object()) {
        err = tag + " 必须是对象";
        return false;
    }
    std::string id = trim(jstr(rc, "id"));
    if (!validCardId(id)) {
        err = tag + " 的 id 不合法（小写字母开头，a-z0-9-，最多 40 位）";
        return false;
    }
    if (ids.count(id)) {
        err = "卡片 id 重复: " + id;
        return false;
    }
    ids.insert(id);
    std::string type = lowerAscii(trim(jstr(rc, "type", "table")));
    static const std::vector<std::string> ctypes = {"kv", "form", "table", "text", "actions", "fs", "console"};
    if (std::find(ctypes.begin(), ctypes.end(), type) == ctypes.end()) {
        err = tag + " 类型不支持: " + type + "（支持 kv/form/table/text/actions/fs/console）";
        return false;
    }
    std::string title = cleanText(jstr(rc, "title", id));
    if (title.empty()) title = id;
    if (title.size() > 80) {
        err = tag + " 的 title 最多 80 字";
        return false;
    }
    std::string sub = cleanText(jstr(rc, "sub"));
    if (sub.size() > 300) {
        err = tag + " 的 sub 最多 300 字";
        return false;
    }
    int span = jint(rc, "span", 2);
    if (span != 1 && span != 2) span = 2;
    int refresh_ms = jint(rc, "refresh_ms", 0);
    if (refresh_ms < 0 || (refresh_ms > 0 && (refresh_ms < 1000 || refresh_ms > 60000))) {
        err = tag + " 的 refresh_ms 只能是 0（不轮询）或 1000-60000";
        return false;
    }
    nc = json{{"id", id}, {"type", type}, {"title", title}, {"span", span},
              {"refresh_ms", refresh_ms}};
    if (!sub.empty()) nc["sub"] = sub;
    std::string region = lowerAscii(trim(jstr(rc, "region")));
    if (region == "main" || region == "top" || region == "side" || region == "bar") nc["region"] = region;
    if (jbool(rc, "no_refresh", false)) nc["no_refresh"] = true;
    if (rc.contains("load_params") && rc["load_params"].is_object()) nc["load_params"] = rc["load_params"];
    if (rc.contains("params") && rc["params"].is_object()) nc["params"] = rc["params"];
    auto checkOp = [&](const std::string& opn, const char* fld) -> bool {
        if (opn.empty()) return true;
        if (!op_map.count(opn)) {
            err = tag + " 的 " + fld + " 引用了不存在的操作: " + opn;
            return false;
        }
        return true;
    };
    auto autoResultMeta = [&](const std::string& opn) {
        json meta = json::array();
        auto it = op_map.find(opn);
        if (it == op_map.end()) return meta;
        const json& rets = (*it->second)["returns"];
        if (rets.is_array()) {
            for (const auto& r : rets)
                meta.push_back(json{{"label", jstr(r, "key")}, {"key", jstr(r, "key")}});
        }
        return meta;
    };
    auto normResultMeta = [&](const json& rmeta_raw, const std::string& opn) {
        json rmeta = autoResultMeta(opn);
        if (rmeta_raw.is_array()) {
            json nm = json::array();
            for (const auto& m : rmeta_raw) {
                if (!m.is_object()) continue;
                std::string k = jstr(m, "key");
                if (k.empty()) continue;
                json item = json{{"label", cleanText(jstr(m, "label", k))}, {"key", k}};
                if (!jstr(m, "format").empty()) item["format"] = jstr(m, "format");
                nm.push_back(item);
            }
            rmeta = nm;
        }
        return rmeta;
    };
    if (type == "kv") {
        std::string load = trim(jstr(rc, "load"));
        if (load.empty()) {
            err = tag + "（kv）需要绑定 load 操作";
            return false;
        }
        if (!checkOp(load, "load")) return false;
        nc["load"] = load;
        int cols = jint(rc, "columns", 2);
        if (cols < 1 || cols > 4) cols = 2;
        nc["columns"] = cols;
        if (rc.contains("label_width") && rc["label_width"].is_number()) {
            int lw = jint(rc, "label_width", 0);
            if (lw >= 40 && lw <= 300) nc["label_width"] = lw;
        }
        json items = json::array();
        const json& ritems = rc.contains("items") ? rc["items"] : json::array();
        if (!ritems.is_array() || ritems.empty()) {
            err = tag + "（kv）至少需要 1 个展示项 items";
            return false;
        }
        if (ritems.size() > 30) {
            err = tag + "（kv）最多 30 个展示项";
            return false;
        }
        for (const auto& it : ritems) {
            if (!it.is_object()) continue;
            std::string key = trim(jstr(it, "key"));
            if (key.empty()) {
                err = tag + "（kv）展示项缺少 key";
                return false;
            }
            std::string label = cleanText(jstr(it, "label", key));
            json ni = json{{"label", label.empty() ? key : label}, {"key", key}};
            std::string fmt = trim(jstr(it, "format"));
            static const std::vector<std::string> fmts = {"mono", "tag", "bytes", "kbytes",
                                                           "duration", "bool", "percent", "progress"};
            if (!fmt.empty() && std::find(fmts.begin(), fmts.end(), fmt) != fmts.end())
                ni["format"] = fmt;
            items.push_back(ni);
        }
        if (items.empty()) {
            err = tag + "（kv）至少需要 1 个展示项 items";
            return false;
        }
        nc["items"] = items;
    } else if (type == "form") {
        std::string submit = trim(jstr(rc, "submit"));
        if (submit.empty()) {
            err = tag + "（form）需要绑定 submit 操作";
            return false;
        }
        if (!checkOp(submit, "submit")) return false;
        nc["submit"] = submit;
        std::string display = lowerAscii(trim(jstr(rc, "display")));
        if (display == "drawer" || display == "inline") nc["display"] = display;
        std::string submit_text = cleanText(jstr(rc, "submit_text", "执行"));
        if (submit_text.empty()) submit_text = "执行";
        if (submit_text.size() > 30) submit_text = submit_text.substr(0, 30);
        nc["submit_text"] = submit_text;
        json fields;
        if (!normalizeFields(rc.contains("fields") ? rc["fields"] : json::array(),
                             tag + "（form）的 fields", fields, err))
            return false;
        if (fields.empty()) {
            err = tag + "（form）至少需要 1 个字段 fields";
            return false;
        }
        nc["fields"] = fields;
        nc["show_result"] = jbool(rc, "show_result", true);
        std::string result_title = cleanText(jstr(rc, "result_title", "执行结果"));
        if (result_title.empty()) result_title = "执行结果";
        if (result_title.size() > 60) result_title = result_title.substr(0, 60);
        nc["result_title"] = result_title;
        nc["result_meta"] = normResultMeta(rc.contains("result_meta") ? rc["result_meta"] : json(),
                                           submit);
        std::string confirm = cleanText(jstr(rc, "confirm"));
        if (!confirm.empty()) nc["confirm"] = confirm.substr(0, 200);
        std::string trigger = cleanText(jstr(rc, "trigger"));
        if (!trigger.empty() && trigger.size() <= 30) nc["trigger"] = trigger;
        if (jbool(rc, "disabled_without_sel", false)) nc["disabled_without_sel"] = true;
        if (rc.contains("default_from_sel") && rc["default_from_sel"].is_string() &&
            rc["default_from_sel"].get<std::string>().size() <= 60)
            nc["default_from_sel"] = rc["default_from_sel"];
    } else if (type == "table") {
        std::string load = trim(jstr(rc, "load"));
        if (load.empty()) {
            err = tag + "（table）需要绑定 load 操作";
            return false;
        }
        if (!checkOp(load, "load")) return false;
        nc["load"] = load;
        std::string data_path = cleanText(jstr(rc, "data_path", "rows"));
        nc["data_path"] = data_path.empty() ? "rows" : data_path;
        nc["page_size"] = 10;
        json columns;
        if (!normalizeColumns(rc.contains("columns") ? rc["columns"] : json::array(),
                              tag + "（table）的 columns", columns, err))
            return false;
        nc["columns"] = columns;
        std::string empty_text = cleanText(jstr(rc, "empty"));
        if (!empty_text.empty()) nc["empty"] = empty_text.substr(0, 100);
        std::string select = lowerAscii(trim(jstr(rc, "select")));
        if (!select.empty()) {
            if (select != "single" && select != "multi") {
                err = tag + "（table）的 select 只能是 single 或 multi";
                return false;
            }
            nc["select"] = select;
        }
        std::string select_key = trim(jstr(rc, "select_key"));
        if (!select_key.empty()) {
            if (select_key.size() > 60) {
                err = tag + "（table）的 select_key 最多 60 字";
                return false;
            }
            nc["select_key"] = select_key;
        }
        if (jbool(rc, "auto_select", false)) nc["auto_select"] = true;
        if (jbool(rc, "hide_empty_columns", false)) nc["hide_empty_columns"] = true;
        std::string filter = lowerAscii(trim(jstr(rc, "filter")));
        if (filter == "none" || filter == "select") nc["filter"] = filter;
        if (rc.contains("search") && rc["search"].is_object()) nc["search"] = rc["search"];
        if (rc.contains("facets") && rc["facets"].is_array()) nc["facets"] = rc["facets"];
        if (rc.contains("actions") && rc["actions"].is_array()) {
            json acts = json::array();
            for (const auto& it : rc["actions"]) {
                if (!it.is_object()) continue;
                std::string label = cleanText(jstr(it, "label"));
                std::string opn = trim(jstr(it, "op"));
                if (label.empty() || !validOpName(opn) || !checkOp(opn, "actions.op")) continue;
                json ni = json{{"label", label}, {"op", opn}};
                if (it.contains("params") && it["params"].is_object()) ni["params"] = it["params"];
                std::string c = cleanText(jstr(it, "confirm"));
                if (!c.empty()) ni["confirm"] = c.substr(0, 200);
                if (jbool(it, "danger", false)) ni["danger"] = true;
                acts.push_back(ni);
            }
            if (!acts.empty()) nc["actions"] = acts;
        }
    } else if (type == "text") {
        std::string load = trim(jstr(rc, "load"));
        std::string key = trim(jstr(rc, "key"));
        if (load.empty()) {
            err = tag + "（text）需要绑定 load 操作";
            return false;
        }
        if (key.empty()) {
            err = tag + "（text）需要 key（从操作结果取文本的字段）";
            return false;
        }
        if (!checkOp(load, "load")) return false;
        nc["load"] = load;
        nc["key"] = key;
        nc["plain"] = jbool(rc, "plain", true);
        nc["hide_when_empty"] = jbool(rc, "hide_when_empty", true);
    } else if (type == "actions") {
        const json& ritems = rc.contains("items") ? rc["items"] : json::array();
        if (!ritems.is_array() || ritems.empty()) {
            err = tag + "（actions）至少需要 1 个动作 items";
            return false;
        }
        if (ritems.size() > 20) {
            err = tag + "（actions）最多 20 个动作";
            return false;
        }
        json items = json::array();
        for (const auto& it : ritems) {
            if (!it.is_object()) continue;
            std::string label = cleanText(jstr(it, "label"));
            std::string opn = trim(jstr(it, "op"));
            if (label.empty()) {
                err = tag + "（actions）动作缺少 label";
                return false;
            }
            if (!validOpName(opn) || !checkOp(opn, "items.op")) {
                if (err.empty()) err = tag + "（actions）动作引用了不存在的操作: " + opn;
                return false;
            }
            json ni = json{{"label", label}, {"op", opn}};
            if (it.contains("params") && it["params"].is_object()) ni["params"] = it["params"];
            std::string confirm = cleanText(jstr(it, "confirm"));
            std::string success = cleanText(jstr(it, "success"));
            if (!confirm.empty()) ni["confirm"] = confirm.substr(0, 200);
            if (!success.empty()) ni["success"] = success.substr(0, 100);
            if (jbool(it, "danger", false)) ni["danger"] = true;
            items.push_back(ni);
        }
        nc["items"] = items;
        std::string hint = cleanText(jstr(rc, "hint"));
        if (!hint.empty()) nc["hint"] = hint.substr(0, 300);
    } else if (type == "fs") {
        if (rc.contains("path_from_sel")) {
            if (rc["path_from_sel"].is_string()) {
                std::string pfs = cleanText(rc["path_from_sel"].get<std::string>());
                if (pfs.size() > 60) pfs = pfs.substr(0, 60);
                if (!pfs.empty()) nc["path_from_sel"] = pfs;
            } else if (rc["path_from_sel"].is_object()) {
                std::string fld = trim(jstr(rc["path_from_sel"], "field"));
                if (fld.size() > 60) fld = fld.substr(0, 60);
                if (!fld.empty()) nc["path_from_sel"] = json{{"field", fld}};
            }
        }
    } else if (type == "console") {
        std::string load = trim(jstr(rc, "load"));
        std::string submit = trim(jstr(rc, "submit"));
        if (!load.empty() && !checkOp(load, "load")) return false;
        if (!submit.empty() && !checkOp(submit, "submit")) return false;
        if (load.empty() && submit.empty()) {
            err = tag + "（console）需要绑定 load 或 submit 操作";
            return false;
        }
        if (!load.empty()) nc["load"] = load;
        if (!submit.empty()) nc["submit"] = submit;
        std::string submit_text = cleanText(jstr(rc, "submit_text", "执行"));
        if (submit_text.empty()) submit_text = "执行";
        if (submit_text.size() > 30) submit_text = submit_text.substr(0, 30);
        nc["submit_text"] = submit_text;
        json fields;
        if (!normalizeFields(rc.contains("fields") ? rc["fields"] : json::array(),
                             tag + "（console）的 fields", fields, err))
            return false;
        if (!fields.empty()) nc["fields"] = fields;
        nc["show_result"] = jbool(rc, "show_result", true);
        if (rc.contains("result_meta"))
            nc["result_meta"] = normResultMeta(rc["result_meta"], load.empty() ? submit : load);
        std::string result_title = cleanText(jstr(rc, "result_title"));
        if (!result_title.empty() && result_title.size() <= 60) nc["result_title"] = result_title;
        std::string result_path = cleanText(jstr(rc, "result_path"));
        if (!result_path.empty() && result_path.size() <= 200) nc["result_path"] = result_path;
        std::string empty_text = cleanText(jstr(rc, "empty"));
        if (!empty_text.empty()) nc["empty"] = empty_text.substr(0, 100);
        std::string meta_key = trim(jstr(rc, "meta_key"));
        if (!meta_key.empty() && meta_key.size() <= 60) nc["meta_key"] = meta_key;
        std::string meta_scope = trim(jstr(rc, "meta_scope"));
        if (!meta_scope.empty() && meta_scope.size() <= 60) nc["meta_scope"] = meta_scope;
        if (rc.contains("presets") && rc["presets"].is_array()) {
            json presets = json::array();
            for (const auto& pr : rc["presets"]) {
                if (!pr.is_object() || presets.size() >= 20) continue;
                std::string label = cleanText(jstr(pr, "label"));
                if (label.empty() || label.size() > 60) continue;
                json np = json{{"label", label}};
                if (pr.contains("set") && pr["set"].is_object()) np["set"] = pr["set"];
                else if (pr.contains("params") && pr["params"].is_object()) np["params"] = pr["params"];
                presets.push_back(np);
            }
            if (!presets.empty()) nc["presets"] = presets;
            std::string presets_label = cleanText(jstr(rc, "presets_label"));
            if (!presets_label.empty() && presets_label.size() <= 40) nc["presets_label"] = presets_label;
        }
    }
    return true;
}

bool normalizeCards(const json& raw, const json& ops, const std::string& plugin_name, json& out,
                    std::string& err) {
    std::map<std::string, const json*> op_map;
    for (const auto& o : ops) op_map[jstr(o, "name")] = &o;
    json ui = raw.is_object() ? raw : json::object();
    int order = jint(ui, "order", 100);
    if (order < 0 || order > 100000) order = 100;
    std::string ui_category = cleanText(jstr(ui, "category", "工具"));
    if (ui_category.size() > 40) ui_category = ui_category.substr(0, 40);
    std::string ui_title = cleanText(jstr(ui, "title", plugin_name));
    if (ui_title.empty()) ui_title = plugin_name;
    if (ui_title.size() > 80) ui_title = ui_title.substr(0, 80);
    out = json{{"order", order}, {"category", ui_category}, {"title", ui_title},
               {"nav", json::array()}, {"cards", json::array()}};
    bool has_nav = ui.contains("nav") && ui["nav"].is_array() && !ui["nav"].empty();
    std::set<std::string> ids, nav_ids;
    size_t total_cards = 0;
    auto normTabCards = [&](const json& rcards, const std::string& tabTag, json& cardOut) -> bool {
        if (!rcards.is_array()) {
            err = tabTag + " 的 cards 必须是数组";
            return false;
        }
        for (size_t ci = 0; ci < rcards.size(); ++ci) {
            total_cards += 1;
            if (total_cards > 20) {
                err = "界面卡片总数最多 20 张";
                return false;
            }
            json nc;
            if (!normalizeCard(rcards[ci], tabTag + " 第 " + std::to_string(ci + 1) + " 张卡片",
                               ops, op_map, ids, nc, err))
                return false;
            cardOut.push_back(nc);
            out["cards"].push_back(nc);
        }
        return true;
    };
    if (has_nav) {
        if (ui["nav"].size() > 8) {
            err = "页面页签（ui.nav）最多 8 个";
            return false;
        }
        for (size_t ti = 0; ti < ui["nav"].size(); ++ti) {
            const json& rt = ui["nav"][ti];
            std::string tag = "第 " + std::to_string(ti + 1) + " 个页签";
            if (!rt.is_object()) {
                err = tag + " 必须是对象";
                return false;
            }
            std::string tid = trim(jstr(rt, "id"));
            if (!validCardId(tid)) {
                err = tag + " 的 id 不合法（小写字母开头，a-z0-9-，最多 40 位）";
                return false;
            }
            if (nav_ids.count(tid)) {
                err = "页签 id 重复: " + tid;
                return false;
            }
            nav_ids.insert(tid);
            std::string label = cleanText(jstr(rt, "label", tid));
            if (label.empty()) label = tid;
            if (label.size() > 40) {
                err = tag + " 的 label 最多 40 字";
                return false;
            }
            json cards = json::array();
            if (!normTabCards(rt.contains("cards") ? rt["cards"] : json::array(), tag, cards))
                return false;
            out["nav"].push_back(json{{"id", tid}, {"label", label}, {"cards", cards}});
        }
        if (total_cards == 0) {
            err = "至少需要 1 张界面卡片（ui.nav[].cards）";
            return false;
        }
    } else {
        const json& rcards = ui.contains("cards") ? ui["cards"] : json::array();
        if (!rcards.is_array() || rcards.empty()) {
            err = "至少需要 1 张界面卡片（ui.cards）";
            return false;
        }
        if (rcards.size() > 20) {
            err = "界面卡片最多 20 张";
            return false;
        }
        std::string nav_id = trim(jstr(ui, "nav_id", "main"));
        if (!validCardId(nav_id)) nav_id = "main";
        std::string nav_label = cleanText(jstr(ui, "nav_label", "功能"));
        if (nav_label.empty()) nav_label = "功能";
        if (nav_label.size() > 40) nav_label = nav_label.substr(0, 40);
        json cards = json::array();
        if (!normTabCards(rcards, "卡片", cards)) return false;
        out["nav"].push_back(json{{"id", nav_id}, {"label", nav_label}, {"cards", cards}});
    }
    return true;
}

std::vector<const json*> cardsOf(const json& ui) {
    std::vector<const json*> out;
    if (!ui.is_object()) return out;
    if (ui.contains("nav") && ui["nav"].is_array()) {
        for (const auto& tab : ui["nav"]) {
            if (!tab.is_object() || !tab.contains("cards") || !tab["cards"].is_array()) continue;
            for (const auto& c : tab["cards"]) out.push_back(&c);
        }
    }
    if (out.empty() && ui.contains("cards") && ui["cards"].is_array())
        for (const auto& c : ui["cards"]) out.push_back(&c);
    return out;
}

// 从规范化 spec 重新计算分析结果。
bool buildAnalysis(const json& spec, json& analysis, std::string& err) {
    (void)err;
    json warnings = json::array();
    const json& p = spec["plugin"];
    const json& req = spec["requirements"];
    const json& ops = spec["ops"];
    const json& ui = spec["ui"];
    const json& caps = spec["capabilities"];
    std::string kind = jstr(spec, "kind");
    std::string name = jstr(p, "name");
    std::string id = jstr(p, "id");
    std::string version = jstr(p, "version");
    std::vector<std::string> write_ops, read_ops, all_ops;
    std::set<std::string> op_names, bound_read, bound_write;
    std::map<std::string, bool> op_write;
    for (const auto& o : ops) {
        std::string n = jstr(o, "name");
        op_names.insert(n);
        bool w = jbool(o, "write", false);
        op_write[n] = w;
        all_ops.push_back(n);
        (w ? write_ops : read_ops).push_back(n);
    }
    for (const json* cp : cardsOf(ui)) {
        std::string type = jstr(*cp, "type");
        auto bind = [&](const std::string& opn) {
            if (opn.empty() || !op_names.count(opn)) return;
            if (op_write[opn]) bound_write.insert(opn);
            else bound_read.insert(opn);
        };
        bind(jstr(*cp, "load"));
        bind(jstr(*cp, "submit"));
        if (type == "actions" && cp->contains("items") && (*cp)["items"].is_array()) {
            for (const auto& it : (*cp)["items"]) bind(jstr(it, "op"));
        }
    }
    for (const auto& n : write_ops) {
        if (!bound_write.count(n))
            warnings.push_back("写操作 " + n + " 没有绑定到 form/actions 卡片；界面无法触发，需要 CLI/调用方直接调用");
    }
    if (jbool(caps, "stream", false) && kind != "agent")
        warnings.push_back("流式 op（rt_plugin_stream）当前只有 agent 宿主有 cmd/tty 消费者；" + kind +
                           " 宿主会导出符号但调用链未接线");
    if (jbool(caps, "root_call", false) && kind != "agent")
        warnings.push_back("root_call / rtunnel-agent-root 只存在于 agent 宿主；" + kind +
                           " 宿主调用特权接口会返回不支持");

    bool any_write = !write_ops.empty();
    bool root = jbool(caps, "root_call", false);
    std::string risk = root ? "high" : (any_write ? "medium" : "low");
    std::string host_name = kind;
    if (kind == "agent") host_name = "rtunnel-agent（设备侧）";
    else if (kind == "relay") host_name = "rtunnel-relay（relay 本机）";
    else if (kind == "client") host_name = "rtunnel-client（客户端本机）";

    json summary = {
        {"kind", kind},
        {"host", host_name},
        {"plugin_id", id},
        {"name", name},
        {"version", version},
        {"arch", jstr(p, "arch", "all")},
        {"risk", risk},
        {"risk_label", risk == "high" ? "高（含 root 特权）" : (risk == "medium" ? "中（含写操作）" : "低（只读）")},
        {"ops_count", (int)ops.size()},
        {"write_ops", write_ops},
        {"read_ops", read_ops},
        {"cards_count", (int)cardsOf(ui).size()},
        {"capabilities", caps},
    };
    json permissions = json::array();
    if (kind == "agent") {
        permissions.push_back(json{{"stage", "设备页/调用"}, {"permission", "device.plugin.read（读 op）/ device.plugin.write（写 op）"},
                                   {"note", "插件以 rtunnel 运行；特权操作必须走 host->root_call 白名单"}});
        permissions.push_back(json{{"stage", "安装/部署"}, {"permission", "device.plugin.write / plugin.write"},
                                   {"note", "插件中心 → Agent 插件 → 部署 tar.gz 到设备"}});
        permissions.push_back(json{{"stage", "仓库发布"}, {"permission", "plugin.publish（普通开发者提交待审核）或 plugin.write/plugin.review"},
                                   {"note", "按开发者归属与审核模式决定直发或 pending"}});
    } else if (kind == "relay") {
        permissions.push_back(json{{"stage", "本机状态/调用"}, {"permission", "plugin.read（读 op）/ plugin.write（写 op）"},
                                   {"note", "POST /api/v1/relay-plugins/:id/call；写操作审计"}});
        permissions.push_back(json{{"stage", "安装到本 relay"}, {"permission", "plugin.write"},
                                   {"note", "插件中心 → Relay 插件 → 安装到本 relay"}});
        permissions.push_back(json{{"stage", "仓库发布"}, {"permission", "plugin.publish / plugin.write / plugin.review"},
                                   {"note", "按开发者归属与审核模式"}});
    } else {
        permissions.push_back(json{{"stage", "客户端本地调用"}, {"permission", "客户端本地控制台 token / 本地 API"},
                                   {"note", "POST /api/v1/plugins/:id/call 或 rtunnel-client client-plugin call"}});
        permissions.push_back(json{{"stage", "安装"}, {"permission", "本地控制台上传本地包，或 client-plugin install 下载仓库包（atk 需 plugin.read）"},
                                   {"note", "插件目录 --plugin-dir（默认 ~/.rtunnel/plugins）"}});
        permissions.push_back(json{{"stage", "仓库发布"}, {"permission", "plugin.publish / plugin.write / plugin.review"},
                                   {"note", "按开发者归属与审核模式"}});
    }
    json data_flow = json::array();
    data_flow.push_back("调用入口（" + host_name + "）收到 op=" + opNamesText(all_ops) + " 与 JSON 参数");
    data_flow.push_back("宿主校验插件已加载、op 在 ops_json 中声明、写操作校验写权限并写审计");
    data_flow.push_back("rt_plugin_invoke → RT_PLUGIN_INVOKE 解析参数并分派到 runPlugin");
    if (jbool(caps, "root_call", false))
        data_flow.push_back("特权操作经 host->root_call 调 rtunnel-agent-root 白名单 op（参数校验 + 固定 argv + 超时）");
    if (jbool(caps, "persist_data", false))
        data_flow.push_back("持久化写入 host->data_dir()（/opt/data/etc/plugins/" + id + " 等宿主可写目录）");
    if (jbool(caps, "stream", false))
        data_flow.push_back("长连接/流式输出由 rt_plugin_stream 返回一次性执行描述（cmd/tty）由宿主建立并管理流");
    if (jbool(caps, "background", false))
        data_flow.push_back("后台长任务必须实现 rt_plugin_busy 返回非 0，避免空闲回收中断；shutdown 时停止线程");
    data_flow.push_back("插件返回统一信封 {ok:true,data:...} / {ok:false,error:...}，界面卡片按 schema 渲染");

    json checklist = json::array();
    checklist.push_back("plugin.json v2 字段、type/category 来自启用字典且 devkey 归属正确");
    checklist.push_back("README 含功能/操作/权限/界面/变更日志，且与 ops/UI 一致");
    checklist.push_back("构建产物只导出 rt_plugin_* 符号、strip 且不依赖 libhv.so");
    checklist.push_back("每个 op 的基本输入/异常输入返回统一信封；写操作验证权限与审计");
    if (jbool(caps, "persist_data", false))
        checklist.push_back("数据文件只写 host->data_dir()，不依赖宿主配置文件或 /etc");
    if (jbool(caps, "background", false))
        checklist.push_back("后台任务期间 rt_plugin_busy()!=0；rt_plugin_shutdown 能停线程/释放 fd");
    if (jbool(caps, "root_call", false))
        checklist.push_back("root 操作使用 host->root_call 且 helper_id 已对齐；helper 不可用时明确报错不回退本地执行");
    checklist.push_back("发布前递增 version 并更新 changelog；下载/部署/调用在真实宿主上验证");
    analysis = json{{"summary", summary}, {"permissions", permissions}, {"data_flow", data_flow},
                    {"warnings", warnings}, {"checklist", checklist}};
    return true;
}

std::string buildOpsMarkdown(const json& spec) {
    std::string s;
    for (const auto& op : spec["ops"]) {
        std::string name = jstr(op, "name");
        s += "#### " + name + " — " + jstr(op, "title") + "\n\n";
        s += "- 写操作：" + std::string(jbool(op, "write", false) ? "是" : "否") + "\n";
        s += "- 超时：" + std::to_string(jint(op, "timeout_ms", 9000)) + " ms\n";
        if (!jstr(op, "description").empty()) s += "- 说明：" + jstr(op, "description") + "\n";
        const json& params = op["params"];
        if (params.is_array() && !params.empty()) {
            s += "\n| 参数 | 类型 | 必填 | 默认 | 说明 |\n|---|---|---|---|---|\n";
            for (const auto& prm : params) {
                std::string def = prm.contains("default") ? jdump(prm["default"]) : "";
                s += "| `" + mdCell(jstr(prm, "name")) + "` | " + mdCell(jstr(prm, "type")) + " | " +
                     (jbool(prm, "required", false) ? "是" : "否") + " | " + mdCell(def) + " | " +
                     mdCell(jstr(prm, "desc")) + " |\n";
            }
            s += "\n";
        }
        const json& rets = op["returns"];
        if (rets.is_array() && !rets.empty()) {
            s += "| 返回字段 | 类型 | 说明 |\n|---|---|---|\n";
            for (const auto& r : rets)
                s += "| `" + mdCell(jstr(r, "key")) + "` | " + mdCell(jstr(r, "type")) + " | " +
                     mdCell(jstr(r, "desc")) + " |\n";
            s += "\n";
        }
    }
    return s;
}

std::string buildCardsMarkdown(const json& spec) {
    std::string s = "| 卡片 | 类型 | 标题 | 绑定操作 | 分组/列/项 |\n|---|---|---|---|---|\n";
    for (const json* cp : cardsOf(spec["ui"])) {
        const json& c = *cp;
        std::string bind = jstr(c, "load");
        std::string submit = jstr(c, "submit");
        if (!bind.empty()) bind = "load: " + bind;
        if (!submit.empty()) bind += (bind.empty() ? "" : "；") + std::string("submit: ") + submit;
        if (jstr(c, "type") == "actions" && c.contains("items") && c["items"].is_array()) {
            std::string ops;
            for (const auto& it : c["items"]) {
                if (!ops.empty()) ops += "/";
                ops += jstr(it, "op");
            }
            bind = "actions: " + ops;
        }
        std::string attr;
        if (jstr(c, "type") == "table" && c.contains("columns"))
            attr = std::to_string(c["columns"].size()) + " 列，每页 10 行";
        else if (jstr(c, "type") == "form" && c.contains("fields"))
            attr = std::to_string(c["fields"].size()) + " 个字段";
        else if (jstr(c, "type") == "kv" && c.contains("items"))
            attr = std::to_string(c["items"].size()) + " 项展示";
        else if (jstr(c, "type") == "actions" && c.contains("items"))
            attr = std::to_string(c["items"].size()) + " 个动作";
        else if (jstr(c, "type") == "text") attr = "key=" + jstr(c, "key");
        s += "| " + mdCell(jstr(c, "id")) + " | " + mdCell(jstr(c, "type")) + " | " +
             mdCell(jstr(c, "title")) + " | " + mdCell(bind) + " | " + mdCell(attr) + " |\n";
    }
    return s;
}

std::string buildRequirementsDoc(const json& spec, const json& analysis) {
    const json& p = spec["plugin"];
    const json& req = spec["requirements"];
    const json& sum = analysis["summary"];
    std::string s = "# 需求分析：" + jstr(p, "name") + "\n\n";
    s += "> 由插件 IDE 根据表单与功能模型生成。后续如修改需求，请同步更新本文件、";
    s += "`docs/02-functional-model.md`、`spec/plugin-model.json` 与 README。\n\n";
    s += "## 1. 项目概览\n\n";
    s += "- 插件 ID：`" + jstr(p, "id") + "`\n";
    s += "- 宿主类型：`" + jstr(spec, "kind") + "`（" + jstr(sum, "host") + "）\n";
    s += "- 版本：`" + jstr(p, "version") + "`；架构：`" + jstr(p, "arch") + "`\n";
    s += "- 风险等级：" + jstr(sum, "risk_label") + "\n";
    s += "- 描述：" + jstr(p, "description") + "\n\n";
    s += "## 2. 背景与问题\n\n" + jstr(req, "background") + "\n\n";
    s += "## 3. 目标\n\n" + jstr(req, "goal") + "\n\n";
    s += "## 4. 目标用户与场景\n\n";
    s += "- 目标用户：" + (jstr(req, "users").empty() ? std::string("（未填写）") : jstr(req, "users")) + "\n\n";
    const json& sc = req["scenarios"];
    if (sc.is_array() && !sc.empty()) {
        s += "使用场景：\n\n";
        for (const auto& x : sc) s += "- " + x.get<std::string>() + "\n";
        s += "\n";
    }
    s += "## 5. 输入与输出\n\n";
    s += "- 输入：" + (jstr(req, "inputs").empty() ? std::string("见功能模型的 ops 参数") : jstr(req, "inputs")) + "\n";
    s += "- 输出：" + (jstr(req, "outputs").empty() ? std::string("见功能模型的 ops 返回字段与界面卡片") : jstr(req, "outputs")) + "\n\n";
    s += "## 6. 非目标\n\n" + (jstr(req, "non_goals").empty() ? std::string("（暂无）") : jstr(req, "non_goals")) + "\n\n";
    s += "## 7. 约束与风险\n\n" + (jstr(req, "constraints").empty() ? std::string("（暂无）") : jstr(req, "constraints")) + "\n\n";
    s += "## 8. 验收标准\n\n" + jstr(req, "acceptance") + "\n\n";
    s += "## 9. 自动分析提示\n\n";
    const json& warns = analysis["warnings"];
    if (warns.is_array() && !warns.empty()) {
        for (const auto& w : warns) s += "- ⚠ " + w.get<std::string>() + "\n";
    } else {
        s += "- 无阻塞警告。\n";
    }
    return s;
}

std::string buildModelDoc(const json& spec) {
    const json& p = spec["plugin"];
    const json& caps = spec["capabilities"];
    std::string s = "# 功能模型：" + jstr(p, "name") + "\n\n";
    s += "## 1. 宿主与能力\n\n";
    s += "- kind：`" + jstr(spec, "kind") + "`；架构：`" + jstr(p, "arch") + "`；最低宿主：`" + jstr(p, "host_min") + "`\n";
    s += "- 能力声明：root_call=" + std::string(jbool(caps, "root_call") ? "是" : "否") +
         "，background=" + (jbool(caps, "background") ? "是" : "否") +
         "，persist_data=" + (jbool(caps, "persist_data") ? "是" : "否") +
         "，stream=" + (jbool(caps, "stream") ? "是" : "否") + "\n\n";
    s += "## 2. 操作（ops）模型\n\n" + buildOpsMarkdown(spec);
    s += "## 3. 界面卡片模型（schema v4）\n\n";
    s += "- 标题：" + jstr(spec["ui"], "title") + "；分组：" + jstr(spec["ui"], "category") + "；order=" +
         std::to_string(jint(spec["ui"], "order", 100)) + "\n\n";
    s += buildCardsMarkdown(spec);
    s += "\n规则：每张 table 固定每页 10 行（`el-pagination`），不设置 max-height；不使用页内小区域二次滚动。\n\n";
    s += "## 4. 元数据\n\n```json\n" + jdump(p, 2) + "\n```\n";
    return s;
}

std::string buildDesignDoc(const json& spec, const json& analysis) {
    const json& p = spec["plugin"];
    const json& caps = spec["capabilities"];
    std::string kind = jstr(spec, "kind");
    std::string host = jstr(analysis["summary"], "host");
    std::string s = "# 设计方案：" + jstr(p, "name") + "\n\n";
    s += "## 1. 宿主选择与边界\n\n";
    s += "- 目标宿主：`" + kind + "`（" + host + "），插件源码放在 `rtunnel/plugins/" + kind + "/" +
         jstr(p, "id") + "/`。\n";
    s += "- 统一框架 ABI 3：插件只依赖 libc 与 `rtunnel/plugin/rt_plugin.h`，不链接 libhv、不共享宿主 C++ 类型。\n";
    if (kind == "agent")
        s += "- 设备侧插件以 `rtunnel` 运行；需要 root 的能力经宿主 `root_call` 调 `rtunnel-agent-root` 白名单 op，不可用时明确报错。\n";
    else if (kind == "relay")
        s += "- relay 插件在 relay 管理面同进程加载；无 root 辅助服务，特权逻辑不应放入本插件。\n";
    else
        s += "- client 插件在客户端本机加载；无 root 辅助服务，插件目录由 `--plugin-dir` 指定。\n";
    s += "\n## 2. 运行与调用链路\n\n";
    for (const auto& step : analysis["data_flow"]) s += "1. " + step.get<std::string>() + "\n";
    s += "\n## 3. 操作与错误处理\n\n";
    s += "- 所有 op 声明在 `ops_json`，未声明的 op 由宿主拒绝；每个响应使用 `{ok, data}` / `{ok, error}` 信封。\n";
    s += "- 参数从 `params_json` 解析，类型不符或必填缺失返回 `{ok:false,error}`，不抛异常穿出 C ABI。\n";
    s += "- `RT_PLUGIN_INVOKE` 统一兜底参数解析、异常与应答分配；业务分派只写 `runPlugin`。\n";
    if (kind == "agent" || jbool(caps, "background", false)) {
        s += "- 插件按需加载、空闲回收；";
        if (jbool(caps, "background", false))
            s += "本插件声明后台任务，必须导出 `rt_plugin_busy()` 在任务运行期间返回非 0，并在 `rt_plugin_shutdown()` 停止线程。\n";
        else
            s += "本插件未声明后台长任务；如果后续加入后台线程/作业，必须补 `rt_plugin_busy()`。\n";
    }
    if (jbool(caps, "persist_data", false))
        s += "- 需要持久化的状态只写 `host->data_dir()`，不要写 `/etc` 或宿主目录。\n";
    if (jbool(caps, "stream", false))
        s += "- 流式输出由 `rt_plugin_stream` 返回执行描述（cmd/tty），由宿主建立/关闭流，插件不自行开 fd。\n";
    if (jbool(caps, "root_call", false))
        s += "- 特权操作必须通过 `host->root_call(op, params, timeout_ms)`，初始化时用 `host->helper_id()` 与 root helper 指纹对齐。\n";
    s += "\n## 4. 权限与安全\n\n| 阶段 | 权限 | 说明 |\n|---|---|---|\n";
    for (const auto& perm : analysis["permissions"])
        s += "| " + mdCell(jstr(perm, "stage")) + " | " + mdCell(jstr(perm, "permission")) + " | " +
             mdCell(jstr(perm, "note")) + " |\n";
    s += "\n## 5. 界面\n\n" + buildCardsMarkdown(spec);
    s += "\n渲染由 `PluginCards.vue` 按 schema v4 完成，不在插件内自绘页面；界面卡片与 ops 一一对应。\n\n";
    s += "## 6. 集成、构建与发布\n\n";
    s += "1. 在 libhv 仓库根目录执行 `bash scripts/apply-to-libhv.sh <libhv-root>`（复制源码并幂等注册 `rtunnel_add_plugin(" +
         kind + " " + jstr(p, "id") + ")`）。\n";
    s += "2. `./rtunnel/deploy/build.sh --component plugin --kind " + kind + " --arch x86_64`（armv7l 同理）。\n";
    s += "3. `rtunnel-client plugin lint --dir rtunnel/plugins/" + kind + "/" + jstr(p, "id") + " --arch x86_64`。\n";
    s += "4. 版本递增、更新 `changelog` 后 `plugin publish`；按审核模式进入 pending 或直接 published。\n";
    s += "\n## 7. 关键决策\n\n";
    if (jbool(caps, "root_call", false))
        s += "- 选择 root_call 而不是本地 sudo/直接提权：设备通常没有 sudo，helper 白名单可审计且可控。\n";
    if (jbool(caps, "persist_data", false))
        s += "- 使用宿主 data_dir 而不是固定路径：升级/重置与权限归属由宿主管理。\n";
    if (jbool(caps, "background", false))
        s += "- 后台任务必须声明 busy：宿主空闲回收会 dlclose 插件，未声明的后台作业会被中断。\n";
    if (kind != "agent" && !jbool(caps, "root_call", false))
        s += "- 当前宿主无 root helper 与流式消费者，功能保持普通 JSON RPC 边界。\n";
    return s;
}

std::string buildVerificationDoc(const json& spec, const json& analysis) {
    const json& p = spec["plugin"];
    std::string kind = jstr(spec, "kind");
    std::string id = jstr(p, "id");
    std::string s = "# 实现与验证规划：" + jstr(p, "name") + "\n\n";
    s += "## 1. 构建与静态检查\n\n```bash\n";
    s += "# 在 libhv 仓库根目录（先执行 bash scripts/apply-to-libhv.sh <repo>）\n";
    s += "./rtunnel/deploy/build.sh --component plugin --kind " + kind + " --arch x86_64\n";
    s += "./build_static/bin/rtunnel-client plugin lint --dir rtunnel/plugins/" + kind + "/" + id + " --arch x86_64\n";
    s += "./rtunnel/deploy/build.sh --component plugin --kind " + kind + " --arch armv7l\n";
    s += "# 产物: build/deploy/plugins-" + kind + "-<arch>/plugins/" + kind + "/" + id + "/lib" + id + ".so\n";
    s += "```\n\n";
    s += "检查点：只导出 `rt_plugin_entry`/`rt_plugin_invoke`/`rt_plugin_free`（及可选 init/shutdown/busy/stream），"
         "无 `libhv.so` 依赖，`--strip-all` 后无 `.symtab`。\n\n";
    s += "## 2. 单元与接口验证\n\n";
    s += "- 为 `runPlugin` 的每个 op 写基本用例：成功路径返回 `ok=true`，缺参/错类型/超时返回 `ok=false` 且不崩溃。\n";
    s += "- 写操作额外验证：无写权限时宿主拒绝；成功调用产生审计记录。\n";
    s += "- 参数边界：必填、类型转换、空串、超大输入、非法 JSON 参数（应落空对象而非异常）。\n";
    if (jbool(spec["capabilities"], "root_call", false))
        s += "- helper 不可用/指纹不一致时返回明确错误，不退回本地执行。\n";
    if (jbool(spec["capabilities"], "background", false))
        s += "- 后台任务运行期间 `rt_plugin_busy()` 非 0，空闲回收不卸载；shutdown 后线程退出、无残留 fd。\n";
    if (jbool(spec["capabilities"], "persist_data", false))
        s += "- 持久化文件落在 `host->data_dir()`，重载后能读回；目录不可写时返回明确错误。\n";
    s += "\n## 3. 调用与界面验收\n\n";
    for (const auto& op : spec["ops"]) {
        std::string n = jstr(op, "name");
        std::string args = "{}";
        if (kind == "agent") {
            s += "- 设备页/设备调用 `plugin_call`：`{\"plugin\":\"" + id + "\",\"op\":\"" + n + "\",\"params\":" + args +
                 "}`，预期统一信封；读/写权限与卡片/CLI 入口一致。\n";
        } else if (kind == "relay") {
            s += "- `POST /api/v1/relay-plugins/" + id + "/call` `{\"op\":\"" + n + "\",\"params\":" + args +
                 "}`，预期统一信封；写 op 检查审计。\n";
        } else {
            s += "- 本地 API `POST /api/v1/plugins/" + id + "/call` 或 `rtunnel-client client-plugin call --id " + id +
                 " --op " + n + "`，预期统一信封。\n";
        }
    }
    s += "- 打开渲染界面逐张检查卡片：\n\n" + buildCardsMarkdown(spec);
    s += "\n- 移动端（≤599px）无横向溢出；表格每页 10 行分页、无页内二次滚动；空态/失败态由 AsyncState 呈现。\n\n";
    s += "## 4. 场景验收\n\n";
    if (spec["verification"].contains("scenarios") && spec["verification"]["scenarios"].is_array() &&
        !spec["verification"]["scenarios"].empty()) {
        for (const auto& sc : spec["verification"]["scenarios"]) {
            s += "### " + jstr(sc, "name", "场景") + "\n\n";
            if (sc.contains("steps") && sc["steps"].is_array()) {
                for (const auto& st : sc["steps"]) s += "1. " + st.get<std::string>() + "\n";
            }
            s += "- 预期：" + jstr(sc, "expected", "统一信封符合预期且界面/日志可见") + "\n\n";
        }
    } else {
        s += "1. 构建并 lint 通过，安装/加载插件成功且版本/架构匹配。\n";
        s += "2. 按功能模型调用每个 op，返回统一信封且界面卡片渲染正确。\n";
        s += "3. 写操作/异常输入按权限与错误约定处理，审计可见。\n\n";
    }
    s += "## 5. 发布与真实环境验证\n\n";
    s += "1. 版本号递增（SemVer）并更新 `plugin.json` 的 `changelog`，重新构建/发布到插件仓库。\n";
    s += "2. 普通开发者提交进入 `pending`，审核通过后 `published`；否则按权限/可信模式直发。\n";
    s += "3. Agent：插件中心部署到设备并从设备页实际调用；Relay：安装到当前 relay 并调用；"
         "Client：`client-plugin install` 或本地包安装后调用。\n";
    s += "4. 记录版本、提交/构建产物校验与调用结果，再交付。\n\n";
    s += "## 6. 上线前清单\n\n";
    for (const auto& c : analysis["checklist"]) s += "- [ ] " + c.get<std::string>() + "\n";
    return s;
}

std::string buildAgentsDoc(const json& spec) {
    const json& p = spec["plugin"];
    std::string kind = jstr(spec, "kind");
    std::string id = jstr(p, "id");
    std::string name = jstr(p, "name");
    std::string s = "# AGENTS.md — " + name + " 插件开发交接\n\n";
    s += "你是接手插件的编码 Agent。目标：按本目录的规格实现业务逻辑并通过验证，不要重新设计框架。\n\n";
    s += "## 阅读顺序\n\n";
    s += "1. `docs/01-requirements.md`（需求分析）\n2. `docs/02-functional-model.md`（ops/UI 功能模型）\n";
    s += "3. `docs/03-design.md`（宿主边界、权限、数据流）\n4. `docs/04-verification.md`（实现与验证规划）\n";
    s += "5. `spec/plugin-model.json`（机器可读规范化模型，改 ops/UI 后同步更新）\n\n";
    s += "## 固定约束（不可破坏）\n\n";
    s += "- 宿主 kind：`" + kind + "`；插件 id：`" + id + "`；源码路径：`rtunnel/plugins/" + kind + "/" + id + "/`。\n";
    s += "- 统一插件框架 ABI 3：只依赖 libc 与 `rtunnel/plugin/rt_plugin.h`，不链接 libhv，不共享宿主 C++ 类型。\n";
    s += "- 必须导出 `rt_plugin_entry`/`rt_plugin_invoke`/`rt_plugin_free`；可选 `init/shutdown/busy/stream`；"
         "构建用 `-fvisibility=hidden`，只导出 `rt_plugin_*`。\n";
    s += "- 跨边界只传 JSON 字符串；`ops_json` 声明的 op 才可调用；统一信封 `{ok:true,data:...}` / `{ok:false,error:...}`。\n";
    s += "- `plugin.json` 使用 schema 2 元数据；README 必须有 `# 标题`、至少两个 `##`、操作章节。\n";
    if (jbool(spec["capabilities"], "root_call", false))
        s += "- 特权操作只走 `host->root_call`（白名单 op），初始化时对齐 `host->helper_id()`，不得本地 sudo 提权。\n";
    if (jbool(spec["capabilities"], "persist_data", false))
        s += "- 可变文件只写 `host->data_dir()`。\n";
    if (jbool(spec["capabilities"], "background", false))
        s += "- 后台任务必须实现 `rt_plugin_busy()` 并保证 `rt_plugin_shutdown()` 停线程/释放 fd。\n";
    if (jbool(spec["capabilities"], "stream", false))
        s += "- 流式 op 由 `rt_plugin_stream` 返回执行描述（cmd/tty），不要自行开 fd/起线程。\n";
    s += "- 界面卡片走 schema v4，由宿主 `PluginCards.vue` 渲染；表格每页 10 行分页，禁止 max-height/页内二次滚动。\n\n";
    s += "## 工作步骤\n\n";
    s += "1. 在 libhv 仓库根目录运行 `bash scripts/apply-to-libhv.sh <libhv-root>`（复制源码并注册 CMake）。\n";
    s += "2. 只改 `plugins/" + kind + "/" + id + "/` 下的业务实现与必要文档；替换骨架里的 TODO 分派与错误处理。\n";
    s += "3. 保持 `plugin.json`、README、`kOps`、`kUi` 与 `spec/plugin-model.json` 一致；新增/改 op 同步改界面与验证。\n";
    s += "4. 运行构建与自检：\n\n```bash\n";
    s += "./rtunnel/deploy/build.sh --component plugin --kind " + kind + " --arch x86_64\n";
    s += "./build_static/bin/rtunnel-client plugin lint --dir rtunnel/plugins/" + kind + "/" + id + " --arch x86_64\n";
    s += "# 或 bash scripts/verify.sh x86_64\n```\n\n";
    s += "5. 按 `docs/04-verification.md` 完成调用/界面/权限/审计/异常验证；交付前递增版本并更新 changelog。\n";
    s += "6. 发布：`rtunnel-client plugin publish --kind " + kind + " --build-dir build/deploy/plugins-" + kind +
         "-x86_64 --arch x86_64 --developer <devkey> --rt <url> --atk-file <file>`。\n\n";
    s += "## 完成定义（DoD）\n\n";
    for (const auto& c : json::array({std::string("构建与 lint 通过，产物只导出 rt_plugin_* 且无 libhv.so 依赖"),
                                      std::string("ops/UI/README/plugin.json 一致，无未实现 TODO 分派"),
                                      std::string("每个 op 有基本成功/失败路径验证，写操作审计/权限正确"),
                                      std::string("按 docs/04-verification.md 在目标宿主实际安装调用通过")}))
        s += "- [ ] " + c.get<std::string>() + "\n";
    return s;
}

std::string buildPluginReadme(const json& spec) {
    const json& p = spec["plugin"];
    std::string s = "# " + jstr(p, "name") + "\n\n" + jstr(p, "description") + "\n\n";
    s += "## 功能\n\n";
    s += "- 宿主类型：`" + jstr(spec, "kind") + "`\n";
    s += "- 插件 ID：`" + jstr(p, "id") + "`；版本：`" + jstr(p, "version") + "`；架构：`" + jstr(p, "arch") + "`\n";
    const json& sc = spec["requirements"]["scenarios"];
    if (sc.is_array() && !sc.empty()) {
        s += "- 场景：" + std::accumulate(sc.begin(), sc.end(), std::string(),
              [](const std::string& a, const json& b) {
                  return a + (a.empty() ? "" : "；") + (b.is_string() ? b.get<std::string>() : std::string());
              }) + "\n";
    }
    s += "\n## 操作\n\n| op | 标题 | 写操作 | 超时(ms) | 说明 |\n|---|---|---|---|---|\n";
    for (const auto& op : spec["ops"])
        s += "| `" + jstr(op, "name") + "` | " + mdCell(jstr(op, "title")) + " | " +
             (jbool(op, "write", false) ? "是" : "否") + " | " +
             std::to_string(jint(op, "timeout_ms", 9000)) + " | " + mdCell(jstr(op, "description")) + " |\n";
    s += "\n## 权限与影响\n\n";
    s += "- 调用入口权限按宿主类型分配（见 docs/03-design.md）\n";
    s += "- " + (jstr(spec["requirements"], "constraints").empty()
                    ? std::string("约束：按统一插件框架运行，不链接 libhv")
                    : "约束：" + jstr(spec["requirements"], "constraints")) + "\n";
    if (jbool(spec["capabilities"], "root_call", false))
        s += "- 需要 root 的能力经 rtunnel-agent-root 白名单 helper 执行。\n";
    if (jbool(spec["capabilities"], "persist_data", false))
        s += "- 可变状态写入宿主 data_dir。\n";
    s += "\n## 界面\n\n" + buildCardsMarkdown(spec);
    s += "\n## 变更日志\n\n- " + jstr(p, "version") + "：" + jstr(p, "changelog") + "\n";
    return s;
}

std::string buildRootReadme(const json& spec) {
    const json& p = spec["plugin"];
    std::string id = jstr(p, "id");
    std::string kind = jstr(spec, "kind");
    std::string s = "# " + jstr(p, "name") + " — 插件 IDE 项目\n\n";
    s += "本目录由 rtunnel 管理台插件 IDE 生成，包含需求分析、功能模型、设计方案、验证规划与可编译模板，"
         "供开发者或本地编码 Agent 直接继续开发。\n\n";
    s += "## 目录\n\n";
    s += "- `AGENTS.md`：给本地编码 Agent 的交接说明（先读这个）\n";
    s += "- `docs/01-requirements.md`：需求分析\n- `docs/02-functional-model.md`：功能模型（ops/UI）\n";
    s += "- `docs/03-design.md`：设计方案\n- `docs/04-verification.md`：实现与验证规划\n";
    s += "- `spec/plugin-model.json`：机器可读完整模型\n";
    s += "- `plugins/" + kind + "/" + id + "/`：插件源码骨架（plugin.json、README.md、*.cpp）\n";
    s += "- `scripts/apply-to-libhv.sh`：把插件接入 libhv 仓库并注册 CMake\n";
    s += "- `scripts/verify.sh`：构建 + lint 自检\n\n";
    s += "## 快速开始\n\n```bash\n# 1. 已解压到 libhv 仓库外时，先接入源码\n"
         "export LIBHV_ROOT=/path/to/libhv\nbash scripts/apply-to-libhv.sh \"`LIBHV_ROOT\"\n\n"
         "# 2. 构建 + lint（默认 x86_64，可传 armv7l）\nbash scripts/verify.sh x86_64\n```\n\n";
    s += "然后把 `AGENTS.md` 和 `docs/` 交给本地编码 Agent，让它按验证规划完善业务逻辑。\n";
    return s;
}

std::string buildApplyScript(const json& spec) {
    std::string kind = jstr(spec, "kind");
    std::string id = jstr(spec["plugin"], "id");
    std::string s = "#!/bin/sh\n";
    s += "# 把本插件源码复制进 libhv 仓库并注册 rtunnel_add_plugin(" + kind + " " + id + ")。\n";
    s += "# 用法: bash scripts/apply-to-libhv.sh <libhv-root> [--force]\n";
    s += "set -eu\n";
    s += "KIND='" + kind + "'\nID='" + id + "'\n";
    s += "SELF_DIR=$(cd \"$(dirname \"$0\")/..\" && pwd)\n";
    s += "ROOT=\"${1:-${LIBHV_ROOT:-}}\"\n";
    s += "FORCE=\"${2:-}\"\n";
    s += "if [ -z \"$ROOT\" ]; then\n";
    s += "  d=\"$SELF_DIR\"\n";
    s += "  while [ \"$d\" != \"/\" ]; do\n";
    s += "    if [ -f \"$d/rtunnel/CMakeLists.txt\" ]; then ROOT=\"$d\"; break; fi\n";
    s += "    d=$(dirname \"$d\")\n";
    s += "  done\n";
    s += "fi\n";
    s += "[ -n \"$ROOT\" ] || { echo \"用法: $0 <libhv 仓库根目录> [--force]\" >&2; exit 2; }\n";
    s += "[ -f \"$ROOT/rtunnel/CMakeLists.txt\" ] || { echo \"不是 libhv 仓库: $ROOT\" >&2; exit 2; }\n";
    s += "SRC=\"$SELF_DIR/plugins/$KIND/$ID\"\nDST=\"$ROOT/rtunnel/plugins/$KIND/$ID\"\n";
    s += "if [ -e \"$DST\" ] && [ \"$FORCE\" != \"--force\" ]; then\n";
    s += "  echo \"目标已存在: $DST（加 --force 覆盖源码）\" >&2; exit 3\nfi\n";
    s += "mkdir -p \"$ROOT/rtunnel/plugins/$KIND\"\n";
    s += "if [ -e \"$DST\" ]; then mkdir -p \"$DST\"; cp -R \"$SRC\"/. \"$DST\"/; else cp -R \"$SRC\" \"$DST\"; fi\n";
    s += "python3 - \"$ROOT/rtunnel/CMakeLists.txt\" \"$KIND\" \"$ID\" <<'PY'\n";
    s += "import sys\npath, kind, pid = sys.argv[1:4]\nline = 'rtunnel_add_plugin(%s %s)' % (kind, pid)\n";
    s += "marker = 'get_property(_plugin_keys GLOBAL PROPERTY RTUNNEL_PLUGIN_KEYS)'\n";
    s += "txt = open(path, encoding='utf-8').read()\n";
    s += "if line not in txt:\n    if marker not in txt:\n        sys.exit('CMakeLists 找不到注册位置标记')\n";
    s += "    txt = txt.replace(marker, line + '\\n\\n' + marker, 1)\n";
    s += "    open(path, 'w', encoding='utf-8').write(txt)\n    print('已注册: ' + line)\n";
    s += "else:\n    print('已存在: ' + line)\nPY\n";
    s += "echo \"下一步: 设置 LIBHV_ROOT 后 cd \\\"$ROOT\\\" 并执行构建/验证\"\n";
    return s;
}

std::string buildVerifyScript(const json& spec) {
    std::string kind = jstr(spec, "kind");
    std::string id = jstr(spec["plugin"], "id");
    std::string s = "#!/bin/sh\n# 构建 + lint 自检：bash scripts/verify.sh [x86_64|armv7l]\nset -eu\n";
    s += "KIND='" + kind + "'\nID='" + id + "'\nARCH=\"${1:-x86_64}\"\n";
    s += "ROOT=\"${LIBHV_ROOT:-}\"\n";
    s += "if [ -z \"$ROOT\" ]; then\n";
    s += "  d=$(pwd)\n  while [ \"$d\" != \"/\" ]; do\n    if [ -f \"$d/rtunnel/CMakeLists.txt\" ]; then ROOT=\"$d\"; break; fi\n";
    s += "    d=$(dirname \"$d\")\n  done\nfi\n";
    s += "if [ -z \"$ROOT\" ]; then echo \"请设置 LIBHV_ROOT 或在 libhv 仓库根目录运行\" >&2; exit 2; fi\n";
    s += "cd \"$ROOT\"\n";
    s += "[ -d \"rtunnel/plugins/$KIND/$ID\" ] || { echo \"未找到源码，请先运行 scripts/apply-to-libhv.sh $ROOT\" >&2; exit 3; }\n";
    s += "./rtunnel/deploy/build.sh --component plugin --kind \"$KIND\" --arch \"$ARCH\"\n";
    s += "CLIENT=\"\"\nfor c in ./build_static/bin/rtunnel-client ./build/bin/rtunnel-client; do [ -x \"$c\" ] && CLIENT=\"$c\" && break; done\n";
    s += "if [ -n \"$CLIENT\" ]; then\n  \"$CLIENT\" plugin lint --dir \"rtunnel/plugins/$KIND/$ID\" --arch \"$ARCH\"\n";
    s += "else\n  echo \"未找到 rtunnel-client，跳过 plugin lint\" >&2\nfi\n";
    s += "echo \"构建自检完成：$KIND/$ID ($ARCH)\"\n";
    return s;
}

} // namespace

const json& cardCatalog() {
    static const json c = json::array({
        json{{"type", "table"}, {"name", "列表"},
             {"desc", "服务端分页列表，固定每页 10 行；每列配置 key/label/宽/format"},
             {"bindings", json::array({"load"})},
             {"fields", json::array({"columns", "data_path", "refresh_ms"})}},
        json{{"type", "form"}, {"name", "表单"},
             {"desc", "字段填写后提交到写/读 op，可展示结果键值"},
             {"bindings", json::array({"submit"})},
             {"fields", json::array({"fields", "submit_text", "show_result", "result_title", "confirm"})}},
        json{{"type", "kv"}, {"name", "键值信息"},
             {"desc", "el-descriptions 展示只读信息项"},
             {"bindings", json::array({"load"})},
             {"fields", json::array({"items", "columns", "refresh_ms"})}},
        json{{"type", "text"}, {"name", "文本输出"},
             {"desc", "从 op 结果的指定 key 显示说明/日志"},
             {"bindings", json::array({"load"})},
             {"fields", json::array({"key", "plain"})}},
        json{{"type", "actions"}, {"name", "动作组"},
             {"desc", "一组带确认/成功提示的操作按钮"},
             {"bindings", json::array({"items[].op"})},
             {"fields", json::array({"items", "hint"})}},
        json{{"type", "fs"}, {"name", "文件管理"},
             {"desc", "复用宿主 FileManagerCard + fs WS 通道的文件管理卡片，不另写界面"},
             {"bindings", json::array()},
             {"fields", json::array({"path_from_sel", "span", "sub"})}},
        json{{"type", "console"}, {"name", "控制台"},
             {"desc", "命令/诊断输出或表单式控制台，绑定 load 或 submit 操作"},
             {"bindings", json::array({"load", "submit"})},
             {"fields", json::array({"fields", "load", "submit", "submit_text", "result_path",
                                     "result_title", "presets", "empty"})}},
    });
    return c;
}

const json& hostCatalog() {
    static const json cat = json{
        {"schema_version", 1},
        {"hosts", json::array({
            json{{"kind", "agent"}, {"name", "Agent 插件"},
                 {"host", "rtunnel-agent（设备侧，rtunnel 用户）"},
                 {"source_dir", "rtunnel/plugins/agent/<id>/"},
                 {"artifact", "build/deploy/plugins-agent-<arch>/plugins/agent/<id>/lib<id>.so"},
                 {"plugin_dir", "/opt/data/plugins"},
                 {"data_dir", "/opt/data/etc/plugins/<id>"},
                 {"install", "插件中心 → Agent 插件 → 部署 tar.gz 到设备 plugin_install"},
                 {"call", "设备详情插件页（WS plugin-rpc）/ 设备 API plugin_call"},
                 {"permissions", json::array({"device.plugin.read（读 op/查看）", "device.plugin.write（写 op/部署）"})},
                 {"publish", "plugin.publish（普通开发者提交待审核）或 plugin.write/plugin.review"},
                 {"abilities", json{{"root_call", true}, {"stream", true}, {"background", true},
                                    {"persist_data", true}, {"host_info", true}, {"helper_id", true},
                                    {"idle_unload", "默认 5 分钟空闲卸载，长任务需 rt_plugin_busy"}}},
                 {"defaults", json{{"arch", "all"}, {"type", "tool"}, {"category", "other"},
                                   {"order", 100}, {"host_min", "1.6.220"}}},
                 {"notes", json::array({"设备通常没有 sudo；特权操作只能走 rtunnel-agent-root 白名单 op",
                                         "插件与 helper 分开构建，init 时要按 host->helper_id() 对齐指纹"})}},
            json{{"kind", "relay"}, {"name", "Relay 插件"},
                 {"host", "rtunnel-relay（管理面同进程）"},
                 {"source_dir", "rtunnel/plugins/relay/<id>/"},
                 {"artifact", "build/deploy/plugins-relay-<arch>/plugins/relay/<id>/lib<id>.so"},
                 {"plugin_dir", "<state_dir>/plugins"},
                 {"data_dir", "<state_dir>/plugins-data/<id>"},
                 {"install", "插件中心 → Relay 插件 → 安装到当前 relay（从仓库同步）"},
                 {"call", "POST /api/v1/relay-plugins/:id/call（读 op plugin.read / 写 op plugin.write）"},
                 {"permissions", json::array({"plugin.read（查看与读 op）", "plugin.write（写 op/安装/启停）"})},
                 {"publish", "plugin.publish（提交审核）/ plugin.write / plugin.review"},
                 {"abilities", json{{"root_call", false}, {"stream", false}, {"background", true},
                                    {"persist_data", true}, {"host_info", true}, {"helper_id", false},
                                    {"idle_unload", "默认 5 分钟空闲卸载，长任务需 rt_plugin_busy"}}},
                 {"defaults", json{{"arch", "all"}, {"type", "tool"}, {"category", "other"},
                                   {"order", 110}, {"host_min", "1.6.220"}}},
                 {"notes", json::array({"无 root 辅助服务，特权逻辑不要放入 relay 插件",
                                         "当前宿主没有流式消费者，流式开关仅保留 ABI 兼容"})}},
            json{{"kind", "client"}, {"name", "Client 插件"},
                 {"host", "rtunnel-client（客户端本机）"},
                 {"source_dir", "rtunnel/plugins/client/<id>/"},
                 {"artifact", "build/deploy/plugins-client-<arch>/plugins/client/<id>/lib<id>.so"},
                 {"plugin_dir", "--plugin-dir（默认 ~/.rtunnel/plugins）"},
                 {"data_dir", "客户端插件数据目录（宿主提供 data_dir）"},
                 {"install", "客户端本地控制台上传本地包，或 rtunnel-client client-plugin install 从仓库下载"},
                 {"call", "本地 API POST /api/v1/plugins/:id/call 或 rtunnel-client client-plugin call"},
                 {"permissions", json::array({"客户端本地控制台 token / 本地 API", "仓库下载需 atk 的 plugin.read"})},
                 {"publish", "plugin.publish（提交审核）/ plugin.write / plugin.review"},
                 {"abilities", json{{"root_call", false}, {"stream", false}, {"background", true},
                                    {"persist_data", true}, {"host_info", true}, {"helper_id", false},
                                    {"idle_unload", "默认 5 分钟空闲卸载，长任务需 rt_plugin_busy"}}},
                 {"defaults", json{{"arch", "all"}, {"type", "tool"}, {"category", "other"},
                                   {"order", 120}, {"host_min", "1.6.220"}}},
                 {"notes", json::array({"插件运行在开发者本机客户端进程，注意本机文件/进程权限边界",
                                         "无 root 辅助服务与流式消费者"})}},
        })},
        {"cards", cardCatalog()},
        {"limits", json{{"ops_max", 20}, {"params_max", 20}, {"returns_max", 20},
                        {"cards_max", 20}, {"fields_max", 30}, {"tags_max", 8}, {"keywords_max", 16}}},
    };
    return cat;
}

bool normalizeSpec(const json& raw, const pluginplatform::Taxonomy& tax,
                   json& spec, json& analysis, std::string& err) {
    err.clear();
    if (!raw.is_object()) {
        err = "请求体必须是 JSON 对象";
        return false;
    }
    std::string kind = lowerAscii(trim(jstr(raw, "kind")));
    if (!pluginrepo::validKind(kind)) {
        err = "kind 只能是 agent / relay / client";
        return false;
    }
    json p = raw.contains("plugin") && raw["plugin"].is_object() ? raw["plugin"] : json::object();
    if (p.empty()) {
        p = json::object();
        for (auto it = raw.begin(); it != raw.end(); ++it) {
            const std::string& k = it.key();
            if (k == "kind" || k == "requirements" || k == "ops" || k == "ui" ||
                k == "capabilities" || k == "verification")
                continue;
            if (k == "id" || k == "name" || k == "version" || k == "arch" || k == "description" ||
                k == "publisher" || k == "type" || k == "category" || k == "tags" || k == "keywords" ||
                k == "license" || k == "host_min" || k == "default_enabled" || k == "changelog")
                p[k] = it.value();
        }
    }
    std::string id = trim(jstr(p, "id"));
    if (!pluginrepo::validId(id)) {
        err = "插件 id 不合法（小写字母开头，2-40 位，仅 a-z0-9_-）";
        return false;
    }
    std::string name = cleanText(jstr(p, "name"));
    if (name.empty()) name = id;
    std::string desc = cleanText(jstr(p, "description"));
    if (desc.empty()) desc = name + "（由插件 IDE 创建）";
    std::string version = trim(jstr(p, "version", "0.1.0"));
    std::string arch = trim(jstr(p, "arch", "all"));
    if (!pluginrepo::validArch(arch)) {
        err = "arch 只能是 all/x86_64/armv7l/aarch64";
        return false;
    }
    std::string publisher = trim(jstr(p, "publisher"));
    bool publisher_default = false;
    if (publisher.empty()) {
        publisher = "official";
        publisher_default = true;
    }
    std::string type = trim(jstr(p, "type", "tool"));
    std::string category = trim(jstr(p, "category", "other"));
    std::string license = cleanText(jstr(p, "license", "BSD-3-Clause"));
    std::string host_min = trim(jstr(p, "host_min", "1.6.220"));
    std::string changelog = cleanText(jstr(p, "changelog"));
    if (changelog.empty()) changelog = "首个版本：由插件 IDE 生成模板";
    std::string tags_err;
    json tags = json::array(), keywords = json::array();
    normalizeStringList(p, "tags", 8, 40, tags, tags_err, "tags");
    if (!tags_err.empty()) { err = tags_err; return false; }
    normalizeStringList(p, "keywords", 16, 40, keywords, tags_err, "keywords");
    if (!tags_err.empty()) { err = tags_err; return false; }
    bool default_enabled = jbool(p, "default_enabled", false);

    json mf = json{{"schema", 2}, {"id", id}, {"kind", kind}, {"name", name},
                   {"version", version}, {"arch", arch}, {"description", desc},
                   {"publisher", publisher}, {"type", type}, {"category", category},
                   {"tags", tags}, {"keywords", keywords}, {"license", license},
                   {"host_min", host_min}, {"default_enabled", default_enabled},
                   {"changelog", changelog}};
    std::string perr;
    if (!pluginplatform::prepareMeta(mf, tax, true, perr)) {
        err = perr;
        return false;
    }

    json req_raw = raw.contains("requirements") && raw["requirements"].is_object()
                       ? raw["requirements"] : json::object();
    struct ReqField { const char* key; int max_len; };
    const ReqField req_fields[] = {
        {"background", 4000}, {"goal", 4000}, {"users", 2000}, {"inputs", 4000},
        {"outputs", 4000}, {"non_goals", 4000}, {"constraints", 4000}, {"acceptance", 4000},
    };
    json req = json::object();
    for (const auto& f : req_fields) {
        std::string v = cleanText(jstr(req_raw, f.key));
        if ((int)v.size() > f.max_len) {
            err = std::string("requirements.") + f.key + " 超过 " + std::to_string(f.max_len) + " 字";
            return false;
        }
        req[f.key] = v;
    }
    if (req_raw.contains("scenarios") && !req_raw["scenarios"].is_null()) {
        if (!req_raw["scenarios"].is_array()) {
            err = "requirements.scenarios 必须是字符串数组";
            return false;
        }
        if (req_raw["scenarios"].size() > 20) {
            err = "requirements.scenarios 最多 20 项";
            return false;
        }
        std::vector<std::string> scenarios;
        for (const auto& sc : req_raw["scenarios"]) {
            if (!sc.is_string()) {
                err = "requirements.scenarios 每项必须是字符串";
                return false;
            }
            std::string v = cleanText(sc.get<std::string>());
            if (v.empty()) continue;
            if (v.size() > 500) {
                err = "requirements.scenarios 单项最多 500 字";
                return false;
            }
            scenarios.push_back(v);
        }
        req["scenarios"] = scenarios;
    } else {
        req["scenarios"] = json::array();
    }
    if (req["background"].get<std::string>().empty()) {
        req["background"] = "（模板默认）为 " + kind + " 宿主提供「" + name + "」能力：" + desc;
    }

    json ops_norm;
    std::vector<OpInfo> ops;
    if (!normalizeOps(raw.contains("ops") ? raw["ops"] : json::array(), ops_norm, ops, err)) return false;
    bool default_goal = false;
    if (req["goal"].get<std::string>().empty()) {
        std::string titles;
        for (size_t i = 0; i < ops.size(); ++i) {
            if (i) titles += "、";
            titles += ops[i].title;
        }
        req["goal"] = "（模板默认）实现 " + titles + "，在 " + kind + " 宿主可加载调用并通过验证清单";
        default_goal = true;
    }
    bool default_acceptance = false;
    if (req["acceptance"].get<std::string>().empty()) {
        req["acceptance"] = "（模板默认）构建与 lint 通过，插件在目标宿主安装/加载成功，全部操作返回统一信封且界面卡片正常渲染";
        default_acceptance = true;
    }

    json caps_raw = raw.contains("capabilities") && raw["capabilities"].is_object()
                        ? raw["capabilities"] : json::object();
    json caps = json{{"root_call", jbool(caps_raw, "root_call", false)},
                     {"background", jbool(caps_raw, "background", false)},
                     {"persist_data", jbool(caps_raw, "persist_data", false)},
                     {"stream", jbool(caps_raw, "stream", false)}};

    json ui_norm;
    if (!normalizeCards(raw.contains("ui") ? raw["ui"] : json::object(), ops_norm, name,
                        ui_norm, err))
        return false;

    json ver_raw = raw.contains("verification") && raw["verification"].is_object()
                       ? raw["verification"] : json::object();
    json ver = json{{"notes", cleanText(jstr(ver_raw, "notes"))}, {"scenarios", json::array()}};
    if (ver["notes"].get<std::string>().size() > 2000) {
        err = "verification.notes 最多 2000 字";
        return false;
    }
    if (ver_raw.contains("scenarios") && ver_raw["scenarios"].is_array()) {
        if (ver_raw["scenarios"].size() > 20) {
            err = "verification.scenarios 最多 20 项";
            return false;
        }
        for (const auto& sc : ver_raw["scenarios"]) {
            if (!sc.is_object()) continue;
            std::string sn = cleanText(jstr(sc, "name"));
            if (sn.empty()) sn = "场景 " + std::to_string(ver["scenarios"].size() + 1);
            json nsc = json{{"name", sn}, {"expected", cleanText(jstr(sc, "expected"))}, {"steps", json::array()}};
            if (sc.contains("steps") && sc["steps"].is_array()) {
                for (const auto& st : sc["steps"]) {
                    if (!st.is_string()) continue;
                    std::string s = cleanText(st.get<std::string>());
                    if (!s.empty() && s.size() <= 500) nsc["steps"].push_back(s);
                }
            }
            ver["scenarios"].push_back(nsc);
        }
    }

    std::string source;
    if (raw.contains("source") && !raw["source"].is_null()) {
        if (!raw["source"].is_string()) {
            err = "source 必须是字符串";
            return false;
        }
        source = raw["source"].get<std::string>();
        if (source.size() > 256 * 1024) {
            err = "source 超过 256KB，请精简实现代码";
            return false;
        }
        if (!source.empty()) {
            if (source.find("rt_plugin_entry") == std::string::npos) {
                err = "source 缺少 rt_plugin_entry 导出";
                return false;
            }
            if (source.find("RT_PLUGIN_INVOKE") == std::string::npos &&
                source.find("rt_plugin_invoke") == std::string::npos) {
                err = "source 缺少 rt_plugin_invoke / RT_PLUGIN_INVOKE 导出";
                return false;
            }
        }
    }
    spec = json{{"schema_version", 1}, {"kind", kind}, {"plugin", mf},
                {"requirements", req}, {"capabilities", caps}, {"ops", ops_norm},
                {"ui", ui_norm}, {"verification", ver}};
    if (!source.empty()) spec["source"] = source;
    if (!buildAnalysis(spec, analysis, err)) return false;
    if (publisher_default)
        analysis["warnings"].push_back("未填写 publisher，已暂用 official；发布到插件仓库前改成所在开发者的 devkey");
    else if (jstr(spec["plugin"], "publisher") == "official")
        analysis["warnings"].push_back("发布者当前是 official；自己的插件请在 plugin.json 填所在开发者 devkey 后再发布");
    if (default_goal)
        analysis["warnings"].push_back("需求目标为空，已按操作列表生成默认目标，建议补全 docs/01-requirements.md");
    if (default_acceptance)
        analysis["warnings"].push_back("验收标准为空，验证计划使用通用构建/调用检查清单");
    {
        json uniq = json::array();
        std::set<std::string> seen;
        for (const auto& w : analysis["warnings"]) {
            std::string s = w.get<std::string>();
            if (seen.insert(s).second) uniq.push_back(s);
        }
        analysis["warnings"] = uniq;
    }
    return true;
}

bool generateFiles(const json& spec, const json& analysis, std::vector<File>& files, std::string& err) {
    files.clear();
    err.clear();
    if (!spec.is_object() || !spec.contains("plugin") || !spec["plugin"].is_object()) {
        err = "spec 缺少 plugin";
        return false;
    }
    const json& p = spec["plugin"];
    std::string kind = jstr(spec, "kind");
    std::string id = jstr(p, "id");
    if (!pluginrepo::validKind(kind) || !pluginrepo::validId(id)) {
        err = "kind 或插件 id 不合法";
        return false;
    }
    json analysis_j = analysis.is_object() ? analysis : json::object();
    if (!analysis_j.contains("summary")) {
        std::string aerr;
        if (!buildAnalysis(spec, analysis_j, aerr)) {
            err = aerr;
            return false;
        }
    }
    std::string ns = id;
    std::replace(ns.begin(), ns.end(), '-', '_');
    const json& ops = spec["ops"];
    const json& ui = spec["ui"];
    const json& caps = spec["capabilities"];
    json kUi = json{{"schema_version", 4}, {"order", jint(ui, "order", 100)},
                    {"category", jstr(ui, "category", "工具")}, {"title", jstr(ui, "title", jstr(p, "name"))},
                    {"nav", json::array()}};
    if (ui.contains("nav") && ui["nav"].is_array() && !ui["nav"].empty()) {
        kUi["nav"] = ui["nav"];
    } else if (ui.contains("cards") && ui["cards"].is_array()) {
        kUi["nav"] = json::array({json{{"id", "main"}, {"label", "功能"}, {"cards", ui["cards"]}}});
    } else {
        kUi["nav"] = json::array();
    }
    std::string ops_json = jdump(ops, 2);
    std::string ui_json = jdump(kUi, 2);

    std::string cpp;
    cpp += "// " + jstr(p, "name") + " 插件（由 rtunnel 插件 IDE 生成，kind=" + kind + "）。\n";
    cpp += "// 先在 libhv 根目录运行 scripts/apply-to-libhv.sh 接入，再按 docs/04-verification.md 实现与验证。\n";
    cpp += "#include \"rt_plugin.h\"\n#include \"plugin_meta_generated.h\"\n#include \"rt_plugin_json.hpp\"\n\n";
    cpp += "#include \"cpputil/json.hpp\"\n\n#include <cstdlib>\n#include <string>\n\nusing nlohmann::json;\n\nnamespace {\n\n";
    cpp += "const char* kOps = " + cppStringLiteral(ops_json) + ";\n\n";
    cpp += "const char* kUi = " + cppStringLiteral(ui_json) + ";\n\n";
    cpp += "const rt_host_api* g_host = nullptr;\n\n";
    cpp += "__attribute__((unused)) std::string strParam(const json& p, const char* key, const std::string& def = std::string()) {\n";
    cpp += "    auto it = p.find(key);\n    if (it == p.end() || !it->is_string()) return def;\n    return it->get<std::string>();\n}\n\n";
    cpp += "__attribute__((unused)) long long intParam(const json& p, const char* key, long long def = 0) {\n";
    cpp += "    auto it = p.find(key);\n    if (it == p.end()) return def;\n";
    cpp += "    if (it->is_number_integer()) return it->get<long long>();\n";
    cpp += "    if (it->is_number_unsigned()) return (long long)it->get<unsigned long long>();\n";
    cpp += "    if (it->is_number_float()) return (long long)it->get<double>();\n";
    cpp += "    if (it->is_string()) return atoll(it->get<std::string>().c_str());\n    return def;\n}\n\n";
    if (jbool(caps, "persist_data", false)) {
        cpp += "__attribute__((unused)) std::string dataPath(const std::string& name) {\n";
        cpp += "    const char* d = (g_host && g_host->data_dir) ? g_host->data_dir() : nullptr;\n";
        cpp += "    if (!d || !*d) return name;\n    return std::string(d) + \"/\" + name;\n}\n\n";
    }
    if (jbool(caps, "root_call", false)) {
        cpp += "__attribute__((unused)) std::string rootCall(const char* op, const std::string& params, int timeout_ms = 9000) {\n";
        cpp += "    if (!g_host || !g_host->root_call) return \"{\\\"ok\\\":false,\\\"error\\\":\\\"root 辅助服务不可用\\\"}\";\n";
        cpp += "    const char* r = g_host->root_call(op, params.c_str(), timeout_ms);\n";
        cpp += "    return r ? std::string(r) : std::string(\"{\\\"ok\\\":false,\\\"error\\\":\\\"root 辅助服务无响应\\\"}\");\n}\n\n";
    }
    for (const auto& op : ops) {
        std::string on = jstr(op, "name");
        cpp += "// op: " + on + " — " + jstr(op, "title") + "\n";
        if (jbool(op, "write", false)) cpp += "// 写操作：宿主负责写权限校验与审计，不要绕过调用入口。\n";
        cpp += "json handle_" + on + "(const json& p) {\n";
        cpp += "    (void)p;\n";
        cpp += "    // TODO: 实现 " + on + "；参数从 JSON 对象 p 读取，返回统一信封。\n";
        const json& params = op["params"];
        for (const auto& param : params) {
            std::string pn = jstr(param, "name");
            std::string pt = jstr(param, "type", "string");
            if (pt == "number") {
                cpp += "    // long long " + pn + " = intParam(p, \"" + pn + "\", 0);\n";
            } else if (pt == "boolean") {
                cpp += "    // bool " + pn + " = p.value(\"" + pn + "\", false);\n";
            } else {
                cpp += "    // std::string " + pn + " = strParam(p, \"" + pn + "\");\n";
            }
        }
        cpp += "    return json{{\"ok\", false}, {\"error\", \"未实现: " + on + "\"}};\n}\n\n";
    }
    cpp += "} // namespace\n\n";
    cpp += "extern \"C\" __attribute__((visibility(\"default\"))) const rt_plugin_desc* rt_plugin_entry(void) {\n";
    cpp += "    static const rt_plugin_desc kDesc = {\n";
    cpp += "        RT_PLUGIN_ABI,\n        rt_plugin_meta_" + ns + "::id,\n        rt_plugin_meta_" + ns + "::name,\n";
    cpp += "        rt_plugin_meta_" + ns + "::version,\n        rt_plugin_meta_" + ns + "::description,\n";
    cpp += "        kUi,\n        kOps,\n        rt_plugin_meta_" + ns + "::arch,\n        nullptr,\n";
    cpp += "        rt_plugin_meta_" + ns + "::default_enabled,\n        __DATE__,\n";
    cpp += "        rt_plugin_meta_" + ns + "::kind,\n        rt_plugin_meta_" + ns + "::host_min,\n    };\n";
    cpp += "    return &kDesc;\n}\n\n";
    cpp += "static json runPlugin(const std::string& op, const json& p) {\n";
    for (const auto& op : ops) {
        std::string on = jstr(op, "name");
        cpp += "    if (op == \"" + on + "\") return handle_" + on + "(p);\n";
    }
    cpp += "    return json{{\"ok\", false}, {\"error\", \"unsupported op: \" + op}};\n}\n\n";
    cpp += "extern \"C\" __attribute__((visibility(\"default\"))) int rt_plugin_init(const rt_host_api* host) {\n";
    cpp += "    g_host = host;\n    return 0;\n}\n\n";
    if (jbool(caps, "background", false)) {
        cpp += "extern \"C\" __attribute__((visibility(\"default\"))) int rt_plugin_busy(void) {\n";
        cpp += "    // TODO: 后台作业运行/待回收时返回非 0，避免宿主空闲回收中断任务。\n";
        cpp += "    return 0;\n}\n\n";
    }
    if (jbool(caps, "stream", false)) {
        cpp += "extern \"C\" __attribute__((visibility(\"default\"))) char* rt_plugin_stream(const char* op, const char* params_json) {\n";
        cpp += "    (void)op;\n    (void)params_json;\n";
        cpp += "    return rtplugin::reply(json{{\"ok\", false}, {\"error\", \"流式 op 尚未实现\"}});\n}\n\n";
    }
    cpp += "RT_PLUGIN_INVOKE(runPlugin, \"" + jstr(p, "name") + "插件执行失败\")\n\n";
    cpp += "extern \"C\" __attribute__((visibility(\"default\"))) void rt_plugin_free(char* s) { free(s); }\n";

    if (spec.contains("source") && spec["source"].is_string() &&
        !spec["source"].get<std::string>().empty()) {
        cpp = spec["source"].get<std::string>();
    }

    std::string root = id + "/";
    auto add = [&](const std::string& path, const std::string& content, unsigned mode, const std::string& lang) {
        files.push_back(File{root + path, content, mode, lang});
    };
    add("AGENTS.md", buildAgentsDoc(spec), 0644, "markdown");
    add("README.md", buildRootReadme(spec), 0644, "markdown");
    add("docs/01-requirements.md", buildRequirementsDoc(spec, analysis_j), 0644, "markdown");
    add("docs/02-functional-model.md", buildModelDoc(spec), 0644, "markdown");
    add("docs/03-design.md", buildDesignDoc(spec, analysis_j), 0644, "markdown");
    add("docs/04-verification.md", buildVerificationDoc(spec, analysis_j), 0644, "markdown");
    json model = json{{"schema_version", 1}, {"kind", kind}, {"plugin", p},
                      {"requirements", spec["requirements"]}, {"capabilities", caps},
                      {"ops", ops}, {"ui", ui}, {"verification", spec["verification"]},
                      {"analysis", analysis_j}};
    add("spec/plugin-model.json", jdump(model, 2) + "\n", 0644, "json");
    std::string plugin_dir = "plugins/" + kind + "/" + id + "/";
    add(plugin_dir + "plugin.json", jdump(p, 2) + "\n", 0644, "json");
    add(plugin_dir + "README.md", buildPluginReadme(spec), 0644, "markdown");
    add(plugin_dir + id + ".cpp", cpp, 0644, "cpp");
    add("scripts/apply-to-libhv.sh", buildApplyScript(spec), 0755, "bash");
    add("scripts/verify.sh", buildVerifyScript(spec), 0755, "bash");
    return true;
}

bool verifySpec(const json& spec, const json& analysis, const std::vector<File>& files,
                json& issues, bool& ok) {
    issues = json::array();
    auto add = [&](const char* sev, const std::string& msg) {
        issues.push_back(json{{"severity", sev}, {"message", msg}});
    };
    auto clampLine = [](const std::string& s) {
        return s.size() > 160 ? s.substr(0, 160) : s;
    };
    (void)analysis;
    if (!spec.is_object() || !spec.contains("plugin") || !spec["plugin"].is_object()) {
        add("error", "spec 缺少 plugin");
        ok = false;
        return true;
    }
    const json& p = spec["plugin"];
    std::string id = jstr(p, "id");
    std::string kind = jstr(spec, "kind");
    if (!pluginrepo::validId(id) || !pluginrepo::validKind(kind)) {
        add("error", "插件 id 或 kind 不合法");
        ok = false;
        return true;
    }
    if (!spec.contains("ops") || !spec["ops"].is_array() || spec["ops"].empty()) {
        add("error", "没有定义任何操作（ops 为空）");
    }
    if (files.empty()) {
        add("error", "模板文件生成结果为空");
    } else {
        bool has_cpp = false, has_manifest = false, has_readme = false;
        for (const auto& f : files) {
            if (f.path.size() >= 4 && f.path.compare(f.path.size() - 4, 4, ".cpp") == 0)
                has_cpp = true;
            if (f.path.find("/plugin.json") != std::string::npos ||
                f.path == "plugin.json")
                has_manifest = true;
            if (f.path.size() >= 9 && f.path.compare(f.path.size() - 9, 9, "README.md") == 0)
                has_readme = true;
        }
        if (!has_cpp) add("error", "生成文件缺少插件源码 .cpp");
        if (!has_manifest) add("error", "生成文件缺少 plugin.json");
        if (!has_readme) add("warning", "生成文件缺少 README.md");
    }
    std::string source;
    if (spec.contains("source") && spec["source"].is_string())
        source = spec["source"].get<std::string>();
    if (source.empty()) {
        add("error", "源码为空（spec.source 缺失），请先开发实现");
    } else {
        if (source.size() > 256 * 1024) add("error", "源码超过 256KB 上限");
        if (source.find("rt_plugin_entry") == std::string::npos)
            add("error", "源码缺少 rt_plugin_entry 导出");
        if (source.find("rt_plugin_free") == std::string::npos)
            add("error", "源码缺少 rt_plugin_free 导出");
        if (source.find("RT_PLUGIN_INVOKE") == std::string::npos &&
            source.find("rt_plugin_invoke") == std::string::npos)
            add("error", "源码缺少 rt_plugin_invoke / RT_PLUGIN_INVOKE 导出");
        if (source.find("TODO") != std::string::npos)
            add("error", "源码仍残留 TODO 占位，请实现完整逻辑");
        if (source.find("未实现") != std::string::npos)
            add("error", "源码仍残留“未实现”占位返回，请实现完整逻辑");

        // include 白名单：允许标准头、指定系统头与插件 SDK 头，阻止引用仓库内部实现。
        static const std::set<std::string> kQuotedAllowed = {
            "rt_plugin.h", "plugin_meta_generated.h", "rt_plugin_json.hpp",
            "cpputil/json.hpp"};
        static const std::set<std::string> kAngleAllowed = {
            // C 标准头
            "assert.h", "ctype.h", "errno.h", "float.h", "inttypes.h", "limits.h",
            "locale.h", "math.h", "setjmp.h", "signal.h", "stdarg.h", "stddef.h",
            "stdint.h", "stdio.h", "stdlib.h", "string.h", "time.h", "wchar.h",
            "wctype.h", "stdbool.h", "stdalign.h", "stdnoreturn.h", "stdatomic.h",
            "threads.h", "uchar.h", "complex.h", "fenv.h", "iso646.h", "tgmath.h",
            // C++ 标准头
            "algorithm", "array", "atomic", "bitset", "cassert", "cctype", "cerrno",
            "cfloat", "chrono", "cinttypes", "climits", "clocale", "cmath",
            "condition_variable", "csetjmp", "csignal", "cstdarg", "cstddef",
            "cstdint", "cstdio", "cstdlib", "cstring", "ctime", "cwchar", "cwctype",
            "deque", "exception", "fstream", "functional", "future", "initializer_list",
            "iomanip", "ios", "iosfwd", "iostream", "istream", "iterator", "limits",
            "list", "locale", "map", "memory", "mutex", "new", "numeric", "ostream",
            "queue", "random", "ratio", "regex", "set", "sstream", "stack",
            "stdexcept", "streambuf", "string", "system_error", "thread", "tuple",
            "type_traits", "typeindex", "typeinfo", "unordered_map", "unordered_set",
            "utility", "valarray", "vector", "cstdbool", "cstddef", "cstdint",
            // POSIX 常用头
            "unistd.h", "fcntl.h", "poll.h", "dirent.h", "pthread.h", "netdb.h", "pwd.h",
            "arpa/inet.h", "netinet/in.h", "sys/types.h", "sys/stat.h", "sys/wait.h",
            "sys/socket.h", "sys/ioctl.h", "sys/utsname.h", "sys/time.h", "ifaddrs.h",
            "termios.h", "syslog.h", "utime.h", "mntent.h", "sys/statvfs.h"};
        size_t pos = 0;
        while (pos < source.size()) {
            size_t nl = source.find('\n', pos);
            std::string line = source.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            pos = nl == std::string::npos ? source.size() : nl + 1;
            std::string t = trim(line);
            if (t.rfind("#include", 0) != 0) continue;
            size_t q1 = t.find('"');
            size_t a1 = t.find('<');
            if (q1 != std::string::npos) {
                size_t q2 = t.find('"', q1 + 1);
                if (q2 == std::string::npos) {
                    add("error", "#include 格式不完整: " + clampLine(t));
                    continue;
                }
                std::string inc = t.substr(q1 + 1, q2 - q1 - 1);
                if (inc.find("..") != std::string::npos || (!inc.empty() && inc[0] == '/')) {
                    add("error", "禁止 include 相对/绝对路径: " + inc);
                } else if (!kQuotedAllowed.count(inc)) {
                    add("error", "include 不在白名单内: " + inc +
                                      "（仅允许 rt_plugin.h / plugin_meta_generated.h / "
                                      "rt_plugin_json.hpp / cpputil/json.hpp）");
                }
            } else if (a1 != std::string::npos) {
                size_t a2 = t.find('>', a1 + 1);
                if (a2 == std::string::npos) {
                    add("error", "#include 格式不完整: " + clampLine(t));
                    continue;
                }
                std::string inc = t.substr(a1 + 1, a2 - a1 - 1);
                if (inc.find("..") != std::string::npos || (!inc.empty() && inc[0] == '/')) {
                    add("error", "禁止 include 相对/绝对路径: " + inc);
                } else if (!kAngleAllowed.count(inc)) {
                    add("error", "系统头文件不在白名单内: " + inc);
                }
            }
        }
    }
    ok = true;
    for (const auto& it : issues) {
        if (it.is_object() && it.value("severity", std::string()) == "error") {
            ok = false;
            break;
        }
    }
    return true;
}

bool packageProject(const std::string& plugin_id, const std::vector<File>& files,
                    std::string& tar_gz, std::string& filename, std::string& err) {
    if (!pluginrepo::validId(plugin_id)) {
        err = "插件 id 不合法";
        return false;
    }
    std::vector<pluginrepo::TarFile> tfiles;
    size_t total = 0;
    for (const auto& f : files) {
        if (f.path.empty() || f.path[0] == '/' || f.path.find("..") != std::string::npos) {
            err = "生成文件路径不合法: " + f.path;
            return false;
        }
        total += f.content.size();
        if (total > 1024 * 1024) {
            err = "生成文件总大小超过 1MB";
            return false;
        }
        tfiles.push_back(pluginrepo::TarFile{f.path, f.content, f.mode});
    }
    if (!pluginrepo::tarGz(tfiles, tar_gz, err)) return false;
    std::string version = "0.1.0";
    for (const auto& f : files) {
        if (f.path.size() >= 11 && f.path.compare(f.path.size() - 11, 11, "plugin.json") == 0) {
            json j = json::parse(f.content, nullptr, false);
            if (j.is_object() && j.contains("version") && j["version"].is_string())
                version = j["version"].get<std::string>();
            break;
        }
    }
    filename = plugin_id + "-plugin-ide-" + version + ".tar.gz";
    return true;
}

} // namespace pluginide
