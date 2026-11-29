// OtaTracker 状态机单测（无需网络）
#include "relay/relay_ota.hpp"

#include <stdio.h>
#include <string>

static int g_fail = 0;

static void expect(bool ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        g_fail++;
    }
}

static bool has(const std::string& js, const char* frag) { return js.find(frag) != std::string::npos; }

int main() {
    OtaTracker t;
    uint32_t tid = 0;
    std::string err;

    expect(t.begin("dev1", "1.5.0", tid, err) && tid == 1, "首次开始拿到 tid=1");
    expect(!t.begin("dev1", "1.5.1", tid, err) && err == "ota already running", "同设备重复开始被拒");
    uint32_t tid2 = 0;
    expect(t.begin("dev2", "1.5.0", tid2, err) && tid2 == 2, "另一台设备可以并行");

    // 阶段推进：verifying 不算完成，installed 才算
    t.ack(tid, R"({"ok":true,"phase":"verifying"})");
    std::string p = t.progress(tid);
    expect(has(p, R"("done":false)") && has(p, R"("phase":"verifying")"), "verifying 未完成");
    t.ack(tid, R"({"ok":true,"phase":"installed"})");
    p = t.progress(tid);
    expect(has(p, R"("done":true)") && has(p, R"("ok":true)"), "installed 完成");

    // 失败 ACK 与坏 JSON
    t.ack(tid2, R"({"ok":false,"phase":"installing","error":"sha256 mismatch"})");
    p = t.progress(tid2);
    expect(has(p, R"("done":true)") && has(p, "sha256 mismatch"), "失败带错误信息");
    expect(has(t.progress(9999), R"("found":false)"), "未知 tid 返回 found=false");

    uint32_t tid3 = 0;
    expect(t.begin("dev3", "1.5.0", tid3, err), "开始 dev3");
    t.ack(tid3, "{not json");
    p = t.progress(tid3);
    expect(has(p, "bad ack"), "坏 JSON 视为失败");

    // 取消：未完成的返回设备名，再取消返回空
    uint32_t tid4 = 0;
    expect(t.begin("dev4", "1.5.0", tid4, err), "开始 dev4");
    expect(t.cancel(tid4) == "dev4", "取消返回设备");
    expect(has(t.progress(tid4), "canceled"), "取消后状态为 canceled");
    expect(t.cancel(tid4).empty(), "已完成/已取消不能再取消");
    expect(t.cancel(9999).empty(), "未知 tid 不能取消");

    // 掉线：只把该设备未完成的标失败，已完成的结果保留
    uint32_t a = 0, b = 0;
    expect(t.begin("dev5", "1.5.0", a, err), "开始 dev5 #1");
    t.ack(a, R"({"ok":true,"phase":"installed"})");
    static_cast<void>(b);
    t.failDevice("dev5", "device disconnected");
    expect(has(t.progress(a), R"("ok":true)"), "已安装的结果不被掉线覆盖");
    expect(t.begin("dev5", "1.5.1", b, err), "已安装后可再次开始");

    // 完成后同设备可以重新开始
    expect(t.begin("dev1", "1.5.1", tid, err), "完成后再开始");

    if (g_fail) {
        printf("FAILED: %d\n", g_fail);
        return 1;
    }
    printf("=== ota tracker: all passed ===\n");
    return 0;
}
