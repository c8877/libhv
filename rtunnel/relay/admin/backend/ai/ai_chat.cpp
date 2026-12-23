// AI 对话：单次模型调用、预热备忘、流式回答与工具循环、连通性测试。
#include "ai/ai_internal.hpp"
#include "ai/ai_prompt_library.hpp"

#include "core/api_reply.hpp"
#include "common/logging.hpp"
#include "cpputil/hstring.h"
#include "http/client/HttpClient.h"
#include "hversion.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <functional>
#include <memory>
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

// 调一次模型。stream=true 时按 SSE 解析上游增量，把正文片段交给 onDelta，
// 最后仍组装成和一次性调用相同的 choices[0].message 形状，调用方无需分支。
static bool aiModelSend(const AdminDeps& d, const AiProfile& prof, const json& messages,
                        const json& tools, int max_tokens, double temperature, int timeout_s,
                        bool stream, const std::function<void(const std::string&)>& onDelta,
                        json& out, std::string& err) {
    if (prof.is_agent) {
        json agent_msgs = messages;
        if (!tools.empty()) {
            json note = json::object();
            note["role"] = "system";
            note["content"] = "本次调用经设备端编程 Agent 插件完成，无法调用平台提供的结构化工具；"
                              "请基于已有上下文直接回答，不要输出工具调用 JSON。";
            agent_msgs.push_back(note);
        }
        json doc;
        std::string aerr;
        if (!aiAgentPluginComplete(d, prof, agent_msgs, timeout_s, doc, aerr)) {
            err = aerr.empty() ? "Agent 插件调用失败" : aerr;
            return false;
        }
        std::string content;
        if (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty()) {
            const json& ch = doc["choices"][0];
            if (ch.contains("message") && ch["message"].is_object() &&
                ch["message"].contains("content") && ch["message"]["content"].is_string())
                content = ch["message"]["content"].get<std::string>();
        }
        if (stream && onDelta && !content.empty()) onDelta(content);
        out = doc;
        return true;
    }
    if (prof.is_cli) {
        json cli_msgs = messages;
        if (!tools.empty()) {
            json note = json::object();
            note["role"] = "system";
            note["content"] = "本次调用通过本地 CLI 完成，无法调用平台提供的结构化工具；"
                              "请基于已有上下文直接回答，不要输出工具调用 JSON。";
            cli_msgs.push_back(note);
        }
        json doc;
        std::string cerr;
        if (!aiCliComplete(prof, cli_msgs, timeout_s, doc, cerr)) {
            err = cerr.empty() ? "CLI 调用失败" : cerr;
            return false;
        }
        std::string content;
        if (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty()) {
            const json& ch = doc["choices"][0];
            if (ch.contains("message") && ch["message"].is_object() &&
                ch["message"].contains("content") && ch["message"]["content"].is_string())
                content = ch["message"]["content"].get<std::string>();
        }
        if (stream && onDelta && !content.empty()) onDelta(content);
        out = doc;
        return true;
    }
    const std::string& endpoint = prof.endpoint;
    const std::string& key = prof.key;
    const std::string& model = prof.model;
    bool insecure = prof.insecure;
    json req_body;
    req_body["model"] = model;
    req_body["messages"] = messages;
    req_body["max_tokens"] = max_tokens;
    req_body["temperature"] = temperature;
    req_body["stream"] = stream;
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

    // 流式：逐行解析 data: {...}，正文增量回调给上层；tool_calls 分片按 index 拼回去
    std::string buf;      // 未处理的半行
    std::string acc;      // 正文
    std::string raw;      // 原始响应：报错用，也用来识别“无视 stream 的网关”
    json calls = json::array();
    std::string finish;
    bool saw_done = false;
    if (stream) {
        resp.http_cb = [&](HttpMessage* m, http_parser_state st, const char* d, size_t n) {
            if (st != HP_BODY || d == nullptr || n == 0) return;
            int code = (m != nullptr && m->type == HTTP_RESPONSE)
                           ? (int)((HttpResponse*)m)->status_code
                           : 200;
            if (raw.size() < 65536) raw.append(d, std::min(n, (size_t)65536 - raw.size()));
            if (code < 200 || code >= 300) return;
            buf.append(d, n);
            size_t pos;
            while ((pos = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, pos);
                buf.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.rfind("data:", 0) != 0) continue;
                std::string payload = line.substr(5);
                if (!payload.empty() && payload[0] == ' ') payload.erase(0, 1);
                if (payload == "[DONE]") {
                    saw_done = true;
                    continue;
                }
                json j = json::parse(payload, nullptr, false);
                if (j.is_discarded() || !j.contains("choices") || !j["choices"].is_array() ||
                    j["choices"].empty())
                    continue;
                const json& ch = j["choices"][0];
                if (ch.contains("finish_reason") && ch["finish_reason"].is_string())
                    finish = ch["finish_reason"].get<std::string>();
                if (!ch.contains("delta") || !ch["delta"].is_object()) continue;
                const json& dl = ch["delta"];
                if (dl.contains("content") && dl["content"].is_string()) {
                    std::string piece = dl["content"].get<std::string>();
                    if (!piece.empty()) {
                        acc += piece;
                        if (onDelta) onDelta(piece);
                    }
                }
                if (dl.contains("tool_calls") && dl["tool_calls"].is_array()) {
                    for (const auto& tc : dl["tool_calls"]) {
                        if (!tc.is_object()) continue;
                        int idx = tc.value("index", 0);
                        if (idx < 0 || idx > 64) continue;
                        while ((int)calls.size() <= idx) calls.push_back(json::object());
                        json& slot = calls[idx];
                        if (!slot.is_object()) slot = json::object();
                        if (tc.contains("id") && tc["id"].is_string()) {
                            std::string id = tc["id"].get<std::string>();
                            if (!id.empty()) slot["id"] = id;
                        }
                        if (tc.contains("type") && tc["type"].is_string()) slot["type"] = tc["type"];
                        if (tc.contains("function") && tc["function"].is_object()) {
                            if (!slot.contains("function") || !slot["function"].is_object())
                                slot["function"] = json::object();
                            json& fn = slot["function"];
                            const json& src = tc["function"];
                            if (src.contains("name") && src["name"].is_string()) {
                                std::string n = src["name"].get<std::string>();
                                if (!n.empty()) {
                                    std::string cur = fn.value("name", std::string());
                                    // 多数厂商一次给全名；分片时按序拼接
                                    fn["name"] = cur.empty() ? n : cur + n;
                                }
                            }
                            if (src.contains("arguments") && src["arguments"].is_string())
                                fn["arguments"] = fn.value("arguments", std::string()) +
                                                  src["arguments"].get<std::string>();
                        }
                    }
                }
            }
        };
    }

    int rc = cli.send(&req, &resp);
    if (rc != 0) {
        err = "连接模型服务失败（rc=" + std::to_string(rc) + "），检查 endpoint 与网络";
        return false;
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        std::string body = stream ? raw : resp.body;
        json e = json::parse(body, nullptr, false);
        std::string msg;
        if (!e.is_discarded() && e.contains("error")) {
            if (e["error"].is_object()) msg = e["error"].value("message", std::string());
            else if (e["error"].is_string()) msg = e["error"].get<std::string>();
        }
        if (msg.empty()) msg = body.substr(0, 200);
        err = "模型返回 " + std::to_string(resp.status_code) + ": " + msg;
        return false;
    }
    if (stream) {
        if (acc.empty() && calls.empty() && finish.empty()) {
            // 有的 OpenAI 兼容网关无视 stream，直接回整包 JSON：按一次性响应处理
            json doc = json::parse(raw, nullptr, false);
            if (!doc.is_discarded() && doc.contains("choices") && doc["choices"].is_array() &&
                !doc["choices"].empty()) {
                std::string text;
                const json& m0 = doc["choices"][0];
                if (m0.contains("message") && m0["message"].contains("content") &&
                    m0["message"]["content"].is_string())
                    text = m0["message"]["content"].get<std::string>();
                if (!text.empty() && onDelta) onDelta(text);
                out = doc;
                return true;
            }
            err = saw_done ? "模型没有返回内容" : "模型流式响应中断（未收到完整回答）";
            return false;
        }
        json msg;
        msg["role"] = "assistant";
        msg["content"] = acc;
        if (!calls.empty()) msg["tool_calls"] = calls;
        json choice;
        choice["message"] = msg;
        if (!finish.empty()) choice["finish_reason"] = finish;
        out = json::object();
        out["choices"] = json::array({choice});
        return true;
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

static bool aiCallModel(const AdminDeps& d, const AiProfile& prof, const json& messages,
                        const json& tools, int max_tokens, double temperature, int timeout_s,
                        json& out, std::string& err) {
    return aiModelSend(d, prof, messages, tools, max_tokens, temperature, timeout_s, false, nullptr,
                       out, err);
}

// 供表单辅助等模块复用：不挂工具的一次性调用。
bool aiModelJson(const AdminDeps& d, const AiProfile& prof, const json& messages, int max_tokens,
                 double temperature, int timeout_s, json& out, std::string& err) {
    return aiModelSend(d, prof, messages, json::array(), max_tokens, temperature, timeout_s, false,
                       nullptr, out, err);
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

// ---------------------------------------------------------------- 流式写回
//
// 模型的调用在 worker 线程，socket 只能在连接的 IO 线程写（HttpResponseWriter
// 的状态位无锁，跨线程写会把状态机写坏）。所以 worker 只把 SSE 帧塞进队列，
// 由 hloop_post_event 投递到 IO 线程落盘；帧按 400B / 50ms 合并，避免每个 token
// 一次系统调用。
namespace {

struct AiSsePost {
    HttpContextPtr ctx;
    std::string    chunk;
    bool           end;
    uint32_t       io_id;
    std::shared_ptr<std::atomic<bool>> gone;
};

inline void aiSsePostCb(hevent_t* ev) {
    AiSsePost* p = static_cast<AiSsePost*>(ev->userdata);
    if (p == nullptr) return;
    if (!p->gone->load()) {
        hv::HttpResponseWriter* w = p->ctx ? p->ctx->writer.get() : nullptr;
        hio_t* io = w ? w->io() : nullptr;
        // 客户端断开后 hv 会把同一块内存给下一个连接：id 变了就不能再写
        bool dead = (w == nullptr || io == nullptr || hio_is_closed(io) ||
                     (p->io_id != 0 && hio_id(io) != p->io_id));
        if (dead) {
            p->gone->store(true);
        } else if (w->isBegin()) {
            // 第一次写之前把响应头刷出去；Connection: close 让客户端以 EOF 收尾，
            // End() 之后 handler 会正常回收连接，不会被下一条 keep-alive 请求判成残留响应。
            if (w->EndHeaders("Content-Type", "text/event-stream") < 0) {
                p->gone->store(true);
            } else if (!p->chunk.empty()) {
                w->WriteBody(p->chunk);
            } else if (p->end) {
                w->End();
            }
        } else if (!p->chunk.empty()) {
            w->WriteBody(p->chunk);
        } else if (p->end) {
            w->End();
        }
    }
    delete p;
}

class AiSse {
public:
    AiSse(const AdminDeps& deps, const HttpContextPtr& ctx)
        : deps_(deps), ctx_(ctx), gone_(std::make_shared<std::atomic<bool>>(false)) {
        hio_t* io = ctx && ctx->writer ? ctx->writer->io() : nullptr;
        loop_ = io ? hevent_loop(io) : nullptr;
        io_id_ = io ? hio_id(io) : 0;
        ended_ = std::make_shared<std::atomic<bool>>(false);
        if (io == nullptr || hio_is_closed(io)) gone_->store(true);
    }

    bool ok() const { return loop_ != nullptr; }
    // 客户端已断开或本端已收尾：worker 看到就尽快别再往下跑
    bool closed() const { return gone_->load() || ended_->load(); }

    // 每个事件立刻投递：合并会让最后一个 token 卡到下一段才到，首屏反而更慢；
    // 增量本身只有几十字节，投递的开销远小于多等一次的体感。
    void event(const char* name, const std::string& data) {
        if (closed() || name == nullptr) return;
        std::string frame;
        frame.reserve(data.size() + 32);
        frame += "event: ";
        frame += name;
        frame += "\ndata: ";
        frame += data;
        frame += "\n\n";
        post(std::move(frame), false);
    }

    // 最后一个事件 + 结束块，之后不再接受写入
    void finish(const char* name, const std::string& data) {
        if (closed()) return;
        if (name != nullptr) event(name, data);
        post(std::string(), true);
        ended_->store(true);
    }

private:

    void post(std::string chunk, bool end) {
        if (loop_ == nullptr) return;
        if (deps_.stop != nullptr && deps_.stop->stopped()) {
            gone_->store(true);
            return;
        }
        AiSsePost* p = new AiSsePost{ctx_, std::move(chunk), end, io_id_, gone_};
        hevent_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.cb = aiSsePostCb;
        ev.userdata = p;
        hloop_post_event(loop_, &ev);
    }

    AdminDeps      deps_;
    HttpContextPtr ctx_;
    hloop_t*       loop_ = nullptr;
    uint32_t       io_id_ = 0;
    std::shared_ptr<std::atomic<bool>> gone_;
    std::shared_ptr<std::atomic<bool>> ended_;
};

}  // namespace

int handleAiChat(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& /*role*/) {
    // 每个账号用自己的配置：换人登录就是换模型/换密钥，不共享
    std::string subject = aiSubject(currentActorSnapshot());
    AiProfile prof = loadAiProfile(*d.db, d.cfg->db_path, subject);
    if (!prof.ready()) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, prof.missing());
        return (int)ctx->response->status_code;
    }
    std::string model = prof.model.empty() ? prof.provider : prof.model;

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
    prof.actor = cur;
    prof.actor_set = true;
    prof.actor_label = actor.label;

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
    double temperature = 0.3;

    // 流式：只有 HTTP/1 连接能分块写（h2 的 SSE 在 libhv 里没实现），
    // 不满足就退回一次性 JSON，客户端按 Content-Type 判断即可。
    bool want_stream = req.value("stream", false);
    hio_t* wio = ctx->writer ? ctx->writer->io() : nullptr;
    bool stream_ok = want_stream && ctx->writer && wio != nullptr &&
                     hevent_loop(wio) != nullptr && !ctx->writer->isHttp2();
    if (stream_ok) {
        ctx->response->headers["Cache-Control"] = "no-cache";
        ctx->response->headers["X-Accel-Buffering"] = "no";   // nginx 不要攒着
        ctx->response->headers["Content-Type"] = "text/event-stream";
        // 流式响应没有 Content-Length，用关闭连接界定结束；也避免 keep-alive 复用
        ctx->response->headers["Connection"] = "close";
    }

    if (!d.spawn([d, ctx, msgs, model, max_tokens, timeout_s, max_rounds,
             temperature, prof, devid, actor, session_id, subject, user_text,
             stream_ok]() {
      long long sid = session_id;
      // 帧一律在 IO 线程写；这里只投递
      std::shared_ptr<AiSse> sse;
      if (stream_ok) sse = std::make_shared<AiSse>(d, ctx);
      if (sse && !sse->ok()) sse.reset();
      auto emit = [&](const char* ev, const std::string& data) {
          if (sse) sse->event(ev, data);
      };
      auto emitStatus = [&](const std::string& phase, const std::string& name, const json& args) {
          if (!sse) return;
          json st;
          st["phase"] = phase;
          if (!name.empty()) st["name"] = name;
          if (args.is_object() && !args.empty()) st["args"] = args;
          sse->event("status", st.dump(-1, ' ', false, json::error_handler_t::replace));
      };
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
        // 流式会话先把 id 建出来：用户中途点停止时前端已经拿到会话号，
        // 下一句还能接在同一条会话里，而不是另起一条。
        if (sse) {
            if (sid <= 0) {
                std::string ce;
                long long nid = 0;
                if (d.db->aiSessionCreate(subject, std::string(), nid, ce) && nid > 0)
                    sid = nid;
                else
                    logf_e_("[ai] create session failed: %s", ce.c_str());
            }
            if (sid > 0) {
                json o;
                o["session_id"] = sid;
                sse->event("open", o.dump());
            }
        }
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
            if (aiCallModel(d, prof, bmsgs, json::array(), 900, 0.2, 20, bdoc, berr)) {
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

        // 流式时把正文增量直接推给前端；非流式仍然一次性拿完整 JSON
        std::string streamed;   // 已经推给前端的正文（停止时用它落库）
        auto callModel = [&](const json& msgs_in, const json& tools_in, json& doc,
                             std::string& e) {
            emitStatus("thinking", std::string(), json::object());
            if (!sse) {
                return aiCallModel(d, prof, msgs_in, tools_in, max_tokens, temperature,
                                   timeout_s, doc, e);
            }
            return aiModelSend(d, prof, msgs_in, tools_in, max_tokens, temperature,
                               timeout_s, true,
                               [&](const std::string& piece) {
                                   if (sse->closed()) return;
                                   streamed += piece;
                                   json dj;
                                   dj["text"] = piece;
                                   sse->event("delta",
                                              dj.dump(-1, ' ', false,
                                                      json::error_handler_t::replace));
                               },
                               doc, e);
        };

        for (int i = 0; i < max_rounds; ++i) {
            if (sse && sse->closed()) break;   // 前端点了停止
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
            if (!callModel(messages, tools, doc, err)) {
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
                    emitStatus("tool", fn_name, args);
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
            if (!callModel(messages, json::array(), doc, ferr)) {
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
            if (sse) {
                sse->finish("error", resp.dump(-1, ' ', false, json::error_handler_t::replace));
            } else {
                sendIfRunning(d, ctx, HTTP_STATUS_BAD_GATEWAY,
                              resp.dump(-1, ' ', false, json::error_handler_t::replace));
            }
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
            // 用户中途停止：历史里存他已经看到的那段，别把没看到的也塞进去
            std::string stored = reply;
            if (sse && sse->closed() && !streamed.empty() && streamed.size() < stored.size())
                stored = streamed + "…（已停止）";
            save_turn(stored, extra);
        }
        resp["session_id"] = sid;
        aiAudit(*d.audit, "ai:assistant|" + actor.label, "ai.chat", "device", devid, "ok",
                "tools=" + std::to_string(used.size()) + " actions=" + std::to_string(actions.size()) +
                    " rounds=" + std::to_string(rounds) +
                    (devid.empty() ? "" : " devid=" + devid), std::string());
        if (sse) {
            sse->finish("done", resp.dump(-1, ' ', false, json::error_handler_t::replace));
        } else {
            sendIfRunning(d, ctx, resp.dump(-1, ' ', false, json::error_handler_t::replace));
        }
      } catch (const std::exception& e) {
        logf_("[ai] chat exception: %s", e.what());
        json resp;
        resp["error"] = std::string("处理失败: ") + e.what();
        json extra;
        extra["error"] = resp["error"];
        save_turn(std::string(), extra);
        resp["session_id"] = sid;
        std::string body = resp.dump(-1, ' ', false, json::error_handler_t::replace);
        if (sse) sse->finish("error", body);
        else sendIfRunning(d, ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, body);
      } catch (...) {
        logf_("[ai] chat exception: unknown");
        json extra;
        extra["error"] = "处理失败";
        save_turn(std::string(), extra);
        std::string body = "{\"error\":\"处理失败\",\"session_id\":" + std::to_string(sid) + "}";
        if (sse) sse->finish("error", body);
        else sendIfRunning(d, ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, body);
      }
    })) {
        if (stream_ok) {
            ctx->response->headers.erase("Cache-Control");
            ctx->response->headers.erase("X-Accel-Buffering");
            ctx->response->headers.erase("Content-Type");
            ctx->response->headers.erase("Connection");
        }
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, "后台作业繁忙，请稍后再试");
        return (int)ctx->response->status_code;
    }

    // 线程已接管响应；路由层返回 HTTP_STATUS_NEXT 表示不要收尾
    return HTTP_STATUS_NEXT;
}

// ---------------------------------------------------------------- 连通性测试


int handleAiTest(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor cur = currentActorSnapshot();
    std::string subject = aiSubject(cur);
    AiProfile prof = loadAiProfile(*d.db, d.cfg->db_path, subject);
    if (!prof.ready()) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, prof.missing());
        return (int)ctx->response->status_code;
    }
    prof.actor = cur;
    prof.actor_set = true;
    prof.actor_label = currentActorLabel();
    if (prof.actor_label.empty()) prof.actor_label = "anonymous";
    int timeout_s = 90;
    if (!d.spawn([d, ctx, timeout_s, prof]() {
        json messages = json::array();
        json m;
        m["role"] = "user";
        m["content"] = "只回复两个字：正常";
        messages.push_back(m);
        auto t0 = std::chrono::steady_clock::now();
        json doc;
        std::string err;
        bool ok = aiCallModel(d, prof, messages, json::array(), 32, 0, timeout_s, doc, err);
        long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t0)
                           .count();
        json resp;
        resp["ok"] = ok;
        resp["provider"] = prof.provider;
        resp["kind"] = prof.is_agent ? "agent" : (prof.is_cli ? "cli" : "http");
        resp["endpoint"] = prof.endpoint;
        resp["model"] = prof.model;
        resp["command"] = prof.cli_command;
        if (prof.is_agent) {
            resp["agent_devid"] = prof.agent_devid;
            resp["agent_plugin"] = prof.agent_plugin;
            resp["agent_op"] = prof.agent_op;
            resp["agent_write"] = prof.agent_write;
        }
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
    })) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, "后台作业繁忙，请稍后再试");
        return (int)ctx->response->status_code;
    }
    // 线程已接管响应；路由层返回 HTTP_STATUS_NEXT 表示不要收尾
    return HTTP_STATUS_NEXT;
}

// ---------------------------------------------------------------- 会话记录
//
