#!/usr/bin/env python3
"""准入等级 e2e：设置页校验 + profile 0/1/2/3 的实际连接行为。

覆盖：
  - 没有数据面 TLS 时，设置页拒绝 2/3；
  - profile 0：设备不带 dtk 也能上线；
  - profile 1：不带 dtk 被拒，带 dtk 正常；
  - profile 2：只有服务端 TLS 时 dtk 设备正常，明文连接不上；
  - profile 3：mTLS，没有客户端证书或 SAN 与 devid 不一致都拒绝。
"""
import glob
import http.cookiejar
import json
import os
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request

import dev_cred
from e2e import Admin as E2EAdmin
from e2e import check, finish, free_port, stop, wait_http, wait_log

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))
RELAY = os.path.join(BIN, "rtunnel-relay")
AGENT = os.path.join(BIN, "rtunnel-agent")

procs = []


class Admin(E2EAdmin):
    """构造即 setup+login（本用例到处直接 new）。

    set_profile 要断言 4xx 的原始 body，所以单独实现，不走 raw()。
    """

    def __init__(self, base, token="admintok"):
        E2EAdmin.__init__(self, base, token)
        self.login(token)

    def set_profile(self, n):
        data = json.dumps({"security.profile": str(n)}).encode()
        req = urllib.request.Request(self.base + "/api/v1/settings", data=data, method="PUT")
        req.add_header("Content-Type", "application/json")
        try:
            with self.op.open(req, timeout=5) as r:
                return r.status, r.read().decode()
        except urllib.error.HTTPError as e:
            return e.code, e.read().decode()


def start_relay(logdir, tag, extra=None):
    rp, ap = free_port(), free_port()
    db = os.path.join(logdir, tag + ".db")
    files = os.path.join(logdir, tag + "-files")
    os.makedirs(files, exist_ok=True)
    log = os.path.join(logdir, tag + "-relay.log")
    argv = [RELAY, "--host", "127.0.0.1", "--port", str(rp),
            "--admin", "127.0.0.1:%d" % ap, "--admin-token", "admintok",
            "--admin-db", db, "--admin-file-dir", files, "--log-file", log]
    argv += extra or []
    p = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    procs.append(p)
    base = "http://127.0.0.1:%d" % ap
    if not wait_http(base):
        raise SystemExit("relay 没起来: %s" % log)
    return {"proc": p, "rp": rp, "ap": ap, "db": db, "log": log, "base": base}


def start_agent(relay, logdir, devid, extra=None, tag="agent"):
    files = os.path.join(logdir, "files-" + devid)
    os.makedirs(files, exist_ok=True)
    log = os.path.join(logdir, "%s-%s.log" % (tag, devid))
    argv = [AGENT, "--server", "127.0.0.1", "--port", str(relay["rp"]),
            "--devid", devid, "--file-dir", files, "--log-file", log]
    argv += extra or []
    p = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    procs.append(p)
    return p, log


def online(relay, devid, timeout=10.0):
    """设备上线以 relay 日志为准：AUTH_OK 后才打 agent online。"""
    return wait_log(relay["log"], "agent online: %s " % devid, timeout)


def openssl(*args):
    subprocess.check_call(["openssl"] + list(args),
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def make_certs(certdir):
    os.makedirs(certdir, exist_ok=True)
    ca_crt = os.path.join(certdir, "ca.crt")
    ca_key = os.path.join(certdir, "ca.key")
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=rtunnel-test-ca", "-keyout", ca_key, "-out", ca_crt)

    def issue(name, san, server=False):
        key = os.path.join(certdir, name + ".key")
        csr = os.path.join(certdir, name + ".csr")
        crt = os.path.join(certdir, name + ".crt")
        ext = os.path.join(certdir, name + ".ext")
        with open(ext, "w") as f:
            f.write("subjectAltName=%s\n" % san)
            f.write("basicConstraints=CA:FALSE\nkeyUsage=digitalSignature,keyEncipherment\n")
            f.write("extendedKeyUsage=%s\n" % ("serverAuth" if server else "clientAuth"))
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=" + name,
                "-keyout", key, "-out", csr)
        openssl("x509", "-req", "-in", csr, "-CA", ca_crt, "-CAkey", ca_key,
                "-CAcreateserial", "-days", "1", "-extfile", ext, "-out", crt)
        return crt, key

    server_crt, server_key = issue("server", "DNS:localhost,IP:127.0.0.1", server=True)
    return ca_crt, server_crt, server_key, issue


def main():
    logdir = os.path.join("/tmp", "rtunnel-profile-%d" % os.getpid())
    shutil.rmtree(logdir, ignore_errors=True)
    os.makedirs(logdir, exist_ok=True)
    try:
        run(logdir)
    finally:
        for p in procs:
            stop(p)
        if not os.environ.get("KEEP"):
            shutil.rmtree(logdir, ignore_errors=True)
        else:
            print("logs kept in", logdir)

    return finish()


def run(logdir):
    # ---------------- 明文 relay：0/1 与设置校验 ----------------
    relay = start_relay(logdir, "plain")
    adm = Admin(relay["base"])

    code, body = adm.set_profile(2)
    check("无 TLS 时拒绝等级 2", code == 400, "code=%s body=%s" % (code, body))
    code, body = adm.set_profile(3)
    check("无 TLS 时拒绝等级 3", code == 400, "code=%s body=%s" % (code, body))

    code, _ = adm.set_profile(0)
    check("可切到等级 0", code == 200, "code=%s" % code)
    time.sleep(1.0)
    start_agent(relay, logdir, "prof0", tag="p0")
    check("等级 0：无 dtk 设备上线", online(relay, "prof0"))

    code, _ = adm.set_profile(1)
    check("可切回等级 1", code == 200, "code=%s" % code)
    time.sleep(1.0)
    # 已在线连接不会被踢；新连接按等级 1 校验
    start_agent(relay, logdir, "prof1anon", tag="p1")
    check("等级 1：无 dtk 新连接被拒", wait_log(relay["log"], "device token required"))
    check("等级 1：无 dtk 设备没有上线", not online(relay, "prof1anon", 1.5))

    dtk = dev_cred.ensure(relay["db"], "prof1")
    start_agent(relay, logdir, "prof1", extra=["--dtk", dtk], tag="p1")
    check("等级 1：dtk 设备上线", online(relay, "prof1"))
    stop(relay["proc"])

    # ---------------- 只做服务端 TLS：等级 2 ----------------
    ca_crt, server_crt, server_key, issue = make_certs(os.path.join(logdir, "cert"))
    relay2 = start_relay(logdir, "tls", extra=["--tls-cert", server_crt, "--tls-key", server_key])
    adm2 = Admin(relay2["base"])
    code, body = adm2.set_profile(2)
    check("有 TLS 时可设等级 2", code == 200, "code=%s body=%s" % (code, body))
    time.sleep(1.0)
    tls_args = ["--tls-ca", ca_crt, "--tls-sni", "localhost"]
    dtk2 = dev_cred.ensure(relay2["db"], "prof2")
    start_agent(relay2, logdir, "prof2", extra=tls_args + ["--dtk", dtk2], tag="p2")
    check("等级 2：TLS + dtk 设备上线", online(relay2, "prof2"))
    # 明文连接在 TLS 监听上握手就不成立，不会走到 AUTH
    dtk2p = dev_cred.ensure(relay2["db"], "prof2plain")
    start_agent(relay2, logdir, "prof2plain", extra=["--dtk", dtk2p], tag="p2")
    check("等级 2：明文设备没有上线", not online(relay2, "prof2plain", 3.0))
    stop(relay2["proc"])

    # ---------------- mTLS：等级 3 ----------------
    relay3 = start_relay(logdir, "mtls", extra=["--tls-cert", server_crt, "--tls-key", server_key,
                                                "--tls-ca", ca_crt])
    adm3 = Admin(relay3["base"])
    code, body = adm3.set_profile(3)
    check("mTLS 可设等级 3", code == 200, "code=%s body=%s" % (code, body))
    time.sleep(1.0)

    dtk3n = dev_cred.ensure(relay3["db"], "prof3nocert")
    start_agent(relay3, logdir, "prof3nocert", extra=tls_args + ["--dtk", dtk3n], tag="p3")
    check("等级 3：无客户端证书不上线", not online(relay3, "prof3nocert", 3.0))

    crt, key = issue("prof3", "DNS:prof3")
    dtk3 = dev_cred.ensure(relay3["db"], "prof3")
    start_agent(relay3, logdir, "prof3",
                extra=tls_args + ["--tls-cert", crt, "--tls-key", key, "--dtk", dtk3], tag="p3")
    check("等级 3：证书 SAN 一致才上线", online(relay3, "prof3"))

    crt2, key2 = issue("wrong", "DNS:somebody-else")
    dtk3w = dev_cred.ensure(relay3["db"], "prof3wrong")
    start_agent(relay3, logdir, "prof3wrong",
                extra=tls_args + ["--tls-cert", crt2, "--tls-key", key2, "--dtk", dtk3w], tag="p3")
    check("等级 3：证书 SAN 不匹配被拒", wait_log(relay3["log"], "cert SAN mismatch"))
    check("等级 3：SAN 不匹配设备没有上线", not online(relay3, "prof3wrong", 1.5))


if __name__ == "__main__":
    sys.exit(main())
