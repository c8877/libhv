// 设备查询的统一等待骨架。
//
// 管理面的设备请求都是同一条链路：投递一帧 → agent 异步回帧 → 结果放进 relay 的结果槽。
// 槽只能从 relay 线程读写，所以调用方要在后台线程里隔一段时间取一次，直到取到或超时。
// 这段循环以前在 10 个 handler 里各写一遍，间隔和「循环次数怎么从毫秒换算」各不相同
// （50ms×400、250ms×(timeout+10)*4、50ms×600），改超时容易漏改一处。
#pragma once

#include <functional>

namespace device_poll {

// 普通查询 50ms 一次；nmap 这类秒级任务 250ms 足够，少打 relay 线程。
enum : int { kFastMs = 50, kSlowMs = 250 };

// 在调用线程里轮询：每 interval_ms 调一次 take()，返回 true 立即结束。
// 等待上限 wait_ms（wait_ms 不足一个间隔时一次都不取，与原实现一致）。
// 返回是否拿到结果。会阻塞最长 wait_ms，必须在后台线程调用。
bool pollUntil(int interval_ms, int wait_ms, const std::function<bool()>& take);

}  // namespace device_poll
