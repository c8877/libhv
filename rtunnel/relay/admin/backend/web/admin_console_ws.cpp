#include "web/admin_console_ws.hpp"

#include "common/logging.hpp"

void ConsoleWsRegistry::add(const WebSocketChannelPtr& ws, long long user_id, long long token_id,
                            const std::string& username, const char* kind) {
    if (!ws) return;
    ConsoleWsEntry e;
    e.ws = ws;
    e.user_id = user_id;
    e.token_id = token_id;
    e.username = username;
    e.kind = kind ? kind : "";
    e.opened_ms = (long long)time(NULL) * 1000;
    std::lock_guard<std::mutex> lk(mu_);
    ws_[ws.get()] = std::move(e);
}

void ConsoleWsRegistry::remove(const hv::WebSocketChannel* ws) {
    if (!ws) return;
    std::lock_guard<std::mutex> lk(mu_);
    ws_.erase(ws);
}

// 先在锁内摘出来再关：close() 会同步触发 onclose → remove()，持锁关会自锁。
int ConsoleWsRegistry::kickWhere(const std::function<bool(const ConsoleWsEntry&)>& pred,
                                 const char* reason) {
    std::vector<WebSocketChannelPtr> victims;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto it = ws_.begin(); it != ws_.end();) {
            if (!pred(it->second)) {
                ++it;
                continue;
            }
            if (auto ws = it->second.ws.lock()) victims.push_back(std::move(ws));
            it = ws_.erase(it);
        }
    }
    int n = 0;
    for (auto& ws : victims) {
        if (!ws) continue;
        logf_("[admin] console ws closed: %s", reason ? reason : "revoked");
        ++n;
        if (ws->isConnected()) ws->close();
    }
    return n;
}

int ConsoleWsRegistry::kickUser(long long user_id, const char* reason) {
    if (user_id <= 0) return 0;
    return kickWhere([user_id](const ConsoleWsEntry& e) { return e.user_id == user_id; }, reason);
}

int ConsoleWsRegistry::kickToken(long long token_id, const char* reason) {
    if (token_id <= 0) return 0;
    return kickWhere([token_id](const ConsoleWsEntry& e) { return e.token_id == token_id; }, reason);
}

int ConsoleWsRegistry::kickAll(const char* reason) {
    return kickWhere([](const ConsoleWsEntry&) { return true; }, reason);
}

size_t ConsoleWsRegistry::size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return ws_.size();
}
