#!/usr/bin/env python3
"""测试辅助：给 e2e 里的设备登记 dtk + 本机指纹。

真实部署走「一键安装」的 `/install/:token/register`（或 SSH 部署作业内部的登记），
测试里没有安装脚本，直接写 relay 的库，效果等价，省掉 curl | sh 那一段。

用法：
    from dev_cred import ensure
    dtk = ensure(db_path, "dev1")          # python 用例
    python3 tests/dev_cred.py a.db dev1     # shell 用例，打印 dtk

dtk 由 devid 推导（`dtk-` + sha256("dev-<devid>")），同一用例重复跑不会堆令牌。
"""
import hashlib
import os
import sqlite3
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))
AGENT = os.path.join(BIN, "rtunnel-agent")

_fp = ""
_comp = ""


def _probe():
    """跑一次 agent 的 --print-fingerprint，缓存摘要与分量 JSON。"""
    global _fp, _comp
    if _fp or _comp:
        return
    try:
        out = subprocess.run([AGENT, "--print-fingerprint"], capture_output=True, text=True,
                             timeout=20).stdout
    except Exception:
        return
    for line in out.splitlines():
        if line.startswith("fingerprint "):
            _fp = line.split(None, 1)[1].strip()
        elif line.startswith("components "):
            _comp = line.split(None, 1)[1].strip()


def fingerprint():
    """本机指纹摘要（跑一次 agent 的 --print-fingerprint）。"""
    _probe()
    return _fp


def components():
    """指纹分量 JSON：AUTH 帧里要带这个（relay 按分量重算哈希比对）。"""
    _probe()
    return _comp


def _wait_schema(db_path):
    """等 relay 建好表：测试通常在 relay 起来后马上登记。"""
    for _ in range(100):
        if os.path.exists(db_path):
            try:
                con = sqlite3.connect("file:%s?mode=ro" % db_path, uri=True, timeout=1)
                ok = con.execute("select 1 from sqlite_master where type='table'"
                                 " and name='admin_tokens'").fetchone()
                con.close()
                if ok:
                    return True
            except sqlite3.Error:
                pass
        time.sleep(0.1)
    return False


def token_for(devid):
    return "dtk-" + hashlib.sha256(("dev-" + devid).encode()).hexdigest()


def ensure(db_path, devid, user_id=1):
    """登记一台测试设备（dtk + 本机指纹），返回 dtk；重复调用幂等。"""
    fp = fingerprint()
    if not fp:
        raise SystemExit("设备登记失败：拿不到设备指纹（先构建 rtunnel-agent）")
    if not _wait_schema(db_path):
        raise SystemExit("设备登记失败：%s 里没有 admin_tokens 表，relay 起来了吗" % db_path)

    dtk = token_for(devid)
    now = int(time.time() * 1000)
    db = sqlite3.connect(db_path, timeout=10)
    try:
        row = db.execute("select id from admin_tokens where token_hash=?",
                         (hashlib.sha256(dtk.encode()).hexdigest(),)).fetchone()
        if row:
            dtk_id = row[0]
        else:
            cur = db.execute(
                "insert into admin_tokens(user_id,username,name,token_hash,token_prefix,status,"
                "expires_at_ms,created_by,created_ms,purpose,variant) "
                "values(?, 'ui-test', ?, ?, ?, 'active', 0, 'ui-test', ?, 'device', 'web')",
                (user_id, "测试设备 " + devid, hashlib.sha256(dtk.encode()).hexdigest(),
                 dtk[:12], now))
            dtk_id = cur.lastrowid
        db.execute(
            "insert or replace into device_creds(devid,dtk_id,fingerprint,arch,hostname,fp_source,"
            "registered_ms,bound_ms,fp_mismatch_ms,fp_mismatch_count) "
            "values(?,?,?, 'test', 'test', 'machine-id+mac', ?, ?, 0, 0)",
            (devid, dtk_id, fp, now, now))
        db.commit()
    finally:
        db.close()
    return dtk


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("用法: dev_cred.py <admin.db> <devid>", file=sys.stderr)
        sys.exit(2)
    print(ensure(sys.argv[1], sys.argv[2]))
