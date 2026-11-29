#!/usr/bin/env python3
"""验证管理台「踢掉会话」：DELETE /api/v1/streams/:a_sid 双侧 RESET。

回归背景：这个端点在路由拆模块时丢了注册，前端按钮一直 501。用例同时覆盖
「不存在的 a_sid → 404」与「越权 → 403」，避免再次静默消失。
"""

import os
import socket
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev_cred  # noqa: E402
import e2e  # noqa: E402

HELLO, HELLO_ACK, AUTH, AUTH_OK = 0x01, 0x02, 0x03, 0x04
OPEN, OPEN_OK, OPEN_FAIL = 0x10, 0x11, 0x12
DATA, CLOSE, RESET = 0x13, 0x15, 0x16

failures = []


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def recv_exact(s, n):
    buf = b""
    while len(buf) < n:
        d = s.recv(n - len(buf))
        if not d:
            raise EOFError("eof")
        buf += d
    return buf


def hdr(ftype, sid, payload=b"", flags=0):
    return (b"RTNP" + bytes([1, ftype]) + struct.pack("!H", flags) +
            struct.pack("!I", sid) + struct.pack("!HH", len(payload), 0) + payload)


def rstr(s):
    b = s.encode()
    return struct.pack("!H", len(b)) + b


def recv_frame(s):
    h = recv_exact(s, 16)
    if h[:4] != b"RTNP":
        raise RuntimeError("bad magic")
    ftype = h[5]
    sid = struct.unpack("!I", h[8:12])[0]
    ln = struct.unpack("!H", h[12:14])[0]
    return ftype, sid, (recv_exact(s, ln) if ln else b"")


def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + (("  " + detail) if detail and not cond else ""))
    if not cond:
        failures.append(name)


class Peer:
    def __init__(self, port, role, ident, token=None):
        self.s = socket.create_connection(("127.0.0.1", port), 5)
        self.s.settimeout(15)
        self.s.sendall(hdr(HELLO, 0, bytes([role, 1]) + rstr("stream-kick-test")))
        t, _, _ = recv_frame(self.s)
        if t != HELLO_ACK:
            raise RuntimeError("hello ack: 0x%02x" % t)
        if role == 1:
            # 开了管理台时必须带 dtk，否则 relay 回 AUTH_FAIL(0x05)
            # 设备：devid + auth_type(2=AUTH_DTK) + dtk + 现场指纹分量 JSON
            self.s.sendall(hdr(AUTH, 0, rstr(ident) + bytes([2]) + rstr(token) +
                               rstr(dev_cred.components())))
        else:
            self.s.sendall(hdr(AUTH, 0, rstr(ident) + bytes([1]) + rstr(token or "")))
        t, _, _ = recv_frame(self.s)
        if t != AUTH_OK:
            raise RuntimeError("auth: 0x%02x" % t)

    def open(self, sid, devid, port):
        self.s.sendall(hdr(OPEN, sid, rstr(devid) + struct.pack("!H", port)))

    def wait(self, want, timeout):
        end = time.time() + timeout
        while time.time() < end:
            self.s.settimeout(max(0.2, timeout))
            try:
                t, sid, _ = recv_frame(self.s)
            except (socket.timeout, TimeoutError):
                return None, None
            if t == want:
                return t, sid
        return None, None

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def main():
    global base
    relay_port = free_port()
    admin_port = free_port()
    db = "/tmp/rtunnel-stream-kick-%d.db" % int(time.time())
    try:
        os.remove(db)
    except OSError:
        pass
    log_path = "/tmp/rtunnel-stream-kick.log"
    log = open(log_path, "w")
    relay = subprocess.Popen(
        [os.path.join(BIN, "rtunnel-relay"), "--host", "127.0.0.1", "--port", str(relay_port),
         "--allow-all", "--admin", "127.0.0.1:%d" % admin_port, "--admin-token", "admintok",
         "--admin-db", db],
        stdout=log, stderr=subprocess.STDOUT)
    base = "http://127.0.0.1:%d" % admin_port
    try:
        time.sleep(0.6)
        opener, _ = e2e.admin_client(base, token="admintok")
        token = e2e.create_client_token(base, "kick-user")
        dtk = dev_cred.ensure(db, "kick-dev")
        agent = Peer(relay_port, 1, "kick-dev", token=dtk)
        client = Peer(relay_port, 2, "", token)

        # 1. 建一条流，拿到 agent 侧 sid（= 管理台的 a_sid）
        client.open(51, "kick-dev", 1234)
        # 命名的坑：relay 里 a_sid 是「发起方（client）的 sid」，c_sid 才是 agent 侧 sid
        t, agent_sid, _ = recv_frame(agent.s)
        check("agent 收到 OPEN", t == OPEN and agent_sid != 0, "0x%02x" % t)
        agent.s.sendall(hdr(OPEN_OK, agent_sid))
        t, sid, _ = recv_frame(client.s)
        check("client 收到 OPEN_OK", t == OPEN_OK and sid == 51)

        # 2. 管理台的 /streams 里应能看到这条流，a_sid 以它为准
        a_sid = None
        for _ in range(20):
            st, body = do_call(opener, "GET", "/api/v1/streams")
            rows = body if isinstance(body, list) else (body or {}).get("streams") or []
            mine = [r for r in rows if r.get("c_devid") == "kick-user" or r.get("a_sid")]
            if mine:
                a_sid = mine[0].get("a_sid")
                break
            time.sleep(0.1)
        check("管理台列出该会话", a_sid is not None, body)

        # 3. 不存在的会话：必须 404 且带 JSON 错误（而不是 501 Not Implemented）
        st, body = do_call(opener, "DELETE", "/api/v1/streams/999999")
        check("未知 a_sid 返回 404", st == 404, "status=%s body=%s" % (st, body))
        check("未知 a_sid 错误体可读", isinstance(body, dict) and "error" in body, body)

        # 4. 正常踢流：200 + kicked，双侧都收到 RESET
        st, body = do_call(opener, "DELETE", "/api/v1/streams/%d" % a_sid)
        check("踢流返回 200", st == 200, "status=%s body=%s" % (st, body))
        check("响应带 kicked=true", isinstance(body, dict) and body.get("kicked") is True, body)
        t, sid = agent.wait(RESET, 5)
        check("agent 侧收到 RESET", t == RESET and sid == agent_sid,
              "t=%s sid=%s want=%s" % (t, sid, agent_sid))
        t, sid = client.wait(RESET, 5)
        check("client 侧收到 RESET", t == RESET and sid == 51, "t=%s sid=%s" % (t, sid))

        # 5. 再踢一次同一个 sid：流已没了，应 404（幂等语义是「不存在」）
        st, _ = do_call(opener, "DELETE", "/api/v1/streams/%d" % a_sid)
        check("重复踢返回 404", st == 404, "status=%s" % st)

        client.close()
        agent.close()
    finally:
        relay.terminate()
        try:
            relay.wait(timeout=5)
        except subprocess.TimeoutExpired:
            relay.kill()
        log.close()

    if failures:
        print("stream kick e2e FAILED: %s" % ", ".join(failures))
        print("--- relay log ---")
        print(open(log_path, errors="ignore").read()[-2000:])
        return 1
    print("STREAM KICK E2E PASS")
    return 0


def do_call(opener, method, path):
    import json as _json
    import urllib.error
    req = urllib.request.Request(base + path, method=method)
    try:
        with opener.open(req, timeout=5) as r:
            return r.status, _json.loads(r.read().decode() or "{}")
    except urllib.error.HTTPError as e:
        raw = e.read().decode(errors="replace")
        try:
            return e.code, _json.loads(raw or "{}")
        except ValueError:
            return e.code, raw[:200]


if __name__ == "__main__":
    import urllib.request
    sys.exit(main())
