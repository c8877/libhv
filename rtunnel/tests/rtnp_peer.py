#!/usr/bin/env python3
"""裸 RTNP 客户端/设备端对端脚本共用的握手与帧收发。"""
import os
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev_cred  # noqa: E402

HELLO, HELLO_ACK, AUTH, AUTH_OK = 0x01, 0x02, 0x03, 0x04
OPEN, OPEN_OK, OPEN_FAIL = 0x10, 0x11, 0x12
DATA, CLOSE, RESET = 0x13, 0x15, 0x16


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


class Peer:
    """裸 RTNP 连接：role=1 是设备（带 dtk+指纹），role=2 是接入客户端（带 rtk）。"""

    def __init__(self, port, role, ident, token=None, fp=None, hello="rtnp-peer"):
        self.s = socket.create_connection(("127.0.0.1", port), 5)
        self.s.settimeout(15)
        self.s.sendall(hdr(HELLO, 0, bytes([role, 1]) + rstr(hello)))
        t, _, _ = recv_frame(self.s)
        if t != HELLO_ACK:
            raise RuntimeError("hello ack: 0x%02x" % t)
        # AUTH 尾部：auth_type + 令牌 + 指纹分量。设备用 dtk(2)+设备侧指纹；
        # client 用 rtk(1)，没有指纹分量。
        if role == 1:
            self.s.sendall(hdr(AUTH, 0, rstr(ident) + bytes([2]) +
                               rstr(token or "") + rstr(fp if fp is not None else dev_cred.components())))
        else:
            self.s.sendall(hdr(AUTH, 0, rstr(ident) + bytes([1]) + rstr(token or "") + rstr("")))
        t, _, _ = recv_frame(self.s)
        if t != AUTH_OK:
            raise RuntimeError("auth: 0x%02x" % t)

    def open(self, sid, devid, port):
        self.s.sendall(hdr(OPEN, sid, rstr(devid) + struct.pack("!H", port)))

    def send_data(self, sid, data):
        self.s.sendall(hdr(DATA, sid, data))

    def wait(self, want, timeout):
        """收帧直到出现 want；返回 (type, sid)。其它帧忽略。"""
        end = time.time() + timeout
        while time.time() < end:
            self.s.settimeout(max(0.2, timeout))
            try:
                t, sid, _ = recv_frame(self.s)
            except (socket.timeout, TimeoutError):
                break
            if t == want:
                return t, sid
        return None, None

    def try_read(self, timeout):
        self.s.settimeout(timeout)
        try:
            return recv_frame(self.s)
        except (socket.timeout, TimeoutError):
            return None
        except EOFError:
            return (None, None, None)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass
