#!/usr/bin/env python3
"""假 agent 压测：只做 HELLO/AUTH/PING，不跑任何业务帧。

用途是量「建连能力」而不是功能：10 万台设备第一次上线、或 relay 重启后的重连风暴，
瓶颈都在 AUTH 这条路上（设备查找、席位统计、指纹校验、last_auth 写库）。这个脚本把
那条路径按真实协议跑一遍，同时报建连耗时、失败数和 relay 的 RSS/CPU。

用法：
    # 先起 relay（空库）
    build/bin/rtunnel-relay --host 127.0.0.1 --port 19900 --admin 127.0.0.1:19400 \
        --admin-token t --admin-db /tmp/load/a.db &

    # 登记 N 台设备并连接（--hold 保持连接并每 15s 发 PING）
    python3 rtunnel/tests/load_agent.py --devices 10000 --db /tmp/load/a.db \
        --port 19900 --hold 30

    # 只重连（复用已登记的凭据）
    python3 rtunnel/tests/load_agent.py --devices 10000 --db /tmp/load/a.db \
        --port 19900 --no-seed --hold 30
"""
import argparse
import asyncio
import hashlib
import os
import socket
import struct
import subprocess
import sys
import time

MAGIC = b"RTNP"
VERSION = 1

HELLO = 0x01
HELLO_ACK = 0x02
AUTH = 0x03
AUTH_OK = 0x04
AUTH_FAIL = 0x05
PING = 0x06
PONG = 0x07

ROLE_AGENT = 1
AUTH_DTK = 2

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
AGENT = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin", "rtunnel-agent"))


def frame(ftype, payload=b"", sid=0, flags=0):
    return MAGIC + bytes([VERSION, ftype]) + struct.pack(">HIHH", flags, sid, len(payload), 0) + payload


def s_str(s):
    b = s.encode()
    return struct.pack(">H", len(b)) + b


def read_frame(buf):
    """返回 (type, payload, 剩余缓冲)；数据不足返回 None。"""
    if len(buf) < 16:
        return None
    if buf[:4] != MAGIC or buf[4] != VERSION:
        raise ValueError("bad magic")
    ftype = buf[5]
    length = struct.unpack(">H", buf[12:14])[0]
    if len(buf) < 16 + length:
        return None
    return ftype, buf[16:16 + length], buf[16 + length:]


def fingerprint():
    out = subprocess.run([AGENT, "--print-fingerprint"], capture_output=True, text=True,
                         timeout=20).stdout
    fp = comp = ""
    for line in out.splitlines():
        if line.startswith("fingerprint "):
            fp = line.split(None, 1)[1].strip()
        elif line.startswith("components "):
            comp = line.split(None, 1)[1].strip()
    return fp, comp


def dtk_for(devid):
    return "dtk-" + hashlib.sha256(("dev-" + devid).encode()).hexdigest()


def seed(db_path, devices, prefix):
    """一次性登记 N 台设备（同一台机器的指纹），返回 devid 列表与各自 dtk。"""
    import sqlite3

    fp, comp = fingerprint()
    if not fp:
        raise SystemExit("拿不到设备指纹，先构建 rtunnel-agent")
    ids = ["%s%05d" % (prefix, i) for i in range(devices)]
    now = int(time.time() * 1000)
    db = sqlite3.connect(db_path, timeout=30)
    try:
        db.execute("PRAGMA journal_mode=WAL")
        db.execute("BEGIN")
        cred_rows = []
        for devid in ids:
            dtk = dtk_for(devid)
            h = hashlib.sha256(dtk.encode()).hexdigest()
            cur = db.execute(
                "insert into admin_tokens(user_id,username,name,token_hash,token_prefix,status,"
                "expires_at_ms,created_by,created_ms,purpose,variant) "
                "values(1, 'load', ?, ?, ?, 'active', 0, 'load', ?, 'device', 'web')",
                ("load " + devid, h, dtk[:12], now))
            cred_rows.append((devid, cur.lastrowid, fp, now, now))
        db.executemany(
            "insert or replace into device_creds(devid,dtk_id,fingerprint,arch,hostname,"
            "fp_source,registered_ms,bound_ms,fp_mismatch_ms,fp_mismatch_count) "
            "values(?, ?, ?, 'load', 'load', 'load', ?, ?, 0, 0)", cred_rows)
        db.commit()
    finally:
        db.close()
    return ids, comp


class Agent:
    __slots__ = ("devid", "dtk", "comp", "host", "port", "src", "reader", "writer", "ok", "err",
                 "t_connect", "t_auth")

    def __init__(self, devid, dtk, comp, host, port, src=None):
        self.src = src
        self.devid = devid
        self.dtk = dtk
        self.comp = comp
        self.host = host
        self.port = port
        self.ok = False
        self.err = ""
        self.t_connect = 0.0
        self.t_auth = 0.0

    async def run(self, hold, sem=None):
        # 并发闸门只罩住「建连 + 握手」：保持连接（hold）不该占着它，
        # 否则 300 个名额 × 60s 保持 = 每秒只能上 5 台，量出来的是自己的节流。
        if sem is not None:
            await sem.acquire()
        t0 = time.perf_counter()
        try:
            # 直接建 socket 再 sock_connect：open_connection(host=...) 每次都走
            # getaddrinfo（线程池 8 个 worker），几万条连接会排在解析上，
            # 量出来的"建连能力"其实是客户端的解析瓶颈。
            # 单机压测还要分散源 IP：127.0.0.1 的临时端口只有 ~28k 个。
            loop = asyncio.get_running_loop()
            sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            sock.setblocking(False)
            if self.src:
                sock.bind((self.src, 0))
            await asyncio.wait_for(loop.sock_connect(sock, (self.host, self.port)), timeout=15)
            self.reader, self.writer = await asyncio.open_connection(sock=sock)
        except Exception as e:                     # noqa: BLE001
            self.err = "connect: %s" % (e or e.__class__.__name__)
            if sem is not None:
                sem.release()
            try:
                sock.close()
            except Exception:                      # noqa: BLE001
                pass
            return
        self.t_connect = time.perf_counter() - t0
        try:
            hello = bytes([ROLE_AGENT, 1]) + s_str("rtunnel-load/1") + struct.pack(">I", 0)
            self.writer.write(frame(HELLO, hello))
            await self.writer.drain()
            if not await self._wait(HELLO_ACK):
                if sem is not None:
                    sem.release()
                return
            auth = s_str(self.devid) + bytes([AUTH_DTK]) + s_str(self.dtk) + s_str(self.comp)
            self.writer.write(frame(AUTH, auth))
            await self.writer.drain()
            if not await self._wait(AUTH_OK):
                if sem is not None:
                    sem.release()
                return
            self.ok = True
            self.t_auth = time.perf_counter() - t0
            if sem is not None:
                sem.release()
                sem = None
            if hold <= 0:
                return
            deadline = time.perf_counter() + hold
            while time.perf_counter() < deadline:
                self.writer.write(frame(PING))
                await self.writer.drain()
                await asyncio.sleep(15)
        except Exception as e:                     # noqa: BLE001
            self.err = "io: %s" % e
        finally:
            if hold <= 0:
                try:
                    self.writer.close()
                except Exception:                  # noqa: BLE001
                    pass

    async def _wait(self, want):
        buf = b""
        deadline = time.perf_counter() + 20
        while True:
            left = deadline - time.perf_counter()
            if left <= 0:
                self.err = "timeout waiting 0x%02x" % want
                return False
            try:
                chunk = await asyncio.wait_for(self.reader.read(4096), timeout=left)
            except asyncio.TimeoutError:
                self.err = "timeout waiting 0x%02x" % want
                return False
            if not chunk:
                self.err = "closed waiting 0x%02x" % want
                return False
            buf += chunk
            while True:
                got = read_frame(buf)
                if got is None:
                    break
                ftype, payload, buf = got
                if ftype == AUTH_FAIL:
                    code = struct.unpack(">H", payload[:2])[0] if len(payload) >= 2 else -1
                    self.err = "auth_fail code=%d" % code
                    return False
                if ftype == want:
                    return True
                if ftype == PING:
                    self.writer.write(frame(PONG))
                elif ftype == HELLO:
                    pass


def relay_stats(pid):
    try:
        with open("/proc/%d/status" % pid) as f:
            rss = 0
            for line in f:
                if line.startswith("VmRSS:"):
                    rss = int(line.split()[1])
        with open("/proc/%d/stat" % pid) as f:
            parts = f.read().split()
        cpu = (int(parts[13]) + int(parts[14])) / os.sysconf("SC_CLK_TCK")
        return rss, cpu
    except Exception:                              # noqa: BLE001
        return 0, 0.0


async def main_async(args):
    ids = ["%s%05d" % (args.prefix, i) for i in range(args.devices)]
    comp = ""
    if not args.no_seed:
        t0 = time.perf_counter()
        ids, comp = seed(args.db, args.devices, args.prefix)
        print("登记 %d 台设备: %.2fs" % (len(ids), time.perf_counter() - t0))
        if args.seed_only:
            return 0
    else:
        _, comp = fingerprint()
        if not comp:
            raise SystemExit("拿不到设备指纹")

    agents = []
    for i, devid in enumerate(ids):
        src = None
        if args.src_net:
            src = "%s%d" % (args.src_net, 1 + i % 250)
        agents.append(Agent(devid, dtk_for(devid), comp, args.host, args.port, src))
    rss0, cpu0 = relay_stats(args.pid) if args.pid else (0, 0.0)
    t0 = time.perf_counter()
    sem = asyncio.Semaphore(args.batch) if args.batch > 0 else None

    async def start_one(a):
        return await a.run(args.hold, sem)

    jobs = [asyncio.create_task(start_one(a)) for a in agents]
    # 进度：每 2s 报一次已认证数
    done_prev = 0
    while True:
        done = [t for t in jobs if t.done()]
        ok = sum(1 for a in agents if a.ok)
        if len(done) == len(jobs):
            break
        if args.pid and int(time.perf_counter() - t0) % 5 < 2 and ok != done_prev:
            rss, cpu = relay_stats(args.pid)
            print("  %5.1fs  auth_ok=%d/%d  relay rss=%.1fMB cpu=%.1fs"
                  % (time.perf_counter() - t0, ok, len(jobs), rss / 1024.0, cpu - cpu0))
            done_prev = ok
        await asyncio.sleep(1.0)
    await asyncio.gather(*jobs, return_exceptions=True)
    elapsed = time.perf_counter() - t0
    ok = [a for a in agents if a.ok]
    bad = [a for a in agents if not a.ok]
    times = sorted(a.t_auth for a in ok)
    rss1, cpu1 = relay_stats(args.pid) if args.pid else (0, 0.0)

    print("\n=== 结果 ===")
    print("设备数        %d" % len(agents))
    print("认证成功      %d" % len(ok))
    print("失败          %d" % len(bad))
    if bad:
        from collections import Counter
        for msg, n in Counter(a.err for a in bad).most_common(5):
            print("  %-40s %d" % (msg or "(empty)", n))
    if times:
        print("总耗时        %.2fs  (%.0f 连接/s)" % (elapsed, len(ok) / elapsed if elapsed else 0))
        print("单连接中位    %.1f ms" % (times[len(times) // 2] * 1000))
        print("单连接 p95    %.1f ms" % (times[int(len(times) * 0.95)] * 1000))
        print("单连接 最慢   %.1f ms" % (times[-1] * 1000))
    if args.pid:
        print("relay RSS     %.1f MB -> %.1f MB" % (rss0 / 1024.0, rss1 / 1024.0))
        print("relay CPU     %.1fs" % (cpu1 - cpu0))
    return 0 if not bad else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--devices", type=int, default=1000)
    ap.add_argument("--prefix", default="load")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=19900)
    ap.add_argument("--db", required=True, help="relay 的 admin.db（要预登记设备凭据）")
    ap.add_argument("--no-seed", action="store_true", help="跳过登记，只用已有凭据重连")
    ap.add_argument("--seed-only", action="store_true", help="只登记凭据，不连接")
    ap.add_argument("--hold", type=int, default=0, help="认证后保持连接并 PING 多少秒")
    ap.add_argument("--pid", type=int, default=0, help="relay 进程号，用于读 RSS/CPU")
    ap.add_argument("--src-net", default="", help="源地址前缀，如 127.0.0.（每连接轮换末位）")
    ap.add_argument("--batch", type=int, default=0,
                    help="同时在握手的连接数上限；0 = 一次全上（模拟重连风暴）")
    args = ap.parse_args()
    sys.exit(asyncio.run(main_async(args)))


if __name__ == "__main__":
    main()
