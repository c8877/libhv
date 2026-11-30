#!/usr/bin/env python3
"""中继列表下发的端到端验收：批次推进、波次、暂停/继续/取消，以及统一任务视图。

起一个 relay + 一个在线 agent（dev1），另用一个不存在的 dev2 充当离线设备：

1. once 模式：dev1 上线后下发列表，行 success、批次 success；
2. wave 模式：dev1 在第 1 波成功，dev2 离线停在 pending，批次保持 running；
3. pause / resume / cancel：批次状态与未完成行一起收敛，拼写统一为 canceled；
4. 统一任务接口：kind=relay 的行出现在 /api/v1/tasks，且 summary 计数与之一致。
"""

import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import http.cookiejar
import urllib.error
import urllib.request

import dev_cred

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print(("  ok   " if ok else "  FAIL ") + name + (("  " + str(detail)) if detail and not ok else ""))


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def wait_http(base, timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            urllib.request.urlopen(base + "/", timeout=1.0).close()
            return True
        except urllib.error.HTTPError:
            return True
        except Exception:
            time.sleep(0.05)
    return False


def wait_log(path, needle, timeout=15.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with open(path, "r", errors="replace") as f:
                if needle in f.read():
                    return True
        except OSError:
            pass
        time.sleep(0.05)
    return False


class Admin:
    def __init__(self, base):
        self.base = base
        jar = http.cookiejar.CookieJar()
        self.op = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar))

    def raw(self, method, path, body=None):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(self.base + path, data=data, method=method)
        if data:
            req.add_header("Content-Type", "application/json")
        try:
            with self.op.open(req, timeout=10) as r:
                return r.status, json.loads(r.read().decode() or "{}")
        except urllib.error.HTTPError as e:
            text = e.read().decode(errors="replace")
            try:
                return e.code, json.loads(text or "{}")
            except ValueError:
                return e.code, text

    def ok(self, method, path, body=None):
        code, out = self.raw(method, path, body)
        return out

    def login(self, token="admintok"):
        for path, body in (
                ("/api/v1/setup", {"token": token, "username": "root", "password": "rootpass1"}),
                ("/api/v1/login", {"username": "root", "password": "rootpass1"})):
            self.raw("POST", path, body)


def wait_batch(admin, batch, pred, timeout=25.0, what=""):
    deadline = time.time() + timeout
    last = {}
    while time.time() < deadline:
        last = admin.ok("GET", "/api/v1/relay-sync/tasks/" + batch)
        if isinstance(last, dict) and pred(last):
            return last
        time.sleep(0.1)
    check("等待批次条件：" + what, False, json.dumps(last, ensure_ascii=False)[:300])
    return last


def main():
    logdir = tempfile.mkdtemp(prefix="rtunnel-relay-sync-")
    logs = {}
    for name in ("relay", "agent"):
        logs[name] = open(os.path.join(logdir, name + ".log"), "w")
    procs = []
    relay_port = free_port()
    admin_port = free_port()
    admin_base = "http://127.0.0.1:%d" % admin_port
    env = dict(os.environ)
    webdist = os.path.join(ROOT, "rtunnel", "relay", "admin", "web", "dist")
    docroot = ["--admin-docroot", webdist] if os.path.isdir(webdist) else []
    try:
        relay = subprocess.Popen(
            [os.path.join(BIN, "rtunnel-relay"), "--host", "127.0.0.1", "--port", str(relay_port),
             "--admin", "127.0.0.1:%d" % admin_port, "--admin-token", "admintok",
             "--admin-db", os.path.join(logdir, "admin.db"),
             "--admin-file-dir", os.path.join(logdir, "files")] + docroot + ["--verbose"],
            stdout=logs["relay"], stderr=subprocess.STDOUT, env=env)
        procs.append(relay)
        check("relay 管理台就绪", wait_http(admin_base))
        admin = Admin(admin_base)
        admin.login()

        agent = subprocess.Popen(
            [os.path.join(BIN, "rtunnel-agent"), "--server", "127.0.0.1", "--port", str(relay_port),
             "--devid", "dev1", "--dtk", dev_cred.ensure(os.path.join(logdir, "admin.db"), "dev1"),
             "--config-file", os.path.join(logdir, "agent.json"), "--verbose"],
            stdout=logs["agent"], stderr=subprocess.STDOUT, env=env)
        procs.append(agent)
        check("agent dev1 上线", wait_log(os.path.join(logdir, "agent.log"), "authenticated", 20))

        # 地址字典 + 有序列表：下发内容就是这份列表
        d1 = admin.ok("POST", "/api/v1/relay-dict",
                      {"host": "127.0.0.1", "port": relay_port, "name": "home"})
        d2 = admin.ok("POST", "/api/v1/relay-dict",
                      {"host": "127.0.0.1", "port": relay_port + 1, "name": "backup"})
        check("地址字典可添加", isinstance(d1, dict) and d1.get("id") and d2.get("id"), (d1, d2))
        admin.op.open(urllib.request.Request(
            admin_base + "/api/v1/relay-list", method="PUT",
            data=json.dumps({"endpoint_ids": [d1["id"], d2["id"]], "allow_leave": True}).encode(),
            headers={"Content-Type": "application/json"}), timeout=10).read()

        # 1. once：唯一目标在线，直接成功
        created = admin.ok("POST", "/api/v1/relay-sync/tasks",
                           {"devids": ["dev1"], "name": "sync-once", "mode": "once"})
        check("创建 once 任务", isinstance(created, dict) and created.get("batch"), created)
        b1 = created.get("batch")
        t1 = wait_batch(admin, b1, lambda j: j.get("status") in ("success", "failed", "partial"),
                        what="once 任务收敛")
        check("once 批次 success", t1.get("status") == "success", t1.get("status"))
        check("once 行全部成功", t1.get("ok") == 1 and t1.get("total") == 1,
              (t1.get("ok"), t1.get("total")))

        # 2. wave：dev1 第 1 波成功，离线 dev2 第 2 波停在 pending
        created = admin.ok("POST", "/api/v1/relay-sync/tasks",
                           {"devids": ["dev1", "dev-offline"], "name": "sync-wave", "mode": "wave",
                            "wave_size": 1, "wave_interval_s": 0, "fail_threshold_pct": 100,
                            "max_retries": 0})
        check("创建 wave 任务", isinstance(created, dict) and created.get("batch"), created)
        b2 = created.get("batch")
        # 第 2 波释放后先变 queued，下一 tick 发现设备离线才落 pending，两个都要等到
        t2 = wait_batch(admin, b2,
                        lambda j: j.get("current_wave", 0) >= 2 and j.get("ok") == 1
                        and j.get("pending") == 1,
                        what="第 1 波完成、第 2 波落到 pending")
        check("wave 共 2 波", t2.get("total_waves") == 2, t2.get("total_waves"))
        check("第 2 波释放到 current_wave=2", t2.get("current_wave") >= 2, t2.get("current_wave"))
        check("离线设备停在 pending", t2.get("pending") == 1, t2.get("pending"))
        check("批次等待离线设备，仍为 running", t2.get("status") == "running", t2.get("status"))

        detail = admin.ok("GET", "/api/v1/relay-sync/tasks/" + b2)
        check("批次详情带逐设备行",
              isinstance(detail, dict) and isinstance(detail.get("items"), list) and
              len(detail["items"]) == 2, str(detail)[:200])

        # 3. pause / resume / cancel
        admin.ok("POST", "/api/v1/relay-sync/tasks/%s/pause" % b2, {})
        got = admin.ok("GET", "/api/v1/relay-sync/tasks/" + b2)
        check("暂停后批次 paused", got.get("status") == "paused", got.get("status"))

        admin.ok("POST", "/api/v1/relay-sync/tasks/%s/resume" % b2, {})
        got = admin.ok("GET", "/api/v1/relay-sync/tasks/" + b2)
        check("继续后批次 running", got.get("status") == "running", got.get("status"))

        admin.ok("POST", "/api/v1/relay-sync/tasks/%s/cancel" % b2, {})
        got = admin.ok("GET", "/api/v1/relay-sync/tasks/" + b2)
        check("取消后批次 canceled（拼写统一）", got.get("status") == "canceled", got.get("status"))
        check("取消后没有未完成行", got.get("active") == 0 and got.get("pending") == 0,
              (got.get("active"), got.get("pending")))

        # 4. 统一任务视图：relay 行可见，summary 与列表口径一致
        lst = admin.ok("GET", "/api/v1/tasks?kind=relay&per_page=50")
        items = lst.get("items", []) if isinstance(lst, dict) else []
        check("统一列表包含 relay 行", len(items) >= 3, len(items))
        check("统一列表行带 kind=relay", all(x.get("kind") == "relay" for x in items), "")

        summary = admin.ok("GET", "/api/v1/tasks/summary?kind=relay")
        check("summary 的 relay 总数与列表一致",
              isinstance(summary, dict) and summary.get("all") == lst.get("total"),
              (summary, lst.get("total")))

        # 5. 没有状态残留旧拼写
        legacy = [x for x in items if x.get("status") in ("cancelled", "verifying", "installing", "confirming")]
        check("没有旧状态拼写残留", not legacy, [x.get("status") for x in legacy][:5])
    finally:
        for p in reversed(procs):
            try:
                p.send_signal(signal.SIGTERM)
            except OSError:
                pass
        for p in reversed(procs):
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
        for f in logs.values():
            f.close()

    failed = [r for r in results if not r[1]]
    print("\n%d/%d 通过" % (len(results) - len(failed), len(results)))
    if failed:
        print("失败用例：" + "、".join(r[0] for r in failed))
        print("日志目录：" + logdir)
        return 1
    shutil.rmtree(logdir, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
