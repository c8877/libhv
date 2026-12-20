#!/usr/bin/env python3
"""权限回归：混合权限组的端口范围、WS 消息路径的身份来源。

1) 只授予 file.read 的组（ports 默认 "*"）不能放大另一个组限定的端口范围；
2) 文件部署 WS 的写权限必须按会话在打开时判定，不能被同 worker 线程上
   其它请求的 tl_actor 覆盖（--admin-threads 1 时是确定性场景）。

依赖：build/bin/rtunnel-relay、build/bin/rtunnel-agent，纯标准库。
"""

import base64
import http.cookiejar
import json
import os
import shutil
import socket
import struct
import sys
import tempfile
import time

import urllib.error
import urllib.request

from e2e import check, finish, free_port, start_relay, start_agent, stop

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))

def http_session(base):
    jar = http.cookiejar.CookieJar()
    op = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar))

    def call(method, path, body=None):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(base + path, data=data, method=method)
        if data:
            req.add_header("Content-Type", "application/json")
        try:
            with op.open(req, timeout=5) as r:
                return json.loads(r.read().decode() or "null")
        except urllib.error.HTTPError as e:
            return {"_status": e.code, "_body": e.read().decode()}

    return jar, call


# ---------------------------------------------------------------- 最小 WS 客户端

def ws_open(host, port, path, cookie):
    s = socket.create_connection((host, port), timeout=5)
    key = base64.b64encode(os.urandom(16)).decode()
    req = ("GET %s HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
           "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nCookie: rt_sid=%s\r\n\r\n"
           % (path, host, port, key, cookie))
    s.sendall(req.encode())
    resp = b""
    while b"\r\n\r\n" not in resp:
        chunk = s.recv(4096)
        if not chunk:
            break
        resp += chunk
    status = resp.split(b"\r\n", 1)[0] if resp else b""
    return s, status


def ws_send(s, text):
    data = text.encode()
    mask = os.urandom(4)
    n = len(data)
    if n < 126:
        head = bytes([0x81, 0x80 | n])
    elif n < 65536:
        head = bytes([0x81, 0x80 | 126]) + struct.pack(">H", n)
    else:
        head = bytes([0x81, 0x80 | 127]) + struct.pack(">Q", n)
    s.sendall(head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))


def ws_recv(s, timeout=5):
    s.settimeout(timeout)
    while True:
        head = s.recv(2)
        if len(head) < 2:
            return None
        op = head[0] & 0x0F
        n = head[1] & 0x7F
        if n == 126:
            n = struct.unpack(">H", s.recv(2))[0]
        elif n == 127:
            n = struct.unpack(">Q", s.recv(8))[0]
        buf = b""
        while len(buf) < n:
            chunk = s.recv(n - len(buf))
            if not chunk:
                return None
            buf += chunk
        if op == 0x1:
            return buf.decode()
        if op == 0x8:
            return None
        # ping/pong/其它帧：跳过


def push_open(s, label):
    ws_send(s, json.dumps({"op": "push_open", "id": 1, "repo": "x", "path": "/tmp/x"}))
    raw = ws_recv(s)
    if not raw:
        return None
    try:
        return json.loads(raw).get("message", "")
    except ValueError:
        return raw


def items(v):
    if isinstance(v, list):
        return v
    for k in ("items", "list", "agents", "users"):
        if isinstance(v, dict) and isinstance(v.get(k), list):
            return v[k]
    return []


def main():
    echo_p = free_port()
    tmp = tempfile.mkdtemp(prefix="rt-perm-")
    os.makedirs(os.path.join(tmp, "files"), exist_ok=True)
    procs = []
    relay = start_relay(os.path.join(tmp, "admin.db"), os.path.join(tmp, "relay.log"),
                        admin_token="t0k", extra=["--admin-threads", "1"])
    relay_p = relay.port
    base = relay.base
    try:
        procs.append(start_agent(relay, "dev1", os.path.join(tmp, "agent.log"),
                                 extra=["--allow", str(echo_p),
                                        "--config-file", os.path.join(tmp, "agent.json")]))

        for _ in range(100):
            try:
                _, call = http_session(base)
                if call("GET", "/api/v1/setup/status").get("initialized") is not None:
                    break
            except Exception:
                pass
            time.sleep(0.1)

        _, call = http_session(base)
        call("POST", "/api/v1/setup", {"token": "t0k", "username": "root", "password": "rootpass1"})
        _, call = http_session(base)
        login = call("POST", "/api/v1/login", {"username": "root", "password": "rootpass1"})
        check("admin login", login and login.get("_status") is None, login)

        for _ in range(100):
            if any(d.get("devid") == "dev1" for d in items(call("GET", "/api/v1/agents"))):
                break
            time.sleep(0.1)
        online = any(d.get("devid") == "dev1" for d in items(call("GET", "/api/v1/agents")))
        check("agent online", online)

        def group(name, resources, ports, global_scope=False):
            r = call("POST", "/api/v1/permission/groups", {
                "name": name, "description": "", "resources": resources,
                "all_devices": False, "devices": ["dev1"], "global_scope": global_scope,
                "ports": ports, "members": []})
            return r.get("id")

        g_p22 = group("p22", ["device.view", "device.port"], "22")
        g_files = group("files", ["file.read"], "*")
        g_ro = group("ro", ["file.read"], "*")
        g_rw = group("rw", ["file.read", "file.write", "repo.read"], "*", global_scope=True)
        g_dist = group("dist1", ["dist.write"], "*")
        check("groups created", all([g_p22, g_files, g_ro, g_rw, g_dist]),
              [g_p22, g_files, g_ro, g_rw, g_dist])

        # ---- 端口范围：混合组不能放大
        acc = call("POST", "/api/v1/client-accounts", {"username": "c1", "display_name": "", "note": ""})
        aid = acc.get("id")
        check("client account created", bool(aid), acc)

        def eff_ports(ids):
            call("PUT", "/api/v1/permission/subjects/client/%d/groups" % aid, {"ids": ids})
            eff = call("GET", "/api/v1/client-accounts/%d/effective" % aid)
            return eff.get("caps", {}).get("tcp_ports")

        check("ports: 只给文件权限的组 -> 无端口", eff_ports([g_files]) == "")
        check("ports: 文件组 + 22 端口组 -> 22", eff_ports([g_files, g_p22]) == "22",
              eff_ports([g_files, g_p22]))
        check("ports: 只给端口组 -> 22", eff_ports([g_p22]) == "22")

        # ---- WS 部署权限按会话判定
        call("POST", "/api/v1/users", {"username": "low", "password": "pw123456", "role": "viewer"})
        call("POST", "/api/v1/users", {"username": "ops", "password": "pw123456", "role": "viewer"})
        users = items(call("GET", "/api/v1/users"))
        uid = {u.get("username"): u.get("id") for u in users}
        call("PUT", "/api/v1/users/%d/perm-groups" % uid["low"], {"ids": [g_ro]})
        call("PUT", "/api/v1/users/%d/perm-groups" % uid["ops"], {"ids": [g_rw]})

        low_jar, low_call = http_session(base)
        low_call("POST", "/api/v1/login", {"username": "low", "password": "pw123456"})
        low_sid = next((c.value for c in low_jar if c.name == "rt_sid"), None)
        ops_jar, ops_call = http_session(base)
        ops_call("POST", "/api/v1/login", {"username": "ops", "password": "pw123456"})
        ops_sid = next((c.value for c in ops_jar if c.name == "rt_sid"), None)
        check("login low/ops", bool(low_sid and ops_sid))

        low_ws, low_st = ws_open("127.0.0.1", relay.admin_port, "/ws/fs/dev1", low_sid)
        check("low opens fs ws", b"101" in low_st, low_st)
        msg = push_open(low_ws, "low none")
        check("low 无部署权限", msg == "没有部署权限", msg)
        call("GET", "/api/v1/overview")   # 同线程上换掉 tl_actor
        msg = push_open(low_ws, "low after admin")
        check("low 权限不被其它请求放大", msg == "没有部署权限", msg)

        ops_ws, ops_st = ws_open("127.0.0.1", relay.admin_port, "/ws/fs/dev1", ops_sid)
        check("ops opens fs ws", b"101" in ops_st, ops_st)
        low_call("GET", "/api/v1/me")     # 同线程上换掉 tl_actor
        msg = push_open(ops_ws, "ops after low")
        check("ops 部署权限不被其它请求吞掉", msg is not None and msg != "没有部署权限", msg)

        # 设备 Web 代理（/device/<devid>/<port>/）的端口范围：超级组不写资源行，
        # 端口并集曾经被算成空集，导致 super 打开任何设备页都得 403 "port not allowed"。
        r = call("GET", "/device/dev1/8099/")
        check("super: 设备代理不被端口范围拦", r.get("_status") != 403, r)

        call("PUT", "/api/v1/users/%d/perm-groups" % uid["low"], {"ids": [g_p22]})
        r = low_call("GET", "/device/dev1/8099/")
        check("low(端口 22): 设备代理端口越界被拒",
              r.get("_status") == 403 and "port not allowed" in (r.get("_body") or ""), r)

        # ---- 批量任务的设备范围：devids 必须逐个在授权范围内。
        #      dist.write 不是全局键，组可以带设备范围；relay.write 是全局键，只能做全局组。
        with open(os.path.join(tmp, "files", "scope.bin"), "wb") as f:
            f.write(b"x" * 16)
        call("PUT", "/api/v1/users/%d/perm-groups" % uid["low"], {"ids": [g_dist]})
        r = low_call("POST", "/api/v1/distributions",
                     {"file": "scope.bin", "devids": ["dev2"], "kind": "file"})
        check("设备范围: 越界设备的分发任务被拒",
              r.get("_status") == 403 and "forbidden device" in (r.get("_body") or ""), r)
        r = low_call("POST", "/api/v1/distributions",
                     {"file": "scope.bin", "devids": ["dev1", "dev2"], "kind": "file"})
        check("设备范围: 混入一台越界设备也整体拒绝",
              r.get("_status") == 403 and "forbidden device" in (r.get("_body") or ""), r)
        r = low_call("POST", "/api/v1/distributions",
                     {"file": "scope.bin", "devids": ["dev1"], "kind": "file"})
        check("设备范围: 范围内设备可以建任务", r.get("_status") in (None, 200), r)

        # ---- 插件写权限：按设备 plugin_list 里 ops[].perm 动态判定
        #      （以前 relay 只硬编码 sysinfo-metrics -> device.metrics.write）。
        g_met = group("pmet", ["device.plugin.read", "device.metrics.write"], "*")
        call("POST", "/api/v1/users", {"username": "pmet", "password": "pw123456", "role": "viewer"})
        uid["pmet"] = next(u.get("id") for u in items(call("GET", "/api/v1/users"))
                           if u.get("username") == "pmet")
        call("PUT", "/api/v1/users/%d/perm-groups" % uid["pmet"], {"ids": [g_met]})
        met_jar, met_call = http_session(base)
        met_call("POST", "/api/v1/login", {"username": "pmet", "password": "pw123456"})
        met_sid = next((c.value for c in met_jar if c.name == "rt_sid"), None)
        check("login pmet", bool(met_sid))
        # 先拉 plugin_list 让 relay 缓存各 op 声明的 perm
        pl = met_call("POST", "/api/v1/agents/dev1/plugin", {"op": "plugin_list"})
        check("pmet 可读插件列表", pl.get("_status") in (None, 200) and pl.get("ok") is True,
              str(pl)[:160])
        r = met_call("POST", "/api/v1/agents/dev1/plugin",
                     {"op": "plugin_call_write",
                      "params": {"id": "sysinfo-metrics", "op": "series_set", "params": {}}})
        check("metrics 写权限可调用监控写 op", r.get("_status") != 403, str(r)[:160])
        r = met_call("POST", "/api/v1/agents/dev1/plugin",
                     {"op": "plugin_call_write",
                      "params": {"id": "sysop-host", "op": "host_set", "params": {}}})
        check("没有 plugin.write 时拒绝其它插件写 op",
              r.get("_status") == 403, str(r)[:160])
        # 反向：只有 device.plugin.write 的账号不能调 metrics 写 op
        g_pw = group("ppw", ["device.plugin.read", "device.plugin.write"], "*")
        call("PUT", "/api/v1/users/%d/perm-groups" % uid["low"], {"ids": [g_pw]})
        low_call("POST", "/api/v1/agents/dev1/plugin", {"op": "plugin_list"})
        r = low_call("POST", "/api/v1/agents/dev1/plugin",
                     {"op": "plugin_call_write",
                      "params": {"id": "sysinfo-metrics", "op": "series_set", "params": {}}})
        check("只有 plugin.write 时 metrics 写 op 仍被拒", r.get("_status") == 403, str(r)[:160])

        low_ws.close()
        ops_ws.close()
    finally:
        for p in reversed(procs):
            stop(p)
        relay.stop()
        shutil.rmtree(tmp, ignore_errors=True)

    return finish()


if __name__ == "__main__":
    sys.exit(main())
