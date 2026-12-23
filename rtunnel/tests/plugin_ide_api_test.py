#!/usr/bin/env python3
"""插件 IDE 接口级验收：本地 relay + 真实 HTTP，覆盖宿主目录、规格分析、项目草稿 CRUD、权限隔离、下载包与审计。"""
import hashlib
import http.cookiejar
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
_cands = [os.path.join(ROOT, p) for p in ("build_static/bin/rtunnel-relay", "build/bin/rtunnel-relay")]
_cands = [c for c in _cands if os.access(c, os.X_OK)]
RELAY = os.environ.get("RELAY_BIN") or (max(_cands, key=os.path.getmtime) if _cands else "")
LOG = "/tmp/plugin-ide-api"
PORT = 19345
RLY = 19346
BASE = "http://127.0.0.1:%d" % PORT

FAILS = []
CALLS = []
STATE = {"ptype": "", "cat": ""}


class FakeModel(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def _send(self, code, obj):
        data = json.dumps(obj, ensure_ascii=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _reply(self, content):
        self._send(200, {"choices": [{"message": {"role": "assistant", "content": content},
                                      "finish_reason": "stop"}]})

    def _spec(self, **kw):
        sp = mk_spec(pid="ai-log-viewer", kind="agent",
                     plugin_type=STATE["ptype"], category=STATE["cat"], **kw)
        sp["plugin"]["publisher"] = ""
        return sp

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = json.loads(self.rfile.read(n).decode() or "{}")
        CALLS.append(body)
        msgs = body.get("messages", [])
        model = body.get("model", "")
        if model == "fail-model":
            self._send(400, {"error": {"message": "model not found"}})
            return
        joined = json.dumps(msgs, ensure_ascii=False)
        last_user = ""
        for m in msgs:
            if m.get("role") == "user":
                last_user = m.get("content", "")
        payload = {}
        try:
            payload = json.loads(last_user)
        except Exception:
            payload = {}
        if not isinstance(payload, dict):
            payload = {}

        def out(spec_obj, summary="已生成日志查看插件方案", notes=None):
            return json.dumps({
                "summary": summary,
                "notes": notes if notes is not None else ["默认按 Agent 插件设计，可继续在表单里调整"],
                "spec": spec_obj,
            }, ensure_ascii=False)

        if "一直坏" in joined:
            bad = self._spec()
            bad["ops"] = []
            self._reply(out(bad))
            return
        if "一直无JSON" in joined:
            self._reply("抱歉，我无法按这个要求生成方案。")
            return
        if "先坏后好" in joined:
            if "未通过插件 IDE 校验" in last_user:
                self._reply(out(self._spec()))
            else:
                bad = self._spec()
                bad["kind"] = "desktop"
                self._reply(out(bad))
            return
        if payload.get("mode") == "refine":
            sp = self._spec()
            cur = payload.get("current_spec") or {}
            if isinstance(cur, dict) and isinstance(cur.get("plugin"), dict) and cur["plugin"].get("id"):
                sp["plugin"]["id"] = cur["plugin"]["id"]
            if isinstance(cur, dict) and cur.get("kind"):
                sp["kind"] = cur["kind"]
            sp["plugin"]["description"] = "AI 完善后的描述"
            self._reply(out(sp, summary="已按草稿完善方案"))
            return
        self._reply(out(self._spec()))

def check(name, cond, detail=""):
    if cond:
        print("PASS", name)
    else:
        print("FAIL", name, detail)
        FAILS.append(name)

class Resp:
    def __init__(self, status, body, headers=None):
        self.status = status
        self.body = body
        self.headers = headers or {}
        try:
            self.json = json.loads(body or "{}")
        except Exception:
            self.json = None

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
            with self.op.open(r, timeout=15) as resp:
                return Resp(resp.status, resp.read().decode(errors="replace"), dict(resp.headers))
        except urllib.error.HTTPError as e:
            return Resp(e.code, e.read().decode(errors="replace"), dict(e.headers))
    def raw(self, method, path, data=None, headers=None):
        r = urllib.request.Request(self.base + path, data=data, method=method, headers=dict(headers or {}))
        try:
            with self.op.open(r, timeout=15) as resp:
                return resp.status, dict(resp.headers), resp.read()
        except urllib.error.HTTPError as e:
            return e.code, dict(e.headers), e.read()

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

def op(name, write=False, title=None):
    d = {
        "name": name, "title": title or name, "description": "测试操作 " + name,
        "write": write, "timeout_ms": 9000,
        "params": [{"name": "limit", "type": "number", "desc": "最多条数", "required": False}],
        "returns": [{"key": "items", "type": "array", "desc": "条目列表"}],
    }
    return d

def mk_spec(pid="demo-hello", kind="agent", plugin_type="tool", category="other", *,
            publisher="acme", version="0.1.0", ops=None, cards=None, caps=None):
    return {
        "kind": kind,
        "plugin": {
            "id": pid, "name": "演示插件 " + pid, "version": version, "arch": "all",
            "description": "由接口测试创建的演示插件", "publisher": publisher,
            "type": plugin_type, "category": category, "tags": ["demo"],
            "keywords": ["demo"], "license": "MIT", "host_min": "1.6.220",
            "default_enabled": False, "changelog": "首个版本",
        },
        "requirements": {
            "background": "设备需要演示能力", "goal": "提供演示读取与写入能力",
            "users": "设备管理员", "inputs": "limit 参数", "outputs": "items 列表",
            "acceptance": "构建、lint、调用与页面卡片检查通过", "constraints": "无特权",
            "non_goals": "不做持久化",
        },
        "capabilities": caps or {"root_call": False, "background": False,
                                 "persist_data": False, "stream": False},
        "ops": ops if ops is not None else [op("list_items"), op("do_thing", True, "执行写入")],
        "ui": {
            "title": "演示页面", "category": "工具", "order": 100,
            "cards": cards if cards is not None else [
                {"id": "summary", "type": "kv", "title": "概览", "load": "list_items",
                 "columns": 2, "items": [{"label": "名称", "key": "name"}]},
                {"id": "form1", "type": "form", "title": "执行操作", "submit": "do_thing",
                 "submit_text": "执行", "fields": [
                     {"key": "limit", "label": "条数", "type": "number", "required": False}]},
            ],
        },
        "verification": {
            "notes": "本机编译并调用",
            "scenarios": [{"name": "读取条目", "expected": "返回 items", "steps": ["安装插件", "调用 list_items"]}],
        },
    }

EXPECTED_FILES = [
    "AGENTS.md", "README.md",
    "docs/01-requirements.md", "docs/02-functional-model.md",
    "docs/03-design.md", "docs/04-verification.md",
    "spec/plugin-model.json",
    "plugins/{kind}/{id}/plugin.json", "plugins/{kind}/{id}/README.md",
    "plugins/{kind}/{id}/{id}.cpp",
    "scripts/apply-to-libhv.sh", "scripts/verify.sh",
]

def main():
    if not RELAY:
        print("missing rtunnel-relay binary")
        return 1
    os.makedirs(LOG, exist_ok=True)
    for n in ("admin.db", "admin.db-wal", "admin.db-shm"):
        try:
            os.remove(os.path.join(LOG, n))
        except OSError:
            pass
    files = os.path.join(LOG, "files")
    if os.path.isdir(files):
        shutil.rmtree(files)
    os.makedirs(files, exist_ok=True)
    model = ThreadingHTTPServer(("127.0.0.1", 0), FakeModel)
    model_port = model.server_address[1]
    threading.Thread(target=model.serve_forever, daemon=True).start()
    logf = open(os.path.join(LOG, "relay.log"), "w")
    proc = subprocess.Popen(
        [RELAY, "--host", "127.0.0.1", "--port", str(RLY),
         "--admin", "127.0.0.1:%d" % PORT, "--admin-token", "admintok",
         "--admin-db", os.path.join(LOG, "admin.db"), "--admin-file-dir", files],
        stdout=logf, stderr=subprocess.STDOUT)
    try:
        wait_http(BASE)
        adm = Session(BASE)
        r = adm.req("POST", "/api/v1/setup", {"token": "admintok", "username": "root", "password": "rootpass1"})
        check("setup", r.status in (200, 403, 400), (r.status, r.body[:200]))
        r = adm.req("POST", "/api/v1/login", {"username": "root", "password": "rootpass1"})
        check("admin login", r.status == 200, (r.status, r.body[:200]))
        r = adm.req("POST", "/api/v1/admin-tokens", {"name": "root-api"})
        atk_root = r.json.get("token", "") if r.json else ""
        check("root atk created", atk_root.startswith("atk-"), r.body[:200])

        for uname, role in (("dev1", "developer"), ("dev2", "developer"), ("viewer1", "viewer")):
            r = adm.req("POST", "/api/v1/users",
                        {"username": uname, "password": "devpass1", "role": role})
            check("create user " + uname, r.status == 200, (r.status, r.body[:200]))
        s1, s2, sv = Session(BASE), Session(BASE), Session(BASE)
        for s, uname in ((s1, "dev1"), (s2, "dev2"), (sv, "viewer1")):
            r = s.req("POST", "/api/v1/login", {"username": uname, "password": "devpass1"})
            check("login " + uname, r.status == 200, (r.status, r.body[:200]))

        # 字典：动态取启用的类型与分类，避免硬编码种子
        r = adm.req("GET", "/api/v1/plugin-taxonomy", headers=bearer(atk_root))
        tax = r.json or {}
        types = [t.get("key") for t in tax.get("types", []) if t.get("enabled", True) and t.get("key")]
        cats = [(c.get("key"), c.get("type_key")) for c in tax.get("categories", [])
                if c.get("enabled", True) and c.get("key")]
        check("taxonomy has enabled types", len(types) >= 1, str(tax)[:200])
        ptype = types[0]
        cat = next((c for c, t in cats if t == ptype), cats[0][0] if cats else "other")
        mismatch_cat = next((c for c, t in cats if t != ptype), None) or "__bad__"
        STATE["ptype"], STATE["cat"] = ptype, cat

        # 1) hosts（三宿主目录 + 卡片类型 + 限制）
        r = adm.req("GET", "/api/v1/plugin-ide/hosts", headers=bearer(atk_root))
        data = (r.json or {}).get("data", {})
        hosts = data.get("hosts", [])
        kinds = [h.get("kind") for h in hosts]
        check("hosts 200", r.status == 200 and r.json.get("ok") is True, (r.status, r.body[:200]))
        check("hosts has 3 kinds", kinds == ["agent", "relay", "client"], str(kinds))
        h0 = hosts[0] if hosts else {}
        for f in ("name", "host", "source_dir", "artifact", "plugin_dir", "data_dir",
                  "install", "call", "permissions", "publish", "abilities", "defaults", "notes"):
            check("host has " + f, f in h0 and h0[f] not in (None, ""), str(h0.get(f)))
        ab = h0.get("abilities", {})
        check("agent abilities root_call+stream true", ab.get("root_call") is True and ab.get("stream") is True, str(ab))
        ab_r = next((h.get("abilities", {}) for h in hosts if h.get("kind") == "relay"), {})
        ab_c = next((h.get("abilities", {}) for h in hosts if h.get("kind") == "client"), {})
        check("relay/client no root_call/stream", ab_r.get("root_call") is False and ab_r.get("stream") is False and
              ab_c.get("root_call") is False and ab_c.get("stream") is False, str(ab_r) + str(ab_c))
        cards = [c.get("type") for c in data.get("cards", [])]
        check("card types 7", set(cards) == {"kv", "form", "table", "text", "actions", "fs", "console"}, str(cards))
        lim = data.get("limits", {})
        check("limits", lim.get("ops_max") == 20 and lim.get("cards_max") == 20, str(lim))
        r = sv.req("GET", "/api/v1/plugin-ide/hosts")
        check("viewer can read hosts", r.status == 200, (r.status, r.body[:160]))
        r = Session(BASE).req("GET", "/api/v1/plugin-ide/hosts")
        check("anonymous denied hosts", r.status in (401, 403), (r.status, r.body[:160]))

        # 2) analyze 成功
        spec = mk_spec(plugin_type=ptype, category=cat)
        r = s1.req("POST", "/api/v1/plugin-ide/analyze", {"spec": spec})
        aj = r.json or {}
        ad = aj.get("data", {})
        check("analyze 200", r.status == 200 and aj.get("ok") is True, (r.status, r.body[:300]))
        an = ad.get("analysis", {})
        summ = an.get("summary", {})
        check("analysis summary", summ.get("plugin_id") == "demo-hello" and summ.get("kind") == "agent" and
              summ.get("ops_count") == 2 and summ.get("cards_count") == 2, str(summ))
        check("risk medium for write op", summ.get("risk") == "medium", str(summ.get("risk")))
        check("no warnings for complete spec", an.get("warnings") == [], str(an.get("warnings")))
        fl = ad.get("files", [])
        paths = [f.get("path") for f in fl]
        dot = "demo-hello"
        exp = [p.format(kind="agent", id=dot) for p in EXPECTED_FILES]
        check("generated 12 files", len(paths) == 12 and all(("demo-hello/" + e) in paths for e in exp),
              str(paths))
        req_file = next((f for f in fl if f["path"].endswith("docs/01-requirements.md")), {})
        check("requirements doc rendered", "设备需要演示能力" in req_file.get("content", "") and
              "提供演示读取与写入能力" in req_file.get("content", ""), req_file.get("content", "")[:200])
        cpp_file = next((f for f in fl if f["path"].endswith("demo-hello.cpp")), {})
        cpp = cpp_file.get("content", "")
        check("cpp uses ABI3 macros", "RT_PLUGIN_INVOKE(runPlugin" in cpp and "rt_plugin_entry" in cpp and
              "list_items" in cpp, cpp[:200])
        check("cpp not includes libhv", "#include <hv/" not in cpp and "hv/" not in cpp, cpp[:200])
        apply_sh = next((f for f in fl if f["path"].endswith("scripts/apply-to-libhv.sh")), {})
        ver_sh = next((f for f in fl if f["path"].endswith("scripts/verify.sh")), {})
        check("scripts executable mode 0755", apply_sh.get("mode") == 0o755 and ver_sh.get("mode") == 0o755,
              str((apply_sh.get("mode"), ver_sh.get("mode"))))
        model_file = next((f for f in fl if f["path"].endswith("spec/plugin-model.json")), {})
        try:
            mj = json.loads(model_file.get("content", ""))
        except Exception:
            mj = {}
        check("plugin-model.json valid", mj.get("kind") == "agent" and
              (mj.get("plugin") or {}).get("id") == "demo-hello", str(mj)[:200])
        old_nav = (mj.get("ui") or {}).get("nav") or []
        check("old ui.cards normalizes to single nav tab",
              len(old_nav) == 1 and old_nav[0].get("id") == "main" and old_nav[0].get("label") == "功能" and
              len(old_nav[0].get("cards") or []) == 2, str(old_nav)[:240])

        # 2.1) 扩展卡片：多页签 ui.nav、表格行选择/列扩展、fs/console、实现源码覆盖
        SRC = ('#include "rt_plugin.h"\nextern "C" int rt_plugin_entry(const rt_plugin_api* a) { return 0; }\n'
               'RT_PLUGIN_INVOKE(runPlugin, "demo 插件执行失败")\n')
        ext = mk_spec(plugin_type=ptype, category=cat)
        ext["ui"] = {
            "title": "存储", "category": "快照", "order": 90,
            "nav": [
                {"id": "files", "label": "文件", "cards": [
                    {"id": "storage-mounts", "type": "table", "title": "挂载点",
                     "load": "list_items", "data_path": "items", "refresh_ms": 15000,
                     "empty": "没有挂载点", "select": "single", "select_key": "mount",
                     "auto_select": True, "hide_empty_columns": True, "filter": "select",
                     "search": {"placeholder": "筛选"}, "facets": [{"key": "fstype", "label": "类型"}],
                     "actions": [{"label": "刷新", "op": "list_items", "danger": False}],
                     "columns": [
                         {"key": "mount", "label": "挂载点", "format": "mono", "min_width": 160,
                          "width": 200, "warn_at": 80, "danger_at": 90, "align": "right",
                          "sortable": True, "phone_hide": True, "phone_width": 120, "filler": True},
                         {"key": "use_pct", "label": "使用率", "format": "progress", "warn_at": 85,
                          "danger_at": 95, "sortable": True},
                     ]},
                    {"id": "storage-files", "type": "fs", "title": "文件管理",
                     "sub": "点击挂载点切换", "path_from_sel": "mount", "span": 2},
                ]},
                {"id": "diag", "label": "诊断", "cards": [
                    {"id": "diag-console", "type": "console", "title": "诊断控制台",
                     "load": "list_items", "submit": "do_thing", "submit_text": "执行",
                     "result_path": "items", "result_title": "输出", "empty": "暂无输出",
                     "fields": [{"key": "limit", "label": "条数", "type": "number"}],
                     "presets": [{"label": "前 10 条", "params": {"limit": 10}},
                                 {"label": "默认", "set": {"limit": 20}}]},
                    {"id": "summary", "type": "kv", "title": "概览", "load": "list_items",
                     "label_width": 120, "items": [{"label": "条目", "key": "total"}]},
                    {"id": "form1", "type": "form", "title": "执行", "submit": "do_thing",
                     "display": "drawer", "trigger": "执行写入", "columns": 2,
                     "fields": [{"key": "limit", "label": "条数", "type": "number", "required": False}]},
                    {"id": "act1", "type": "actions", "title": "操作",
                     "items": [{"label": "写入", "op": "do_thing", "confirm": "确认执行？",
                                "success": "已执行"}]},
                ]},
            ],
        }
        ext["source"] = SRC
        r = s1.req("POST", "/api/v1/plugin-ide/analyze", {"spec": ext})
        ej = r.json or {}
        ed = ej.get("data", {})
        e_spec = ed.get("spec", {})
        e_nav = (e_spec.get("ui") or {}).get("nav") or []
        e_files = ed.get("files", [])
        e_cpp = next((f.get("content", "") for f in e_files if f["path"].endswith("demo-hello.cpp")), "")
        e_model = next((json.loads(f.get("content", "{}")) for f in e_files
                        if f["path"].endswith("spec/plugin-model.json")), {})
        e_cards = (e_model.get("ui") or {}).get("cards") or []
        e_tbl = next((c for c in e_cards if c.get("id") == "storage-mounts"), {})
        e_fs = next((c for c in e_cards if c.get("id") == "storage-files"), {})
        e_con = next((c for c in e_cards if c.get("id") == "diag-console"), {})
        e_col0 = (e_tbl.get("columns") or [{}])[0]
        check("analyze extended cards 200", r.status == 200 and ej.get("ok") is True, (r.status, r.body[:240]))
        check("ui.nav two tabs normalized",
              [(t.get("id"), t.get("label")) for t in e_nav] == [("files", "文件"), ("diag", "诊断")] and
              len((e_model.get("ui") or {}).get("nav") or []) == 2 and len(e_cards) == 6,
              str(e_nav)[:240])
        check("table selection and extras normalized",
              e_tbl.get("select") == "single" and e_tbl.get("select_key") == "mount" and
              e_tbl.get("auto_select") is True and e_tbl.get("hide_empty_columns") is True and
              e_tbl.get("empty") == "没有挂载点" and e_tbl.get("filter") == "select" and
              isinstance(e_tbl.get("search"), dict) and len(e_tbl.get("facets") or []) == 1 and
              len(e_tbl.get("actions") or []) == 1, str(e_tbl)[:320])
        check("table column extras normalized",
              e_col0.get("min_width") == 160 and e_col0.get("width") == 200 and
              e_col0.get("warn_at") == 80 and e_col0.get("danger_at") == 90 and
              e_col0.get("align") == "right" and e_col0.get("sortable") is True and
              e_col0.get("phone_hide") is True and e_col0.get("phone_width") == 120 and
              e_col0.get("filler") is True, str(e_col0)[:280])
        check("fs card normalized", e_fs.get("type") == "fs" and e_fs.get("path_from_sel") == "mount" and
              e_fs.get("span") == 2, str(e_fs)[:240])
        check("console card normalized", e_con.get("type") == "console" and e_con.get("load") == "list_items" and
              e_con.get("submit") == "do_thing" and e_con.get("result_path") == "items" and
              e_con.get("result_title") == "输出" and len(e_con.get("fields") or []) == 1 and
              len(e_con.get("presets") or []) == 2 and e_con.get("empty") == "暂无输出", str(e_con)[:320])
        check("source overrides generated cpp", e_cpp == SRC and e_spec.get("source") == SRC,
              (len(e_cpp), len(SRC)))

        # fs path_from_sel 对象形式 + source 校验 + 多页签/console 校验失败
        ext_obj = mk_spec(plugin_type=ptype, category=cat)
        ext_obj["ui"] = {"title": "x", "nav": [{"id": "main", "label": "功能", "cards": [
            {"id": "fs1", "type": "fs", "title": "文件", "path_from_sel": {"field": "mount"}}]}]}
        rr = s1.req("POST", "/api/v1/plugin-ide/analyze", {"spec": ext_obj})
        fs_norm = (((((rr.json or {}).get("data") or {}).get("spec") or {}).get("ui") or {})
                   .get("nav") or [{}])[0].get("cards", [{}])[0]
        check("fs path_from_sel object normalized", rr.status == 200 and
              fs_norm.get("path_from_sel") == {"field": "mount"}, (rr.status, str(fs_norm)[:200]))

        def bad_spec(name, mutate, substr=""):
            sp = mk_spec(plugin_type=ptype, category=cat)
            mutate(sp)
            rr = s1.req("POST", "/api/v1/plugin-ide/analyze", {"spec": sp})
            ok = rr.status == 400 and bool((rr.json or {}).get("error"))
            if substr:
                ok = ok and substr in (rr.body or "")
            check(name, ok, (rr.status, rr.body[:200]))
        bad_spec("reject source missing entry", lambda x: x.update({"source": "int rt_plugin_invoke(){}"}),
                 "rt_plugin_entry")
        bad_spec("reject source missing invoke", lambda x: x.update({"source": "int rt_plugin_entry(){}"}),
                 "rt_plugin_invoke")
        bad_spec("reject source non-string", lambda x: x.update({"source": 123}), "source")
        bad_spec("reject table bad select",
                 lambda x: x["ui"]["cards"].append({"id": "t1", "type": "table", "title": "表",
                                                    "load": "list_items", "select": "many",
                                                    "columns": [{"key": "a", "label": "A"}]}),
                 "select")
        bad_spec("reject console without load/submit",
                 lambda x: x["ui"]["cards"].append({"id": "c1", "type": "console", "title": "控制台"}),
                 "load 或 submit")
        bad_spec("reject duplicate nav id",
                 lambda x: x["ui"].update({"nav": [
                     {"id": "main", "label": "A", "cards": x["ui"]["cards"][:1]},
                     {"id": "main", "label": "B", "cards": x["ui"]["cards"][1:2]}]}), "页签 id 重复")
        bad_spec("reject nav over 8 tabs",
                 lambda x: x["ui"].update({"nav": [
                     {"id": "t%d" % i, "label": "T%d" % i,
                      "cards": [x["ui"]["cards"][0]] if i == 0 else []} for i in range(9)]}),
                 "最多 8 个")

        # 3) analyze 校验失败与警告
        def bad(name, mutate, substr=""):
            sp = mk_spec(plugin_type=ptype, category=cat)
            mutate(sp)
            rr = s1.req("POST", "/api/v1/plugin-ide/analyze", {"spec": sp})
            ok = rr.status == 400 and bool((rr.json or {}).get("error"))
            if substr:
                ok = ok and substr in (rr.body or "")
            check(name, ok, (rr.status, rr.body[:200]))
        bad("reject invalid kind", lambda x: x.update({"kind": "desktop"}))
        bad("reject empty ops", lambda x: x.update({"ops": []}))
        bad("reject invalid op name", lambda x: x["ops"][0].update({"name": "Bad-Name"}))
        bad("reject duplicate op", lambda x: x["ops"][1].update({"name": "list_items"}))
        bad("reject invalid arch", lambda x: x["plugin"].update({"arch": "mips"}))
        bad("reject invalid id", lambda x: x["plugin"].update({"id": "A"}))
        bad("reject type/category mismatch",
            lambda x: x["plugin"].update({"type": ptype, "category": mismatch_cat}))
        bad("reject empty cards", lambda x: x["ui"].update({"cards": []}))
        bad("reject duplicate card id", lambda x: x["ui"]["cards"][1].update({"id": "summary"}))
        bad("reject card unknown load op", lambda x: x["ui"]["cards"][0].update({"load": "nope"}))
        bad("reject invalid card type", lambda x: x["ui"]["cards"][0].update({"type": "chart"}))
        bad("reject bad refresh_ms", lambda x: x["ui"]["cards"][0].update({"refresh_ms": 500}))

        def warn(name, mutate, substr):
            sp = mk_spec(plugin_type=ptype, category=cat)
            mutate(sp)
            rr = s1.req("POST", "/api/v1/plugin-ide/analyze", {"spec": sp})
            ws = ((rr.json or {}).get("data") or {}).get("analysis", {}).get("warnings", [])
            check(name, rr.status == 200 and any(substr in w for w in ws), str(ws))
        warn("warn write op unbound", lambda x: x["ui"]["cards"].pop(1), "没有绑定到 form/actions")
        sp_off = mk_spec(plugin_type=ptype, category=cat, publisher="official")
        rr = s1.req("POST", "/api/v1/plugin-ide/analyze", {"spec": sp_off})
        ws = ((rr.json or {}).get("data") or {}).get("analysis", {}).get("warnings", [])
        check("warn official publisher", rr.status == 200 and any("official" in w for w in ws), str(ws))
        sp_rs = mk_spec(kind="relay", plugin_type=ptype, category=cat,
                        caps={"root_call": True, "stream": True, "background": False, "persist_data": False})
        rr = s1.req("POST", "/api/v1/plugin-ide/analyze", {"spec": sp_rs})
        ws = ((rr.json or {}).get("data") or {}).get("analysis", {}).get("warnings", [])
        check("warn non-agent root/stream caps",
              rr.status == 200 and any("root_call" in w for w in ws) and any("流式" in w for w in ws), str(ws))
        check("relay risk high for root_call",
              ((rr.json or {}).get("data") or {}).get("analysis", {}).get("summary", {}).get("risk") == "high",
              str(((rr.json or {}).get("data") or {}).get("analysis", {}).get("summary")))

        # 坏 JSON body 不崩溃
        status, _, raw = sv.raw("POST", "/api/v1/plugin-ide/analyze", b"{bad json",
                                {"Content-Type": "application/json"})
        check("malformed JSON handled", status in (400, 422), (status, raw[:160]))
        r = sv.req("GET", "/api/v1/plugin-ide/hosts")
        check("relay alive after bad JSON", r.status == 200, r.status)

        # 4) 创建项目 + 权限
        r = sv.req("POST", "/api/v1/plugin-ide/projects", {"project_name": "viewer 项目", "spec": spec})
        check("viewer cannot create project", r.status == 403, (r.status, r.body[:160]))
        r = s1.req("POST", "/api/v1/plugin-ide/projects",
                   {"project_name": "", "spec": mk_spec(plugin_type=ptype, category=cat)})
        cj = r.json or {}
        cd = cj.get("data", {})
        pid = cd.get("id")
        check("dev1 create project", r.status == 200 and isinstance(pid, int) and pid > 0 and
              cd.get("plugin_id") == "demo-hello", (r.status, r.body[:300]))
        r = s1.req("POST", "/api/v1/plugin-ide/projects", {"spec": mk_spec(plugin_type=ptype, category=cat,
                                                                           pid="BadId")})
        check("create invalid spec rejected", r.status == 400, (r.status, r.body[:160]))

        # 额外创建 10 个项目用于分页（共 11 个属于 dev1）
        for i in range(10):
            sp = mk_spec(pid="demo-p%02d" % i, plugin_type=ptype, category=cat,
                         kind=("relay" if i < 3 else "agent"))
            s1.req("POST", "/api/v1/plugin-ide/projects", {"project_name": "分页项目 %02d" % i, "spec": sp})
        r = s2.req("POST", "/api/v1/plugin-ide/projects",
                   {"project_name": "dev2 项目", "spec": mk_spec(pid="dev2-demo", plugin_type=ptype, category=cat)})
        d2pid = ((r.json or {}).get("data") or {}).get("id")
        check("dev2 create project", r.status == 200 and d2pid, (r.status, r.body[:200]))

        # 5) 列表/分页/过滤/owner 隔离
        r = s1.req("GET", "/api/v1/plugin-ide/projects")
        ld = (r.json or {}).get("data", {})
        check("list default page_size 10", r.status == 200 and len(ld.get("items", [])) == 10 and
              ld.get("total") == 11 and ld.get("page") == 1 and ld.get("page_size") == 10,
              (r.status, len(ld.get("items", [])), ld.get("total"), r.body[:200]))
        r = s1.req("GET", "/api/v1/plugin-ide/projects?page=2&page_size=10")
        ld2 = (r.json or {}).get("data", {})
        check("list page 2 has 1", len(ld2.get("items", [])) == 1 and ld2.get("total") == 11,
              (len(ld2.get("items", [])), ld2.get("total")))
        r = s1.req("GET", "/api/v1/plugin-ide/projects?kind=relay")
        ld3 = (r.json or {}).get("data", {})
        check("list kind filter", r.status == 200 and len(ld3.get("items", [])) == 3 and
              all(i.get("kind") == "relay" for i in ld3.get("items", [])), str(ld3)[:200])
        import urllib.parse
        r = s1.req("GET", "/api/v1/plugin-ide/projects?q=" + urllib.parse.quote("分页项目 0"))
        ld4 = (r.json or {}).get("data", {})
        check("list q filter", r.status == 200 and ld4.get("total", 0) >= 1 and
              all("分页项目 0" in i.get("project_name", "") for i in ld4.get("items", [])), str(ld4)[:200])
        r = s1.req("GET", "/api/v1/plugin-ide/projects")
        ids1 = {i.get("id") for i in ((r.json or {}).get("data") or {}).get("items", [])}
        r2 = s2.req("GET", "/api/v1/plugin-ide/projects")
        ld_s2 = (r2.json or {}).get("data", {})
        check("dev2 sees only own project", r2.status == 200 and ld_s2.get("total") == 1 and
              [i.get("plugin_id") for i in ld_s2.get("items", [])] == ["dev2-demo"], str(ld_s2)[:200])
        r = adm.req("GET", "/api/v1/plugin-ide/projects?page_size=100", headers=bearer(atk_root))
        check("admin sees all projects", r.status == 200 and
              ((r.json or {}).get("data") or {}).get("total", 0) == 12, r.body[:200])

        # 6) 详情/修改/越权
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d" % pid)
        gd = (r.json or {}).get("data", {})
        check("get project detail", r.status == 200 and gd.get("id") == pid and
              gd.get("owner_username") == "dev1" and gd.get("spec", {}).get("kind") == "agent" and
              len(gd.get("files", [])) == 12 and "analysis" in gd, (r.status, r.body[:200]))
        r = s2.req("GET", "/api/v1/plugin-ide/projects/%d" % pid)
        check("dev2 cannot get dev1 project", r.status == 403, (r.status, r.body[:160]))
        r = adm.req("GET", "/api/v1/plugin-ide/projects/%d" % pid, headers=bearer(atk_root))
        check("admin can get project", r.status == 200, (r.status, r.body[:160]))
        r = s1.req("GET", "/api/v1/plugin-ide/projects/999999")
        check("missing project 404", r.status == 404, (r.status, r.body[:160]))

        new_spec = mk_spec(pid="demo-hello", plugin_type=ptype, category=cat)
        new_spec["plugin"]["description"] = "更新后的描述"
        r = s1.req("PATCH", "/api/v1/plugin-ide/projects/%d" % pid,
                   {"project_name": "我的演示插件", "spec": new_spec})
        check("dev1 patch project", r.status == 200 and
              ((r.json or {}).get("data") or {}).get("project_name") == "我的演示插件", (r.status, r.body[:200]))
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d" % pid)
        gd2 = (r.json or {}).get("data", {})
        check("patch persisted", gd2.get("project_name") == "我的演示插件" and
              gd2.get("spec", {}).get("plugin", {}).get("description") == "更新后的描述", str(gd2)[:200])
        r = s2.req("PATCH", "/api/v1/plugin-ide/projects/%d" % pid, {"project_name": "hack", "spec": new_spec})
        check("dev2 cannot patch dev1 project", r.status == 403, (r.status, r.body[:160]))
        r = s1.req("PATCH", "/api/v1/plugin-ide/projects/%d" % pid, {"project_name": "仅改名"})
        check("patch without spec keeps stored spec", r.status == 200 and
              ((r.json or {}).get("data") or {}).get("project_name") == "仅改名", (r.status, r.body[:200]))
        bad_sp = mk_spec(plugin_type=ptype, category=cat)
        bad_sp["ops"] = []
        r = s1.req("PATCH", "/api/v1/plugin-ide/projects/%d" % pid, {"project_name": "x", "spec": bad_sp})
        check("patch invalid spec 400", r.status == 400, (r.status, r.body[:160]))
        r = adm.req("PATCH", "/api/v1/plugin-ide/projects/%d" % pid, {"project_name": "管理员改名"},
                    headers=bearer(atk_root))
        check("admin can patch any project", r.status == 200, (r.status, r.body[:160]))

        # 7) 下载包
        st, hdr, body = s1.raw("GET", "/api/v1/plugin-ide/projects/%d/download" % pid)
        lh = {k.lower(): v for k, v in hdr.items()}
        check("download 200", st == 200, (st, body[:120]))
        check("download content-type gzip", lh.get("content-type", "").startswith("application/gzip"),
              str(lh.get("content-type")))
        cdh = lh.get("content-disposition", "")
        check("download disposition filename",
              "attachment" in cdh and "demo-hello-plugin-ide-0.1.0.tar.gz" in cdh, cdh)
        sha = hashlib.sha256(body).hexdigest()
        check("download sha256 header matches", lh.get("x-package-sha256") == sha,
              (lh.get("x-package-sha256"), sha))
        check("download cache-control no-store", lh.get("cache-control") == "no-store", lh.get("cache-control"))
        names, modes = [], {}
        try:
            with tarfile.open(fileobj=io.BytesIO(body), mode="r:gz") as tf:
                for m in tf.getmembers():
                    if m.isfile():
                        names.append(m.name)
                        modes[m.name] = m.mode & 0o777
        except Exception as e:
            check("download tar readable", False, str(e))
        check("all entries under demo-hello/", names and all(n.startswith("demo-hello/") for n in names), str(names))
        exp2 = ["demo-hello/" + p.format(kind="agent", id="demo-hello") for p in EXPECTED_FILES]
        check("tar has 12 expected files", len(names) == 12 and all(e in names for e in exp2), str(names))
        check("tar scripts mode 0755",
              modes.get("demo-hello/scripts/apply-to-libhv.sh") == 0o755 and
              modes.get("demo-hello/scripts/verify.sh") == 0o755, str(modes))
        r = s2.raw("GET", "/api/v1/plugin-ide/projects/%d/download" % pid)
        check("dev2 cannot download dev1 project", r[0] == 403, (r[0], r[2][:160]))
        st2, _, _ = s1.raw("GET", "/api/v1/plugin-ide/projects/999999/download")
        check("download missing 404", st2 == 404, st2)

        # 8) 删除 + 越权
        r = s2.req("DELETE", "/api/v1/plugin-ide/projects/%d" % pid)
        check("dev2 cannot delete dev1 project", r.status == 403, (r.status, r.body[:160]))
        r = sv.req("DELETE", "/api/v1/plugin-ide/projects/%d" % pid)
        check("viewer cannot delete", r.status == 403, (r.status, r.body[:160]))
        r = s1.req("DELETE", "/api/v1/plugin-ide/projects/%d" % pid)
        check("dev1 delete own project", r.status == 200 and
              ((r.json or {}).get("data") or {}).get("id") == pid, (r.status, r.body[:160]))
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d" % pid)
        check("deleted project 404", r.status == 404, (r.status, r.body[:160]))
        r = s1.req("DELETE", "/api/v1/plugin-ide/projects/%d" % pid)
        check("delete missing 404", r.status == 404, (r.status, r.body[:160]))

        # 8.5) AI 辅助：权限、缺模型、校验重试、refine、上游错误
        CALLS.clear()
        r = s1.req("POST", "/api/v1/plugin-ide/ai", {"mode": "generate", "intent": "正常日志插件"})
        check("AI no ai.chat -> 403", r.status == 403 and "ai.chat" in (r.body or ""), (r.status, r.body[:200]))
        r = adm.req("POST", "/api/v1/plugin-ide/ai", {"mode": "generate", "intent": "正常日志插件"},
                    headers=bearer(atk_root))
        check("AI unconfigured -> 503", r.status == 503 and bool((r.json or {}).get("error")),
              (r.status, r.body[:200]))
        r = adm.req("PUT", "/api/v1/ai/config", {
            "provider": "custom", "endpoint": "http://127.0.0.1:%d/v1" % model_port, "model": "fake-model",
        }, headers=bearer(atk_root))
        check("AI config saved", r.status == 200, (r.status, r.body[:200]))
        r = adm.req("PUT", "/api/v1/ai/key", {"key": "sk-ide-test-123456"}, headers=bearer(atk_root))
        check("AI key saved", r.status == 200, (r.status, r.body[:200]))

        def ai_call(body):
            return adm.req("POST", "/api/v1/plugin-ide/ai", body, headers=bearer(atk_root))
        r = ai_call({"mode": "generate"})
        check("AI generate missing intent 400", r.status == 400, (r.status, r.body[:160]))
        r = ai_call({"mode": "refine", "intent": "优化"})
        check("AI refine missing spec 400", r.status == 400, (r.status, r.body[:160]))
        r = ai_call({"mode": "magic", "intent": "x"})
        check("AI invalid mode 400", r.status == 400, (r.status, r.body[:160]))

        CALLS.clear()
        r = ai_call({"mode": "generate", "intent": "正常日志插件", "kind": "agent"})
        aj = r.json or {}
        adata = aj.get("data", {})
        check("AI generate 200", r.status == 200 and aj.get("ok") is True and aj.get("model") == "fake-model",
              (r.status, r.body[:300]))
        check("AI generate normalized spec", adata.get("mode") == "generate" and
              (adata.get("spec") or {}).get("plugin", {}).get("id") == "ai-log-viewer" and
              (adata.get("spec") or {}).get("plugin", {}).get("publisher") == "official",
              str((adata.get("spec") or {}).get("plugin", {}))[:200])
        check("AI generate warns publisher default",
              any("publisher" in w for w in (adata.get("analysis") or {}).get("warnings", [])),
              str((adata.get("analysis") or {}).get("warnings", []))[:200])
        check("AI generate has analysis/summary/notes", isinstance(adata.get("analysis"), dict) and
              bool(adata.get("summary")) and isinstance(adata.get("notes"), list) and
              len(adata.get("notes", [])) >= 1, str(adata)[:300])
        ok_call = CALLS[-1] if CALLS else {}
        ok_user = next((m.get("content", "") for m in ok_call.get("messages", []) if m.get("role") == "user"), "")
        try:
            ok_payload = json.loads(ok_user)
        except Exception:
            ok_payload = {}
        check("AI prompt sends taxonomy/hosts/limits",
              ok_call.get("max_tokens") == 6144 and
              isinstance(ok_payload.get("taxonomy"), dict) and
              len(ok_payload.get("taxonomy", {}).get("types", [])) >= 1 and
              len(ok_payload.get("hosts", [])) == 3 and "limits" in ok_payload, str(ok_payload)[:300])
        sys_msg = next((m.get("content", "") for m in ok_call.get("messages", []) if m.get("role") == "system"), "")
        check("AI system prompt requires spec json", "summary" in sys_msg and "notes" in sys_msg and "spec" in sys_msg,
              sys_msg[:120])
        check("AI system prompt includes fs/console and table extensions",
              "fs" in sys_msg and "console" in sys_msg and "path_from_sel" in sys_msg and
              "select_key" in sys_msg and "warn_at" in sys_msg, sys_msg[:200])

        # refine：带上 current_spec，保留原 id，kind_hint 取 current.kind
        cur_spec = mk_spec(pid="my-draft", kind="relay", plugin_type=ptype, category=cat)
        cur_spec["source"] = SRC
        CALLS.clear()
        r = ai_call({"mode": "refine", "intent": "补充界面说明", "spec": cur_spec})
        aj = r.json or {}
        adata = aj.get("data", {})
        check("AI refine 200 keeps id", r.status == 200 and adata.get("mode") == "refine" and
              (adata.get("spec") or {}).get("plugin", {}).get("id") == "my-draft" and
              (adata.get("spec") or {}).get("kind") == "relay", (r.status, r.body[:300]))
        check("AI refine preserves current source when model omits it",
              (adata.get("spec") or {}).get("source") == SRC,
              str((adata.get("spec") or {}).get("source", ""))[:120])
        rf_call = CALLS[-1] if CALLS else {}
        rf_user = next((m.get("content", "") for m in rf_call.get("messages", []) if m.get("role") == "user"), "")
        try:
            rf_payload = json.loads(rf_user)
        except Exception:
            rf_payload = {}
        check("AI refine payload has current_spec/kind_hint",
              rf_payload.get("mode") == "refine" and rf_payload.get("kind_hint") == "relay" and
              (rf_payload.get("current_spec") or {}).get("plugin", {}).get("id") == "my-draft",
              str(rf_payload)[:200])

        # 首轮非法 → 带校验原因重试一次 → 成功
        CALLS.clear()
        r = ai_call({"mode": "generate", "intent": "先坏后好"})
        check("AI retry after invalid spec succeeds", r.status == 200 and len(CALLS) == 2 and
              "未通过插件 IDE 校验" in (CALLS[-1].get("messages", [{}])[-1].get("content", "")),
              (r.status, len(CALLS), r.body[:200]))

        # 两次都非法 / 始终无 JSON → 422
        CALLS.clear()
        r = ai_call({"mode": "generate", "intent": "一直坏"})
        check("AI invalid twice -> 422", r.status == 422 and "未通过校验" in (r.body or "") and len(CALLS) == 2,
              (r.status, len(CALLS), r.body[:200]))
        CALLS.clear()
        r = ai_call({"mode": "generate", "intent": "一直无JSON"})
        check("AI no json twice -> 422", r.status == 422 and len(CALLS) == 2, (r.status, len(CALLS), r.body[:200]))

        # 上游错误 → 502 且文案可读；恢复模型
        r = adm.req("PUT", "/api/v1/ai/config", {"model": "fail-model"}, headers=bearer(atk_root))
        check("AI switch fail model", r.status == 200, (r.status, r.body[:160]))
        r = ai_call({"mode": "generate", "intent": "正常日志插件"})
        check("AI upstream error -> 502", r.status == 502 and bool((r.json or {}).get("error")),
              (r.status, r.body[:200]))
        adm.req("PUT", "/api/v1/ai/config", {"model": "fake-model"}, headers=bearer(atk_root))

        # 8.5.1) CLI provider：子进程执行 + 提示词/输出解析
        cli_dir = os.path.join(LOG, "cli")
        os.makedirs(cli_dir, exist_ok=True)
        cli_args_file = os.path.join(cli_dir, "args.txt")
        cli_payload_file = os.path.join(cli_dir, "payload.json")
        cli_path = os.path.join(cli_dir, "fake-cli.py")
        cli_payload = {
            "summary": "CLI 生成日志插件方案",
            "notes": ["来自 fake CLI 子进程"],
            "spec": mk_spec(pid="cli-log-viewer", kind="agent", plugin_type=ptype, category=cat),
        }
        with open(cli_payload_file, "w") as f:
            f.write(json.dumps(cli_payload, ensure_ascii=False))
        with open(cli_path, "w") as f:
            f.write("#!/usr/bin/env python3\n"
                    "import sys\n"
                    "with open(%r, 'w') as f:\n"
                    "    f.write('\\n'.join(sys.argv[1:]))\n"
                    "with open(%r) as f:\n"
                    "    print(f.read())\n" % (cli_args_file, cli_payload_file))
        os.chmod(cli_path, 0o755)
        # CLI 不需要 API Key：先清掉密钥，配置仍需 ready
        r = adm.req("DELETE", "/api/v1/ai/key", headers=bearer(atk_root))
        check("CLI clear key", r.status == 200, (r.status, r.body[:160]))
        r = adm.req("PUT", "/api/v1/ai/config", {"provider": "cli", "endpoint": cli_path, "model": ""},
                    headers=bearer(atk_root))
        cj = (r.json or {}).get("data") or r.json or {}
        check("CLI config saved ready without key", r.status == 200 and cj.get("ready") is True and
              cj.get("kind") == "cli" and cj.get("command") == cli_path,
              (r.status, r.body[:240]))
        provs = {x.get("key"): x for x in (cj.get("providers") or []) if isinstance(x, dict)}
        check("CLI providers catalog", all(k in provs and provs[k].get("kind") == "cli" and
              provs[k].get("requires_key") is False for k in ("cli-codebuddy", "cli-kimi", "cli-deepseek", "cli")),
              str({k: provs.get(k) for k in ("cli-codebuddy", "cli-kimi", "cli-deepseek", "cli")}))
        r = adm.req("PUT", "/api/v1/ai/config", {"provider": "cli", "endpoint": "", "model": ""},
                    headers=bearer(atk_root))
        check("CLI custom empty command rejected", r.status == 400, (r.status, r.body[:200]))
        r = ai_call({"mode": "generate", "intent": "CLI 生成日志插件"})
        aj = r.json or {}
        adata = aj.get("data", {})
        check("CLI AI generate 200", r.status == 200 and aj.get("ok") is True and
              aj.get("model") == "cli" and adata.get("summary") == "CLI 生成日志插件方案" and
              (adata.get("spec") or {}).get("plugin", {}).get("id") == "cli-log-viewer",
              (r.status, r.body[:300]))
        try:
            cli_args = open(cli_args_file).read()
        except Exception:
            cli_args = ""
        check("CLI prompt passed via -p", "-p" in cli_args.split("\n") and "CLI 生成日志插件" in cli_args,
              cli_args[:200])
        # 不存在的命令：502 且错误可读
        r = adm.req("PUT", "/api/v1/ai/config",
                    {"provider": "cli", "endpoint": "/nonexistent/rtunnel-cli-xyz", "model": ""},
                    headers=bearer(atk_root))
        check("CLI missing command config saves", r.status == 200, (r.status, r.body[:160]))
        r = ai_call({"mode": "generate", "intent": "CLI 生成日志插件"})
        check("CLI missing command -> 502", r.status == 502 and "无法启动 CLI 命令" in (r.body or ""),
              (r.status, r.body[:200]))
        # 恢复 HTTP 模型配置
        r = adm.req("PUT", "/api/v1/ai/config", {
            "provider": "custom", "endpoint": "http://127.0.0.1:%d/v1" % model_port, "model": "fake-model",
        }, headers=bearer(atk_root))
        adm.req("PUT", "/api/v1/ai/key", {"key": "sk-ide-test-123456"}, headers=bearer(atk_root))


        # 8.6) 开发历史：自动记录/批量追加/差异/回放快照/去重/权限/分页/级联删除
        hspec = mk_spec(plugin_type=ptype, category=cat)
        r = s1.req("POST", "/api/v1/plugin-ide/projects", {"project_name": "历史项目", "spec": hspec})
        hpid = ((r.json or {}).get("data") or {}).get("id")
        check("history project created", r.status == 200 and isinstance(hpid, int) and hpid > 0,
              (r.status, r.body[:200]))
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d" % hpid)
        check("project detail has history_count 1", ((r.json or {}).get("data") or {}).get("history_count") == 1,
              r.body[:200])
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d/events" % hpid)
        hd = (r.json or {}).get("data") or {}
        hitems = hd.get("items") or []
        check("history list create event", r.status == 200 and hd.get("total") == 1 and len(hitems) == 1 and
              hitems[0].get("seq") == 1 and hitems[0].get("kind") == "project.create" and
              hitems[0].get("source") == "backend" and hitems[0].get("has_snapshot") is True and
              "snapshot" not in hitems[0] and isinstance(hitems[0].get("diff"), list),
              str(hd)[:300])
        # 更新：step + diff + 标题
        uspec = mk_spec(plugin_type=ptype, category=cat)
        uspec["plugin"]["description"] = "更新后的描述"
        r = s1.req("PATCH", "/api/v1/plugin-ide/projects/%d" % hpid,
                   {"project_name": "历史项目 v2", "spec": uspec, "step": 2})
        check("history project patched", r.status == 200, (r.status, r.body[:160]))
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d/events?order=asc" % hpid)
        hitems = ((r.json or {}).get("data") or {}).get("items") or []
        ev2 = hitems[1] if len(hitems) > 1 else {}
        diff2 = ev2.get("diff") or []
        check("history update event seq2 step2", ev2.get("seq") == 2 and ev2.get("kind") == "project.update" and
              ev2.get("step") == 2 and ev2.get("title") == "保存草稿", str(ev2)[:260])
        check("history update diff description", any(c.get("path") == "plugin.description" and
              c.get("op") == "set" and c.get("before") == "由接口测试创建的演示插件" and
              c.get("after") == "更新后的描述" for c in diff2), str(diff2)[:260])
        # 下载自动事件（无快照）
        s1.raw("GET", "/api/v1/plugin-ide/projects/%d/download" % hpid)
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d/events?order=asc" % hpid)
        hitems = ((r.json or {}).get("data") or {}).get("items") or []
        ev3 = hitems[2] if len(hitems) > 2 else {}
        check("history download event seq3", ev3.get("seq") == 3 and ev3.get("kind") == "project.download" and
              ev3.get("has_snapshot") is False and (ev3.get("diff") or []) == [] and
              "demo-hello-plugin-ide-0.1.0.tar.gz" in str(ev3.get("detail", {})), str(ev3)[:260])
        # 单条追加（无快照）：详情回退最近前置快照
        r = s1.req("POST", "/api/v1/plugin-ide/projects/%d/events" % hpid,
                   {"kind": "project.analyze", "title": "生成预览", "step": 4,
                    "detail": {"warnings": 0, "files": 12}})
        aj = (r.json or {}).get("data") or {}
        aev = (aj.get("events") or [{}])[0]
        check("history append analyze event", r.status == 200 and aj.get("count") == 1 and
              aev.get("seq") == 4 and aev.get("has_snapshot") is False and aev.get("step") == 4,
              (r.status, r.body[:260]))
        if aev.get("id"):
            r = s1.req("GET", "/api/v1/plugin-ide/projects/%d/events/%d" % (hpid, aev.get("id")))
            ed = (r.json or {}).get("data") or {}
            check("history detail resolves prior snapshot",
                  r.status == 200 and isinstance(ed.get("snapshot"), dict) and
                  ed.get("snapshot_seq") == 2 and
                  (ed.get("snapshot") or {}).get("plugin", {}).get("description") == "更新后的描述" and
                  (ed.get("detail") or {}).get("files") == 12, str(ed)[:260])
        else:
            check("history detail resolves prior snapshot", False, str(aj)[:200])
        # 批量追加：ui.edit + 同快照去重 + 新增操作自动标题 + AI 事件
        es2 = mk_spec(plugin_type=ptype, category=cat)
        es2["plugin"]["description"] = "UI 编辑后的描述"
        es2["requirements"]["goal"] = "UI 更新后的目标"
        r = s1.req("POST", "/api/v1/plugin-ide/projects/%d/events" % hpid,
                   {"items": [
                       {"kind": "ui.edit", "source": "ui", "step": 1, "spec": es2},
                       {"kind": "ui.edit", "source": "ui", "step": 1, "spec": es2},
                       {"kind": "ai.generate", "source": "ai", "title": "AI 生成方案", "step": 0,
                        "detail": {"mode": "generate", "intent": "日志插件", "model": "fake-model",
                                   "summary": "已生成", "notes": ["说明"], "warnings": []}},
                   ]})
        bj = (r.json or {}).get("data") or {}
        bev = bj.get("events") or []
        edit_ev = next((e for e in bev if e.get("kind") == "ui.edit"), {})
        check("history batch append + dedup", r.status == 200 and bj.get("dedup") == 1 and
              bj.get("count") == 2 and len(bev) == 2, (r.status, r.body[:260]))
        check("history ui.edit auto title/diff",
              edit_ev.get("seq") == 5 and edit_ev.get("has_snapshot") is True and
              "编辑表单" in str(edit_ev.get("title")) and "元数据" in str(edit_ev.get("title")) and
              any(c.get("path") == "plugin.description" and c.get("after") == "UI 编辑后的描述"
                  for c in (edit_ev.get("diff") or [])), str(edit_ev)[:300])
        ai_ev = next((e for e in bev if e.get("kind") == "ai.generate"), {})
        check("history ai event detail", ai_ev.get("source") == "ai" and
              (ai_ev.get("detail") or {}).get("intent") == "日志插件" and
              (ai_ev.get("detail") or {}).get("model") == "fake-model", str(ai_ev)[:200])
        es3 = mk_spec(plugin_type=ptype, category=cat)
        es3["plugin"]["description"] = "UI 编辑后的描述"
        es3["requirements"]["goal"] = "UI 更新后的目标"
        es3["ops"].append(op("history_op"))
        r = s1.req("POST", "/api/v1/plugin-ide/projects/%d/events" % hpid,
                   {"kind": "ui.edit", "step": 2, "spec": es3})
        evn = (((r.json or {}).get("data") or {}).get("events") or [{}])[0]
        check("history add op diff/title", r.status == 200 and "新增操作 history_op" in str(evn.get("title")) and
              any(str(c.get("path", "")).startswith("ops[history_op]") and c.get("op") == "add"
                  for c in (evn.get("diff") or [])), str(evn)[:300])
        # 分页/排序/空快照过滤
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d/events?page_size=2" % hpid)
        pd = (r.json or {}).get("data") or {}
        check("history list paging desc", r.status == 200 and len(pd.get("items") or []) == 2 and
              (pd.get("items") or [{}])[0].get("seq", 0) > (pd.get("items") or [{}])[1].get("seq", 0) and
              pd.get("total", 0) >= 7, str(pd)[:200])
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d/events?order=asc&page_size=100" % hpid)
        all_ev = ((r.json or {}).get("data") or {}).get("items") or []
        check("history list order asc", len(all_ev) == pd.get("total") and all_ev[0].get("seq") == 1 and
              all(all_ev[i].get("seq") < all_ev[i+1].get("seq") for i in range(len(all_ev)-1)),
              str([e.get("seq") for e in all_ev]))
        # 校验与权限
        bad_bodies = [
            {"kind": "BadKind"},
            {"items": []},
            {"kind": "ui.edit", "detail": [1, 2]},
            {"kind": "ui.edit", "step": 9},
            {"kind": "ui.edit", "spec": "not-object"},
            {"kind": "ui.edit", "source": "root"},
            {"items": [{"kind": "ui.edit"}] * 21},
        ]
        for i, bb in enumerate(bad_bodies):
            rr = s1.req("POST", "/api/v1/plugin-ide/projects/%d/events" % hpid, bb)
            check("history bad body %d -> 400" % i, rr.status == 400, (rr.status, rr.body[:160]))
        r = s2.req("POST", "/api/v1/plugin-ide/projects/%d/events" % hpid, {"kind": "ui.edit"})
        check("dev2 cannot append dev1 history", r.status == 403, (r.status, r.body[:160]))
        r = sv.req("POST", "/api/v1/plugin-ide/projects/%d/events" % hpid, {"kind": "ui.edit"})
        check("viewer cannot append history", r.status == 403, (r.status, r.body[:160]))
        r = s2.req("GET", "/api/v1/plugin-ide/projects/%d/events" % hpid)
        check("dev2 cannot read dev1 history", r.status == 403, (r.status, r.body[:160]))
        r = sv.req("GET", "/api/v1/plugin-ide/projects/%d/events" % hpid)
        check("viewer cannot read dev1 history", r.status == 403, (r.status, r.body[:160]))
        r = adm.req("GET", "/api/v1/plugin-ide/projects/%d/events" % hpid, headers=bearer(atk_root))
        check("admin can read any history", r.status == 200 and ((r.json or {}).get("data") or {}).get("total", 0) >= 7,
              (r.status, r.body[:200]))
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d/events/999999" % hpid)
        check("history missing event 404", r.status == 404, (r.status, r.body[:160]))
        r = adm.req("GET", "/api/v1/plugin-ide/projects/%d/events/%d" % (d2pid, aev.get("id") or 0),
                    headers=bearer(atk_root))
        check("history event wrong project 404", r.status == 404, (r.status, r.body[:160]))
        import sqlite3
        con = sqlite3.connect(os.path.join(LOG, "admin.db"))
        r = s1.req("DELETE", "/api/v1/plugin-ide/projects/%d" % hpid)
        check("history project deleted", r.status == 200, (r.status, r.body[:160]))
        try:
            cnt = con.execute("SELECT COUNT(*) FROM plugin_ide_events WHERE project_id=?", (hpid,)).fetchone()[0]
        except Exception as e:
            cnt = -1
        con.close()
        check("history events deleted with project", cnt == 0, cnt)
        r = s1.req("GET", "/api/v1/plugin-ide/projects/%d/events" % hpid)
        check("deleted project history 404", r.status == 404, (r.status, r.body[:160]))

        # 9) 审计记录（内存 ring）
        r = adm.req("GET", "/api/v1/audit?limit=500", headers=bearer(atk_root))
        for act in ("plugin.ide.create", "plugin.ide.update", "plugin.ide.delete", "plugin.ide.download",
                    "plugin.ide.ai", "plugin.ide.events"):
            check("audit has " + act, r.status == 200 and act in (r.body or ""), (r.status, act))

        # 10) 坏 JSON 创建不崩溃
        status, _, raw = sv.raw("POST", "/api/v1/plugin-ide/projects", b"not json",
                                {"Content-Type": "application/json"})
        check("malformed JSON create handled", status in (400, 403, 422), (status, raw[:160]))
        r = sv.req("GET", "/api/v1/plugin-ide/hosts")
        check("relay alive at end", r.status == 200, r.status)
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
        model.shutdown()
        model.server_close()
    print("FAILURES:", len(FAILS), FAILS)
    return 1 if FAILS else 0

if __name__ == "__main__":
    sys.exit(main())
