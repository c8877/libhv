// AI 对话：单次模型调用、预热备忘、流式回答与工具循环、连通性测试。
#include "ai/ai_internal.hpp"
#include "ai/ai_prompt_library.hpp"

#include "core/api_reply.hpp"
#include "common/logging.hpp"
#include "cpputil/hstring.h"
#include "http/client/HttpClient.h"
#include "hversion.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;

const size_t kMaxMessages = 40;          // 带上文的条数上限（不含 system）
const size_t kMaxToolResultBytes = 6000; // 单个工具结果进上下文的字节上限
// 工具轮次不是“问几次就结束”的墙：给足预算让它自己查完，另有时间上限防止跑飞；
// 无论哪种原因停下，都会再要一次不带工具的收尾回答。
const int    kMaxToolRounds = 24;
const int    kToolPhaseBudgetSec = 180;

static std::string joinPath(const std::string& base, const char* tail) {
    std::string b = base;
    while (!b.empty() && b.back() == '/') b.pop_back();
    return b + tail;
}

static bool aiCallModel(const std::string& endpoint, const std::string& key, const std::string& model,
                        const json& messages, const json& tools, int max_tokens, double temperature,
                        int timeout_s, bool insecure, json& out, std::string& err) {
    json req_body;
    req_body["model"] = model;
    req_body["messages"] = messages;
    req_body["max_tokens"] = max_tokens;
    req_body["temperature"] = temperature;
    req_body["stream"] = false;
    if (!tools.empty()) {
        req_body["tools"] = tools;
        req_body["tool_choice"] = "auto";
    }

    hv::HttpClient cli;
    cli.setTimeout(timeout_s);
    if (endpoint.rfind("https://", 0) == 0 && insecure) {
        hssl_ctx_opt_t opt;
        memset(&opt, 0, sizeof(opt));
        opt.verify_peer = 0;
        cli.newSslCtx(&opt);
    }
    HttpRequest req;
    req.method = HTTP_POST;
    req.url = joinPath(endpoint, "/chat/completions");
    req.headers["Content-Type"] = "application/json";
    req.headers["Authorization"] = "Bearer " + key;
    req.body = req_body.dump();
    HttpResponse resp;
    int rc = cli.send(&req, &resp);
    if (rc != 0) {
        err = "连接模型服务失败（rc=" + std::to_string(rc) + "），检查 endpoint 与网络";
        return false;
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        json e = json::parse(resp.body, nullptr, false);
        std::string msg;
        if (!e.is_discarded() && e.contains("error")) {
            if (e["error"].is_object()) msg = e["error"].value("message", std::string());
            else if (e["error"].is_string()) msg = e["error"].get<std::string>();
        }
        if (msg.empty()) msg = resp.body.substr(0, 200);
        err = "模型返回 " + std::to_string(resp.status_code) + ": " + msg;
        return false;
    }
    json doc = json::parse(resp.body, nullptr, false);
    if (doc.is_discarded() || !doc.contains("choices") || !doc["choices"].is_array() ||
        doc["choices"].empty()) {
        err = "模型响应格式不对（缺少 choices）";
        return false;
    }
    out = doc;
    return true;
}

static bool aiBlank(const std::string& s) {
    return s.find_first_not_of(" \t\r\n") == std::string::npos;
}

// 按字符边界截断，避免把 UTF-8 中文切坏
static std::string aiClampUtf8(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t n = max_bytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
    return s.substr(0, n);
}

// 预热备忘：每个主体一份，和密钥同目录。首行记版本/模型，换了模型或提示词库就重做。
static std::string aiBriefPath(const std::string& db_path, const std::string& subject) {
    return aiKeyDir(db_path) + "/" + subject + ".brief";
}

static std::string aiReadBrief(const std::string& path, const std::string& libver,
                        const std::string& model) {
    FILE* f = fopen(path.c_str(), "r");
    if (f == nullptr) return std::string();
    std::string all;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, n);
    fclose(f);
    size_t nl = all.find('\n');
    if (nl == std::string::npos) return std::string();
    std::string head = all.substr(0, nl);
    if (head != "#rtunnel-brief " + libver + " " + model) return std::string();
    return hv::trim(all.substr(nl + 1));
}

static void aiWriteBrief(const std::string& path, const std::string& libver,
                  const std::string& model, const std::string& text) {
    size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) ensureKeyDir(path.substr(0, slash));
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    std::string all = "#rtunnel-brief " + libver + " " + model + "\n" + text + "\n";
    size_t off = 0;
    while (off < all.size()) {
        ssize_t w = write(fd, all.data() + off, all.size() - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    close(fd);
}


// 把工具结果裁到上下文可接受的大小
static std::string clampResult(const std::string& s) {
    if (s.size() <= kMaxToolResultBytes) return s;
    return s.substr(0, kMaxToolResultBytes) + "\n…(已截断)";
}

int handleAiChat(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& /*role*/) {
    // 每个账号用自己的配置：换人登录就是换模型/换密钥，不共享
    std::string subject = aiSubject(currentActorSnapshot());
    AiProfile prof = loadAiProfile(*d.db, d.cfg->db_path, subject);
    if (!prof.ready()) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, prof.missing());
        return (int)ctx->response->status_code;
    }
    std::string endpoint = prof.endpoint;
    std::string model = prof.model;
    std::string key = prof.key;

    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object() || !req.contains("messages") ||
        !req["messages"].is_array()) {
        apiBad(ctx, "需要 messages 数组");
        return (int)ctx->response->status_code;
    }

    // 快照身份：新线程里 tl_actor 是空的
    AiActor actor;
    AdminActor cur = currentActorSnapshot();
    actor.is_client = cur.is_client;
    actor.super = cur.super;
    actor.all_devices = cur.all_devices;
    actor.tenant_id = cur.tenant_id;
    actor.devices = cur.devices;
    actor.perms = cur.perms;
    actor.label = currentActorLabel();
    if (actor.label.empty()) actor.label = "anonymous";

    // 只接受 user/assistant，防客户端伪造 system 覆盖规则
    json msgs = json::array();
    for (auto& m : req["messages"]) {
        if (!m.is_object()) continue;
        std::string r = m.value("role", std::string());
        if (r != "user" && r != "assistant") continue;
        if (!m.contains("content") || !m["content"].is_string()) continue;
        std::string c = m["content"].get<std::string>();
        if (c.size() > 8000) c = c.substr(0, 8000) + "…";
        json o;
        o["role"] = r;
        o["content"] = c;
        msgs.push_back(o);
    }
    if (msgs.empty()) {
        apiBad(ctx, "没有有效消息");
        return (int)ctx->response->status_code;
    }
    while (msgs.size() > kMaxMessages) msgs.erase(msgs.begin());

    std::string devid = req.value("devid", std::string());
    if (!devid.empty() && !ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
        return (int)ctx->response->status_code;
    }

    // 会话：0/缺省表示新建（线程里落库后把 id 带回去），>0 表示续在已有会话上。
    // 归属校验交给 DB 层（带 subject 条件），别人的 id 会直接写不进去。
    long long session_id = req.value("session_id", (long long)0);
    if (session_id < 0) session_id = 0;
    std::string user_text = msgs[msgs.size() - 1].value("content", std::string());

    // 参数固定成一组对运维问答合适的值：这些不是给用户调的东西
    int max_tokens = 2048;
    int timeout_s = 90;
    int max_rounds = kMaxToolRounds;
    bool insecure = prof.insecure;
    double temperature = 0.3;

    d.spawn([d, ctx, msgs, endpoint, model, key, max_tokens, timeout_s, max_rounds,
             temperature, insecure, devid, actor, session_id, subject, user_text]() {
      long long sid = session_id;
      // 记一轮问答：新建会话用问句做标题；失败也记下来，历史里能看到当时为什么没答上来
      auto save_turn = [&](const std::string& reply, const json& extra) {
          std::string e;
          if (sid > 0) {
              if (d.db->aiSessionAddTurn(sid, subject, user_text, reply, extra.dump(), e)) return;
              logf_e_("[ai] save turn failed: %s (session %lld)", e.c_str(), sid);
              if (e != "会话不存在") return;
              // 不是自己的会话（或已被删）：别把消息塞给别人，另起一个
              sid = 0;
          }
          if (!d.db->aiSessionCreate(subject, std::string(), sid, e) || sid <= 0) {
              logf_e_("[ai] create session failed: %s", e.c_str());
              sid = 0;
              return;
          }
          if (!d.db->aiSessionAddTurn(sid, subject, user_text, reply, extra.dump(), e))
              logf_e_("[ai] save turn failed: %s", e.c_str());
      };
      try {
        json tools = toolDefsFor(actor);
        // 没有工具也要能答：权限不足最多是查不了实时数据，不能连“平台能做什么”都拒绝。
        std::string libver = aiPromptLibraryVersion();

        // 预热：第一次对话（或换模型/换语料）先让模型读一遍完整手册，压成内部备忘，
        // 之后同账号直接复用。这一步就是“用自己的模型接口做预训练”，失败不影响主流程。
        std::string brief;
        std::string bp = aiBriefPath(d.cfg->db_path, subject);
        brief = aiReadBrief(bp, libver, model);
        static std::mutex warm_mu;
        static std::map<std::string, time_t> warm_fail;
        std::string warm_key = subject + "|" + libver + "|" + model;
        bool warm_skip = false;
        {
            std::lock_guard<std::mutex> lk(warm_mu);
            auto it = warm_fail.find(warm_key);
            warm_skip = it != warm_fail.end() && time(nullptr) - it->second < 300;
        }
        if (brief.empty() && !warm_skip && !aiBlank(aiPromptLibraryAll())) {
            json bm;
            bm["role"] = "user";
            bm["content"] =
                "【平台预热】下面是你需要长期记住的平台能力提示词库。请输出一份不超过 400 字的"
                "内部备忘，只给后续对话用、不面向用户：1) 平台能做什么、不能做什么；"
                "2) 常见问题分别该查哪个工具；3) 最容易答错或越界的点。只输出备忘正文。\n\n" +
                aiPromptLibraryAll();
            json bmsgs = json::array();
            bmsgs.push_back(bm);
            json bdoc;
            std::string berr;
            if (aiCallModel(endpoint, key, model, bmsgs, json::array(), 900, 0.2, 20, insecure,
                            bdoc, berr)) {
                std::string bt;
                if (bdoc.contains("choices") && bdoc["choices"].is_array() &&
                    !bdoc["choices"].empty() && bdoc["choices"][0].contains("message")) {
                    json bmsg = bdoc["choices"][0]["message"];
                    if (bmsg.contains("content") && bmsg["content"].is_string())
                        bt = bmsg["content"].get<std::string>();
                }
                bt = hv::trim(bt);
                if (!bt.empty()) {
                    brief = aiClampUtf8(bt, 1600);
                    aiWriteBrief(bp, libver, model, brief);
                }
            } else {
                logf_w_("[ai] warmup failed: %s", berr.c_str());
                std::lock_guard<std::mutex> lk(warm_mu);
                warm_fail[warm_key] = time(nullptr);
            }
        }

        // 实时上下文：身份/范围/可用工具/总览/设备预览一次给全，省掉“先查环境”的轮次。
        json facts;
        {
            time_t now = time(nullptr);
            char ts[32] = {0};
            struct tm tmv;
            localtime_r(&now, &tmv);
            strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
            facts["now"] = ts;
            facts["operator"] = actor.label;
            facts["super"] = actor.super;
            facts["all_devices"] = actor.all_devices;
            facts["device_scope"] = actor.all_devices
                                        ? std::string("全部设备")
                                        : (std::to_string(actor.devices.size()) + " 台授权设备");
            if (!devid.empty()) facts["current_devid"] = devid;
            json tn = json::array();
            for (auto& t : tools) tn.push_back(t["function"].value("name", std::string()));
            facts["available_tools"] = tn;
            std::string out, terr;
            if (aiRunToolIn(d, actor, "platform_overview", json::object(), out, terr)) {
                json o = json::parse(out, nullptr, false);
                if (!o.is_discarded()) facts["overview"] = o;
            }
            if (aiRunToolIn(d, actor, "list_devices", json::object(), out, terr)) {
                json d = json::parse(out, nullptr, false);
                if (!d.is_discarded() && d.contains("devices") && d["devices"].is_array()) {
                    json preview = json::array();
                    for (size_t i = 0; i < d["devices"].size() && i < 20; ++i)
                        preview.push_back(d["devices"][i]);
                    facts["devices_preview"] = preview;
                    facts["devices_total"] = d.value("total", (int)d["devices"].size());
                }
            }
        }

        // 检索：常驻规则 + 与问题最相关的模块说明（问部署给部署路径，问费用给计费口径）
        std::string q = user_text;
        for (size_t i = msgs.size(); i > 0 && i + 3 > msgs.size(); --i)
            if (msgs[i - 1].value("role", std::string()) == "user")
                q += "\n" + msgs[i - 1].value("content", std::string());
        std::string manual = aiPromptContext(q);

        std::string facts_json = facts.dump(-1, ' ', false, json::error_handler_t::replace);
        // 本地小模型上下文有限：手册+实时数据已经很大时，预热备忘就不塞了
        if (brief.size() > 0 && manual.size() + facts_json.size() > 12000) brief.clear();

        json messages = json::array();
        json sys;
        sys["role"] = "system";
        sys["content"] =
            std::string("你是 rtunnel 运维平台的管理台助手。下面是岗位手册与本次实时上下文："
                        "手册说明平台能力、边界和正确路径；实时上下文是事实来源。"
                        "工具结果 > 实时上下文 > 手册 > 通用知识，冲突时以工具结果为准。\n\n"
                        "【岗位手册（按当前问题检索）】\n") +
            manual +
            "\n【本次会话实时上下文（JSON）】\n" + facts_json +
            (brief.empty() ? std::string()
                           : "\n\n【预热备忘（模型根据完整手册生成，供参考；与手册冲突时以手册为准）】\n" +
                                 brief) +
            "\n\n【最后要求】先给结论；查不到就说清差什么并给下一步；"
            "绝不返回空回答，绝不让用户拆分问题。";
        messages.push_back(sys);
        for (auto& m : msgs) messages.push_back(m);

        json used = json::array();
        json actions = json::array();
        std::string reply;
        std::string err;
        int rounds = 0;
        long long usage_p = 0;
        long long usage_c = 0;
        auto started = std::chrono::steady_clock::now();
        std::map<std::string, std::string> seen_calls;   // 同名同参只执行一次
        std::string last_call;
        int repeat_streak = 0;

        for (int i = 0; i < max_rounds; ++i) {
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::steady_clock::now() - started)
                               .count();
            if (elapsed > kToolPhaseBudgetSec) {
                logf_("[ai] tool phase budget reached (%llds)", (long long)elapsed);
                break;
            }
            if (devid.empty() && i == 0) {
                json hint;
                hint["role"] = "system";
                hint["content"] = "用户当前没有选定设备；问题涉及某台设备的状态或操作时才先调用 "
                                  "list_devices 确定设备，涉及平台/账号/任务/证书/费用时用对应模块的工具。"
                                  "问的是能力、是否支持、怎么接入/部署这类问题时不需要查设备，直接回答。";
                messages.push_back(hint);
            }
            json doc;
            if (!aiCallModel(endpoint, key, model, messages, tools, max_tokens, temperature, timeout_s,
                             insecure, doc, err)) {
                break;
            }
            rounds = i + 1;
            if (doc.contains("usage") && doc["usage"].is_object()) {
                usage_p += doc["usage"].value("prompt_tokens", (long long)0);
                usage_c += doc["usage"].value("completion_tokens", (long long)0);
            }
            json msg = doc["choices"][0].contains("message")
                           ? doc["choices"][0]["message"]
                           : json::object();
            // OpenAI 在 tool_calls 时把 content 置为 null，直接 value<string> 会抛
            std::string content;
            if (msg.contains("content") && msg["content"].is_string())
                content = msg["content"].get<std::string>();
            json calls = json::array();
            if (msg.contains("tool_calls") && msg["tool_calls"].is_array())
                calls = msg["tool_calls"];
            if (calls.empty()) {
                reply = content;
                break;
            }
            // 把 assistant 的 tool_calls 原样回填，再追加 tool 结果
            json asst;
            asst["role"] = "assistant";
            asst["content"] = content;
            asst["tool_calls"] = calls;
            messages.push_back(asst);

            for (auto& c : calls) {
                std::string fn_name;
                json args = json::object();
                std::string cid = c.value("id", std::string());
                if (c.contains("function") && c["function"].is_object()) {
                    fn_name = c["function"].value("name", std::string());
                    std::string raw;
                    if (c["function"].contains("arguments") &&
                        c["function"]["arguments"].is_string())
                        raw = c["function"]["arguments"].get<std::string>();
                    if (!raw.empty()) {
                        json parsed = json::parse(raw, nullptr, false);
                        if (!parsed.is_discarded() && parsed.is_object()) args = parsed;
                    }
                }
                std::string out;
                std::string terr;
                std::string call_key = fn_name + "|" + args.dump();
                bool cached = false;
                bool ok = false;
                auto hit = seen_calls.find(call_key);
                if (!fn_name.empty() && hit != seen_calls.end()) {
                    out = hit->second;
                    ok = true;
                    cached = true;
                } else {
                    ok = !fn_name.empty() && aiRunToolIn(d, actor, fn_name, args, out, terr);
                    if (ok) seen_calls[call_key] = out;
                }
                // 提议类工具的结果要单独回给前端渲染成“确认卡片”
                if (ok && (fn_name == "propose_exec" || fn_name == "draft_playbook")) {
                    json a = json::parse(out, nullptr, false);
                    if (!a.is_discarded() && a.is_object()) {
                        a["type"] = fn_name;
                        actions.push_back(a);
                    }
                }
                json rec;
                rec["name"] = fn_name;
                rec["args"] = args;
                rec["ok"] = ok;
                if (cached) rec["cached"] = true;
                if (!ok) {
                    rec["error"] = terr;
                    out = "{\"error\":" + json(terr).dump() + "}";
                }
                used.push_back(rec);

                json t;
                t["role"] = "tool";
                t["tool_call_id"] = cid;
                t["content"] = ok ? clampResult(out) : out;
                if (cached)
                    t["content"] = t["content"].get<std::string>() +
                                   "\n（同一调用已经执行过，结果相同；不要再重复调用，"
                                   "请改用其他工具、调整参数，或直接基于已有结果回答）";
                messages.push_back(t);

                if (call_key == last_call) {
                    ++repeat_streak;
                } else {
                    repeat_streak = 0;
                    last_call = call_key;
                }
            }

            // 连续三轮完全相同的调用：结果不会变，强行进入收尾
            if (repeat_streak >= 2) break;
        }

        // 工具阶段结束不等于答不出来：助手自己收尾，再要一次“只总结、不许调工具”的回答。
        // 不把“请把问题拆小”甩给用户——拆不拆是助手的事，用户只负责问。
        auto finalize = [&]() -> bool {
            json stop;
            stop["role"] = "system";
            stop["content"] =
                "工具阶段结束，不要再调用任何工具。请直接基于上面已经拿到的工具结果、实时上下文和"
                "岗位手册给出最终回答：查到的部分给结论和具体数字；没来得及查的部分明确说还差什么、"
                "建议怎么继续；如果这个问题本来就不需要工具（能力/可行性问题），直接说清楚能做什么、"
                "不能做什么。不要让用户自己拆分问题，也不要只回一句“没有内容”。";
            messages.push_back(stop);
            json doc;
            std::string ferr;
            if (!aiCallModel(endpoint, key, model, messages, json::array(), max_tokens, temperature,
                             timeout_s, insecure, doc, ferr)) {
                if (err.empty()) err = ferr;
                return false;
            }
            ++rounds;
            if (doc.contains("usage") && doc["usage"].is_object()) {
                usage_p += doc["usage"].value("prompt_tokens", (long long)0);
                usage_c += doc["usage"].value("completion_tokens", (long long)0);
            }
            json msg = doc["choices"][0].contains("message")
                           ? doc["choices"][0]["message"]
                           : json::object();
            // 有的模型会无视“别再调工具”，这里只取文本，不再进工具循环
            std::string content;
            if (msg.contains("content") && msg["content"].is_string())
                content = msg["content"].get<std::string>();
            content = hv::trim(content);
            if (content.empty()) return false;
            reply = content;
            err.clear();
            return true;
        };

        if (aiBlank(reply) && rounds > 0) finalize();

        // 收尾调用也失败：至少把“已经查了什么”交代清楚，别丢一个空回答
        if (aiBlank(reply) && !used.empty()) {
            std::string names;
            for (auto& u : used) {
                std::string n = u.value("name", std::string());
                if (n.empty() || names.find(n) != std::string::npos) continue;
                names += (names.empty() ? "" : "、") + n;
            }
            reply = "这次问了 " + std::to_string(used.size()) + " 项数据（" + names +
                    "），但模型在收尾时没有给出总结";
            if (!err.empty()) reply += "：" + err;
            reply += "。接口本身是通的，稍后重问同一个问题通常就能拿到结论。";
            err.clear();
        }
        if (aiBlank(reply) && err.empty()) {
            err = "模型没有返回可读的回答（已调用 " + std::to_string(rounds) + " 轮）";
        }

        json resp;
        if (!err.empty()) {
            resp["error"] = err;
            resp["actions"] = actions;
            resp["tools"] = used;
            json extra;
            extra["error"] = err;
            extra["actions"] = actions;
            extra["tools"] = used;
            save_turn(std::string(), extra);
            resp["session_id"] = sid;
            aiAudit(*d.audit, "ai:assistant|" + actor.label, "ai.chat", "ai", devid, "error",
                    (devid.empty() ? "-" : devid) + " err=" + err.substr(0, 160), std::string());
            sendIfRunning(d, ctx, HTTP_STATUS_BAD_GATEWAY,
                          resp.dump(-1, ' ', false, json::error_handler_t::replace));
            return;   // 作业线程：响应已回写，函数返回 void（不能 return 状态码）
        }
        if (!aiBlank(reply)) reply = hv::trim(reply);
        resp["reply"] = reply;
        resp["actions"] = actions;
        resp["tools"] = used;
        resp["rounds"] = rounds;
        resp["usage"] = {{"prompt_tokens", usage_p}, {"completion_tokens", usage_c}};
        {
            json extra;
            json meta;
            if (rounds > 0) meta["rounds"] = rounds;
            if (usage_c > 0) meta["usage"] = usage_c;
            if (!meta.empty()) {
                std::string ms;
                if (meta.contains("rounds")) ms += std::to_string(rounds) + " 轮";
                if (meta.contains("usage"))
                    ms += (ms.empty() ? "" : " · ") + std::to_string(usage_c) + " tokens";
                extra["meta"] = ms;
            }
            if (!actions.empty()) extra["actions"] = actions;
            if (!used.empty()) extra["tools"] = used;
            save_turn(reply, extra);
        }
        resp["session_id"] = sid;
        aiAudit(*d.audit, "ai:assistant|" + actor.label, "ai.chat", "device", devid, "ok",
                "tools=" + std::to_string(used.size()) + " actions=" + std::to_string(actions.size()) +
                    " rounds=" + std::to_string(rounds) +
                    (devid.empty() ? "" : " devid=" + devid), std::string());
        sendIfRunning(d, ctx, resp.dump(-1, ' ', false, json::error_handler_t::replace));
      } catch (const std::exception& e) {
        logf_("[ai] chat exception: %s", e.what());
        json resp;
        resp["error"] = std::string("处理失败: ") + e.what();
        json extra;
        extra["error"] = resp["error"];
        save_turn(std::string(), extra);
        resp["session_id"] = sid;
        sendIfRunning(d, ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR,
                      resp.dump(-1, ' ', false, json::error_handler_t::replace));
      } catch (...) {
        logf_("[ai] chat exception: unknown");
        json extra;
        extra["error"] = "处理失败";
        save_turn(std::string(), extra);
        sendIfRunning(d, ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR,
                      "{\"error\":\"处理失败\",\"session_id\":" + std::to_string(sid) + "}");
      }
    });

    // 线程已接管响应；路由层返回 HTTP_STATUS_NEXT 表示不要收尾
    return HTTP_STATUS_NEXT;
}

// ---------------------------------------------------------------- 连通性测试


int handleAiTest(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string subject = aiSubject(currentActorSnapshot());
    AiProfile prof = loadAiProfile(*d.db, d.cfg->db_path, subject);
    if (!prof.ready()) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, prof.missing());
        return (int)ctx->response->status_code;
    }
    std::string endpoint = prof.endpoint;
    std::string model = prof.model;
    std::string key = prof.key;
    bool insecure = prof.insecure;
    int timeout_s = 90;
    d.spawn([d, ctx, endpoint, model, key, insecure, timeout_s, prof]() {
        json messages = json::array();
        json m;
        m["role"] = "user";
        m["content"] = "只回复两个字：正常";
        messages.push_back(m);
        auto t0 = std::chrono::steady_clock::now();
        json doc;
        std::string err;
        bool ok = aiCallModel(endpoint, key, model, messages, json::array(), 32, 0, timeout_s,
                              insecure, doc, err);
        long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t0)
                           .count();
        json resp;
        resp["ok"] = ok;
        resp["provider"] = prof.provider;
        resp["endpoint"] = endpoint;
        resp["model"] = model;
        resp["latency_ms"] = ms;
        if (!ok) {
            resp["error"] = err;
            sendIfRunning(d, ctx, resp.dump(-1, ' ', false, json::error_handler_t::replace));
            return;
        }
        std::string reply;
        if (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty()) {
            json msg = doc["choices"][0].contains("message") ? doc["choices"][0]["message"]
                                                            : json::object();
            if (msg.contains("content") && msg["content"].is_string())
                reply = msg["content"].get<std::string>();
        }
        resp["reply"] = reply;
        // 网关可能把请求路由到别的模型；把它回的实际 model 带回来，便于确认
        if (doc.contains("model") && doc["model"].is_string())
            resp["served_model"] = doc["model"].get<std::string>();
        sendIfRunning(d, ctx, resp.dump(-1, ' ', false, json::error_handler_t::replace));
    });
    // 线程已接管响应；路由层返回 HTTP_STATUS_NEXT 表示不要收尾
    return HTTP_STATUS_NEXT;
}

// ---------------------------------------------------------------- 会话记录
//
