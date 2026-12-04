// 表单内的 AI 辅助：给定页面、操作、字段定义、当前值和已加载的上下文，返回逐字段建议。
// 只生成草稿，不执行任何设备操作——填入与提交仍由页面和原有接口完成。
#include "ai/ai_internal.hpp"

#include "core/api_reply.hpp"
#include "common/logging.hpp"

#include <algorithm>
#include <cstdlib>
#include <string>

using nlohmann::json;

namespace {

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

    // 字段级用字段自己的提示词；整表才用整表提示词。两者关注点不同：
    // 整表要讲字段之间的取舍，单字段只讲这个值怎么定，不能互相复用。
    json fieldPrompts = (form.contains("field_prompts") && form["field_prompts"].is_object())
                            ? form["field_prompts"]
                            : json::object();
    std::string fieldPrompt;
    std::string focusLabel = focus;
    json focusDefs = json::array();
    for (auto& f : fields) {
        if (f.value("key", std::string()) != focus) continue;
        focusLabel = f.value("label", focus);
        focusDefs.push_back(f);
    }
    if (!focus.empty() && fieldPrompts.contains(focus) && fieldPrompts[focus].is_string())
        fieldPrompt = fieldPrompts[focus].get<std::string>();

    const bool fieldMode = !focus.empty();
    const int wantOptions = fieldMode ? 10 : 8;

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
        "4. 字段覆盖：fields 里每个 key 都要处理，不能漏。有把握就给值；没把握就给最保守的可行值"
        "（bool 给 false，enum 选最保守的选项，int 取范围内最小可用值），并在该方案的 warnings 里"
        "注明要人工确认；完全无法判断就给空字符串 \"\" 并把 key 写进 missing。"
        "required=true 的字段必须给出非空值，不能改进 missing。\n"
        "5. 依据必须来自 context 里的事实；不要编造地址、名称、占用情况或上下文里没有的选项。\n"
        "6. 如果变更会切断管理通道、改掉默认路由、影响在用的地址或服务，写进 warnings。\n"
        "7. 全部用中文；每个方案的 summary ≤ 30 字；reasons 只写最关键的 1-2 个字段，"
        "其余字段不用写理由，每条 reason/warning ≤ 40 字。\n"
        "8. 方案之间要有实质差异（保守 / 省事 / 性能优先 / 就地最小改动），不要只改一两个字；"
        "有地址/端口/数值字段时，每个方案至少让其中一个值不同，重复的方案会被直接丢弃。\n";

    // 地址类字段才需要避开邻居/网关，别的表单别被这句话带偏
    bool hasAddr = false;
    for (auto& f : fields) {
        std::string t = f.value("type", std::string());
        if (t == "cidr" || t == "ip") hasAddr = true;
    }
    if (hasAddr)
        rules += "地址字段：context.neighbors 是网段内已经出现过的地址，给新地址时必须避开它和网关。\n";

    if (fieldMode) {
        rules += "\n这次只填一个字段：focus=" + focus + "（「" + focusLabel + "」）。" +
                 "请在 options 里给 " + std::to_string(wantOptions) +
                 " 个候选值，按推荐度排序：第一个 score=10，最后一个 score=1，score 互不相同。"
                 "每个候选的 fields 与 reasons 里只能有 " + focus +
                 " 这一个 key；候选值之间要真的不同（不同位置/不同粒度/不同风险），不要重复。\n";
        if (!fieldPrompt.empty()) rules += "这个字段的额外要求：\n" + fieldPrompt + "\n";
    } else {
        rules += "\n请在 options 里给 " + std::to_string(wantOptions) +
                 " 个完整的填写方案，每个方案都要覆盖 fields 里的全部 key"
                 "（确实无法判断的写进 missing）。第一个 score=10，按推荐度递减，score 互不相同，"
                 "第一个必须是你最推荐的方案。\n";
        if (!form.empty() && !form.value("prompt", std::string()).empty()) {
            rules += "\n这张表单（" + form.value("title", form_key) + "）的额外要求：\n";
            rules += form.value("prompt", std::string());
            rules += "\n";
        }
    }

    rules +=
        "输出格式：{\"summary\":\"…\",\"options\":[{\"score\":10,\"summary\":\"…\","
        "\"fields\":{\"<key>\":\"值\"},\"reasons\":{\"<key>\":\"依据\"},"
        "\"missing\":[\"<key>\"],\"warnings\":[\"…\"],\"risk\":\"normal|warn|high\"}]}";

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
    d.spawn([d, ctx, endpoint, model, key, insecure, messages, fields, focus, focusDefs, focusLabel,
             fieldMode, wantOptions, page, action, actor, form_key, values, context, evalCall]() {
        json msgs = messages;
        json bestOpts = json::array();
        json bestOut = json::object();
        std::string finish;
        std::string content;
        std::string violation;
        bool have = false;

        // 最多两轮：第一轮不完整/不过校验就带着原因让模型补一次，还不行就用第一轮的兜底。
        // 不追求“总能给出值”——给错值比不给更麻烦。
        // 推理类模型（deepseek-reasoner 等）的思维链也算 completion_tokens：被截断时
        // 先加预算、并让它少给几个方案重来一次（不占修正轮），实在不行才报错。
        int maxTok = fieldMode ? 3200 : 6144;
        bool bumped = false;
        for (int attempt = 0; attempt < 2 && !have; ++attempt) {
            json doc;
            std::string err;
            if (!aiModelJson(endpoint, key, model, msgs, maxTok, 0.2, 90, insecure, doc, err)) {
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
            json out = parseLooseJson(content);

            // 认三种形状：options 数组、单个 fields/values、字段平铺在顶层
            json raw = json::array();
            if (out.contains("options") && out["options"].is_array()) raw = out["options"];
            else if (out.contains("fields") || out.contains("values")) raw.push_back(out);
            else if (out.is_object() && !out.empty()) raw.push_back(out);

            json opts = json::array();
            std::string optErr;
            for (auto& item : raw) {
                if (!item.is_object() || opts.size() >= 12) break;
                json src = json::object();
                if (item.contains("fields") && item["fields"].is_object()) src = item["fields"];
                else if (item.contains("values") && item["values"].is_object()) src = item["values"];
                else src = item;

                json fo = json::object();
                json ro = json::object();
                for (auto& f : fields) {
                    std::string k = f.value("key", std::string());
                    if (k.empty() || !src.contains(k)) continue;
                    std::string v = valueText(src[k]);
                    if (v.empty() || v.size() > 200) continue;
                    fo[k] = v;
                    if (item.contains("reasons") && item["reasons"].is_object() &&
                        item["reasons"].contains(k) && item["reasons"][k].is_string())
                        ro[k] = clampText(item["reasons"][k].get<std::string>(), 200);
                }
                if (fo.empty()) continue;
                // 字段级：只保留 focus，模型顺手给的其它字段丢掉
                if (fieldMode) {
                    if (!fo.contains(focus)) continue;
                    json one = json::object();
                    one[focus] = fo[focus];
                    fo = one;
                    json r1 = json::object();
                    if (ro.contains(focus)) r1[focus] = ro[focus];
                    ro = r1;
                }
                // 字段级只校验这一个字段；整表按整张表校验（含必填）
                std::string vErr = aiValidateSuggestion(form_key, fieldMode ? focusDefs : fields,
                                                        fo, values, context);
                if (!vErr.empty()) {
                    if (optErr.empty()) {
                        optErr = vErr;
                        logf_("[ai] assist option rejected: form=%s focus=%s why=%s got=%s",
                              form_key.c_str(), focus.c_str(), vErr.c_str(),
                              clampText(fo.dump(), 160).c_str());
                    }
                    continue;
                }

                int score = 10 - (int)opts.size();
                if (item.contains("score")) {
                    if (item["score"].is_number_integer())
                        score = item["score"].get<int>();
                    else if (item["score"].is_string())
                        score = atoi(item["score"].get<std::string>().c_str());
                }
                if (score > 10) score = 10;
                if (score < 1) score = 1;

                // missing：整表方案里「没填的字段」，页面上要能看出是哪些
                json miss = json::array();
                if (!fieldMode) {
                    if (item.contains("missing") && item["missing"].is_array()) {
                        for (auto& m : item["missing"]) {
                            if (!m.is_string()) continue;
                            std::string mk = m.get<std::string>();
                            bool declared = false;
                            for (auto& f : fields)
                                if (f.value("key", std::string()) == mk) declared = true;
                            if (!declared || fo.contains(mk)) continue;
                            bool dup = false;
                            for (auto& x : miss)
                                if (x.get<std::string>() == mk) dup = true;
                            if (!dup) miss.push_back(mk);
                        }
                    }
                    // 模型没交代的也列出来，别让字段静默消失
                    for (auto& f : fields) {
                        std::string k = f.value("key", std::string());
                        if (fo.contains(k)) continue;
                        bool dup = false;
                        for (auto& x : miss)
                            if (x.get<std::string>() == k) dup = true;
                        if (!dup) miss.push_back(k);
                    }
                }

                json w = json::array();
                if (item.contains("warnings") && item["warnings"].is_array()) {
                    for (auto& x : item["warnings"]) {
                        if (!x.is_string()) continue;
                        w.push_back(clampText(x.get<std::string>(), 200));
                        if (w.size() >= 4) break;
                    }
                }
                std::string risk = item.value("risk", std::string("normal"));
                if (risk != "normal" && risk != "warn" && risk != "high") risk = "normal";
                // 改的是设备正在用的接口地址，最轻也是「需要确认」：不让模型偶尔给 normal
                if (form_key == "sysop.network.net_static" && risk == "normal") risk = "warn";

                json opt;
                opt["score"] = score;
                opt["summary"] = clampText(item.value("summary", std::string()), 200);
                opt["fields"] = fo;
                opt["reasons"] = ro;
                opt["missing"] = miss;
                opt["warnings"] = w;
                opt["risk"] = risk;
                opts.push_back(opt);
            }

            // 去重（同一组值只留第一条）并按分数从高到低
            json uniq = json::array();
            for (auto& o : opts) {
                bool same = false;
                for (auto& u : uniq)
                    if (u["fields"].dump() == o["fields"].dump()) same = true;
                if (!same) uniq.push_back(o);
            }
            std::sort(uniq.begin(), uniq.end(), [](const json& a, const json& b) {
                return a.value("score", 0) > b.value("score", 0);
            });
            opts = uniq;

            if (opts.empty() && finish == "length" && !bumped) {
                bumped = true;
                maxTok = 8192;
                --attempt;   // 加预算重来，不算一次修正
                logf_("[ai] assist truncated, retry with %d tokens: form=%s", maxTok,
                      form_key.c_str());
                // 只加预算往往还是被思维链吃光：这次明确少给几个方案，先把 JSON 收完整
                msgs.push_back({{"role", "assistant"}, {"content", content.empty() ? "（空）" : content}});
                msgs.push_back({{"role", "user"},
                                {"content", "输出被截断了。这次" +
                                                std::string(fieldMode ? "只给 5 个候选" : "只给 4 个方案") +
                                                "，summary 与 reason 各不超过 20 字，其余要求不变。"}});
                continue;
            }
            if (opts.empty()) {
                logf_("[ai] assist empty options: form=%s finish=%s why=%s raw=%s", form_key.c_str(),
                      finish.c_str(), optErr.c_str(), clampText(content, 400).c_str());
                if (attempt == 0) {
                    msgs.push_back({{"role", "assistant"}, {"content", content.empty() ? "（空）" : content}});
                    if (!optErr.empty()) {
                        // 有方案但都被校验拦下：带着原因让它改，别说成“没输出”
                        msgs.push_back({{"role", "user"},
                                        {"content", "上一版没通过校验：" + optErr +
                                                        "。请按同样的 JSON 格式修正这一处，其它方案保持原样。"}});
                    } else {
                        // 空响应 / 全是解释文字：模型偶发抽风，重来一次，别把一次抖动当成「不会」
                        msgs.push_back({{"role", "user"},
                                        {"content", "只输出那个 JSON 对象，不要任何解释、前后缀或 markdown。"
                                                    "字段要求与上面完全一致，options 里每个方案都要给值。"}});
                    }
                    continue;
                }
                violation = !optErr.empty()
                                ? optErr
                                : ((finish == "length")
                                       ? "模型输出被截断（思维链占满了预算），换一个非推理模型或缩短说明再试"
                                       : "模型没有给出可用的建议，换个说法再试一次");
                break;
            }

            bestOpts = opts;
            bestOut = out;
            // 第一轮不够好：字段没交代、或方案数太少，带着具体要求让模型补一次（旧方案留着兜底）
            std::string gap;
            if (!fieldMode) {
                for (auto& k : opts[0]["missing"]) {
                    if (!k.is_string()) continue;
                    gap += (gap.empty() ? "" : "、") + k.get<std::string>();
                }
            }
            std::string few;
            if (opts.size() < 6)
                few = "现在只有 " + std::to_string(opts.size()) + " 个方案，期望 " +
                      std::to_string(wantOptions) + " 个";
            if ((!gap.empty() || !few.empty()) && attempt == 0) {
                logf_("[ai] assist incomplete: form=%s missing=%s options=%d", form_key.c_str(),
                      gap.c_str(), (int)opts.size());
                std::string ask = "这一版还不完整：";
                if (!gap.empty()) ask += "这些字段没给值：" + gap + "。";
                if (!few.empty()) ask += few + "。";
                ask += "请补齐方案数与字段覆盖：重复的值会被直接去重丢弃，"
                       "每个方案至少要有一个字段不同（地址/端口/数量/风险），不要只改 summary；"
                       "其余格式不变。";
                msgs.push_back({{"role", "assistant"}, {"content", content}});
                msgs.push_back({{"role", "user"}, {"content", ask}});
                continue;
            }
            have = true;
        }

        if (!have && !bestOpts.empty()) have = true;   // 第二轮更差时用第一轮兜底

        if (!have) {
            json resp;
            resp["error"] = violation.empty() ? "没有给出可用的建议"
                                              : ("AI 给的值没通过校验：" + violation);
            sendIfRunning(d, ctx, HTTP_STATUS_UNPROCESSABLE_ENTITY,
                          resp.dump(-1, ' ', false, json::error_handler_t::replace));
            return;
        }

        json top = bestOpts[0];
        json of = top["fields"];
        std::string risk = top.value("risk", std::string("normal"));
        std::string summary = bestOut.value("summary", std::string());
        if (summary.empty()) summary = top.value("summary", std::string());

        json data;
        data["summary"] = clampText(summary, 200);
        data["mode"] = fieldMode ? "field" : "form";
        // options 是按 score 从高到低排好的候选；顶层 fields 就是第一条，页面/评测沿用
        data["options"] = bestOpts;
        data["fields"] = of;
        data["reasons"] = top["reasons"];
        data["missing"] = top["missing"];
        data["warnings"] = top["warnings"];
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
        std::string detail = "fields=" + std::to_string(of.size()) + " options=" +
                             std::to_string(bestOpts.size()) + " risk=" + risk;
        if (!form_key.empty()) detail += " form=" + form_key;
        aiAudit(*d.audit, "ai:assistant|" + actor, "ai.assist", target, action, "ok", detail,
                std::string());
    });

    return HTTP_STATUS_NEXT;
}
