#pragma once
// 管理台 WS 会话登记表。
//
// 终端/串口/文件/服务/设备代理这五类 WS 都跑在独立线程，登录态只在握手时查一次；
// 撤权、停用、吊销之后必须主动断开，否则旧连接会继续用已经撤销的权限操作设备。
// 这张表就是「谁开着哪些 WS」，与 AdminServer 无关，单独一个对象方便被拆出去的
// handler 直接使用。

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "http/server/WebSocketServer.h"

namespace hv {
class WebSocketChannel;
}

struct ConsoleWsEntry {
    std::weak_ptr<hv::WebSocketChannel> ws;
    long long   user_id = 0;
    long long   token_id = 0;
    std::string username;
    std::string kind;          // terminal / tty / fs / svc / proxy
    long long   opened_ms = 0;
};

class ConsoleWsRegistry {
public:
    void add(const WebSocketChannelPtr& ws, long long user_id, long long token_id,
             const std::string& username, const char* kind);
    void remove(const hv::WebSocketChannel* ws);

    // 关闭匹配的会话，返回关闭条数。reason 只进日志。
    int kickUser(long long user_id, const char* reason);
    int kickToken(long long token_id, const char* reason);
    // 全部关闭（停机时用）
    int kickAll(const char* reason);

    size_t size() const;

private:
    int kickWhere(const std::function<bool(const ConsoleWsEntry&)>& pred, const char* reason);

    mutable std::mutex mu_;
    std::map<const hv::WebSocketChannel*, ConsoleWsEntry> ws_;
};
