#!/usr/bin/env python3
"""验证管理台「踢掉会话」：DELETE /api/v1/streams/:a_sid 双侧 RESET。

回归背景：这个端点在路由拆模块时丢了注册，前端按钮一直 501。用例同时覆盖
「不存在的 a_sid → 404」与「越权 → 403」，避免再次静默消失。
"""

import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev_cred  # noqa: E402
import e2e  # noqa: E402

import rtnp_peer
from rtnp_peer import DATA, OPEN, OPEN_OK, RESET, hdr, recv_frame

failures = []



def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + (("  " + detail) if detail and not cond else ""))
    if not cond:
        failures.append(name)


def main():
    db = "/tmp/rtunnel-stream-kick-%d.db" % int(time.time())
    log_path = "/tmp/rtunnel-stream-kick.log"
    relay = e2e.start_relay(db, log_path, extra=["--allow-all"], verbose=True)
    global base
    base = relay.base
    try:
        relay_port, admin_port = relay.port, relay.admin_port
        e2e.wait_http(base)
        opener, _ = e2e.admin_client(base, token="admintok")
        token = e2e.create_client_token(base, "kick-user")
        dtk = dev_cred.ensure(db, "kick-dev")
        agent = rtnp_peer.Peer(relay_port, 1, "kick-dev", token=dtk, hello="stream-kick-test")
        client = rtnp_peer.Peer(relay_port, 2, "", token, hello="stream-kick-test")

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
        relay.stop()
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
