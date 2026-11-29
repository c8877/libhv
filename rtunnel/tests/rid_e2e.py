#!/usr/bin/env python3
"""请求 id 贯穿链路：HTTP 响应头 → 管理面访问日志 → 内部代理 → 数据面 OPEN。

覆盖：
  1. /api 响应带 X-Request-Id，且访问日志里的 rid 与响应头一致
  2. WebSocket 建流单独生成 rid，并写进访问日志
  3. relay 记录同一条 rid：proxy auth 与 OPEN 日志都能按 rid 捞到
"""

import base64
import http.cookiejar
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))
sys.path.insert(0, HERE)
import dev_cred  # noqa: E402
import e2e  # noqa: E402

RID_RE = re.compile(r"rid=([0-9a-f]+-[0-9a-f]+)")


def http_session(base):
    jar = http.cookiejar.CookieJar()
    op = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar))

    def call(method, path, body=None):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(base + path, data=data, method=method)
        if data:
            req.add_header("Content-Type", "application/json")
        try:
            with op.open(req, timeout=8) as r:
                return r.status, r.headers, r.read()
        except urllib.error.HTTPError as e:
            return e.code, e.headers, e.read()

    return jar, call


def ws_upgrade(port, path, sid_cookie):
    s = socket.create_connection(("127.0.0.1", port), 5)
    key = base64.b64encode(os.urandom(16)).decode()
    req = ("GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nUpgrade: websocket\r\n"
           "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n"
           "Cookie: rt_sid=%s\r\n\r\n" % (path, port, key, sid_cookie))
    s.sendall(req.encode())
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = s.recv(4096)
        if not chunk:
            break
        buf += chunk
    return s, buf.split(b"\r\n", 1)[0].decode(errors="ignore")


def log_text(path):
    try:
        with open(path, "r", errors="ignore") as f:
            return f.read()
    except FileNotFoundError:
        return ""


def wait_line(path, pattern, timeout=10):
    """等日志里出现匹配行，返回匹配对象（含 rid）。"""
    end = time.time() + timeout
    while time.time() < end:
        m = re.search(pattern, log_text(path))
        if m:
            return m
        time.sleep(0.1)
    return None


def main():
    relay_port = e2e.free_port()
    admin_port = e2e.free_port()
    workdir = tempfile.mkdtemp(prefix="rtunnel-rid-")
    db = os.path.join(workdir, "admin.db")
    relay_log = os.path.join(workdir, "relay.log")
    log = open(relay_log, "w")
    base = "http://127.0.0.1:%d" % admin_port
    relay = subprocess.Popen(
        [os.path.join(BIN, "rtunnel-relay"), "--host", "127.0.0.1", "--port", str(relay_port),
         "--admin", "127.0.0.1:%d" % admin_port, "--admin-token", "admintok",
         "--admin-db", db, "--admin-file-dir", os.path.join(workdir, "files"), "--verbose"],
        stdout=log, stderr=subprocess.STDOUT)
    agent = None
    try:
        jar, call = http_session(base)
        e2e.check("rid: 管理面已监听", e2e.wait_log(relay_log, "[admin] listening on", timeout=10))
        call("POST", "/api/v1/setup",
             {"token": "admintok", "username": "root", "password": "rootpass1"})
        call("POST", "/api/v1/login", {"username": "root", "password": "rootpass1"})

        # 1) 响应头与访问日志同 id
        status, headers, _ = call("GET", "/api/v1/overview")
        hdr_rid = headers.get("X-Request-Id")
        e2e.check("rid: 响应头带 X-Request-Id", status == 200 and bool(hdr_rid),
                  "status=%s rid=%r" % (status, hdr_rid))
        line = wait_line(relay_log, r"\[http\] rid=(\S+) GET /api/v1/overview")
        e2e.check("rid: 访问日志与响应头一致",
                  bool(line) and line.group(1) == hdr_rid,
                  "log=%r hdr=%r" % (line.group(1) if line else None, hdr_rid))

        # 2) WS 建流：登记设备后开 /ws/fs/<devid>
        dtk = dev_cred.ensure(db, "dev1")
        agent = subprocess.Popen(
            [os.path.join(BIN, "rtunnel-agent"), "--server", "127.0.0.1", "--port", str(relay_port),
             "--devid", "dev1", "--dtk", dtk, "--allow", "22"],
            stdout=open(os.path.join(workdir, "agent.log"), "w"), stderr=subprocess.STDOUT)
        e2e.check("rid: agent 上线", e2e.wait_log(relay_log, "agent online: dev1", timeout=10))

        sid = [c.value for c in jar if c.name == "rt_sid"]
        e2e.check("rid: 拿到管理台会话", bool(sid), "cookie 数=%d" % len(jar))

        ws, status_line = ws_upgrade(admin_port, "/ws/fs/dev1", sid[0] if sid else "")
        e2e.check("rid: WS 升级成功", "101" in status_line, status_line)
        time.sleep(0.5)

        ws_line = wait_line(relay_log, r"\[http\] rid=(\S+) WS /ws/fs/dev1")
        e2e.check("rid: WS 访问日志有 rid", bool(ws_line),
                  "日志里没有 WS rid 行")
        ws_rid = ws_line.group(1) if ws_line else ""
        auth_line = wait_line(relay_log, r"proxy auth rid=(\S+)")
        e2e.check("rid: relay 内部代理用同一 id",
                  bool(auth_line) and auth_line.group(1) == ws_rid,
                  "ws=%r proxy=%r" % (ws_rid, auth_line.group(1) if auth_line else None))
        open_line = wait_line(relay_log, r"OPEN dev1:0 .* rid=(\S+)")
        e2e.check("rid: 数据面 OPEN 用同一 id",
                  bool(open_line) and open_line.group(1) == ws_rid,
                  "ws=%r open=%r" % (ws_rid, open_line.group(1) if open_line else None))
        ws.close()

        # 3) 前端把页面请求的 rid 放 query：relay 直接沿用，不再另生成
        client_rid = "1a2b3c4d5e6-0042"
        ws2, status2 = ws_upgrade(admin_port, "/ws/fs/dev1?rid=" + client_rid, sid[0] if sid else "")
        e2e.check("rid: 回传 rid 的 WS 升级成功", "101" in status2, status2)
        proxy2 = wait_line(relay_log, r"proxy auth rid=" + re.escape(client_rid))
        e2e.check("rid: relay 沿用客户端 rid", bool(proxy2), "没等到 proxy auth rid=%s" % client_rid)
        open2 = wait_line(relay_log, r"OPEN dev1:0 .* rid=" + re.escape(client_rid))
        e2e.check("rid: 客户端 rid 直达 OPEN", bool(open2), "没等到 OPEN rid=%s" % client_rid)
        ws2.close()
    finally:
        if agent is not None:
            agent.terminate()
            try:
                agent.wait(timeout=3)
            except subprocess.TimeoutExpired:
                agent.kill()
        relay.terminate()
        try:
            relay.wait(timeout=5)
        except subprocess.TimeoutExpired:
            relay.kill()
        log.close()
    return e2e.finish()


if __name__ == "__main__":
    sys.exit(main())
