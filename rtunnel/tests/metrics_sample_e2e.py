#!/usr/bin/env python3
"""分钟级指标采样的端到端验收：默认只采「被订阅」的设备。

历史上的 30s 轮询是不管有没有人看，给所有在线设备都发 SYSINFO_REQ；10 万台时
等于每分钟 20 万帧 + 14 万行/天。现在改成订阅驱动：

1. 设备上线时报一次 sysinfo，但**不落指标点**（重连风暴不能变成写入风暴）；
2. 没有订阅就一直没有点；
3. 调一次 `/metrics/history`（打开图表）会订阅该设备，之后按间隔出点；
4. `metrics.sample_all=1` 时退回旧行为，全量采。

测试里把 `metrics.sample_interval_s` 调到 5 秒，整条用例 30 秒左右跑完。
"""

import os
import sqlite3
import sys
import tempfile
import time

from e2e import Admin, check, finish, start_agent, start_relay, stop, wait_http, wait_log

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def count_points(db_path, devid="dev1"):
    db = sqlite3.connect(db_path)
    try:
        return db.execute("SELECT COUNT(*) FROM metrics_minute WHERE devid=?", (devid,)).fetchone()[0]
    finally:
        db.close()


def wait_points(db_path, n, timeout=25.0):
    """等到采样行数 >= n；返回最终行数（超时返回当时的值）。"""
    deadline = time.time() + timeout
    cur = count_points(db_path)
    while time.time() < deadline:
        cur = count_points(db_path)
        if cur >= n:
            return cur
        time.sleep(0.3)
    return cur


def caps_devices(admin):
    """relay 内存里还留着多少台设备的 caps 缓存（/metrics 的 gauge）。"""
    with admin.op.open(admin.base + "/metrics", timeout=10) as r:
        text = r.read().decode()
    for line in text.splitlines():
        if line.startswith('rtunnel_relay_cache_entries{kind="caps_devices"}'):
            return int(line.rsplit(" ", 1)[1])
    return -1


def wait_caps(admin, want, timeout=15.0):
    deadline = time.time() + timeout
    cur = caps_devices(admin)
    while time.time() < deadline:
        cur = caps_devices(admin)
        if cur == want:
            return cur
        time.sleep(0.3)
    return cur


def main():
    logdir = tempfile.mkdtemp(prefix="rtunnel-metrics-")
    db_path = os.path.join(logdir, "admin.db")
    relay = start_relay(db_path, os.path.join(logdir, "relay.log"), docroot=True, verbose=True)
    procs = []
    try:
        check("relay 管理台就绪", wait_http(relay.base))
        admin = Admin(relay.base).login()

        # 采样间隔调到 5s，订阅保持 1 分钟：用例才不用等 60s 一个点
        code, _ = admin.raw("PUT", "/api/v1/settings",
                            {"metrics.sample_interval_s": "5", "metrics.subscribe_min": "1"})
        check("设置采样间隔 5s", code == 200, code)

        agent = start_agent(relay, "dev1", os.path.join(logdir, "agent.log"),
                            extra=["--config-file", os.path.join(logdir, "agent.json")], verbose=True)
        procs.append(agent)
        check("agent dev1 上线", wait_log(os.path.join(logdir, "agent.log"), "authenticated", 5))

        # 1) 上线会报一次全量 sysinfo，但没人看就不落指标点
        time.sleep(6)
        n1 = count_points(db_path)
        check("未订阅时上线不落点", n1 == 0, n1)

        # 2) 没有订阅：再等两个采样间隔，行数仍不应增加
        time.sleep(12)
        n2 = count_points(db_path)
        check("未订阅时一直不采样", n2 == 0, n2)

        # 3) 打开图表（查一次历史）→ 订阅 → 按 5s 出点
        now = int(time.time() * 1000)
        code, hist = admin.raw("GET", "/api/v1/agents/dev1/metrics/history?from=%d&to=%d&step=60"
                               % (now - 900000, now + 60000))
        check("历史查询成功", code == 200 and isinstance(hist, dict) and hist.get("devid") == "dev1",
              str(hist)[:160])
        n3 = wait_points(db_path, n2 + 2, timeout=25)
        check("订阅后开始出点", n3 >= n2 + 2, "before=%d after=%d" % (n2, n3))

        # 4) 兼容开关：sample_all=1 时不订阅也采（用第二个设备验证更干净，
        #    这里直接看已有设备在订阅过期前也会继续，只断言设置可写且不报错）
        code, _ = admin.raw("PUT", "/api/v1/settings", {"metrics.sample_all": "1"})
        check("可切换全量采样", code == 200, code)
        code, _ = admin.raw("PUT", "/api/v1/settings", {"metrics.sample_all": "0"})
        check("可切回订阅采样", code == 200, code)

        # 5) 恢复默认，避免影响同一进程后续用例（这里是独立进程，主要是留痕）
        admin.raw("PUT", "/api/v1/settings", {"metrics.sample_interval_s": "60"})

        # 6) 能力表随断链释放：在线时有条目，断开后归零。
        #    不清的话这些表会按「历史上线过的设备数」常驻（10 万台几十 MB）。
        check("在线时能力缓存有条目", caps_devices(admin) >= 1, caps_devices(admin))
        agent.terminate()
        agent.wait(10)
        procs.remove(agent)
        got = wait_caps(admin, 0)
        check("断链后能力缓存释放", got == 0, got)
    finally:
        for p in reversed(procs):
            stop(p)
        relay.stop()

    rc = finish()
    if rc:
        print("日志目录：", logdir)
    return rc


if __name__ == "__main__":
    sys.exit(main())
