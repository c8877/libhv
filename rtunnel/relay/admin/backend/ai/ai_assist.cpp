// 表单内的 AI 辅助：给定页面、操作、字段定义、当前值和已加载的上下文，返回逐字段建议。
// 只生成草稿，不执行任何设备操作——填入与提交仍由页面和原有接口完成。
#include "ai/ai_internal.hpp"

#include "core/api_reply.hpp"
#include "common/logging.hpp"

#include <string>

using nlohmann::json;

namespace {

bool fieldKeyOk(const std::string& k) {
    if (k.empty() || k.size() > 32) return false;
    for (size_t i = 0; i < k.size(); ++i) {
        char c = k[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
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

// 模型偶尔会包一层 ```json，或前后带一句话：取最外层的一对花括号再解析。
json parseLooseJson(const std::string& text) {
    std::string s = text;
    size_t a = s.find('{');
    size_t b = s.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return json::object();
    json j = json::parse(s.substr(a, b - a + 1), nullptr, false);
    return j.is_discarded() ? json::object() : j;
}

// 建议值统一成字符串：页面上的输入框都是字符串，数字/布尔转一下即可；
// 数组（如 DNS）按空格拼起来，和表单里的写法一致。
std::string valueText(const json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number_unsigned()) return std::to_string(v.get<unsigned long long>());
    if (v.is_number_float()) return v.dump();
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    if (v.is_array()) {
        std::string out;
        for (size_t i = 0; i < v.size() && i < 8; ++i) {
            if (!v[i].is_string() && !v[i].is_number()) continue;
            std::string one = valueText(v[i]);
            if (one.empty()) continue;
            out += (out.empty() ? "" : " ") + one;
        }
        return out;
    }
    return std::string();
}

}  // namespace

int handleAiAssist(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string subject = aiSubject(currentActorSnapshot());
    AiProfile prof = loadAiProfile(*d.db, d.cfg->db_path, subject);
    if (!prof.ready()) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, prof.missing());
        return (int)ctx->response->status_code;
    }

    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        apiBad(ctx, "请求体不是 JSON 对象");
        return (int)ctx->response->status_code;
    }

    std::string page = clampText(req.value("page", std::string()), 48);
    std::string action = clampText(req.value("action", std::string()), 32);
    std::string devid = clampText(req.value("devid", std::string()), 64);
    std::string intent = clampText(req.value("intent", std::string()), 600);
    std::string focus = clampText(req.value("focus", std::string()), 32);
    std::string form_key = clampText(req.value("form_key", std::string()), 96);
    if (!devid.empty() && !ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
        return (int)ctx->response->status_code;
    }

    // 提示词库：form_key = 页面路由 + 表单 id。字段定义优先取这里，
    // 页面只要报 key 就能用；请求里带的 fields 只是覆盖/补充（老页面兼容）。
    json form;
    if (!form_key.empty()) form = aiFormResolve(*d.db, form_key);
    if (!form.empty() && !form.value("enabled", true)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "这张表单的 AI 辅助已关闭");
        return (int)ctx->response->status_code;
    }

    json fields = json::array();
    // enum 的候选值、int 的范围也带给模型和校验层：模型只能从候选里选，校验层按同一份判
    auto pushField = [&](const json& f) {
        if (!f.is_object() || fields.size() >= 32) return;
        std::string key = f.value("key", std::string());
        if (!fieldKeyOk(key)) return;
        for (auto& x : fields)
            if (x.value("key", std::string()) == key) return;
        json o;
        o["key"] = key;
        o["label"] = clampText(f.value("label", key), 40);
        o["type"] = clampText(f.value("type", std::string("text")), 16);
        o["hint"] = clampText(f.value("hint", std::string()), 160);
        o["required"] = f.value("required", false);
        if (f.contains("options") && f["options"].is_array() && !f["options"].empty()) {
            json opts = json::array();
            for (auto& x : f["options"]) {
                if (opts.size() >= 24) break;
                if (x.is_string()) opts.push_back(clampText(x.get<std::string>(), 48));
                else if (x.is_number_integer()) opts.push_back(std::to_string(x.get<long long>()));
            }
            if (!opts.empty()) o["options"] = opts;
        }
        if (f.contains("min") && f["min"].is_number()) o["min"] = f["min"];
        if (f.contains("max") && f["max"].is_number()) o["max"] = f["max"];
        fields.push_back(o);
    };
    // 库里的定义是主线（同一张表在所有页面上标签一致），请求里的只补缺
    if (!form.empty() && form.contains("fields") && form["fields"].is_array()) {
        for (auto& f : form["fields"]) pushField(f);
    }
    if (req.contains("fields") && req["fields"].is_array()) {
        for (auto& f : req["fields"]) pushField(f);
    }
    if (fields.empty()) {
        apiBad(ctx, "缺少字段定义");
        return (int)ctx->response->status_code;
    }
    if (!focus.empty()) {
        bool found = false;
        for (auto& f : fields)
            if (f.value("key", std::string()) == focus) found = true;
        if (!found) focus.clear();
    }

    json values = json::object();
    if (req.contains("values") && req["values"].is_object()) {
        for (auto it = req["values"].begin(); it != req["values"].end(); ++it) {
            if (!fieldKeyOk(it.key())) continue;
            std::string v = valueText(it.value());
            if (v.size() > 200) continue;
            values[it.key()] = v;
        }
    }

    // 上下文只接受前端已经取到的数据；过大就丢掉，避免把整页塞进模型
    json context = json::object();
    if (req.contains("context") && req["context"].is_object()) {
        if (req["context"].dump().size() <= 20000)
            context = req["context"];
        else
            context["note"] = "页面上下文过大，已省略；需要更多信息请在 intent 里说明";
    }
    // nmap 的侵入式脚本：只有用户自己在话里点了名（口令猜解/利用）才允许，校验层据此放行
    if (form_key == "device.nmap.scan") {
        std::string li;
        for (char c : intent) li += char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        bool intrusive = li.find("brute") != std::string::npos || li.find("exploit") != std::string::npos ||
                         intent.find("口令") != std::string::npos || intent.find("暴力") != std::string::npos ||
                         intent.find("破解") != std::string::npos || intent.find("弱口令") != std::string::npos;
        context["intrusive"] = intrusive;
    }

    std::string rules =
        "你是 rtunnel 运维管理台的表单助手。用户正停在一个具体表单上，你只负责把字段填成可用、"
        "安全的值，并说明依据。\n"
        "规则：\n"
        "1. 只输出一个 JSON 对象，不要 markdown 代码块，不要任何额外文字。\n"
        "2. 只能使用 fields 里给出的 key，绝对不要新增字段。\n"
        "3. 给出的值必须符合该字段的 type 与 hint：cidr=地址/前缀，ip=单个 IPv4，"
        "dns=空格分隔的 IP，int=整数（有 min/max 时必须落在范围内），bool=true/false，"
        "enum=只能从 options 里选一个（没有 options 就按 hint 列出的选项），"
        "list=英文逗号分隔，argv=每行一段，text=文本。\n"
        "4. 依据必须来自 context 里的事实；不要编造地址、名称、占用情况或上下文里没有的选项。"
        "required=true 的字段必须给：拿不准时给最保守的可行值，并在 warnings 里写明要人工确认；"
        "非必填字段没有依据就少给，在 summary 里说明还缺什么。\n"
        "5. 如果变更会切断管理通道、改掉默认路由、影响在用的地址或服务，写进 warnings。\n"
        "6. 全部用中文，summary ≤ 60 字，每条 reason/warning ≤ 60 字。\n"
        "输出格式：{\"summary\":\"…\",\"fields\":{\"<key>\":\"值\"},"
        "\"reasons\":{\"<key>\":\"依据\"},\"warnings\":[\"…\"],"
        "\"risk\":\"normal|warn|high\"}";

    // 地址类字段才需要避开邻居/网关，别的表单别被这句话带偏
    bool hasAddr = false;
    for (auto& f : fields) {
        std::string t = f.value("type", std::string());
        if (t == "cidr" || t == "ip") hasAddr = true;
    }
    if (hasAddr)
        rules += "地址字段：context.neighbors 是网段内已经出现过的地址，给新地址时必须避开它和网关。\n";

    if (!form.empty() && !form.value("prompt", std::string()).empty()) {
        rules += "\n这张表单（" + form.value("title", form_key) + "）的额外要求：\n";
        rules += form.value("prompt", std::string());
    }

    json sys;
    sys["role"] = "system";
    sys["content"] = rules;

    json payload;
    payload["form"] = form_key;
    payload["page"] = page.empty() ? form.value("page", std::string()) : page;
    payload["action"] = action.empty() ? form.value("action", std::string()) : action;
    payload["devid"] = devid;
    payload["intent"] = intent;
    payload["focus"] = focus;
    payload["fields"] = fields;
    payload["values"] = values;
    payload["context"] = context;

    json usr;
    usr["role"] = "user";
    usr["content"] = payload.dump(-1, ' ', false, json::error_handler_t::replace);
    json messages = json::array({sys, usr});

    std::string endpoint = prof.endpoint;
    std::string model = prof.model;
    std::string key = prof.key;
    bool insecure = prof.insecure;
    std::string actor = currentActorLabel();
    if (actor.empty()) actor = "anonymous";

    const bool evalCall = !ctx->header("X-AI-Eval").empty();
    d.spawn([d, ctx, endpoint, model, key, insecure, messages, fields, focus, page, action, actor,
             form_key, values, context, evalCall]() {
        json msgs = messages;
        json out = json::object();
        json of = json::object();
        json reasons = json::object();
        std::string finish;
        std::string content;
        std::string violation;
        std::string firstErr;   // 第一次没通过校验的原因：重试若连字段都没给，也要报这个
        bool have = false;

        // 最多两轮：第一轮不过校验就带着原因让模型改一次，还不过就拒绝。
        // 不追求“总能给出值”——给错值比不给更麻烦。
        // 推理类模型（deepseek-reasoner 等）的思维链也算 completion_tokens：被截断时
        // 先加预算重来一次（不占修正轮），实在不行才报错——不能指望用户自己换模型。
        int maxTok = 2400;
        bool bumped = false;
        for (int attempt = 0; attempt < 2 && !have; ++attempt) {
            json doc;
            std::string err;
            if (!aiModelJson(endpoint, key, model, msgs, maxTok, 0.2, 60, insecure, doc, err)) {
                json resp;
                resp["error"] = err;
                sendIfRunning(d, ctx, HTTP_STATUS_BAD_GATEWAY,
                              resp.dump(-1, ' ', false, json::error_handler_t::replace));
                return;
            }
            content.clear();
            finish.clear();
            if (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty()) {
                json ch = doc["choices"][0];
                finish = ch.value("finish_reason", std::string());
                json msg = ch.contains("message") ? ch["message"] : json::object();
                if (msg.contains("content") && msg["content"].is_string())
                    content = msg["content"].get<std::string>();
            }
            out = parseLooseJson(content);

            of = json::object();
            reasons = json::object();
            // 模型偶尔把字段平铺在顶层、或塞进 values：这两种也认，只取 fields 里声明过的 key
            json src = json::object();
            if (out.contains("fields") && out["fields"].is_object()) src = out["fields"];
            else if (out.contains("values") && out["values"].is_object()) src = out["values"];
            else if (out.is_object()) src = out;
            if (!src.empty()) {
                for (auto& f : fields) {
                    std::string k = f.value("key", std::string());
                    if (k.empty() || !src.contains(k)) continue;
                    std::string v = valueText(src[k]);
                    if (v.empty() || v.size() > 200) continue;
                    of[k] = v;
                    if (out.contains("reasons") && out["reasons"].is_object() &&
                        out["reasons"].contains(k) && out["reasons"][k].is_string())
                        reasons[k] = clampText(out["reasons"][k].get<std::string>(), 200);
                }
            }
            if (of.empty() && finish == "length" && !bumped) {
                bumped = true;
                maxTok = 4096;
                --attempt;   // 加预算重来，不算一次修正
                logf_("[ai] assist truncated, retry with %d tokens: form=%s", maxTok,
                      form_key.c_str());
                continue;
            }
            if (of.empty()) {
                logf_("[ai] assist empty fields: form=%s finish=%s raw=%s", form_key.c_str(),
                      finish.c_str(), clampText(content, 400).c_str());
                if (attempt == 0) {
                    // 空响应 / 全是解释文字：模型偶发抽风，重来一次，别把一次抖动当成「不会」
                    msgs.push_back({{"role", "assistant"}, {"content", content.empty() ? "（空）" : content}});
                    msgs.push_back({{"role", "user"},
                                    {"content", "只输出那个 JSON 对象，不要任何解释、前后缀或 markdown。"
                                                "字段要求与上面完全一致。"}});
                    continue;
                }
                violation = !firstErr.empty()
                                ? firstErr
                                : ((finish == "length")
                                       ? "模型输出被截断（思维链占满了预算），换一个非推理模型或缩短说明再试"
                                       : "模型没有给出可用的建议，换个说法再试一次");
                break;
            }

            violation = aiValidateSuggestion(form_key, fields, of, values, context);
            if (violation.empty()) {
                have = true;
                break;
            }
            logf_("[ai] assist rejected: form=%s why=%s attempt=%d got=%s", form_key.c_str(),
                  violation.c_str(), attempt + 1, clampText(of.dump(), 300).c_str());
            if (firstErr.empty()) firstErr = violation;
            if (attempt == 0) {
                msgs.push_back({{"role", "assistant"}, {"content", content}});
                msgs.push_back({{"role", "user"},
                                {"content", "上一版没通过校验：" + violation +
                                                "。请按上面同样的 JSON 格式修正这一处，不要改其它字段。"}});
            }
        }

        if (!have) {
            json resp;
            resp["error"] = violation.empty() ? "没有给出可用的建议"
                                              : ("AI 给的值没通过校验：" + violation);
            sendIfRunning(d, ctx, HTTP_STATUS_UNPROCESSABLE_ENTITY,
                          resp.dump(-1, ' ', false, json::error_handler_t::replace));
            return;
        }
        // 字段级调用只回一个字段，避免把整张表都改掉
        if (!focus.empty() && of.contains(focus)) {
            json one = json::object();
            one[focus] = of[focus];
            of = one;
            if (reasons.contains(focus)) {
                json r = json::object();
                r[focus] = reasons[focus];
                reasons = r;
            }
        }

        json warnings = json::array();
        if (out.contains("warnings") && out["warnings"].is_array()) {
            for (auto& w : out["warnings"]) {
                if (!w.is_string()) continue;
                warnings.push_back(clampText(w.get<std::string>(), 200));
                if (warnings.size() >= 4) break;
            }
        }
        std::string risk = out.value("risk", std::string("normal"));
        if (risk != "normal" && risk != "warn" && risk != "high") risk = "normal";

        json data;
        data["summary"] = clampText(out.value("summary", std::string()), 200);
        data["fields"] = of;
        data["reasons"] = reasons;
        data["warnings"] = warnings;
        data["risk"] = risk;

        long long sid = 0;
        // 评测台（run-eval.mjs）发的请求不算真实使用：混进来会把采纳率拉到底，
        // 让「哪张表该改」的判断完全失效。它自己带 X-AI-Eval: 1。
        if (!form_key.empty() && !evalCall)
            d.db->aiAssistLogAdd(form_key, actor, of.dump(), risk, sid);

        json resp;
        resp["ok"] = true;
        resp["data"] = data;
        if (sid > 0) resp["id"] = sid;
        resp["model"] = model;
        sendIfRunning(d, ctx, resp.dump(-1, ' ', false, json::error_handler_t::replace));
        std::string target = page.empty() ? std::string("-") : page;
        std::string detail = "fields=" + std::to_string(of.size()) + " risk=" + risk;
        if (!form_key.empty()) detail += " form=" + form_key;
        aiAudit(*d.audit, "ai:assistant|" + actor, "ai.assist", target, action, "ok", detail,
                std::string());
    });

    return HTTP_STATUS_NEXT;
}
