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


def main():
    shutil.rmtree(LOG, ignore_errors=True)
    for d in (TMP, os.path.join(TMP, "etc"), os.path.join(TMP, "files"),
              os.path.join(TMP, "plugins"), os.path.join(TMP, "bin")):
        os.makedirs(d, exist_ok=True)
    cli_log = os.path.join(TMP, "cli_args.txt")
    fake = os.path.join(TMP, "bin", "codebuddy-code")
    with open(fake, "w") as f:
        f.write("#!/usr/bin/env python3\n"
                "import os, sys\n"
                "args = sys.argv[1:]\n"
                "if '--version' in args or '-V' in args:\n"
                "    print('codebuddy-code 9.9.9')\n"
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
              "node_version" in sd, str(sd)[:300])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "probe",
                            {"agent": "custom", "check_updates": True})
        ci = ((r.get("data") or {}).get("items") or []) if isinstance(r, dict) else []
        check("probe agent filter + latest check",
              st == 200 and len(ci) == 1 and ci[0].get("agent") == "custom" and
              ci[0].get("latest_version") == "" and "npm_package" in (ci[0].get("latest_error") or ""),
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
        check("schema v5 tabs",
              st == 200 and schema.get("schema_version") == 5 and
              tids == ["overview", "codebuddy", "kimi", "deepseek", "custom"],
              (st, str(schema)[:260]))
        cb_tab = next((t for t in (tc.get("tabs") or []) if t.get("id") == "codebuddy"), {})
        cb_cards = {c.get("id"): c for c in (cb_tab.get("cards") or [])}
        cfg_card = cb_cards.get("config_codebuddy") or {}
        cfg_keys = [f.get("key") for f in (cfg_card.get("fields") or []) if isinstance(f, dict)]
        check("schema model config fields",
              all(k in cfg_keys for k in ("api_key", "base_url", "model", "reasoning_effort",
                                          "context_window", "permission_mode", "clear_api_key")),
              cfg_keys)
        adv_card = cb_cards.get("adv_codebuddy") or {}
        adv_keys = [f.get("key") for f in (adv_card.get("fields") or []) if isinstance(f, dict)]
        check("schema advanced config collapsed",
              adv_card.get("default_collapsed") is True and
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
              "--print" in args_text and "--no-session-persistence" in args_text and
              "--permission-mode" in args_text and "acceptEdits" in args_text and
              "--effort" in args_text and "high" in args_text and
              "--context-window" in args_text and "400k" in args_text, args_text[-400:])

        # 5b) deepseek(dsh)：--profile headless + --patch 模型/推理强度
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
              rd.get("reply") == "ECHO:deep check" and rd.get("model") == "deepseek-v4-pro",
              (st, str(r)[:300]))
        try:
            dl = open(cli_log).read().strip().splitlines()[-1]
        except Exception:
            dl = ""
        check("deepseek args use headless + patch",
              "'--profile', 'headless', '--patch'" in dl and "profile.patch.yml" in dl,
              dl[:300])
        patch_found = []
        for root, _dirs, files in os.walk(TMP):
            for fn in files:
                if fn == "profile.patch.yml":
                    patch_found.append(os.path.join(root, fn))
        ptext = open(patch_found[0], encoding="utf-8").read() if patch_found else ""
        check("deepseek patch has model/effort",
              bool(patch_found) and "deepseek-v4-pro" in ptext and
              'reasoningEffort: "high"' in ptext and "sk-ds-e2e" not in ptext,
              ptext[:300])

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
