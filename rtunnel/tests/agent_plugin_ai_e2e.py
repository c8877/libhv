#!/usr/bin/env python3
"""编程 Agent 插件 + agent-plugin AI provider 端到端验收。

本地 relay + 真实 agent + coding-agent 插件 + 假编程 CLI：
- 插件接口 plugin_list/config_get/config_set/probe/run、长提示词（>32KB gzip SYSOP）
- AI provider agent-plugin 配置校验、测试连接、对话、插件 IDE AI 调用链路
"""
import json
import os
import shutil
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# 默认用 build_static/bin（随包插件在 ../plugins/agent）
if not os.environ.get("RTUNNEL_BIN"):
    cand = os.path.join(ROOT, "build_static", "bin")
    if os.path.isdir(cand):
        os.environ["RTUNNEL_BIN"] = cand
if not os.environ.get("RTUNNEL_LIB"):
    cand = os.path.join(ROOT, "build_static", "lib")
    if os.path.isdir(cand):
        os.environ["RTUNNEL_LIB"] = cand

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import e2e  # noqa: E402
from e2e import Admin, check, finish, start_agent, start_relay, stop, wait_http, wait_log  # noqa: E402

LOG = "/tmp/agent-plugin-ai-e2e"
TMP = os.path.join(LOG, "work")


def unwrap(j):
    if isinstance(j, dict) and isinstance(j.get("data"), dict) and "ok" in j:
        return j["data"]
    return j if isinstance(j, dict) else {}


def post_plugin(adm, devid, body):
    st, js = adm.raw("POST", "/api/v1/agents/%s/plugin" % devid, body)
    return st, js


def call_plugin(adm, devid, write, plugin, op, params):
    payload = {"op": "plugin_call_write" if write else "plugin_call",
               "params": {"id": plugin, "op": op, "params": params}}
    return post_plugin(adm, devid, payload)


SDK_FAKE = r'''import json, os, sys
args = globals().get('args') or sys.argv[1:]
log = os.environ.get('FAKE_CLI_LOG')
patch = ''
if '--patch' in args:
    try:
        patch = open(args[args.index('--patch') + 1], encoding='utf-8').read()
    except Exception:
        patch = ''
info = {'sdk': True, 'args': args, 'cwd': os.getcwd(), 'patch': patch,
        'dsh_permission_mode': os.environ.get('DSH_PERMISSION_MODE'),
        'initialize': None, 'resume': None, 'queries': []}
def flush_log():
    if not log:
        return
    try:
        with open(log, 'a') as lf:
            print(json.dumps(info, ensure_ascii=False), file=lf)
    except Exception:
        pass
sid = 'session-sdk'
for raw in sys.stdin:
    raw = raw.strip()
    if not raw:
        continue
    try:
        msg = json.loads(raw)
    except Exception:
        continue
    mid = msg.get('id')
    method = msg.get('method') or ''
    params = msg.get('params') or {}
    if method == 'initialize':
        info['initialize'] = params
        print(json.dumps({'jsonrpc': '2.0', 'id': mid,
                          'result': {'serverInfo': {'name': 'deepseek-harness-sdk-runtime',
                                                    'version': '0.0.1'}}}), flush=True)
    elif method == 'session/resume':
        info['resume'] = params
        sid = params.get('sessionId') or sid
        print(json.dumps({'jsonrpc': '2.0', 'id': mid, 'result': {}}), flush=True)
    elif method == 'session/query':
        sid = params.get('sessionId') or sid
        blocks = params.get('contentBlocks') or []
        text = ''.join(b.get('text', '') for b in blocks if isinstance(b, dict))
        info['queries'].append(text)
        print(json.dumps({'jsonrpc': '2.0', 'id': mid,
                          'result': {'kind': 'prompt', 'messageId': 'msg-1'}}), flush=True)
        reply = 'ECHO:deep check' if text.strip() == 'deep check' else ('DSH-REPLY:' + text)
        print(json.dumps({'jsonrpc': '2.0', 'method': 'session.event',
                          'params': {'sessionId': sid, 'event': {
                              'type': 'assistant/message',
                              'data': {'message': {'content': [{'type': 'text', 'text': reply}]}}}}}), flush=True)
        print(json.dumps({'jsonrpc': '2.0', 'method': 'session.event',
                          'params': {'sessionId': sid, 'event': {
                              'type': 'turn/end', 'data': {'reason': {'kind': 'completed'}}}}}), flush=True)
        print(json.dumps({'jsonrpc': '2.0', 'method': 'session.status',
                          'params': {'sessionId': sid, 'status': 'idle'}}), flush=True)
    elif method == 'shutdown':
        print(json.dumps({'jsonrpc': '2.0', 'id': mid, 'result': {}}), flush=True)
        flush_log()
        sys.exit(0)
    else:
        print(json.dumps({'jsonrpc': '2.0', 'id': mid, 'result': {}}), flush=True)
flush_log()
sys.exit(0)
'''


def main():
    shutil.rmtree(LOG, ignore_errors=True)
    for d in (TMP, os.path.join(TMP, "etc"), os.path.join(TMP, "files"),
              os.path.join(TMP, "plugins"), os.path.join(TMP, "bin")):
        os.makedirs(d, exist_ok=True)
    cli_log = os.path.join(TMP, "cli_args.txt")
    sdk_fake = os.path.join(TMP, "bin", "sdk_fake.py")
    with open(sdk_fake, "w", encoding="utf-8") as f:
        f.write(SDK_FAKE)
    fake = os.path.join(TMP, "bin", "codebuddy-code")
    with open(fake, "w") as f:
        f.write("#!/usr/bin/env python3\n"
                "import os, sys\n"
                "args = sys.argv[1:]\n"
                "if '--version' in args or '-V' in args:\n"
                "    print('codebuddy-code 9.9.9')\n"
                "    sys.exit(0)\n"
                "if '--profile' in args and 'sdk-preset' in args:\n"
                "    exec(compile(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'sdk_fake.py')).read(), 'sdk_fake.py', 'exec'), {'args': args})\n"
                "    sys.exit(0)\n"
                "log = os.environ.get('FAKE_CLI_LOG')\n"
                "if log:\n"
                "    with open(log, 'a') as lf:\n"
                "        lf.write(repr(args) + '\\n')\n"
                "prompt = args[-1] if args else ''\n"
                "if len(prompt) > 1000:\n"
                "    print('LEN=%d TAIL=%s' % (len(prompt), prompt.endswith('TAIL')))\n"
                "else:\n"
                "    print('ECHO:' + prompt)\n")
    os.chmod(fake, 0o755)

    relay = None
    agent = None
    try:
        relay = start_relay(os.path.join(TMP, "admin.db"), os.path.join(LOG, "relay.log"))
        wait_http(relay.base, timeout=15)
        adm = Admin(relay.base).login()

        env = e2e.make_env()
        env["PATH"] = os.path.join(TMP, "bin") + ":" + env.get("PATH", "")
        env["RTUNNEL_PLUGIN_DIR"] = os.path.join(TMP, "plugins")
        env["RTUNNEL_PLUGIN_STATE"] = os.path.join(TMP, "plugins", "plugins.json")
        env["FAKE_CLI_LOG"] = cli_log
        env["CODEBUDDY_CONFIG_DIR"] = os.path.join(TMP, "codebuddy-home")
        env["KIMI_CODE_HOME"] = os.path.join(TMP, "kimi-home")
        agent = start_agent(relay, "dev1", os.path.join(LOG, "agent.log"),
                            extra=["--config-file", os.path.join(TMP, "etc", "rtunnel-agent.json"),
                                   "--file-dir", os.path.join(TMP, "files")],
                            env=env)
        # 等设备上线
        online = False
        for _ in range(60):
            st, js = adm.raw("GET", "/api/v1/agents")
            items = js.get("items", js) if isinstance(js, dict) else js
            if isinstance(items, list) and any(isinstance(x, dict) and x.get("devid") == "dev1" and x.get("online")
                                               for x in items):
                online = True
                break
            time.sleep(0.2)
        check("agent online", online)

        # 1) plugin_list 缓存（coding-agent 存在、ops/timeout 声明）
        st, plist = post_plugin(adm, "dev1", {"op": "plugin_list"})
        items = []
        if isinstance(plist, dict):
            items = (plist.get("data") or {}).get("items") or []
        ca = next((x for x in items if isinstance(x, dict) and x.get("id") == "coding-agent"), None)
        check("plugin_list has coding-agent", st == 200 and ca is not None, (st, str(plist)[:240]))
        if ca:
            ops = {o.get("name"): o for o in (ca.get("ops") or []) if isinstance(o, dict)}
            check("coding-agent ops/timeout",
                  all(k in ops for k in ("about", "probe", "config_get", "config_set", "run")) and
                  ops["config_set"].get("write") is True and ops["run"].get("write") is True and
                  ops["run"].get("timeout_ms") == 120000,
                  str(ops)[:400])

        # 2) config_get 默认配置
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "config_get", {})
        data = r.get("data") if isinstance(r, dict) else None
        agents = {x.get("agent"): x for x in (data or {}).get("items", []) if isinstance(x, dict)}
        check("config_get default agents",
              st == 200 and r.get("ok") is True and all(k in agents for k in
                                                       ("codebuddy", "kimi", "deepseek", "custom")) and
              (data or {}).get("default_agent") == "codebuddy",
              (st, str(r)[:400]))

        # 3) config_set 保存 + 校验非法 agent 名
        # 托管 bin 目录会被 agentEnv 固定 prepend 到 PATH 前面，这里显式用绝对路径指向假 CLI。
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "codebuddy", "command": fake,
                             "env": {"FAKE_CFG": "1"}, "timeout_ms": 15000})
        check("config_set ok", st == 200 and r.get("ok") is True, (st, str(r)[:300]))
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "config_get", {})
        data = r.get("data") or {}
        cb = next((x for x in data.get("items", []) if x.get("agent") == "codebuddy"), {})
        check("config_get reflects save", cb.get("timeout_ms") == 15000 and "FAKE_CFG" in (cb.get("env_keys") or ""),
              str(cb)[:300])

        # 3b) 模型配置：API Key/Base URL/模型/规格/权限，密钥不回显
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set", {
            "agent": "codebuddy", "api_key": "sk-e2e-secret-9527",
            "base_url": "https://example.com/v1", "model": "hy4.1-flash",
            "reasoning_effort": "high", "context_window": "400k",
            "permission_mode": "acceptEdits", "clear_api_key": False})
        check("config_set model options", st == 200 and r.get("ok") is True and
              (r.get("data") or {}).get("model") == "hy4.1-flash" and
              (r.get("data") or {}).get("permission_mode") == "acceptEdits",
              (st, str(r)[:300]))
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "config_get", {"agent": "codebuddy"})
        raw_get = json.dumps(r, ensure_ascii=False)
        dcur = (r.get("data") or {}).get("current") or {}
        ci = ((r.get("data") or {}).get("items") or [{}])[0]
        check("config_get hides api key + returns current",
              st == 200 and "sk-e2e-secret-9527" not in raw_get and
              ci.get("api_key_set") is True and ci.get("api_key_status") == "已配置" and
              ci.get("base_url") == "https://example.com/v1" and
              ci.get("reasoning_effort") == "high" and ci.get("context_window") == "400k" and
              ci.get("permission_mode") == "acceptEdits" and
              dcur.get("model") == "hy4.1-flash" and dcur.get("permission_mode") == "acceptEdits",
              (st, raw_get[:400]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "codebuddy", "base_url": "ftp://bad"})
        check("config_set rejects bad base_url", isinstance(r, dict) and r.get("ok") is False, str(r)[:200])
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "deepseek", "permission_mode": "bogus"})
        check("config_set rejects bad permission", isinstance(r, dict) and r.get("ok") is False, str(r)[:200])
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "codebuddy", "clear_api_key": True})
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "config_get", {"agent": "codebuddy"})
        ci2 = ((r.get("data") or {}).get("items") or [{}])[0]
        check("config_set clears api key", st == 200 and ci2.get("api_key_set") is False and
              ci2.get("api_key_status") == "未配置", str(ci2)[:260])
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "bad name"})
        check("config_set rejects bad agent", isinstance(r, dict) and r.get("ok") is False,
              (st, str(r)[:200]))

        # 4) probe 探测假 CLI
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "probe", {})
        pdata = r.get("data") if isinstance(r, dict) else {}
        pitem = next((x for x in (pdata or {}).get("items", []) if x.get("agent") == "codebuddy"), {})
        check("probe finds fake codebuddy",
              st == 200 and r.get("ok") is True and pitem.get("available") is True and
              "codebuddy-code 9.9.9" in (pitem.get("version") or ""),
              str(pitem)[:260])
        check("probe current_version parsed",
              pitem.get("current_version") == "9.9.9" and pitem.get("latest_version") == "",
              str(pitem)[:260])
        pmodels = pitem.get("models") or []
        check("probe returns model options",
              len(pmodels) == 22 and
              "deepseek-v4.1-flash" in [m.get("value") for m in pmodels if isinstance(m, dict)] and
              all("label" in m and "value" in m for m in pmodels if isinstance(m, dict)),
              str(pmodels)[:240])

        # 4b) 运行环境、单 Agent 版本、agent 过滤与可升级检查、页签 schema
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "runtime", {})
        rt = r.get("data") if isinstance(r, dict) else {}
        check("runtime reports node/npm",
              st == 200 and r.get("ok") is True and "node_version" in (rt or {}) and
              "npm_version" in (rt or {}) and (rt or {}).get("default_agent") == "codebuddy",
              str(rt)[:260])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "agent_status",
                            {"agent": "codebuddy", "check_updates": False})
        sd = r.get("data") if isinstance(r, dict) else {}
        check("agent_status codebuddy",
              st == 200 and r.get("ok") is True and sd.get("agent") == "codebuddy" and
              sd.get("available") is True and sd.get("current_version") == "9.9.9" and
              "node_version" in sd and len(sd.get("models") or []) == 22, str(sd)[:300])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "probe",
                            {"agent": "custom", "check_updates": True})
        ci = ((r.get("data") or {}).get("items") or []) if isinstance(r, dict) else []
        check("probe agent filter + latest check",
              st == 200 and len(ci) == 1 and ci[0].get("agent") == "custom" and
              ci[0].get("latest_version") == "" and "npm_package" in (ci[0].get("latest_error") or "") and
              ci[0].get("models") == [],
              str(ci)[:300])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "config_get", {"agent": "deepseek"})
        gi = ((r.get("data") or {}).get("items") or []) if isinstance(r, dict) else []
        check("config_get agent filter",
              st == 200 and len(gi) == 1 and gi[0].get("agent") == "deepseek",
              str(gi)[:240])
        st, r = post_plugin(adm, "dev1", {"op": "plugin_schema",
                                          "params": {"id": "coding-agent"}})
        schema = ((r or {}).get("data") or {}).get("schema") or {}
        cars = ((schema.get("nav") or [{}])[0].get("cards") or [])
        tc = next((c for c in cars if c.get("type") == "tabs"), {})
        tids = [t.get("id") for t in (tc.get("tabs") or [])]
        check("schema v6 tabs",
              st == 200 and schema.get("schema_version") == 6 and
              tids == ["overview", "codebuddy", "kimi", "deepseek", "custom"],
              (st, str(schema)[:260]))
        def flatten_tab_cards(cards):
            out = []
            for c in cards or []:
                if not isinstance(c, dict):
                    continue
                out.append(c)
                if c.get("type") == "tabs":
                    for t in c.get("tabs") or []:
                        if isinstance(t, dict):
                            out.extend(flatten_tab_cards(t.get("cards") or []))
            return out

        def section_ids(tab):
            secs = []
            for c in (tab or {}).get("cards") or []:
                if isinstance(c, dict) and c.get("type") == "tabs":
                    for t in c.get("tabs") or []:
                        if isinstance(t, dict):
                            secs.append((t.get("label"),
                                         [x.get("id") for x in (t.get("cards") or []) if isinstance(x, dict)]))
            return secs

        WANT_SECS = ["会话", "版本与状态", "安装", "更新", "高级配置"]
        for tid in ("codebuddy", "kimi", "deepseek", "custom"):
            tab = next((t for t in (tc.get("tabs") or []) if t.get("id") == tid), {})
            secs = section_ids(tab)
            labels = [x[0] for x in secs]
            by_label = {x[0]: x[1] for x in secs}
            if tid == "custom":
                ok = ("run_custom" in by_label.get("会话", []) and
                      "status_custom" in by_label.get("版本与状态", []) and
                      "install_custom" in by_label.get("安装", []) and
                      "update_custom" in by_label.get("更新", []) and
                      {"config_custom", "config_view_custom"} <= set(by_label.get("高级配置", [])))
            else:
                ok = (by_label.get("会话") == ["chat_" + tid] and
                      by_label.get("版本与状态") == ["status_" + tid] and
                      by_label.get("安装") == ["install_" + tid] and
                      by_label.get("更新") == ["update_" + tid] and
                      {"adv_" + tid, "config_view_" + tid} <= set(by_label.get("高级配置", [])))
            check(tid + " tab groups sections with inner el-tabs",
                  labels == WANT_SECS and ok, (labels, by_label))
        ds_tab = next((t for t in (tc.get("tabs") or []) if t.get("id") == "deepseek"), {})
        ds_cards = {c.get("id"): c for c in flatten_tab_cards(ds_tab.get("cards"))}
        chat_card = ds_cards.get("chat_deepseek") or {}
        check("deepseek tab uses harness_chat session card",
              chat_card.get("type") == "harness_chat" and
              "config_deepseek" not in ds_cards and "run_deepseek" not in ds_cards and
              chat_card.get("load") == "sessions" and chat_card.get("run_op") == "run" and
              len(chat_card.get("config_fields") or []) >= 5 and
              any(x.get("key") == "base_url" for x in (chat_card.get("config_fields") or [])) and
              any(x.get("key") == "mode" for x in (chat_card.get("config_fields") or [])) and
              [m.get("value") for m in (chat_card.get("modes") or []) if isinstance(m, dict)] ==
              ["standard", "chat", "ptc", "minimal", "cordis"],
              (list(ds_cards), str(chat_card)[:300]))
        cb_tab = next((t for t in (tc.get("tabs") or []) if t.get("id") == "codebuddy"), {})
        cb_cards = {c.get("id"): c for c in flatten_tab_cards(cb_tab.get("cards"))}
        cb_chat = cb_cards.get("chat_codebuddy") or {}
        cfg_keys = [f.get("key") for f in (cb_chat.get("config_fields") or []) if isinstance(f, dict)]
        check("schema model config fields",
              cb_chat.get("type") == "harness_chat" and
              "config_codebuddy" not in cb_cards and "run_codebuddy" not in cb_cards and
              all(k in cfg_keys for k in ("api_key", "base_url", "model", "reasoning_effort",
                                          "mode", "context_window", "permission_mode", "clear_api_key")),
              (list(cb_cards), cfg_keys))
        km_tab = next((t for t in (tc.get("tabs") or []) if t.get("id") == "kimi"), {})
        km_cards = {c.get("id"): c for c in flatten_tab_cards(km_tab.get("cards"))}
        km_chat = km_cards.get("chat_kimi") or {}
        km_keys = [f.get("key") for f in (km_chat.get("config_fields") or []) if isinstance(f, dict)]
        check("kimi tab uses harness_chat session card",
              km_chat.get("type") == "harness_chat" and
              "config_kimi" not in km_cards and "run_kimi" not in km_cards and
              km_chat.get("params", {}).get("agent") == "kimi" and
              all(k in km_keys for k in ("api_key", "base_url", "model", "reasoning_effort",
                                         "permission_mode")) and "mode" not in km_keys,
              (list(km_cards), km_keys))
        adv_card = cb_cards.get("adv_codebuddy") or {}
        adv_keys = [f.get("key") for f in (adv_card.get("fields") or []) if isinstance(f, dict)]
        check("schema advanced config fields",
              adv_card.get("type") == "form" and adv_card.get("default_collapsed") is not True and
              all(k in adv_keys for k in ("command", "args", "model_args", "env", "timeout_ms")),
              (adv_card.get("default_collapsed"), adv_keys))
        ds_item = next((x for x in (gi or []) if x.get("agent") == "deepseek"), {})
        check("deepseek default preset headless",
              "--profile headless" in (ds_item.get("args_preview") or ""), str(ds_item)[:200])

        # 5) run 基本执行 + model 参数
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run",
                            {"prompt": "hello world", "model": "m-test"})
        rdata = r.get("data") if isinstance(r, dict) else {}
        check("run basic reply", st == 200 and r.get("ok") is True and
              rdata.get("reply") == "ECHO:hello world" and rdata.get("agent") == "codebuddy",
              (st, str(r)[:300]))
        args_text = ""
        try:
            args_text = open(cli_log).read()
        except Exception:
            pass
        check("run passes model args", "--model" in args_text and "m-test" in args_text and
              "--print" in args_text and "--no-session-persistence" not in args_text and
              "'--output-format', 'json'" in args_text and
              "--permission-mode" in args_text and "acceptEdits" in args_text and
              "--effort" in args_text and "high" in args_text and
              "--context-window" in args_text and "400k" in args_text, args_text[-400:])

        # 5b) deepseek(dsh)：--profile sdk-preset JSON-RPC + 每运行独立 --patch（工作模式/模型/规格）
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set", {
            "agent": "deepseek", "command": fake, "model": "deepseek-v4-pro",
            "reasoning_effort": "high", "permission_mode": "read-only",
            "api_key": "sk-ds-e2e", "base_url": "https://api.deepseek.example"})
        check("config_set deepseek model config", st == 200 and r.get("ok") is True,
              (st, str(r)[:250]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run",
                            {"agent": "deepseek", "prompt": "deep check"})
        rd = r.get("data") if isinstance(r, dict) else {}
        check("deepseek run with patch", st == 200 and r.get("ok") is True and
              rd.get("reply") == "ECHO:deep check" and rd.get("model") == "deepseek-v4-pro" and
              rd.get("mode") == "standard" and rd.get("permission_mode") == "read-only",
              (st, str(r)[:300]))
        try:
            dl = json.loads(open(cli_log).read().strip().splitlines()[-1])
        except Exception:
            dl = {}
        dtext = dl.get("patch", "") if isinstance(dl, dict) else ""
        check("deepseek args use sdk-preset + unique patch",
              dl.get("sdk") is True and "--profile" in (dl.get("args") or []) and
              "sdk-preset" in (dl.get("args") or []) and "--patch" in (dl.get("args") or []) and
              dl.get("dsh_permission_mode") == "read-only",
              str(dl)[:300])
        check("deepseek patch has mode/model/effort",
              'default: "standard"' in dtext and "deepseek-v4-pro" in dtext and
              'reasoningEffort: "high"' in dtext and "sk-ds-e2e" not in dtext,
              dtext[:300])
        leftover = []
        ds_dir = os.path.join(TMP, "plugins", "plugins", "coding-agent", "agents", "deepseek")
        for root, _dirs, files in os.walk(ds_dir):
            leftover += [fn for fn in files if fn.startswith("run-") and fn.endswith(".patch.yml")]
        check("deepseek run patch cleaned up", not leftover, leftover)

        # 工作模式与执行权限互相独立：mode 改 Agent 预设、permission_mode 改沙箱/审批
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "deepseek", "mode": "ptc"})
        check("config_set deepseek working mode", st == 200 and r.get("ok") is True and
              (r.get("data") or {}).get("mode") == "ptc", (st, str(r)[:260]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "deepseek", "prompt": "deep check", "permission_mode": "workspace-write"})
        md = r.get("data") if isinstance(r, dict) else {}
        try:
            ml = json.loads(open(cli_log).read().strip().splitlines()[-1])
        except Exception:
            ml = {}
        mtext = ml.get("patch", "") if isinstance(ml, dict) else ""
        check("deepseek mode and permission independent",
              st == 200 and r.get("ok") is True and md.get("mode") == "ptc" and
              md.get("permission_mode") == "workspace-write" and
              'default: "ptc"' in mtext and ml.get("dsh_permission_mode") == "workspace-write" and
              ml.get("initialize", {}).get("model") == "deepseek-v4-pro",
              (st, str(r)[:260], str(ml)[:300]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "deepseek", "mode": "__default__"})
        check("config_set deepseek reset mode", st == 200 and r.get("ok") is True and
              (r.get("data") or {}).get("mode") == "", (st, str(r)[:200]))

        # 5b2) deepseek-harness 会话历史：sessions/session_get 只读 op 与 --session-id 续聊
        import time as _time
        ds_base = os.path.join(TMP, "plugins", "plugins", "coding-agent", "agents", "deepseek")
        dsh_home = os.path.join(ds_base, "home")
        hist_work = os.path.join(TMP, "history-work")
        os.makedirs(hist_work, exist_ok=True)
        sess_dir = os.path.join(dsh_home, "sessions", "--history--", "session-e2e-history")
        os.makedirs(sess_dir, exist_ok=True)
        now_ms = int(_time.time() * 1000)
        hist_events = [
            {"type": "session", "version": 4, "id": "session-e2e-history",
             "createdAt": now_ms - 60000, "cwd": hist_work, "isSeeded": False,
             "delegationDepth": 0, "agentPreset": "ptc"},
            {"type": "request/context", "time": now_ms - 59000,
             "data": {"model": "deepseek-flash"}},
            {"type": "turn/start", "time": now_ms - 58000, "data": {}},
            {"type": "user/message", "time": now_ms - 57000,
             "data": {"source": {"kind": "user"},
                      "content": [{"type": "text", "text": "hello history"}]}},
            {"type": "assistant/message", "time": now_ms - 56000,
             "data": {"message": {"content": [
                 {"type": "reasoning", "text": "hidden thinking"},
                 {"type": "tool-call", "id": "t1", "name": "shell"},
                 {"type": "text", "text": "history reply"}]}}},
            {"type": "session/title", "time": now_ms - 55000,
             "data": {"title": "历史会话 E2E"}},
        ]
        with open(os.path.join(sess_dir, "session.jsonl"), "w", encoding="utf-8") as hf:
            for ev in hist_events:
                hf.write(json.dumps(ev, ensure_ascii=False) + "\n")
        # 子会话是普通 UUID，不应出现在会话列表里
        sub_dir = os.path.join(dsh_home, "sessions", "--history--",
                               "11111111-2222-3333-4444-555555555555")
        os.makedirs(sub_dir, exist_ok=True)
        with open(os.path.join(sub_dir, "session.jsonl"), "w", encoding="utf-8") as hf:
            hf.write(json.dumps({"type": "session", "version": 4,
                                 "id": "11111111-2222-3333-4444-555555555555",
                                 "createdAt": now_ms, "cwd": hist_work,
                                 "origin": "subagent",
                                 "parentSession": "session-e2e-history"}) + "\n")

        st, r = call_plugin(adm, "dev1", False, "coding-agent", "sessions",
                            {"agent": "deepseek", "limit": 100})
        sdata = r.get("data") if isinstance(r, dict) else {}
        sits = (sdata or {}).get("items") or []
        sit = next((x for x in sits if x.get("id") == "session-e2e-history"), None)
        check("sessions lists root dsh history only",
              st == 200 and r.get("ok") is True and (sdata or {}).get("total") == 1 and
              len(sits) == 1 and sit is not None and sit.get("title") == "历史会话 E2E" and
              sit.get("workspace") == "history-work" and
              all(not x.get("id", "").startswith("11111111") for x in sits),
              (st, str(r)[:400]))
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "session_get",
                            {"agent": "deepseek", "session_id": "session-e2e-history"})
        hdata = r.get("data") if isinstance(r, dict) else {}
        hmsgs = (hdata or {}).get("messages") or []
        check("session_get returns user/assistant text only",
              st == 200 and r.get("ok") is True and
              hdata.get("session_id") == "session-e2e-history" and
              hdata.get("title") == "历史会话 E2E" and hdata.get("cwd") == hist_work and
              hdata.get("model") == "deepseek-flash" and len(hmsgs) == 2 and
              hmsgs[0].get("role") == "user" and hmsgs[0].get("text") == "hello history" and
              hmsgs[1].get("role") == "assistant" and hmsgs[1].get("text") == "history reply" and
              "hidden thinking" not in json.dumps(hdata, ensure_ascii=False),
              (st, str(r)[:500]))
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "session_get",
                            {"agent": "deepseek", "session_id": "session-missing-e2e"})
        check("session_get missing is readable",
              st == 200 and isinstance(r, dict) and r.get("ok") is False and
              "不存在" in (r.get("error") or ""), str(r)[:200])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "session_get",
                            {"agent": "deepseek", "session_id": "../etc/passwd"})
        check("session_get rejects bad id",
              st == 200 and isinstance(r, dict) and r.get("ok") is False, str(r)[:200])

        # 假 dsh：按真实方式输出 NDJSON 事件（session/text/final），日志带 cwd
        fake_dsh = os.path.join(TMP, "bin", "fake_dsh")
        fake_src = (
            "#!/usr/bin/env python3\n"
            "import json, os, sys\n"
            "args = sys.argv[1:]\n"
            "if '--version' in args:\n"
            "    print('dsh 0.3.0-e2e'); sys.exit(0)\n"
            "if '--profile' in args and 'sdk-preset' in args:\n"
            "    exec(compile(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'sdk_fake.py')).read(), 'sdk_fake.py', 'exec'), {'args': args})\n"
            "    sys.exit(0)\n"
            "log = os.environ.get('FAKE_CLI_LOG')\n"
            "if log:\n"
            "    with open(log, 'a') as lf:\n"
            "        lf.write(repr(args) + '|cwd=' + os.getcwd() + '\\n')\n"
            "sid = args[args.index('--session-id') + 1] if '--session-id' in args else 'session-created-e2e'\n"
            "prompt = args[-1] if args else ''\n"
            "print(json.dumps({'type': 'session', 'sessionId': sid, 'cwd': os.getcwd()}))\n"
            "print(json.dumps({'type': 'status', 'phase': 'turn_start', 'turn': 1}))\n"
            "print(json.dumps({'type': 'text', 'text': 'DSH-REPLY:' + prompt}))\n"
            "print(json.dumps({'type': 'final', 'text': 'DSH-REPLY:' + prompt}))\n"
        )
        with open(fake_dsh, "w", encoding="utf-8") as f:
            f.write(fake_src)
        os.chmod(fake_dsh, 0o755)
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "deepseek", "command": fake_dsh})
        check("config_set deepseek fake dsh", st == 200 and r.get("ok") is True, str(r)[:200])
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "deepseek", "prompt": "new session", "reasoning_effort": "low",
            "permission_mode": "workspace-write"})
        nd = r.get("data") if isinstance(r, dict) else {}
        expect_ws = os.path.join(ds_base, "workspace")
        check("deepseek new session returns session_id and overrides",
              st == 200 and r.get("ok") is True and
              nd.get("reply") == "DSH-REPLY:new session" and
              (nd.get("session_id") or "").startswith("session-") and
              len(nd.get("session_id") or "") >= 16 and
              nd.get("reasoning_effort") == "low" and
              nd.get("mode") == "standard" and
              nd.get("permission_mode") == "workspace-write" and
              nd.get("session_cwd") == expect_ws and os.path.isdir(expect_ws),
              (st, str(r)[:400]))
        try:
            nlog = json.loads(open(cli_log).read().strip().splitlines()[-1])
        except Exception:
            nlog = {}
        check("deepseek new session uses sdk JSON-RPC and workspace cwd",
              nlog.get("sdk") is True and nlog.get("cwd") == expect_ws and
              "--profile" in (nlog.get("args") or []) and "sdk-preset" in (nlog.get("args") or []) and
              "--json" not in (nlog.get("args") or []) and
              nlog.get("resume") is None and
              'default: "standard"' in (nlog.get("patch") or "") and
              'reasoningEffort: "low"' in (nlog.get("patch") or ""), str(nlog)[:400])
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "deepseek", "prompt": "continue history",
            "session_id": "session-e2e-history"})
        cd = r.get("data") if isinstance(r, dict) else {}
        check("deepseek resumes history session by id",
              st == 200 and r.get("ok") is True and
              cd.get("reply") == "DSH-REPLY:continue history" and
              cd.get("session_id") == "session-e2e-history" and
              cd.get("session_cwd") == hist_work and
              cd.get("session_title") == "历史会话 E2E",
              (st, str(r)[:400]))
        try:
            clog = json.loads(open(cli_log).read().strip().splitlines()[-1])
        except Exception:
            clog = {}
        check("deepseek resume passes session-id and recorded cwd",
              clog.get("sdk") is True and clog.get("cwd") == hist_work and
              (clog.get("resume") or {}).get("sessionId") == "session-e2e-history" and
              (clog.get("resume") or {}).get("permissionMode") == "read-only" and
              any("continue history" in q for q in (clog.get("queries") or [])),
              str(clog)[:400])
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "deepseek", "prompt": "bad session", "session_id": "session-missing-e2e"})
        check("deepseek resume missing session fails",
              st == 200 and isinstance(r, dict) and r.get("ok") is False and
              "无法读取历史会话" in (r.get("error") or ""), str(r)[:240])

        # 5c) kimi：插件隔离 KIMI_CODE_HOME/config.toml + 权限参数
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set", {
            "agent": "kimi", "command": fake, "args": ["{prompt}"],
            "model": "deepseek/deepseek-flash", "reasoning_effort": "low",
            "permission_mode": "auto", "api_key": "sk-kimi-e2e",
            "base_url": "https://kimi.example/v1"})
        check("config_set kimi model config", st == 200 and r.get("ok") is True,
              (st, str(r)[:250]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run",
                            {"agent": "kimi", "prompt": "kimi check"})
        rd = r.get("data") if isinstance(r, dict) else {}
        check("kimi run with managed config", st == 200 and r.get("ok") is True and
              rd.get("reply") == "ECHO:kimi check", (st, str(r)[:320]))
        try:
            kl = open(cli_log).read().strip().splitlines()[-1]
        except Exception:
            kl = ""
        check("kimi args include model + permission",
              "--model" in kl and "deepseek/deepseek-flash" in kl and "--auto" in kl, kl[:300])
        kcfg = []
        for root, _dirs, files in os.walk(TMP):
            for fn in files:
                if fn == "config.toml" and "kimi" in root:
                    kcfg.append(os.path.join(root, fn))
        ktext = open(kcfg[0], encoding="utf-8").read() if kcfg else ""
        check("kimi generated config maps model/effort",
              bool(kcfg) and 'default_model = "deepseek/deepseek-flash"' in ktext and
              'model = "deepseek-flash"' in ktext and 'effort = "low"' in ktext and
              'base_url = "https://kimi.example/v1"' in ktext and 'api_key = "sk-kimi-e2e"' in ktext,
              ktext[:400])

        # 5d) codebuddy / kimi 统一会话工作台：sessions / session_get / 新会话与续聊
        cb_base = os.path.join(TMP, "plugins", "plugins", "coding-agent", "agents", "codebuddy")
        km_base = os.path.join(TMP, "plugins", "plugins", "coding-agent", "agents", "kimi")
        cb_ws = os.path.join(cb_base, "workspace")
        km_ws = os.path.join(km_base, "workspace")

        fake_cb = os.path.join(TMP, "bin", "fake_cb_json")
        cb_src = """#!/usr/bin/env python3
import json, os, sys, time
args = sys.argv[1:]
if '--version' in args:
    print('codebuddy-code 9.9.9'); sys.exit(0)
log = os.environ.get('FAKE_CLI_LOG')
if log:
    with open(log, 'a') as lf:
        lf.write(repr(args) + '|cwd=' + os.getcwd() + '\\n')
prompt = args[-1] if args else ''
sid = None
if '--resume' in args:
    i = args.index('--resume')
    if i + 1 < len(args): sid = args[i + 1]
resumed = bool(sid)
if not sid: sid = 'cb-e2e-session-1'
home = os.environ.get('CODEBUDDY_CONFIG_DIR') or os.path.join(os.path.expanduser('~'), '.codebuddy')
d = os.path.join(home, 'projects', 'e2e-project')
os.makedirs(d, exist_ok=True)
f = os.path.join(d, sid + '.jsonl')
reply = ('CB:RESUMED:' if resumed else 'CB:NEW:') + prompt
now = int(time.time() * 1000)
def line(o):
    with open(f, 'a', encoding='utf-8') as fh:
        fh.write(json.dumps(o, ensure_ascii=False) + '\\n')
if not os.path.exists(f):
    line({'type': 'session-meta', 'sessionId': sid, 'timestamp': now - 2000,
          'meta': {'codebuddy.ai/sessionTitle': [{'type': 'ai-title', 'aiTitle': 'CodeBuddy 历史会话 E2E'}]}})
    line({'type': 'ai-title', 'aiTitle': 'CodeBuddy 历史会话 E2E', 'sessionId': sid, 'cwd': os.getcwd(), 'timestamp': now - 1500})
line({'type': 'message', 'role': 'user', 'sessionId': sid, 'cwd': os.getcwd(), 'timestamp': now - 1000,
      'content': [{'type': 'input_text', 'text': prompt}]})
line({'type': 'message', 'role': 'assistant', 'sessionId': sid, 'cwd': os.getcwd(), 'timestamp': now,
      'providerData': {'model': 'deepseek-v4.1-flash'},
      'content': [{'type': 'output_text', 'text': reply}]})
print(json.dumps({'type': 'result', 'subtype': 'success', 'is_error': False,
                  'result': reply, 'session_id': sid}, ensure_ascii=False))
"""
        with open(fake_cb, "w", encoding="utf-8") as f:
            f.write(cb_src)
        os.chmod(fake_cb, 0o755)

        fake_km = os.path.join(TMP, "bin", "fake_kimi_json")
        km_src = """#!/usr/bin/env python3
import json, os, sys, time
args = sys.argv[1:]
if '--version' in args:
    print('kimi 2.5.3-e2e'); sys.exit(0)
log = os.environ.get('FAKE_CLI_LOG')
if log:
    with open(log, 'a') as lf:
        lf.write(repr(args) + '|cwd=' + os.getcwd() + '\\n')
prompt = ''
if '--prompt' in args:
    i = args.index('--prompt')
    if i + 1 < len(args): prompt = args[i + 1]
elif '-p' in args:
    i = args.index('-p')
    if i + 1 < len(args): prompt = args[i + 1]
sid = None
for flag in ('--session', '-S'):
    if flag in args:
        i = args.index(flag)
        if i + 1 < len(args): sid = args[i + 1]
resumed = bool(sid)
if not sid: sid = 'session_e2e-kimi-1'
home = os.environ.get('KIMI_CODE_HOME') or os.path.join(os.path.expanduser('~'), '.kimi-code')
d = os.path.join(home, 'sessions', 'wd_e2e', sid)
os.makedirs(os.path.join(d, 'agents', 'main'), exist_ok=True)
now = int(time.time() * 1000)
state = {'id': sid, 'version': 2, 'cwd': os.getcwd(), 'archived': False,
         'agents': {'main': {'homedir': os.path.join(d, 'agents', 'main'), 'type': 'main'}},
         'title': 'Kimi 历史会话 E2E', 'lastPrompt': prompt,
         'createdAt': now - 1000, 'updatedAt': now}
with open(os.path.join(d, 'state.json'), 'w', encoding='utf-8') as fh:
    json.dump(state, fh, ensure_ascii=False)
wire = os.path.join(d, 'agents', 'main', 'wire.jsonl')
with open(wire, 'a', encoding='utf-8') as fh:
    fh.write(json.dumps({'type': 'profile.bind', 'modelAlias': 'deepseek/deepseek-flash',
                         'thinkingEffort': 'low'}, ensure_ascii=False) + '\\n')
    fh.write(json.dumps({'type': 'agent.message.appended', 'time': now - 500,
                         'message': {'message': {'role': 'user', 'content': [{'type': 'text', 'text': prompt}]},
                                     'meta': {'source': 'input'}}}, ensure_ascii=False) + '\\n')
    reply = ('KM:RESUMED:' if resumed else 'KM:NEW:') + prompt
    fh.write(json.dumps({'type': 'agent.message.appended', 'time': now,
                         'message': {'message': {'role': 'assistant',
                                                 'content': [{'type': 'think', 'text': 'hidden'},
                                                             {'type': 'text', 'text': reply}]},
                                     'meta': {'source': 'llm'}}}, ensure_ascii=False) + '\\n')
print(json.dumps({'role': 'meta', 'type': 'system.version', 'version': '2.5.3'}))
print(json.dumps({'role': 'assistant', 'content': reply}, ensure_ascii=False))
print(json.dumps({'role': 'meta', 'type': 'session.resume_hint', 'session_id': sid}))
"""
        with open(fake_km, "w", encoding="utf-8") as f:
            f.write(km_src)
        os.chmod(fake_km, 0o755)

        # codebuddy：空历史 -> 新会话（result JSON 提取 session_id）-> 列表/详情 -> 续聊
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "sessions",
                            {"agent": "codebuddy", "limit": 100})
        cbs = r.get("data") if isinstance(r, dict) else {}
        check("codebuddy sessions starts empty",
              st == 200 and r.get("ok") is True and (cbs or {}).get("items") == [] and
              (cbs or {}).get("total") == 0, (st, str(r)[:260]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "codebuddy", "command": fake_cb, "workdir": ""})
        check("config_set codebuddy fake json cli",
              st == 200 and r.get("ok") is True, (st, str(r)[:200]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "codebuddy", "prompt": "cb new", "model": "hy4.1-flash",
            "reasoning_effort": "low", "permission_mode": "plan"})
        cbd = r.get("data") if isinstance(r, dict) else {}
        check("codebuddy new session returns session metadata",
              st == 200 and r.get("ok") is True and
              cbd.get("reply") == "CB:NEW:cb new" and
              cbd.get("session_id") == "cb-e2e-session-1" and
              cbd.get("session_cwd") == cb_ws and os.path.isdir(cb_ws) and
              cbd.get("session_title") == "CodeBuddy 历史会话 E2E" and
              cbd.get("model") == "hy4.1-flash" and
              cbd.get("reasoning_effort") == "low" and cbd.get("permission_mode") == "plan",
              (st, str(r)[:500]))
        try:
            cblog = open(cli_log).read().strip().splitlines()[-1]
        except Exception:
            cblog = ""
        check("codebuddy run normalizes json args and workspace cwd",
              "'--output-format', 'json'" in cblog and "--no-session-persistence" not in cblog and
              "'--resume'" not in cblog and "|cwd=" + cb_ws in cblog, cblog[:400])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "sessions",
                            {"agent": "codebuddy", "limit": 100})
        cbs = r.get("data") if isinstance(r, dict) else {}
        cit = next((x for x in (cbs or {}).get("items", []) if x.get("id") == "cb-e2e-session-1"), None)
        check("codebuddy sessions lists new session",
              st == 200 and r.get("ok") is True and cit is not None and
              cit.get("title") == "CodeBuddy 历史会话 E2E" and
              cit.get("workspace") == "workspace" and cit.get("cwd") == cb_ws,
              str(cit)[:300])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "session_get",
                            {"agent": "codebuddy", "session_id": "cb-e2e-session-1"})
        cgd = r.get("data") if isinstance(r, dict) else {}
        cgm = (cgd or {}).get("messages") or []
        check("codebuddy session_get returns text messages",
              st == 200 and r.get("ok") is True and cgd.get("cwd") == cb_ws and
              cgd.get("model") == "deepseek-v4.1-flash" and len(cgm) >= 2 and
              any(m.get("role") == "user" and m.get("text") == "cb new" for m in cgm) and
              any(m.get("role") == "assistant" and m.get("text") == "CB:NEW:cb new" for m in cgm),
              (st, str(r)[:500]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "codebuddy", "prompt": "cb resume", "session_id": "cb-e2e-session-1"})
        cbd = r.get("data") if isinstance(r, dict) else {}
        check("codebuddy resumes session by id",
              st == 200 and r.get("ok") is True and
              cbd.get("reply") == "CB:RESUMED:cb resume" and
              cbd.get("session_id") == "cb-e2e-session-1" and
              cbd.get("session_cwd") == cb_ws and
              cbd.get("session_title") == "CodeBuddy 历史会话 E2E", (st, str(r)[:400]))
        try:
            cbclog = open(cli_log).read().strip().splitlines()[-1]
        except Exception:
            cbclog = ""
        check("codebuddy resume passes --resume and recorded cwd",
              "'--resume', 'cb-e2e-session-1'" in cbclog and "|cwd=" + cb_ws in cbclog,
              cbclog[:400])
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "codebuddy", "prompt": "cb missing", "session_id": "cb-missing-e2e"})
        check("codebuddy resume missing session fails",
              st == 200 and isinstance(r, dict) and r.get("ok") is False and
              "无法读取历史会话" in (r.get("error") or ""), str(r)[:240])

        # kimi：stream-json 解析 session_id / 文本 -> 列表/详情 -> 续聊
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "kimi", "command": fake_km})
        check("config_set kimi fake stream cli",
              st == 200 and r.get("ok") is True, (st, str(r)[:200]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "kimi", "prompt": "km new", "permission_mode": "plan"})
        kmd = r.get("data") if isinstance(r, dict) else {}
        check("kimi new session returns session metadata",
              st == 200 and r.get("ok") is True and
              kmd.get("reply") == "KM:NEW:km new" and
              kmd.get("session_id") == "session_e2e-kimi-1" and
              kmd.get("session_cwd") == km_ws and os.path.isdir(km_ws) and
              kmd.get("session_title") == "Kimi 历史会话 E2E" and
              kmd.get("permission_mode") == "plan", (st, str(r)[:500]))
        try:
            kmlog = open(cli_log).read().strip().splitlines()[-1]
        except Exception:
            kmlog = ""
        check("kimi run normalizes stream-json args and workspace cwd",
              "'--output-format', 'stream-json'" in kmlog and
              "'--prompt', 'km new'" in kmlog and "'--plan'" in kmlog and
              "|cwd=" + km_ws in kmlog, kmlog[:400])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "sessions",
                            {"agent": "kimi", "limit": 100})
        kms = r.get("data") if isinstance(r, dict) else {}
        kit = next((x for x in (kms or {}).get("items", []) if x.get("id") == "session_e2e-kimi-1"), None)
        check("kimi sessions lists new session",
              st == 200 and r.get("ok") is True and kit is not None and
              kit.get("title") == "Kimi 历史会话 E2E" and
              kit.get("workspace") == "workspace" and kit.get("cwd") == km_ws,
              str(kit)[:300])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "session_get",
                            {"agent": "kimi", "session_id": "session_e2e-kimi-1"})
        kgd = r.get("data") if isinstance(r, dict) else {}
        kgm = (kgd or {}).get("messages") or []
        check("kimi session_get returns text messages",
              st == 200 and r.get("ok") is True and kgd.get("cwd") == km_ws and
              kgd.get("model") == "deepseek/deepseek-flash" and
              kgd.get("reasoning_effort") == "low" and len(kgm) >= 2 and
              any(m.get("role") == "user" and m.get("text") == "km new" for m in kgm) and
              any(m.get("role") == "assistant" and m.get("text") == "KM:NEW:km new" for m in kgm) and
              "hidden" not in json.dumps(kgd, ensure_ascii=False),
              (st, str(r)[:500]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "kimi", "prompt": "km resume", "session_id": "session_e2e-kimi-1"})
        kmd = r.get("data") if isinstance(r, dict) else {}
        check("kimi resumes session by id",
              st == 200 and r.get("ok") is True and
              kmd.get("reply") == "KM:RESUMED:km resume" and
              kmd.get("session_id") == "session_e2e-kimi-1" and
              kmd.get("session_cwd") == km_ws and
              kmd.get("session_title") == "Kimi 历史会话 E2E", (st, str(r)[:400]))
        try:
            kmclog = open(cli_log).read().strip().splitlines()[-1]
        except Exception:
            kmclog = ""
        check("kimi resume passes --session and recorded cwd",
              "'--session', 'session_e2e-kimi-1'" in kmclog and "|cwd=" + km_ws in kmclog,
              kmclog[:400])
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "agent": "kimi", "prompt": "km missing", "session_id": "session-missing-e2e"})
        check("kimi resume missing session fails",
              st == 200 and isinstance(r, dict) and r.get("ok") is False and
              "无法读取历史会话" in (r.get("error") or ""), str(r)[:240])
        # 恢复默认 agent codebuddy 的通用假 CLI（后续 AI 测试/长提示词用例依赖 ECHO/LEN 输出）
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                            {"agent": "codebuddy", "command": fake})
        check("restore codebuddy fake cli", st == 200 and r.get("ok") is True, (st, str(r)[:200]))

        # 6) 长提示词（>32KB SYSOP 单帧，走 gzip 压缩/解压）
        big = "A" * 80000 + "TAIL"
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {"prompt": big})
        rdata = r.get("data") if isinstance(r, dict) else {}
        check("run large prompt >32KB", st == 200 and r.get("ok") is True and
              rdata.get("reply") == "LEN=80004 TAIL=True",
              (st, str(r)[:300]))

        # 7) AI provider agent-plugin：配置/校验
        st, js = adm.raw("GET", "/api/v1/ai/config")
        cfg = unwrap(js)
        provs = {x.get("key"): x for x in (cfg.get("providers") or []) if isinstance(x, dict)}
        check("provider catalog has agent-plugin",
              "agent-plugin" in provs and provs["agent-plugin"].get("kind") == "agent" and
              provs["agent-plugin"].get("requires_key") is False, str(provs.get("agent-plugin")))

        st, js = adm.raw("PUT", "/api/v1/ai/config", {
            "provider": "agent-plugin", "agent_devid": "", "agent_plugin": "coding-agent",
            "agent_op": "run", "agent_write": True})
        check("agent config requires devid", st == 400, (st, str(js)[:200]))
        st, js = adm.raw("PUT", "/api/v1/ai/config", {
            "provider": "agent-plugin", "agent_devid": "no-such-device",
            "agent_plugin": "coding-agent", "agent_op": "run", "agent_write": True})
        check("agent config rejects unknown device", st == 400, (st, str(js)[:200]))
        st, js = adm.raw("PUT", "/api/v1/ai/config", {
            "provider": "agent-plugin", "agent_devid": "dev1", "agent_plugin": "bad id!",
            "agent_op": "run", "agent_write": True})
        check("agent config rejects bad plugin id", st == 400, (st, str(js)[:200]))
        st, js = adm.raw("PUT", "/api/v1/ai/config", {
            "provider": "agent-plugin", "agent_devid": "dev1", "agent_plugin": "coding-agent",
            "agent_op": "run", "agent_write": True, "model": "m-ai"})
        cfg = unwrap(js)
        check("agent config saved ready",
              st == 200 and cfg.get("ready") is True and cfg.get("kind") == "agent" and
              cfg.get("agent_devid") == "dev1" and cfg.get("agent_plugin") == "coding-agent" and
              cfg.get("agent_op") == "run" and cfg.get("agent_write") is True,
              (st, str(js)[:320]))

        # 未登录访问 AI 接口 -> 401/403
        try:
            urllib.request.urlopen(relay.base + "/api/v1/ai/config", timeout=3).close()
            anon = 200
        except urllib.error.HTTPError as e:
            anon = e.code
        check("anonymous AI config denied", anon in (401, 403), anon)

        # 8) AI 测试连接
        st, js = adm.raw("POST", "/api/v1/ai/test", {})
        check("AI test via agent plugin",
              st == 200 and js.get("ok") is True and js.get("kind") == "agent" and
              js.get("agent_plugin") == "coding-agent" and js.get("agent_devid") == "dev1" and
              "只回复两个字" in (js.get("reply") or "") and isinstance(js.get("latency_ms"), (int, float)),
              (st, str(js)[:360]))

        # 9) AI 对话（经设备插件 run）
        st, js = adm.raw("POST", "/api/v1/ai/chat",
                         {"messages": [{"role": "user", "content": "你好，做个自我介绍"}]})
        reply = (js or {}).get("reply", "")
        check("AI chat via agent plugin",
              st == 200 and isinstance(js, dict) and "LEN=" in reply and not js.get("error"),
              (st, str(js)[:360]))

        # 10) 插件 IDE AI 调用链路（模型输出不是合法 JSON 时应回 502 而不是未配置/403）
        st, js = adm.raw("POST", "/api/v1/plugin-ide/ai", {"mode": "generate", "intent": "日志查看插件"})
        check("plugin IDE AI reaches agent plugin",
              st in (200, 422, 502) and "未配置" not in json.dumps(js, ensure_ascii=False) and
              "ai.chat" not in json.dumps(js, ensure_ascii=False),
              (st, str(js)[:360]))

        # 11) 非写操作（agent_write=false）走只读 plugin_call：run 是写 op，应被设备拒绝
        st, js = adm.raw("PUT", "/api/v1/ai/config", {
            "provider": "agent-plugin", "agent_devid": "dev1", "agent_plugin": "coding-agent",
            "agent_op": "run", "agent_write": False, "model": ""})
        cfg = unwrap(js)
        check("agent config write=false saved", st == 200 and cfg.get("agent_write") is False and
              cfg.get("ready") is True, (st, str(js)[:240]))
        st, js = adm.raw("POST", "/api/v1/ai/chat", {"messages": [{"role": "user", "content": "你好"}]})
        check("write=false rejects write op", st == 502 and bool((js or {}).get("error")),
              (st, str(js)[:260]))
    finally:
        stop(agent)
        if relay is not None:
            relay.stop()
    return finish()


if __name__ == "__main__":
    sys.exit(main())
