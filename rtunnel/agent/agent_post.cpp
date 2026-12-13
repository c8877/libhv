// 发送辅助的实现：小响应直接写 loop 线程，工作线程结果投递回 loop 再发。
#include "agent_post.hpp"

#include "common/logging.hpp"

#include <cstring>
#include <utility>

// loop 线程直接回一帧 JSON（参数错误、busy 等小响应）。
void sendJsonFrame(hio_t* io, uint8_t type, uint32_t sid, const nlohmann::json& j) {
    std::string body = j.dump();
    rtnp::Writer w;
    w.str(body.c_str());
    rtnp::send(io, type, sid, w.data, (uint16_t)w.len);
}

// CONFIG_SET 的参数校验失败统一回 CONFIG_ACK
void ackConfigError(hio_t* io, uint32_t sid, const char* msg) {
    nlohmann::json e;
    e["ok"] = false;
    e["error"] = msg;
    sendJsonFrame(io, rtnp::CONFIG_ACK, sid, e);
}


// 异步采集结果必须回到 loop 线程再写，避免连接已重连时往旧 io 发送
struct AsyncPost {
    hevent_t ev;
    AgentApp* app = nullptr;
    uint16_t type = rtnp::NET_INFO;
    uint32_t sid = 0;
    std::string body;
    bool raw = false;   // true：body 已经是完整 payload（分块帧用）
};

void asyncPostCb(hevent_t* ev) {
    AsyncPost* p = static_cast<AsyncPost*>(hevent_userdata(ev));
    if (p->app && p->app->io) {
        if (p->raw) {
            rtnp::send(p->app->io, p->type, p->sid, p->body.data(),
                       (uint16_t)p->body.size());
        }
        else {
            rtnp::Writer w;
            // strn 而不是 str(c_str())：压缩过的结果里可能有 NUL，c_str() 会截断
            w.strn(p->body.data(), p->body.size());
            rtnp::send(p->app->io, p->type, p->sid, w.data, (uint16_t)w.len);
        }
    }
    delete p;
}

// 工作线程把结果投递回 loop 线程发送：重连后 io 已换，不能直接写。
void postFrame(AgentApp* app, hloop_t* lp, uint8_t type, uint32_t sid, std::string body) {
    AsyncPost* t = new AsyncPost;
    memset(&t->ev, 0, sizeof t->ev);
    t->ev.cb = asyncPostCb;
    t->ev.userdata = t;
    t->app = app;
    t->type = type;
    t->sid = sid;
    t->body = std::move(body);
    hloop_post_event(lp, &t->ev);
}

// 不套 str 包装：调用方自己拼好 payload（nmap 分块帧）
void postRawFrame(AgentApp* app, hloop_t* lp, uint8_t type, uint32_t sid, std::string body) {
    AsyncPost* t = new AsyncPost;
    memset(&t->ev, 0, sizeof t->ev);
    t->ev.cb = asyncPostCb;
    t->ev.userdata = t;
    t->app = app;
    t->type = type;
    t->sid = sid;
    t->body = std::move(body);
    t->raw = true;
    hloop_post_event(lp, &t->ev);
}

// 大块结果（诊断包、目录树）：INFO 带元信息，DATA 按 32KB 顺序分块，END 收尾。
// 在工作线程里生成，回到 loop 线程发送，避免连接重连后写到旧 io。
void chunkPostCb(hevent_t* ev) {
    ChunkPost* p = static_cast<ChunkPost*>(hevent_userdata(ev));
    hio_t* io = p->app ? p->app->io : nullptr;
    if (io) {
        rtnp::Writer w;
        w.str(p->meta.c_str());
        rtnp::send(io, p->info_type, p->sid, w.data, (uint16_t)w.len);
        if (p->ok && !p->body.empty()) {
            const size_t kChunk = rtnp::MAX_PAYLOAD;
            for (size_t off = 0; off < p->body.size(); off += kChunk) {
                size_t n = p->body.size() - off;
                if (n > kChunk) n = kChunk;
                rtnp::send(io, p->data_type, p->sid, p->body.data() + off, (uint16_t)n);
            }
        }
        rtnp::Writer e;
        e.str(p->end.c_str());
        rtnp::send(io, p->end_type, p->sid, e.data, (uint16_t)e.len);
    }
    delete p;
}

// 执行结果：DATA 每块首字节是流标记（0=stdout 1=stderr），END 带汇总。
// 分块在发送前组装好，避免在 loop 线程里再切分把标记切到块中间。
void execPostCb(hevent_t* ev) {
    ExecPost* p = static_cast<ExecPost*>(hevent_userdata(ev));
    hio_t* io = p->app ? p->app->io : nullptr;
    if (io) {
        for (const auto& c : p->chunks) {
            rtnp::send(io, rtnp::EXEC_DATA, p->sid, c.data(), (uint16_t)c.size());
        }
        rtnp::Writer w;
        w.str(p->end.c_str());
        rtnp::send(io, rtnp::EXEC_END, p->sid, w.data, (uint16_t)w.len);
    }
    if (p->app) p->app->exec_active--;
    delete p;
}

// 执行命令并抓 stdout；截断到 cap，命令本身用 timeout 兜底。
std::string diagRun(const std::string& cmd, size_t cap) {
    std::string out;
    FILE* fp = popen(cmd.c_str(), "r");
    if (!fp) return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        if (out.size() >= cap) continue;
        size_t left = cap - out.size();
        out.append(buf, n < left ? n : left);
    }
    pclose(fp);
    return out;
}

bool diagWrite(const std::string& path, const std::string& data) {
    FILE* fp = fopen(path.c_str(), "w");
    if (!fp) return false;
    size_t n = fwrite(data.data(), 1, data.size(), fp);
    fclose(fp);
    return n == data.size();
}

