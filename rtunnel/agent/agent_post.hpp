// agent 的发送辅助：loop 线程直写、工作线程投递、大块结果分块回传。
//
// 从 agent_app.cpp 拆出来，供 streams / config / files / query / exec / power 共用。
#pragma once

#include "agent_app.hpp"
#include "cpputil/json.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// loop 线程直接回一帧 JSON（参数错误、busy 等小响应）
void sendJsonFrame(hio_t* io, uint8_t type, uint32_t sid, const nlohmann::json& j);
// CONFIG_SET 的参数校验失败统一回 CONFIG_ACK
void ackConfigError(hio_t* io, uint32_t sid, const char* msg);

// 工作线程把结果投递回 loop 线程发送：重连后 io 已换，不能直接写
void postFrame(AgentApp* app, hloop_t* lp, uint8_t type, uint32_t sid, std::string body);
// 不套 str 包装：调用方自己拼好 payload（nmap 分块帧）
void postRawFrame(AgentApp* app, hloop_t* lp, uint8_t type, uint32_t sid, std::string body);

// 大块结果（诊断包、目录树）：INFO 带元信息，DATA 按 32KB 顺序分块，END 收尾
struct ChunkPost {
    hevent_t ev;
    AgentApp* app = nullptr;
    uint32_t sid = 0;
    uint8_t info_type = 0;
    uint8_t data_type = 0;
    uint8_t end_type = 0;
    bool ok = false;
    std::string meta;
    std::string end;
    std::string body;
};
void chunkPostCb(hevent_t* ev);

// 执行结果：DATA 每块首字节是流标记（0=stdout 1=stderr），END 带汇总
struct ExecPost {
    hevent_t ev;
    AgentApp* app = nullptr;
    uint32_t sid = 0;
    std::vector<std::string> chunks;
    std::string end;
};
void execPostCb(hevent_t* ev);
