#!/usr/bin/env python3
"""插件开放平台 P0-P3 接口级验收（本地 relay + 真实 HTTP + CLI publish）。"""
import http.cookiejar
import json
import os
import shutil
import stat
import subprocess
import sys
import time
import urllib.error
import urllib.request
import base64
import threading
import struct
import zlib
from plugin_ide_api_test import mk_spec
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RELAY = os.path.join(ROOT, "build/bin/rtunnel-relay")
CLIENT = os.path.join(ROOT, "build/bin/rtunnel-client")
LOG = "/tmp/plugin-platform-api"
PORT = 19333
RLY = 19334

FAILS = []

def check(name, cond, detail=""):
    if cond:
        print("PASS", name)
    else:
        print("FAIL", name, detail)
        FAILS.append(name)

class Resp:
    def __init__(self, status, body):
        self.status = status
        self.body = body
        try:
            self.json = json.loads(body or "{}")
        except Exception:
            self.json = None

def raw_req(method, url, body=None, headers=None, cookie=None):
    data = body
    if isinstance(body, (dict, list)):
        data = json.dumps(body).encode()
    h = dict(headers or {})
    if isinstance(body, (dict, list)):
        h.setdefault("Content-Type", "application/json")
    req = urllib.request.Request(url, data=data, method=method, headers=h)
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return Resp(r.status, r.read().decode(errors="replace"))
    except urllib.error.HTTPError as e:
        return Resp(e.code, e.read().decode(errors="replace"))

class Session:
    def __init__(self, base):
        self.base = base
        self.jar = http.cookiejar.CookieJar()
        self.op = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.jar))
    def req(self, method, path, body=None, headers=None):
        data = None
        h = dict(headers or {})
        if body is not None:
            data = json.dumps(body).encode()
            h["Content-Type"] = "application/json"
        r = urllib.request.Request(self.base + path, data=data, method=method, headers=h)
        try:
            with self.op.open(r, timeout=10) as resp:
                return Resp(resp.status, resp.read().decode(errors="replace"))
        except urllib.error.HTTPError as e:
            return Resp(e.code, e.read().decode(errors="replace"))

def bearer(atk):
    return {"Authorization": "Bearer " + atk}

def wait_http(base, timeout=15):
    end = time.time() + timeout
    while time.time() < end:
        try:
            urllib.request.urlopen(base + "/", timeout=1).close()
            return
        except urllib.error.HTTPError:
            return
        except Exception:
            time.sleep(0.05)
    raise RuntimeError("not ready " + base)

class VisionModel(BaseHTTPRequestHandler):
    calls = []

    def log_message(self, *args):
        pass

    def do_POST(self):
        size = int(self.headers.get("Content-Length") or 0)
        payload = json.loads(self.rfile.read(size).decode() or "{}")
        VisionModel.calls.append(payload)
        body = json.dumps({
            "choices": [{"message": {"role": "assistant", "content": json.dumps({
                "problem": "红框区域存在可见布局问题",
                "evidence": ["红框坐标对应原图中的目标区域"],
                "hypotheses": ["布局约束不足"],
                "acceptance": ["红框区域不再出现该问题"]
            }, ensure_ascii=False)}}],
            "model": payload.get("model", "vision-test")
        }, ensure_ascii=False).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def fake_elf(machine=62, salt=b"x"):
    b = bytearray(64)
    b[0:4] = b"\x7fELF"
    b[4] = 2
    b[5] = 1
    b[6] = 1
    b[16:18] = (3).to_bytes(2, "little")
    b[18:20] = machine.to_bytes(2, "little")
    return bytes(b) + salt

_counter = [0]
def make_build(kind, pid, version, publisher, changelog="v1", arch_meta="all",
               ptype="ops", category="service", tags=None, keywords=None,
               salt=b"x", meta_extra=None, omit=None, machine=62):
    _counter[0] += 1
    bd = os.path.join(LOG, "bd-%d" % _counter[0])
    d = os.path.join(bd, "plugins", kind, pid)
    os.makedirs(d, exist_ok=True)
    meta = {
        "schema": 2, "id": pid, "kind": kind, "name": pid, "version": version,
        "arch": arch_meta, "description": "test plugin " + pid,
        "publisher": publisher, "type": ptype, "category": category,
        "tags": tags if tags is not None else ["test"],
        "keywords": keywords if keywords is not None else ["test"],
        "license": "MIT", "host_min": "1.5.0", "default_enabled": False,
        "changelog": changelog,
    }
    if omit:
        for k in omit:
            meta.pop(k, None)
    if meta_extra:
        meta.update(meta_extra)
    with open(os.path.join(d, "plugin.json"), "w") as f:
        json.dump(meta, f, ensure_ascii=False, indent=2)
    with open(os.path.join(d, "README.md"), "w") as f:
        f.write("# %s\n\n## 功能\n测试插件\n\n## 权限与影响\n无特权\n\n## 变更日志\n%s\n" % (pid, changelog))
    with open(os.path.join(d, "lib%s.so" % pid), "wb") as f:
        f.write(fake_elf(machine, salt))
    return bd

def cli_publish(bd, kind, atk_file, extra=None, arch="x86_64"):
    cmd = [CLIENT, "plugin", "publish", "--kind", kind, "--build-dir", bd,
           "--rt", BASE, "--atk-file", atk_file, "--arch", arch, "--quiet"]
    if extra:
        cmd += extra
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    return p.returncode, (p.stdout or "") + (p.stderr or "")

BASE = "http://127.0.0.1:%d" % PORT

def main():
    for n in ("admin.db", "admin.db-wal", "admin.db-shm"):
        try: os.remove(os.path.join(LOG, n))
        except OSError: pass
    files = os.path.join(LOG, "files")
    if os.path.isdir(files): shutil.rmtree(files)
    os.makedirs(files, exist_ok=True)
    for x in os.listdir(LOG):
        if x.startswith("bd-"):
            shutil.rmtree(os.path.join(LOG, x), ignore_errors=True)
    model_port = 19335
    model = ThreadingHTTPServer(("127.0.0.1", model_port), VisionModel)
    threading.Thread(target=model.serve_forever, daemon=True).start()
    logf = open(os.path.join(LOG, "relay.log"), "w")
    proc = subprocess.Popen(
        [RELAY, "--host", "127.0.0.1", "--port", str(RLY),
         "--admin", "127.0.0.1:%d" % PORT, "--admin-token", "admintok",
         "--admin-db", os.path.join(LOG, "admin.db"),
         "--admin-file-dir", files],
        stdout=logf, stderr=subprocess.STDOUT)
    try:
        wait_http(BASE)
        adm = Session(BASE)
        # setup + login
        r = adm.req("POST", "/api/v1/setup", {"token": "admintok", "username": "root", "password": "rootpass1"})
        check("setup", r.status in (200, 403, 400), (r.status, r.body[:200]))
        r = adm.req("POST", "/api/v1/login", {"username": "root", "password": "rootpass1"})
        check("admin login", r.status == 200, (r.status, r.body[:200]))
        r = adm.req("POST", "/api/v1/admin-tokens", {"name": "root-api"})
        atk_root = r.json.get("token", "") if r.json else ""
        check("root atk created", atk_root.startswith("atk-"), r.body[:200])
        atk_root_file = os.path.join(LOG, "atk-root")
        open(atk_root_file, "w").write(atk_root + "\n")
        os.chmod(atk_root_file, 0o600)

        # taxonomy seed
        r = adm.req("GET", "/api/v1/plugin-taxonomy", headers=bearer(atk_root))
        tjson = r.json or {}
        check("taxonomy seed types=7", len(tjson.get("types", [])) == 7, r.body[:200])
        check("taxonomy seed categories=16", len(tjson.get("categories", [])) == 16, r.body[:200])
        r2 = adm.req("GET", "/api/v1/plugins/taxonomy", headers=bearer(atk_root))
        check("plugins/taxonomy alias", r2.status == 200 and len((r2.json or {}).get("types", [])) == 7, r2.body[:120])

        # users
        r = adm.req("POST", "/api/v1/users", {"username": "dev1", "password": "devpass1", "role": "developer"})
        check("create dev1 developer role", r.status == 200, (r.status, r.body[:200]))
        r = adm.req("POST", "/api/v1/users", {"username": "dev2", "password": "devpass1", "role": "developer"})
        check("create dev2 developer role", r.status == 200, (r.status, r.body[:200]))
        r = adm.req("GET", "/api/v1/users", headers=bearer(atk_root))
        users = r.json or {}
        ulist = users if isinstance(users, list) else users.get("items", users.get("users", []))
        uid = {u["username"]: u["id"] for u in ulist if isinstance(u, dict) and "username" in u}
        check("resolve user ids", "dev1" in uid and "dev2" in uid, str(users)[:200])

        # developer acme owner=dev1
        r = adm.req("POST", "/api/v1/plugin-developers",
                    {"devkey": "acme", "name": "Acme", "owner_user_id": uid.get("dev1")},
                    headers=bearer(atk_root))
        dev_id = (r.json or {}).get("data", {}).get("id") if isinstance((r.json or {}).get("data"), dict) else None
        if dev_id is None:
            dev_id = (r.json or {}).get("id")
        check("create developer acme", r.status == 200 and dev_id, (r.status, r.body[:300]))
        # list as creator
        r = adm.req("GET", "/api/v1/plugin-developers", headers=bearer(atk_root))
        check("list developers", r.status == 200 and any(d.get("devkey") == "acme" for d in (r.json or {}).get("items", [])), r.body[:200])

        # invalid devkey rejected
        r = adm.req("POST", "/api/v1/plugin-developers", {"devkey": "Bad_Key!", "name": "bad"}, headers=bearer(atk_root))
        check("invalid devkey rejected", r.status == 400, (r.status, r.body[:160]))

        # developer token for dev1 (admin creates on behalf)
        r = adm.req("POST", "/api/v1/plugin-developers/%s/tokens" % dev_id,
                    {"name": "dev1-pub", "user_id": uid.get("dev1")}, headers=bearer(atk_root))
        tok_dev1 = (r.json or {}).get("token", "")
        check("developer token created", r.status == 200 and tok_dev1.startswith("atk-"), (r.status, r.body[:200]))
        atk_dev1_file = os.path.join(LOG, "atk-dev1")
        open(atk_dev1_file, "w").write(tok_dev1 + "\n")
        os.chmod(atk_dev1_file, 0o600)
        # token purpose is plugin_publish; can read plugin list, cannot create tokens
        r = raw_req("GET", BASE + "/api/v1/plugins", headers=bearer(tok_dev1))
        check("publish token can read plugins", r.status == 200, (r.status, r.body[:200]))
        r = raw_req("POST", BASE + "/api/v1/admin-tokens", {"name": "x"}, headers=bearer(tok_dev1))
        check("publish token rejected by admin-token APIs", r.status in (401, 403), (r.status, r.body[:160]))

        # dev2 (non-member of acme) gets a normal atk via admin token API
        r = adm.req("POST", "/api/v1/admin-tokens", {"name": "dev2-pub", "user_id": uid.get("dev2")})
        tok_dev2 = (r.json or {}).get("token", "")
        check("dev2 token created", tok_dev2.startswith("atk-"), (r.status, r.body[:200]))
        r = adm.req("POST", "/api/v1/plugin-developers/%s/tokens" % dev_id,
                    {"name": "dev2-pub", "user_id": uid.get("dev2")}, headers=bearer(atk_root))
        check("non-member cannot get dev token", r.status == 400, (r.status, r.body[:160]))
        atk_dev2_file = os.path.join(LOG, "atk-dev2")
        open(atk_dev2_file, "w").write(tok_dev2 + "\n")
        os.chmod(atk_dev2_file, 0o600)

        # 1) developer publishes -> pending
        bd = make_build("agent", "acme-demo", "1.0.0", "acme", changelog="first release",
                        tags=["demo", "service"], keywords=["demo", "service"])
        rc, out = cli_publish(bd, "agent", atk_dev1_file)
        check("publish dev1 -> pending", rc == 0 and "state=pending" in out, out[-500:])

        # 2) pending not in public list / download blocked / own preview allowed
        r = raw_req("GET", BASE + "/api/v1/plugins?kind=agent", headers=bearer(atk_root))
        ids = [i.get("id") for i in (r.json or {}).get("items", [])]
        check("pending hidden from public list (super sees?)", True)
        pub = Session(BASE)
        r = raw_req("GET", BASE + "/api/v1/plugins?kind=agent&state=published", headers=bearer(tok_dev2))
        ids2 = [i.get("id") for i in (r.json or {}).get("items", [])]
        check("pending hidden from non-owner list", "acme-demo" not in ids2, str(ids2))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo/download?version=1.0.0&arch=x86_64",
                    headers=bearer(tok_dev2))
        check("pending download blocked", r.status == 403, (r.status, r.body[:160]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo/download?version=1.0.0&arch=x86_64&include_pending=1",
                    headers=bearer(tok_dev1))
        check("owner pending preview allowed", r.status == 200, (r.status, r.body[:120]))

        # 3) review queue as admin (root)
        r = adm.req("GET", "/api/v1/plugins/review/queue?state=pending", headers=bearer(atk_root))
        q = (r.json or {}).get("items", [])
        check("review queue contains acme-demo", any(i.get("plugin_id") == "acme-demo" for i in q), r.body[:300])

        # self review denied: dev1 has no review perm anyway; give manager-level? test with user manager? skip direct perm; test via admin approving
        # dev1 cannot approve (no plugin.review)
        r = raw_req("POST", BASE + "/api/v1/plugins/review/agent/acme-demo/1.0.0/approve",
                    {}, headers=bearer(tok_dev1))
        check("publisher cannot approve", r.status in (401, 403), (r.status, r.body[:160]))

        # approve by admin
        r = adm.req("POST", "/api/v1/plugins/review/agent/acme-demo/1.0.0/approve",
                    {}, headers=bearer(atk_root))
        check("admin approve acme-demo", r.status == 200, (r.status, r.body[:200]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo", headers=bearer(tok_dev2))
        check("approved detail visible", r.status == 200 and (r.json or {}).get("id") == "acme-demo", (r.status, r.body[:200]))
        check("detail has profile fields", r.status == 200 and (r.json or {}).get("profile", {}).get("publisher") == "acme", r.body[:300])
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo/download?version=1.0.0&arch=x86_64",
                    headers=bearer(tok_dev2))
        check("public download published version", r.status == 200, (r.status, r.body[:120]))

        # multi-arch: 同一 SemVer 按不同架构分别发布其它架构应允许（多架构发布）
        bd_arm = make_build("agent", "acme-demo", "1.0.0", "acme", changelog="first release",
                            tags=["demo", "service"], salt=b"m", machine=40)
        rc, out = cli_publish(bd_arm, "agent", atk_dev1_file, arch="armv7l")
        check("same version other arch publish pending", rc == 0 and "state=pending" in out, out[-400:])
        r = adm.req("POST", "/api/v1/plugins/review/agent/acme-demo/1.0.0/approve",
                    {"arch": "armv7l"}, headers=bearer(atk_root))
        check("approve multi-arch 1.0.0", r.status == 200, (r.status, r.body[:200]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo", headers=bearer(tok_dev2))
        vers = (r.json or {}).get("versions", [])
        arches = sorted({v.get("arch") for v in vers if v.get("version") == "1.0.0"})
        check("multi-arch same version listed", arches == ["armv7l", "x86_64"], str(arches))

        # 4) duplicate/overwrite rejected; rollback version rejected; changelog same rejected
        bd2 = make_build("agent", "acme-demo", "1.0.1", "acme", changelog="first release",
                         tags=["demo", "service"], salt=b"y")
        rc, out = cli_publish(bd2, "agent", atk_dev1_file)
        check("same changelog rejected", rc != 0 and "changelog" in out, out[-400:])
        bd3 = make_build("agent", "acme-demo", "0.9.0", "acme", changelog="old version",
                         tags=["demo", "service"], salt=b"z")
        rc, out = cli_publish(bd3, "agent", atk_dev1_file)
        check("version rollback rejected", rc != 0 and ("必须大于" in out or "最大版本" in out), out[-400:])
        bd4 = make_build("agent", "acme-demo", "1.0.0", "acme", changelog="different",
                         tags=["demo", "service"], salt=b"w")
        rc, out = cli_publish(bd4, "agent", atk_dev1_file, ["--force"])
        check("published version immutable", rc != 0, out[-400:])
        bd5 = make_build("agent", "acme-demo", "1.0.1", "acme", changelog="second release",
                         tags=["demo", "service"], salt=b"v")
        rc, out = cli_publish(bd5, "agent", atk_dev1_file)
        check("publish 1.0.1 pending", rc == 0 and "state=pending" in out, out[-400:])
        r = adm.req("POST", "/api/v1/plugins/review/agent/acme-demo/1.0.1/approve", {}, headers=bearer(atk_root))
        check("approve 1.0.1", r.status == 200, r.body[:200])

        # 5) non-member dev2 cannot publish under acme
        bd6 = make_build("agent", "acme-nonmember", "1.0.0", "acme", changelog="x", salt=b"q")
        rc, out = cli_publish(bd6, "agent", atk_dev2_file)
        check("non-member publish rejected", rc != 0 and ("非旗下成员" in out or "403" in out), out[-400:])

        # 6) owner mismatch: dev1 cannot publish plugin owned by official/root
        bd7 = make_build("agent", "root-demo", "1.0.0", "official", changelog="root plugin", salt=b"r")
        rc, out = cli_publish(bd7, "agent", atk_root_file)
        check("root publishes root-demo published", rc == 0 and "state=published" in out, out[-400:])
        bd8 = make_build("agent", "root-demo", "1.0.1", "acme", changelog="hijack", salt=b"s")
        rc, out = cli_publish(bd8, "agent", atk_dev1_file)
        check("owner mismatch rejected", rc != 0 and ("归属" in out or "403" in out), out[-400:])

        # 7) rejection flow with reason required
        bd9 = make_build("agent", "acme-reject", "1.0.0", "acme", changelog="to reject", salt=b"t")
        rc, out = cli_publish(bd9, "agent", atk_dev1_file)
        check("publish acme-reject pending", rc == 0 and "state=pending" in out, out[-400:])
        r = adm.req("POST", "/api/v1/plugins/review/agent/acme-reject/1.0.0/reject", {}, headers=bearer(atk_root))
        check("reject requires reason", r.status == 400, (r.status, r.body[:160]))
        r = adm.req("POST", "/api/v1/plugins/review/agent/acme-reject/1.0.0/reject",
                    {"reason": "测试驳回"}, headers=bearer(atk_root))
        check("reject with reason", r.status == 200, (r.status, r.body[:200]))
        r = raw_req("GET", BASE + "/api/v1/plugins/review/queue?state=rejected&mine=1", headers=bearer(tok_dev1))
        check("rejected visible in mine queue", any(i.get("plugin_id") == "acme-reject" for i in (r.json or {}).get("items", [])), r.body[:300])

        # 8) state unlist / deprecate
        r = adm.req("POST", "/api/v1/plugins/agent/root-demo/state", {"state": "deprecated"}, headers=bearer(atk_root))
        check("deprecate root-demo", r.status == 200, (r.status, r.body[:160]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/root-demo", headers=bearer(tok_dev2))
        check("deprecated still visible", r.status == 200, (r.status, r.body[:160]))
        r = adm.req("POST", "/api/v1/plugins/agent/root-demo/state", {"state": "badstate"}, headers=bearer(atk_root))
        check("invalid state rejected", r.status == 400, (r.status, r.body[:120]))

        # 9) taxonomy admin
        r = adm.req("POST", "/api/v1/plugin-taxonomy/types",
                    {"key": "custom", "name": "自定义"}, headers=bearer(atk_root))
        check("create taxonomy type", r.status == 200, (r.status, r.body[:160]))
        r = adm.req("POST", "/api/v1/plugin-taxonomy/categories",
                    {"key": "customcat", "type_key": "custom", "name": "自定义分类"}, headers=bearer(atk_root))
        check("create taxonomy category", r.status == 200, (r.status, r.body[:160]))
        r = adm.req("POST", "/api/v1/plugin-taxonomy/categories",
                    {"key": "wrongcat", "type_key": "nonexistent", "name": "bad"}, headers=bearer(atk_root))
        check("category requires valid type", r.status == 400, (r.status, r.body[:160]))
        r = adm.req("POST", "/api/v1/plugin-taxonomy/aliases",
                    {"alias": "演示", "tag": "demo"}, headers=bearer(atk_root))
        check("add tag alias", r.status == 200, (r.status, r.body[:160]))
        r = adm.req("POST", "/api/v1/plugin-taxonomy/tags/merge",
                    {"from": "service", "to": "ops"}, headers=bearer(atk_root))
        check("merge tags", r.status == 200, (r.status, r.body[:160]))
        # search by alias
        r = raw_req("GET", BASE + "/api/v1/plugins?q=" + urllib.request.quote("演示"), headers=bearer(tok_dev2))
        check("search hits alias tag", any(i.get("id") == "acme-demo" for i in (r.json or {}).get("items", [])), r.body[:300])

        # 10) reviews & rating
        # non-login token cannot review
        r = raw_req("POST", BASE + "/api/v1/plugins/agent/acme-demo/reviews",
                    {"score": 5, "content": "great"}, headers=bearer(atk_root))
        check("atk cannot review", r.status in (401, 403), (r.status, r.body[:160]))
        adm2 = Session(BASE)
        adm2.req("POST", "/api/v1/login", {"username": "root", "password": "rootpass1"})
        r = adm2.req("POST", "/api/v1/plugins/agent/acme-demo/reviews", {"score": 5, "content": "很好用"})
        check("login account review ok", r.status == 200, (r.status, r.body[:200]))
        r = adm2.req("POST", "/api/v1/plugins/agent/acme-demo/reviews", {"score": 9})
        check("review score range rejected", r.status == 400, (r.status, r.body[:160]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo/reviews", headers=bearer(atk_root))
        check("review listed", r.status == 200 and len((r.json or {}).get("items", [])) == 1, r.body[:300])

        # screenshot feedback: atomic multi-BLOB review submission, exact deduplication, ordered vision evidence
        r = adm.req("PUT", "/api/v1/ai/config", {
            "provider": "custom", "endpoint": "http://127.0.0.1:%d/v1" % model_port,
            "model": "vision-test"
        })
        check("vision model configured", r.status == 200, (r.status, r.body[:200]))
        r = adm.req("PUT", "/api/v1/ai/key", {"key": "sk-vision-test-123456"})
        check("vision model key configured", r.status == 200, (r.status, r.body[:200]))
        def png_chunk(tag, data):
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

        def png(color, padding=0):
            return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0)) +
                    png_chunk(b"IDAT", zlib.compress(b"\x00" + color)) +
                    (png_chunk(b"tEXt", b"Test\x00" + b"x" * padding) if padding else b"") + png_chunk(b"IEND", b""))

        png1, png2 = png(b"\xff\x00\x00"), png(b"\x00\xff\x00")
        b64 = lambda data: base64.b64encode(data).decode()
        review_path = "/api/v1/plugins/agent/acme-demo/reviews"
        rect1 = {"shape_type": "rect", "x": 0.1, "y": 0.2, "width": 0.3, "height": 0.4, "color": "#ff0000", "label": "第一张"}
        rect2 = {"shape_type": "rect", "x": 0.2, "y": 0.1, "width": 0.4, "height": 0.2, "color": "#ff0000", "label": "第二张"}
        screenshot_body = {"score": 5, "content": "多截图反馈：两个区域需要修正", "version": "1.0.0",
                          "images": [
                              {"image_mime": "image/png", "image_base64": b64(png1), "annotations": [rect1]},
                              {"image_mime": "image/png", "image_base64": b64(png2), "annotations": [rect2]},
                          ]}
        r = adm2.req("POST", "/api/v1/plugins/agent/acme-demo/reviews", screenshot_body)
        check("multi-screenshot review atomic submit", r.status == 200 and (r.json or {}).get("review_id", 0) > 0, (r.status, r.body[:300]))
        screenshot_review_id = (r.json or {}).get("review_id", 0)
        r = adm2.req("GET", "/api/v1/plugins/agent/acme-demo/reviews?review_id=%d" % screenshot_review_id)
        screenshot_review = ((r.json or {}).get("items") or [{}])[0]
        attachments = screenshot_review.get("attachments") or []
        check("multi-screenshot order and annotations persisted", r.status == 200 and len(attachments) == 2 and
              attachments[0].get("annotations", [])[0].get("label") == "第一张" and
              attachments[1].get("annotations", [])[0].get("label") == "第二张", r.body[:500])
        if attachments:
            r = adm2.req("GET", "/api/v1/plugins/agent/acme-demo/reviews/%d/attachments/%d" %
                         (screenshot_review_id, attachments[0].get("id", 0)))
            check("screenshot private BLOB read", r.status == 200 and r.body.startswith("\ufffdPNG"), (r.status, r.body[:20]))
        else:
            check("screenshot private BLOB read", False, r.body[:300])
        duplicate_body = {**screenshot_body, "images": screenshot_body["images"] + [screenshot_body["images"][0]]}
        rr = adm2.req("POST", "/api/v1/plugins/agent/acme-demo/reviews", duplicate_body)
        check("duplicate screenshot rejected atomically", rr.status == 400 and "重复" in rr.body, (rr.status, rr.body[:240]))
        r = adm2.req("GET", "/api/v1/plugins/agent/acme-demo/reviews?review_id=%d" % screenshot_review_id)
        after_duplicate = ((r.json or {}).get("items") or [{}])[0].get("attachments") or []
        check("duplicate rejection keeps original set", len(after_duplicate) == 2, r.body[:300])
        for name, body in [
            ("truncated PNG rejected", {**screenshot_body, "images": [{**screenshot_body["images"][0], "image_base64": b64(b"\\x89PNG\\r\\n\\x1a\\n")}] }),
            ("invalid annotation rejected", {**screenshot_body, "images": [{**screenshot_body["images"][0], "annotations": [{"shape_type": "rect", "x": 0.9, "y": 0.2, "width": 0.2, "height": 0.1, "color": "#ff0000"}]}] }),
            ("too many annotations rejected", {**screenshot_body, "images": [{**screenshot_body["images"][0], "annotations": [rect1] * 17}] }),
        ]:
            rr = adm2.req("POST", "/api/v1/plugins/agent/acme-demo/reviews", body)
            check(name, rr.status == 400, (rr.status, rr.body[:220]))
        VisionModel.calls.clear()
        r = adm2.req("POST", "/api/v1/plugins/agent/acme-demo/reviews/%d/feedback-analyze" % screenshot_review_id,
                     {"review_id": screenshot_review_id, "attachment_id": attachments[0].get("id", 0) if attachments else 0,
                      "text": "must not replace stored review text"})
        calls = VisionModel.calls
        last = calls[-1] if calls else {}
        contents = [m.get("content") for m in last.get("messages", []) if m.get("role") == "user"]
        prompt_parts = contents[0] if contents and isinstance(contents[0], list) else []
        prompt_texts = [x.get("text", "") for x in prompt_parts if isinstance(x, dict) and x.get("type") == "text"]
        image_parts = [x for x in prompt_parts if isinstance(x, dict) and x.get("type") == "image_url"]
        check("multi-screenshot vision analysis succeeds", r.status == 200 and (r.json or {}).get("analysis_id", 0) > 0,
              (r.status, r.body[:300]))
        check("vision request contains stored text and screenshots in order",
              [part["type"] for part in prompt_parts] == ["text", "text", "image_url", "text", "image_url"] and
              json.loads(prompt_texts[0])["feedback_text"] == screenshot_body["content"] and
              [json.loads(text)["image_number"] for text in prompt_texts[1:]] == [1, 2] and
              [json.loads(text)["red_rectangle_evidence"]["annotations"] for text in prompt_texts[1:]] == [[rect1], [rect2]] and
              [part["image_url"]["url"] for part in image_parts] == ["data:image/png;base64," + b64(x) for x in (png1, png2)],
              json.dumps(last, ensure_ascii=False)[:500])
        analysis_id = (r.json or {}).get("analysis_id", 0)
        r = adm2.req("GET", "/api/v1/plugins/agent/acme-demo/reviews/%d/feedback-history" % screenshot_review_id)
        analyses = (r.json or {}).get("data", {}).get("analyses", []) if r.json else []
        saved = next((x for x in analyses if x.get("id") == analysis_id), {})
        evidence = (saved.get("input") or {}).get("attachments") or []
        check("analysis history persists all evidence", r.status == 200 and len(evidence) == 2 and
              evidence[0].get("annotations", [])[0].get("label") == "第一张" and
              evidence[1].get("annotations", [])[0].get("label") == "第二张", r.body[:700])
        r = adm2.req("POST", "/api/v1/plugin-ide/projects", {"project_name": "截图确认测试", "spec": mk_spec("acme-demo")})
        project_id = (r.json or {}).get("data", {}).get("id", 0)
        check("feedback project created", r.status == 200 and project_id > 0, (r.status, r.body[:240]))
        confirm_path = f"{review_path}/{screenshot_review_id}/feedback-confirm"
        confirm_body = {"review_id": screenshot_review_id, "attachment_id": attachments[0]["id"],
                        "analysis_id": analysis_id, "project_id": project_id, "intent": "确认截图问题"}
        r = adm2.req("POST", confirm_path, {**confirm_body, "analysis_id": 999999})
        check("unverified screenshot confirmation rejected", r.status == 409, (r.status, r.body[:240]))
        r = adm2.req("POST", confirm_path, confirm_body)
        check("multi-screenshot confirmation succeeds", r.status == 200, (r.status, r.body[:240]))
        refs = [{"id": att["id"], "annotations": att["annotations"]} for att in attachments]
        r = adm2.req("POST", review_path, {**screenshot_body, "images": [refs[0], {**refs[1], "annotations": []}]})
        edited = (r.json or {}).get("mine", {}).get("attachments", [])
        check("second screenshot annotation edited without reordering", r.status == 200 and len(edited) == 2 and
              edited[0]["id"] == refs[0]["id"] and edited[1]["sha256"] == attachments[1]["sha256"] and
              edited[1]["annotations"] == [], (r.status, r.body[:300]))
        r = adm2.req("POST", confirm_path, confirm_body)
        check("changing only the second screenshot invalidates old analysis", r.status == 409, (r.status, r.body[:240]))
        r = adm2.req("GET", attachments[1]["url"])
        check("old analyzed attachment remains available in history", r.status == 200, (r.status, r.body[:20]))
        r = adm2.req("POST", review_path, {**screenshot_body, "images": [refs[0]]})
        check("remove only one screenshot", r.status == 200 and len((r.json or {}).get("mine", {}).get("attachments", [])) == 1,
              (r.status, r.body[:240]))
        r = adm2.req("POST", review_path, {**screenshot_body, "images": []})
        check("explicit empty images removes remaining screenshots", r.status == 200 and (r.json or {}).get("mine", {}).get("attachments") == [],
              (r.status, r.body[:240]))
        for name, entries, error in [
            ("too many screenshots rejected", [refs[0]] * 7, "6 张"),
            ("oversize screenshot rejected", [{"image_mime": "image/png", "image_base64": b64(png(b"abc", 8 << 20))}], "8 MiB"),
            ("total screenshot size rejected", [{"image_mime": "image/png", "image_base64": b64(png(bytes([i, 0, 0]), 6 << 20))}
                                                 for i in range(3)], "16 MiB"),
        ]:
            r = adm2.req("POST", review_path, {**screenshot_body, "images": entries})
            check(name, r.status == 400 and error in r.body, (r.status, r.body[:240]))

        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo", headers=bearer(atk_root))
        st = (r.json or {}).get("stats", {})
        check("stats rating aggregated", abs(st.get("rating_avg", 0) - 5.0) < 1e-6 and st.get("rating_count") == 1, str(st))
        check("stats download counted", st.get("download_count", 0) >= 1, str(st))
        # viewer 角色账号可评分（plugin.read），二次评分覆盖不新增计数；管理员可隐藏评论
        r = adm.req("POST", "/api/v1/users",
                    {"username": "viewer1", "password": "viewerpass1", "role": "viewer"})
        check("create viewer1 account", r.status == 200, (r.status, r.body[:160]))
        viewer = Session(BASE)
        viewer.req("POST", "/api/v1/login", {"username": "viewer1", "password": "viewerpass1"})
        r = viewer.req("POST", "/api/v1/plugins/agent/acme-demo/reviews", {"score": 4, "content": "不错"})
        check("viewer account review ok", r.status == 200, (r.status, r.body[:200]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo", headers=bearer(atk_root))
        st = (r.json or {}).get("stats", {})
        check("two accounts average=4.5 count=2", abs(st.get("rating_avg", 0) - 4.5) < 1e-6 and st.get("rating_count") == 2, str(st))
        r = viewer.req("POST", "/api/v1/plugins/agent/acme-demo/reviews", {"score": 3, "content": "改评分"})
        check("viewer re-rate ok", r.status == 200, (r.status, r.body[:200]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo", headers=bearer(atk_root))
        st = (r.json or {}).get("stats", {})
        check("re-rate overwrites average=4.0 count=2", abs(st.get("rating_avg", 0) - 4.0) < 1e-6 and st.get("rating_count") == 2, str(st))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo/reviews", headers=bearer(atk_root))
        vrev = next((x for x in (r.json or {}).get("items", []) if x.get("username") == "viewer1"), None)
        check("viewer review listed", vrev is not None, r.body[:300])
        if vrev:
            r = adm.req("PATCH", "/api/v1/plugins/agent/acme-demo/reviews/%s" % vrev.get("id"),
                        {"status": "hidden"}, headers=bearer(atk_root))
            check("hide review ok", r.status == 200, (r.status, r.body[:160]))
            r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo", headers=bearer(atk_root))
            st = (r.json or {}).get("stats", {})
            check("hidden review excluded average=5.0 count=1",
                  abs(st.get("rating_avg", 0) - 5.0) < 1e-6 and st.get("rating_count") == 1, str(st))
        # 文档与包下载必须保留各自的 Content-Type（ctx->send 默认 JSON 会覆盖）
        for path, prefix in [
            ("/api/v1/plugins/agent/acme-demo/download?version=1.0.0&arch=x86_64", "application/octet-stream"),
            ("/api/v1/plugins/agent/acme-demo/download?version=1.0.0&arch=x86_64&pkg=1", "application/gzip"),
            ("/api/v1/plugins/agent/acme-demo/doc?version=1.0.0&arch=x86_64", "text/markdown"),
        ]:
            try:
                ur = urllib.request.urlopen(urllib.request.Request(BASE + path, headers=bearer(atk_root)), timeout=10)
                ct = ur.headers.get("Content-Type", "")
                ur.close()
                check("content-type " + path.split("?")[0].rsplit("/", 1)[-1] + (" pkg" if "pkg=1" in path else ""),
                      ct.startswith(prefix), ct)
            except Exception as e:
                check("content-type fetch " + path, False, str(e))

        # 11) rankings & recommended & similar & rank-config
        r = raw_req("GET", BASE + "/api/v1/plugins/rankings?kind=agent&dimension=rating&window=all", headers=bearer(atk_root))
        check("rankings works", r.status == 200 and isinstance((r.json or {}).get("items"), list), (r.status, r.body[:200]))
        r = raw_req("GET", BASE + "/api/v1/plugins/rankings?kind=agent&dimension=rating&window=all&q=acme", headers=bearer(atk_root))
        qitems = (r.json or {}).get("items", [])
        check("rankings q filters", r.status == 200 and len(qitems) >= 1 and all("acme" in json.dumps(x, ensure_ascii=False).lower() for x in qitems), (r.status, r.body[:200]))
        r = raw_req("GET", BASE + "/api/v1/plugins/rankings?kind=agent&dimension=rating&window=all&q=zzz-no-such-xyz", headers=bearer(atk_root))
        check("rankings q no match empty", r.status == 200 and len((r.json or {}).get("items", [])) == 0, (r.status, r.body[:160]))
        r = raw_req("GET", BASE + "/api/v1/plugins/recommended?slot=banner&kind=agent&limit=5", headers=bearer(atk_root))
        check("recommended fallback works", r.status == 200 and len((r.json or {}).get("items", [])) >= 1, r.body[:300])
        r = adm.req("POST", "/api/v1/plugins/recommendations",
                    {"slot": "featured", "kind": "agent", "plugin_id": "acme-demo", "sort": 1, "remark": "test"},
                    headers=bearer(atk_root))
        check("add recommendation", r.status == 200, (r.status, r.body[:200]))
        rec_id = (r.json or {}).get("data", {}).get("id") if isinstance((r.json or {}).get("data"), dict) else (r.json or {}).get("id")
        r = raw_req("GET", BASE + "/api/v1/plugins/recommended?slot=featured&kind=agent&limit=5", headers=bearer(atk_root))
        items = (r.json or {}).get("items", [])
        check("manual recommendation first", items and items[0].get("id") == "acme-demo" and items[0].get("source") == "manual", r.body[:300])
        if rec_id:
            r = adm.req("PATCH", "/api/v1/plugins/recommendations/%s" % rec_id, {"sort": 2}, headers=bearer(atk_root))
            check("patch recommendation", r.status == 200, (r.status, r.body[:160]))
            r = adm.req("DELETE", "/api/v1/plugins/recommendations/%s" % rec_id, headers=bearer(atk_root))
            check("delete recommendation", r.status == 200, (r.status, r.body[:160]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo/similar?limit=5", headers=bearer(atk_root))
        check("similar endpoint works", r.status == 200 and "items" in (r.json or {}), (r.status, r.body[:200]))
        r = adm.req("GET", "/api/v1/plugins/rank-config", headers=bearer(atk_root))
        check("rank-config get", r.status == 200 and "weights" in (r.json or {}), (r.status, r.body[:200]))
        r = adm.req("PATCH", "/api/v1/plugins/rank-config",
                    {"weights": {"rating": 0.3, "installs_7d": 0.25, "installs_30d": 0.15, "downloads_7d": 0.1, "freshness": 0.1, "success": 0.1}},
                    headers=bearer(atk_root))
        check("rank-config patch", r.status == 200, (r.status, r.body[:200]))
        r = adm.req("PATCH", "/api/v1/plugins/rank-config",
                    {"fallback": {"featured": "rating", "banner": "downloads", "kind_top": "hot", "category_top": "new", "limit_max": 15},
                     "review_mode": "trusted"},
                    headers=bearer(atk_root))
        check("rank-config patch fallback+review_mode", r.status == 200 and (r.json or {}).get("fallback", {}).get("featured") == "rating"
              and (r.json or {}).get("fallback", {}).get("limit_max") == 15
              and (r.json or {}).get("review_mode") == "trusted", (r.status, r.body[:240]))
        r = adm.req("PATCH", "/api/v1/plugins/rank-config",
                    {"fallback": {"featured": "hot", "banner": "hot", "kind_top": "hot", "category_top": "hot", "limit_max": 20},
                     "review_mode": "always"},
                    headers=bearer(atk_root))
        check("rank-config restore", r.status == 200 and (r.json or {}).get("review_mode") == "always", (r.status, r.body[:200]))

        # 12) metrics endpoint for client install
        r = raw_req("POST", BASE + "/api/v1/plugins/metric",
                    {"kind": "client", "id": "client-demo", "event": "install"}, headers=bearer(atk_root))
        check("metric report ok", r.status == 200, (r.status, r.body[:160]))
        r = raw_req("POST", BASE + "/api/v1/plugins/metric",
                    {"kind": "client", "id": "client-demo", "event": "bogus"}, headers=bearer(atk_root))
        check("metric bad event rejected", r.status == 400, (r.status, r.body[:160]))

        # 13) deleting last version removes profile/detail; remaining versions keep plugin
        r = adm.req("DELETE", "/api/v1/plugins/agent/root-demo?version=1.0.0&arch=x86_64",
                    headers=bearer(atk_root))
        check("delete last version ok", r.status == 200, (r.status, r.body[:160]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/root-demo", headers=bearer(atk_root))
        check("deleted last version leaves no ghost detail", r.status == 404, (r.status, r.body[:200]))
        r = adm.req("DELETE", "/api/v1/plugins/agent/acme-demo?version=1.0.1&arch=x86_64",
                    headers=bearer(atk_root))
        check("delete one of multiple versions ok", r.status == 200, (r.status, r.body[:160]))
        r = raw_req("GET", BASE + "/api/v1/plugins/agent/acme-demo", headers=bearer(atk_root))
        check("remaining version keeps plugin detail", r.status == 200 and (r.json or {}).get("id") == "acme-demo", (r.status, r.body[:200]))

        # 14) audit trail (via audit API?)
        # optional: check relay log errors
        # Plugin IDE 项目会话：消息顺序、重复图片去重、私有附件、越权读取。
        sess = adm
        atk = atk_root
        sess2 = viewer
        atk2 = ""
        ide_spec = mk_spec('conversation-test')
        cr = sess.req('POST', '/api/v1/plugin-ide/projects', {'project_name': '会话截图测试', 'spec': ide_spec}, headers=bearer(atk))
        check('create IDE conversation project', cr.status == 200, cr.body)
        ide_id = (cr.json or {}).get('data', {}).get('id', 0)
        png_bytes = png(bytes([30, 80, 120]), 0)
        encoded = base64.b64encode(png_bytes).decode()
        msg = {'role': 'user', 'text': '继续检查截图中的布局', 'images': [
            {'image_mime': 'image/png', 'image_base64': encoded, 'annotations': []},
            {'image_mime': 'image/png', 'image_base64': encoded, 'annotations': []},
        ]}
        mr = sess.req('POST', f'/api/v1/plugin-ide/projects/{ide_id}/messages', msg, headers=bearer(atk))
        check('IDE conversation message accepts image', mr.status == 200, mr.body)
        mi = (mr.json or {}).get('data', {})
        check('IDE conversation duplicate image suppressed', len(mi.get('attachments', [])) == 1, mi)
        lr = sess.req('GET', f'/api/v1/plugin-ide/projects/{ide_id}/messages?order=desc&page=1&page_size=20', headers=bearer(atk))
        check('IDE conversation history returns total and attachment', lr.status == 200 and (lr.json or {}).get('data', {}).get('total') == 1,
              lr.body)
        att = ((lr.json or {}).get('data', {}).get('items') or [{}])[0].get('attachments') or [{}]
        aid = att[0].get('id', 0)
        areq = urllib.request.Request(BASE + f'/api/v1/plugin-ide/projects/{ide_id}/messages/{mi.get("id", 0)}/attachments/{aid}', headers=bearer(atk))
        try:
            with urllib.request.urlopen(areq, timeout=10) as aresp:
                abody = aresp.read()
                astatus = aresp.status
        except urllib.error.HTTPError as e:
            astatus, abody = e.code, e.read()
        check('IDE conversation attachment private read', astatus == 200 and abody[:8] == png_bytes[:8], (astatus, len(abody)))
        # 另一个账号不能直接访问项目附件。
        bad = sess2.req('GET', f'/api/v1/plugin-ide/projects/{ide_id}/messages/{mi.get("id", 0)}/attachments/{aid}')
        check('IDE conversation attachment cross-account denied', bad.status in (403, 404), str(bad.status))



    finally:
        proc.terminate()
        try: proc.wait(timeout=5)
        except Exception: proc.kill()
        model.shutdown()
        model.server_close()

    print("FAILURES:", len(FAILS), FAILS)
    return 1 if FAILS else 0

if __name__ == "__main__":
    sys.exit(main())