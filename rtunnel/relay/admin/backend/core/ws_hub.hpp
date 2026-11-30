// WS 会话表：按通道指针索引，注册 / 取用 / 摘除都在锁内完成。
//
// 摘除（take）之后必须回到锁外再 close：close() 会同步触发 onclose → 再次进表，
// 持锁关会自锁（admin_console_ws.cpp 里踩过，注释也留在那儿）。
// 终端 / 串口 / 文件 / 设备代理四类 WS 共用这一张表的语义，避免每个文件各写一遍锁。
#pragma once

#include <map>
#include <memory>
#include <mutex>

namespace hv {
class WebSocketChannel;
}

template <typename T>
class WsHub {
public:
    using Ptr = std::shared_ptr<T>;

    void add(const hv::WebSocketChannel* ch, Ptr s) {
        if (!ch) return;
        std::lock_guard<std::mutex> lk(mu_);
        map_[ch] = std::move(s);
    }

    // 取用（不摘除）：找不到返回 nullptr
    Ptr get(const hv::WebSocketChannel* ch) {
        if (!ch) return nullptr;
        std::lock_guard<std::mutex> lk(mu_);
        auto it = map_.find(ch);
        return it == map_.end() ? nullptr : it->second;
    }

    // 摘除并交出所有权：之后对会话和通道的操作（包括 close）都在锁外进行
    Ptr take(const hv::WebSocketChannel* ch) {
        if (!ch) return nullptr;
        std::lock_guard<std::mutex> lk(mu_);
        auto it = map_.find(ch);
        if (it == map_.end()) return nullptr;
        Ptr s = it->second;
        map_.erase(it);
        return s;
    }

    size_t size() const {
        std::lock_guard<std::mutex> lk(mu_);
        return map_.size();
    }

private:
    mutable std::mutex mu_;
    std::map<const hv::WebSocketChannel*, Ptr> map_;
};
