#pragma once
// WebSocket 会话表：Web 终端、文件通道、端口代理共用一张按 channel 索引的表。
//
// 结构放在头文件里是因为 AdminServer 按值持有它（构造早于 start）；
// 会话体本身仍是 terminal.cpp 的私有类型，这里只存 shared_ptr，前后置声明即可。
#include <map>
#include <memory>
#include <mutex>

#include "http/WebSocketChannel.h"

struct TerminalSession;

struct TerminalHub {
    std::mutex mu;   // 多个 HTTP worker 会并发进出 WS open/message/close
    std::map<hv::WebSocketChannel*, std::shared_ptr<TerminalSession>> sessions;
};
