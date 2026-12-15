#!/usr/bin/env python3
"""验证 relay 的流空闲回收：OPEN 后长时间无数据会被 RESET，期间有数据则保持。"""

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
    db = "/tmp/rtunnel-stream-idle-%d.db" % int(time.time())
    log_path = "/tmp/rtunnel-stream-idle.log"
    relay = e2e.start_relay(db, log_path, extra=["--allow-all", "--stream-idle", "2"], verbose=True)
    try:
        relay_port, admin_port = relay.port, relay.admin_port
        e2e.wait_http(relay.base)
        token = e2e.create_client_token(relay.base, "idle-user")
        dtk = dev_cred.ensure(db, "idle-dev")
        agent = rtnp_peer.Peer(relay_port, 1, "idle-dev", token=dtk, fp=dev_cred.components(), hello="stream-idle-test")
        client = rtnp_peer.Peer(relay_port, 2, "", token, hello="stream-idle-test")

        # 1. 建流后不发数据，应在 idle(2s) + 扫描周期(5s) 内被 RESET
        client.open(41, "idle-dev", 1234)
        t, sid, _ = recv_frame(agent.s)
        check("agent 收到 OPEN", t == OPEN and sid != 0, "0x%02x" % t)
        agent.s.sendall(hdr(OPEN_OK, sid))
        t, sid, _ = recv_frame(client.s)
        check("client 收到 OPEN_OK", t == OPEN_OK and sid == 41, "0x%02x sid=%s" % (t, sid))

        t, sid = client.wait(RESET, 20)
        check("空闲流被 relay RESET", t == RESET and sid == 41, "t=%s sid=%s" % (t, sid))
        t, sid = agent.wait(RESET, 3)
        check("agent 侧也收到 RESET", t == RESET, "t=%s" % t)

        # 流已删除：再用旧 sid 发数据应回 unknown sid
        client.send_data(41, b"x")
        t, sid, payload = client.try_read(3)
        check("回收后旧 sid 不再可用", t == RESET and sid == 41, "t=%s sid=%s" % (t, sid))

        # 2. 持续有数据时不会被回收
        client.open(42, "idle-dev", 1234)
        t, sid2, _ = recv_frame(agent.s)
        check("第二条流 OPEN", t == OPEN, "0x%02x" % t)
        agent.s.sendall(hdr(OPEN_OK, sid2))
        t, _, _ = recv_frame(client.s)
        check("第二条流 OPEN_OK", t == OPEN_OK, "0x%02x" % t)
        for _ in range(8):
            client.send_data(42, b"ping")
            t, _, _ = recv_frame(agent.s)
            if t != DATA:
                check("活跃流转发 DATA", False, "0x%02x" % t)
                break
            time.sleep(0.8)
        else:
            check("活跃流未被回收", client.try_read(0.1) is None)

        # 停止发数据后仍会被回收
        client.send_data(42, b"last")
        recv_frame(agent.s)
        t, sid = client.wait(RESET, 20)
        check("停止活动后被回收", t == RESET and sid == 42, "t=%s sid=%s" % (t, sid))

        client.close()
        agent.close()
    finally:
        relay.stop()
    if failures:
        print("stream idle e2e FAILED: %s" % ", ".join(failures))
        print("--- relay log ---")
        print(open(log_path, errors="ignore").read()[-2000:])
        return 1
    print("STREAM IDLE E2E PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
