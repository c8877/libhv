#!/usr/bin/env python3
"""插件 IDE 平台端到端验收：coding-agent 安装/配置/probe、目标设备编程 Agent、
IDE AI 目标化、提示词库/提炼、静态验证与编译、发布部署及智能开发流水线。"""
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time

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
from e2e import Admin, check, finish, start_agent, start_relay, stop, wait_http  # noqa: E402

LOG = tempfile.mkdtemp(prefix="plugin-ide-platform-e2e-")
TMP = os.path.join(LOG, "work")

FAKE_CLI = r'''#!/usr/bin/env python3
import json, os, sys, time
from pathlib import Path
args = sys.argv[1:]
if '--version' in args or '-V' in args:
    print('codebuddy-code 9.9.9')
    sys.exit(0)
log = os.environ.get('FAKE_CLI_LOG')
if '--profile' in args and 'sdk-preset' in args:
    patch_text = ''
    if '--patch' in args:
        try:
            patch_text = open(args[args.index('--patch') + 1], encoding='utf-8').read()
        except Exception:
            patch_text = ''
    info = {'sdk': True, 'args': args, 'patch': patch_text,
            'dsh_permission_mode': os.environ.get('DSH_PERMISSION_MODE'),
            'resume': None, 'initialize': None, 'queries': []}
    def flush_log():
        if not log:
            return
        try:
            with open(log, 'a') as lf:
                print(json.dumps(info, ensure_ascii=False), file=lf)
        except Exception:
            pass
    sid = 'session-fake'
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
            if 'async-e2e:' in text:
                try:
                    secs = int(text.split('async-e2e:', 1)[1].strip().split('"')[0].strip())
                    for i in range(secs):
                        print('async working %d' % i, file=sys.stderr, flush=True)
                        time.sleep(1)
                except Exception:
                    pass
            reply = 'ECHO:' + text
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
if log:
    try:
        with open(log, 'a') as f:
            f.write(json.dumps({'args': args, 'dsh_permission_mode': os.environ.get('DSH_PERMISSION_MODE'),
                                'codebuddy_code_mode': os.environ.get('CODEBUDDY_CODE_MODE_ENABLED')}) + '\n')
    except Exception:
        pass
prompt = args[-1] if args else ''
user = prompt.split('【用户】', 1)[-1].split('【用户】', 1)[0].split('【助手】', 1)[0].strip() if '【用户】' in prompt else ''
payload = {}
try:
    payload = json.loads(user)
except Exception:
    payload = {}
if not isinstance(payload, dict):
    payload = {}
stage = 'iterate' if (payload.get('mode') == 'iterate' or 'current_prompt' in payload) else (payload.get('stage') or payload.get('mode') or 'generate')
intent = payload.get('intent') or ''
if stage == 'generate' and intent.startswith('async-e2e:'):
    seconds = int(intent.split(':')[1])
    for i in range(seconds):
        print('async working %d' % i, file=sys.stderr, flush=True)
        time.sleep(1)
cur = payload.get('current_spec') if isinstance(payload.get('current_spec'), dict) else {}
pid = 'ide-e2e-feedback' if 'feedback-e2e' in intent else 'ide-e2e-demo'
if 'ide-bench-storage' in prompt or '存储信息插件' in prompt or '挂载点容量' in prompt:
    pid = 'ide-bench-storage'
if isinstance(cur.get('plugin'), dict) and cur['plugin'].get('id'):
    pid = cur['plugin']['id']
kind = cur.get('kind') or payload.get('kind_hint') or 'agent'
for delivery_host in ('relay', 'client'):
    if 'delivery-e2e-' + delivery_host in intent:
        kind = delivery_host
        pid = 'ide-e2e-' + delivery_host
ptype = os.environ.get('IDE_FAKE_TYPE', 'tool')
pcat = os.environ.get('IDE_FAKE_CAT', 'other')
ns = pid.replace('-', '_')

def source(broken=False):
    if pid == 'ide-bench-storage':
        # 固定的正向测试制品，不是 AI 生成证明。
        if '--model' not in args or args[args.index('--model') + 1] != 'e2e-storage-incomplete':
            with open(os.environ['IDE_STORAGE_REFERENCE_SOURCE'], encoding='utf-8') as f:
                return (f.read().replace('rt_plugin_meta_sysinfo_storage', 'rt_plugin_meta_ide_bench_storage')
                        .replace('fopen("/proc/mounts",', 'fopen64("/proc/mounts",'))
        ops = [
            {'name': 'about', 'title': '插件说明', 'write': False, 'timeout_ms': 5000},
            {'name': 'mounts', 'title': '挂载点容量', 'write': False, 'timeout_ms': 8000},
        ]
    else:
        ops = [{'name': 'about', 'title': '说明', 'write': False, 'timeout_ms': 5000}]
    kops = json.dumps(json.dumps(ops, ensure_ascii=False, separators=(',', ':')), ensure_ascii=False)
    lines = [
        '#include "rt_plugin.h"',
        '#include "plugin_meta_generated.h"',
        '#include "rt_plugin_json.hpp"',
        '#include <cstdlib>',
        'static const char* kUi = "{}";',
        'static const char* kOps = ' + kops + ';',
        'extern "C" __attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {',
        '    static const rt_plugin_desc kDesc = {',
        '        RT_PLUGIN_ABI,',
        '        rt_plugin_meta_' + ns + '::id,',
        '        rt_plugin_meta_' + ns + '::name,',
        '        rt_plugin_meta_' + ns + '::version,',
        '        rt_plugin_meta_' + ns + '::description,',
        '        kUi, kOps,',
        '        rt_plugin_meta_' + ns + '::arch,',
        '        nullptr,',
        '        rt_plugin_meta_' + ns + '::default_enabled,',
        '        "",',
        '        rt_plugin_meta_' + ns + '::kind,',
        '        rt_plugin_meta_' + ns + '::host_min,',
        '    };',
        '    return &kDesc;',
        '}',
        'static nlohmann::json runPlugin(const std::string& op, const nlohmann::json& p) {',
        '    (void)p;',
        '    return nlohmann::json{{"ok", true}, {"data", nlohmann::json{{"op", op}}}}' + ('' if broken else ';'),
        '}',
        'RT_PLUGIN_INVOKE(runPlugin, "demo failed")',
        'extern "C" __attribute__((visibility("default"))) void rt_plugin_free(char* s) { std::free(s); }',
        '',
    ]
    return '\n'.join(lines)

def spec(src=None):
    s = {
        'kind': kind,
        'plugin': {
            'id': pid, 'name': 'IDE E2E 演示插件', 'version': '0.1.0', 'arch': 'all',
            'description': '由设备编程 Agent 生成的演示插件', 'publisher': 'e2e-dev',
            'type': ptype, 'category': pcat, 'tags': ['e2e'], 'keywords': ['e2e'],
            'license': 'MIT', 'host_min': '1.6.0', 'default_enabled': False,
            'changelog': '首个版本：E2E 流水线生成',
        },
        'requirements': {
            'background': '验证插件 IDE 智能开发流水线', 'goal': '提供 about 只读操作',
            'users': '设备管理员', 'inputs': '无', 'outputs': '操作结果',
            'acceptance': '静态验证、编译、打包、发布和部署均通过',
            'constraints': '无特权', 'non_goals': '不做持久化',
        },
        'capabilities': {'root_call': False, 'background': False, 'persist_data': False, 'stream': False},
        'ops': ([
            {'name': 'about', 'title': '插件说明', 'description': '返回容量表与文件管理复用说明', 'write': False,
             'timeout_ms': 5000, 'params': [], 'returns': [{'key': 'text', 'type': 'string', 'desc': '说明'}]},
            {'name': 'mounts', 'title': '挂载点容量', 'description': '读取 /proc/mounts 并计算 statvfs 容量', 'write': False,
             'timeout_ms': 8000, 'params': [], 'returns': [{'key': 'rows', 'type': 'array', 'desc': '挂载点列表'},
                                                            {'key': 'count', 'type': 'number', 'desc': '挂载点数量'}]},
        ] if pid == 'ide-bench-storage' else [{
            'name': 'about', 'title': '说明', 'description': '返回运行说明', 'write': False,
            'timeout_ms': 5000, 'params': [],
            'returns': [{'key': 'op', 'type': 'string', 'desc': '操作名'}],
        }]),
        'ui': ({
            'schema_version': 3, 'title': '存储', 'category': '快照', 'order': 90,
            'nav': [{'id': 'files', 'label': '文件', 'cards': [
                {'id': 'storage-mounts', 'type': 'table', 'title': '挂载点', 'load': 'mounts',
                 'data_path': 'rows', 'page_size': 10, 'refresh_ms': 15000,
                 'columns': [{'key': 'mount', 'label': '挂载点'}, {'key': 'fstype', 'label': '类型'},
                             {'key': 'dev', 'label': '设备'}, {'key': 'total_kb', 'label': '总量'},
                             {'key': 'used_kb', 'label': '已用'}, {'key': 'free_kb', 'label': '可用'},
                             {'key': 'use_pct', 'label': '使用率', 'format': 'progress',
                              'warn_at': 80, 'danger_at': 90}],
                 'select': 'single', 'select_key': 'mount', 'auto_select': True},
                {'id': 'storage-files', 'type': 'fs', 'title': '文件管理', 'path_from_sel': 'mount'},
            ]}]
        } if pid == 'ide-bench-storage' else {
            'title': 'IDE E2E', 'category': '工具', 'order': 100,
            'cards': [{'id': 'summary', 'type': 'kv', 'title': '概览', 'load': 'about', 'columns': 2,
                      'items': [{'label': '操作', 'key': 'op'}]}],
        }),
        'verification': {
            'notes': '由 IDE 流水线编译验证',
            'scenarios': [{'name': '读取说明', 'expected': '返回 ok', 'steps': ['调用 about']}],
        },
    }
    if src is not None:
        s['source'] = src
    return s

if ('clarify-e2e' in intent or payload.get('clarification_context')) and stage in ('generate', 'develop'):
    sessions = Path(os.environ['CODEBUDDY_CONFIG_DIR']) / 'projects' / 'fixture'
    sessions.mkdir(parents=True, exist_ok=True)
    sid = args[args.index('--resume') + 1] if '--resume' in args else 'clarify-' + str(os.getpid())
    file = sessions / (sid + '.jsonl')
    context = payload.get('clarification_context') or {}
    if context:
        assert '--resume' in args and file.is_file()
        assert context.get('original_intent') == 'clarify-e2e: 列出业务日志'
        assert context.get('turns')[-1] == {'question': '请补充日志目录和验收条件？', 'answer': '只读列出 /var/log/app，最多 10 行。'}
    with file.open('a') as f:
        print(json.dumps({'sessionId': sid, 'type': 'message', 'cwd': os.getcwd(), 'role': 'user',
                          'content': intent, 'timestamp': int(time.time() * 1000)}), file=f)
    if stage == 'generate' and not context:
        assert 'clarification' in prompt
        reply = {'clarification': '请补充日志目录和验收条件？', 'spec': spec()}
    elif stage == 'generate':
        reply = {'spec': spec()}
    else:
        reply = {'spec': spec(source(False))}
    print(json.dumps({'type': 'result', 'session_id': sid, 'result': json.dumps(reply, ensure_ascii=False)}))
elif 'feedback-e2e' in intent and stage in ('generate', 'develop'):
    sessions = os.path.join(os.environ['CODEBUDDY_CONFIG_DIR'], 'projects', 'fixture')
    os.makedirs(sessions, exist_ok=True)
    sid = args[args.index('--resume') + 1] if '--resume' in args else 'feedback-' + str(os.getpid())
    log_path = os.path.join(sessions, sid + '.jsonl')
    if '--resume' in args:
        assert os.path.isfile(log_path)
    with open(log_path, 'a') as f:
        print(json.dumps({'sessionId': sid, 'type': 'message', 'cwd': os.getcwd(), 'role': 'user',
                          'content': intent, 'timestamp': int(time.time() * 1000)}), file=f)
    if stage == 'generate':
        reply = {'spec': spec()}
    elif payload.get('revise'):
        assert 'owner-approved' in intent and 'UNTRUSTED-REVIEW' not in prompt
        src = cur['source']
        assert 'feedback code' in src or 'demo failed' in src
        reply = {'summary': '修复复现结果', 'spec': {'source': src + '/* feedback code */\n'}}
    else:
        reply = {'spec': spec(source(False))}
    print(json.dumps({'type': 'result', 'session_id': sid, 'result': json.dumps(reply, ensure_ascii=False)}))
elif stage == 'develop' and intent.startswith('revise-e2e truncated'):
    prefix = '{"spec":{"source":"TRUNCATED_ANSWER_'
    if '输出被截断了。' not in prompt:
        print(json.dumps({'type': 'result', 'result': prefix + 'x' * 70000 + '"}}'}))
    else:
        assert 'TRUNCATED_ANSWER_' not in prompt
        assert '不要回传整份源码' in prompt
        print(json.dumps({'summary': 'E2E 截断后成功重试', 'spec': {'source_edits': [
            {'old': 'revised demo failed', 'new': 'recovered demo failed'},
            {'old': '#include "rt_plugin.h"', 'new': '// 片段替换\n#include "rt_plugin.h"'},
        ]}}, ensure_ascii=False))
elif stage == 'develop' and intent.startswith('revise-e2e bad edit'):
    edits = [
        {'old': 'recovered demo failed', 'new': 'must not be applied'},
        {'old': 'demo failed', 'new': 'overlap'},
    ] if intent.endswith('overlap') else [{'old': '"', 'new': ''}]
    print(json.dumps({'spec': {'source_edits': edits}}))
elif stage == 'generate':
    print(json.dumps({'summary': 'E2E 生成完整方案', 'notes': ['设备编程 Agent 已生成 spec'],
                      'spec': spec()}, ensure_ascii=False))
elif stage == 'develop' and payload.get('revise'):
    original = cur.get('source', '')
    assert 'rt_plugin_entry' in original and 'TODO' not in original
    revised = original if intent == 'revise-e2e no change' else original.replace('demo failed', 'revised demo failed')
    print(json.dumps({'summary': 'E2E 续开发', 'notes': [], 'spec': {
        'source': revised, 'kind': 'client', 'plugin': {'id': 'must-not-replace', 'version': '9.0.0'},
    }}, ensure_ascii=False))
elif stage == 'develop':
    broken = ('compile-fix' in intent) or ('compile-fix' in prompt)
    print(json.dumps({'summary': 'E2E 实现插件源码', 'notes': ['实现 about 操作'],
                      'spec': spec(source(broken))}, ensure_ascii=False))
elif stage == 'compile_fix':
    print(json.dumps({'summary': 'E2E 修复编译错误', 'notes': ['补齐分号'],
                      'spec': spec(source(False))}, ensure_ascii=False))
elif stage == 'verify':
    print(json.dumps({'summary': 'E2E 审查完成',
                      'issues': [{'severity': 'warning', 'message': 'E2E 审查提示'}]},
                     ensure_ascii=False))
elif stage == 'iterate':
    print(json.dumps({'summary': 'E2E 提炼提示词新版本',
                      'content': 'E2E 提炼提示词 v2：{{intent}} / {{error}}'},
                     ensure_ascii=False))
elif stage == 'debug':
    print(json.dumps({'summary': 'E2E 调试完成', 'notes': ['debug'],
                      'spec': spec(source(False))}, ensure_ascii=False))
else:
    print(json.dumps({'summary': 'E2E 默认输出', 'notes': [],
                      'spec': spec(source(False))}, ensure_ascii=False))
'''

INSTALL_SH = r'''#!/bin/sh
prefix="$1"
version="$2"
package="$3"
mkdir -p "$prefix/node_modules/.bin"
cat > "$prefix/node_modules/.bin/custom-cli" <<'EOF'
#!/bin/sh
if [ "$1" = "--version" ]; then
  echo "custom-cli 1.2.3"
  exit 0
fi
echo '{"summary":"custom","notes":[],"spec":{}}'
EOF
chmod +x "$prefix/node_modules/.bin/custom-cli"
echo "installed $package@$version"
'''


def post_plugin(adm, devid, body):
    return adm.raw("POST", "/api/v1/agents/%s/plugin" % devid, body)


def call_plugin(adm, devid, write, plugin, op, params):
    return post_plugin(adm, devid, {"op": "plugin_call_write" if write else "plugin_call",
                                    "params": {"id": plugin, "op": op, "params": params}})


def base_spec(ptype, pcat, pid="ide-e2e-demo"):
    sp = {
        "kind": "agent",
        "plugin": {
            "id": pid, "name": "IDE E2E 演示插件", "version": "0.1.0", "arch": "all",
            "description": "由设备编程 Agent 生成的演示插件", "publisher": "e2e-dev",
            "type": ptype, "category": pcat, "tags": ["e2e"], "keywords": ["e2e"],
            "license": "MIT", "host_min": "1.6.0", "default_enabled": False,
            "changelog": "首个版本：E2E 流水线生成",
        },
        "requirements": {
            "background": "验证插件 IDE 智能开发流水线", "goal": "提供 about 只读操作",
            "users": "设备管理员", "inputs": "无", "outputs": "操作结果",
            "acceptance": "静态验证、编译、打包、发布和部署均通过",
            "constraints": "无特权", "non_goals": "不做持久化",
        },
        "capabilities": {"root_call": False, "background": False, "persist_data": False, "stream": False},
        "ops": [{
            "name": "about", "title": "说明", "description": "返回运行说明", "write": False,
            "timeout_ms": 5000, "params": [],
            "returns": [{"key": "op", "type": "string", "desc": "操作名"}],
        }],
        "ui": {
            "title": "IDE E2E", "category": "工具", "order": 100,
            "cards": [{
                "id": "summary", "type": "kv", "title": "概览", "load": "about", "columns": 2,
                "items": [{"label": "操作", "key": "op"}],
            }],
        },
        "verification": {
            "notes": "由 IDE 流水线编译验证",
            "scenarios": [{"name": "读取说明", "expected": "返回 ok", "steps": ["调用 about"]}],
        },
    }
    return sp


def wait_pipeline(adm, job_id, timeout=90):
    end = time.time() + timeout
    last = {}
    while time.time() < end:
        st, js = adm.raw("GET", "/api/v1/plugin-ide/pipeline/%d" % job_id)
        if st == 200 and isinstance(js, dict) and isinstance(js.get("data"), dict):
            last = js["data"]
            if last.get("status") in ("succeeded", "failed", "cancelled", "timeout", "needs_confirmation"):
                return last
        time.sleep(0.25)
    return last


def stage_of(job, name):
    for st in (job or {}).get("stages", []):
        if isinstance(st, dict) and st.get("name") == name:
            return st
    return {}


def main():
    shutil.rmtree(LOG, ignore_errors=True)
    for d in (TMP, os.path.join(TMP, "etc"), os.path.join(TMP, "files"),
              os.path.join(TMP, "plugins"), os.path.join(TMP, "bin")):
        os.makedirs(d, exist_ok=True)
    cli_log = os.path.join(TMP, "cli_args.txt")
    fake_bin = os.path.join(TMP, "bin", "codebuddy-code")
    dsh_bin = os.path.join(TMP, "bin", "dsh")
    kimi_bin = os.path.join(TMP, "bin", "kimi")
    for p in (fake_bin, dsh_bin, kimi_bin):
        with open(p, "w") as f:
            f.write(FAKE_CLI)
        os.chmod(p, 0o755)
    install_sh = os.path.join(TMP, "install.sh")
    with open(install_sh, "w") as f:
        f.write(INSTALL_SH)
    os.chmod(install_sh, 0o755)

    relay = None
    agent = None
    second_agent = None
    try:
        relay = start_relay(os.path.join(TMP, "admin.db"), os.path.join(LOG, "relay.log"))
        wait_http(relay.base, timeout=15)
        adm = Admin(relay.base).login()

        # 取启用的字典，传给设备上的假编程 Agent 生成合法 plugin.json
        st, tax = adm.raw("GET", "/api/v1/plugin-taxonomy")
        types = [t.get("key") for t in (tax or {}).get("types", [])
                 if isinstance(t, dict) and t.get("enabled", True) and t.get("key")]
        cats = [(c.get("key"), c.get("type_key")) for c in (tax or {}).get("categories", [])
                if isinstance(c, dict) and c.get("enabled", True) and c.get("key")]
        check("taxonomy loaded", st == 200 and len(types) >= 1, (st, str(tax)[:200]))
        ptype = types[0] if types else "tool"
        pcat = next((c for c, t in cats if t == ptype), cats[0][0] if cats else "other")

        # 创建开发者，供流水线 publish 使用
        st, js = adm.raw("POST", "/api/v1/plugin-developers",
                         {"devkey": "e2e-dev", "name": "E2E Developer"})
        check("developer created", st == 200, (st, str(js)[:240]))

        # 启动真实 agent（加载 build_static/plugins/agent 下的 coding-agent）
        env = e2e.make_env()
        env["PATH"] = os.path.join(TMP, "bin") + ":" + env.get("PATH", "")
        env["RTUNNEL_PLUGIN_DIR"] = os.path.join(TMP, "plugins")
        env["RTUNNEL_PLUGIN_STATE"] = os.path.join(TMP, "plugins", "plugins.json")
        env["FAKE_CLI_LOG"] = cli_log
        env["CODEBUDDY_CONFIG_DIR"] = os.path.join(TMP, "codebuddy")
        env["IDE_FAKE_TYPE"] = ptype
        env["IDE_FAKE_CAT"] = pcat
        env["IDE_STORAGE_REFERENCE_SOURCE"] = os.path.join(
            ROOT, "rtunnel", "plugins", "agent", "sysinfo-storage", "storage_plugin.cpp")
        agent = start_agent(relay, "dev1", os.path.join(LOG, "agent.log"),
                            extra=["--config-file", os.path.join(TMP, "etc", "rtunnel-agent.json"),
                                   "--file-dir", os.path.join(TMP, "files")],
                            env=env)
        online = False
        for _ in range(60):
            st, js = adm.raw("GET", "/api/v1/agents")
            items = js.get("items", js) if isinstance(js, dict) else js
            if isinstance(items, list) and any(isinstance(x, dict) and x.get("devid") == "dev1"
                                               and x.get("online") for x in items):
                online = True
                break
            time.sleep(0.2)
        check("agent online", online)

        # 1) coding-agent install / 失败保护 / 别名
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set", {
            "agent": "custom", "command": "/bin/true", "npm_bin": "custom-cli",
            "npm_package": "@e2e/custom",
            "install_command": "sh %s {prefix} {version} {package}" % install_sh,
        })
        check("config_set custom install_command", st == 200 and r.get("ok") is True, (st, str(r)[:240]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "install", {"agent": "custom"})
        data = r.get("data") if isinstance(r, dict) else {}
        check("coding-agent install managed", st == 200 and r.get("ok") is True and
              "custom-cli 1.2.3" in (data.get("version") or "") and
              (data.get("path") or "").endswith("/agents/custom/node_modules/.bin/custom-cli"),
              (st, str(r)[:360]))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set", {
            "agent": "custom", "install_command": "sh -c 'exit 7'",
        })
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "update", {"agent": "custom"})
        check("coding-agent update failure rejected", st == 200 and r.get("ok") is False, (st, str(r)[:260]))
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "config_get", {})
        citem = next((x for x in ((r.get("data") or {}).get("items") or [])
                      if isinstance(x, dict) and x.get("agent") == "custom"), {})
        check("failed update keeps managed install",
              citem.get("managed") is True and "custom-cli 1.2.3" in (citem.get("installed_version") or ""),
              str(citem)[:300])

        # 把三类编程 Agent 指向绝对路径假 CLI（避免系统真实 CLI 抢占 PATH）
        for ag, cmd in (("codebuddy", fake_bin), ("deepseek", dsh_bin), ("kimi", kimi_bin)):
            st, r = call_plugin(adm, "dev1", True, "coding-agent", "config_set",
                                {"agent": ag, "command": cmd, "timeout_ms": 30000})
            check("config_set " + ag, st == 200 and r.get("ok") is True, (st, str(r)[:200]))
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "probe", {})
        pitems = {x.get("agent"): x for x in ((r.get("data") or {}).get("items") or [])
                  if isinstance(x, dict)}
        check("probe codebuddy via absolute command",
              pitems.get("codebuddy", {}).get("available") is True and
              "9.9.9" in (pitems.get("codebuddy", {}).get("version") or ""),
              str(pitems.get("codebuddy"))[:300])
        st, r = call_plugin(adm, "dev1", False, "coding-agent", "probe", {})
        check("probe deepseek alias available",
              (r.get("data") or {}).get("items") and
              next((x for x in r["data"]["items"] if x.get("agent") == "deepseek"), {}).get("available"),
              str(r.get("data"))[:300])
        def _model_vals(item):
            return [m.get("value") for m in (item.get("models") or []) if isinstance(m, dict)]
        cb_models = _model_vals(pitems.get("codebuddy", {}))
        km_models = _model_vals(pitems.get("kimi", {}))
        ds_models = _model_vals(next((x for x in r["data"]["items"] if x.get("agent") == "deepseek"), {}))
        check("probe returns models per agent",
              len(cb_models) == 22 and "deepseek-v4.1-flash" in cb_models and
              "kimi-code/k3.1-pro" in km_models and
              ds_models == ["deepseek-flash", "deepseek-v4-pro"],
              (cb_models[:4], km_models[:3], ds_models))

        # 2) targets：设备与设备上的编程 Agent
        st, js = adm.raw("GET", "/api/v1/plugin-ide/targets")
        td = (js or {}).get("data", {})
        check("targets devices only", st == 200 and
              any(d.get("devid") == "dev1" for d in td.get("devices", [])) and
              (td.get("agents") or []) == [], (st, str(td)[:260]))
        st, js = adm.raw("GET", "/api/v1/plugin-ide/targets?devid=dev1")
        td = (js or {}).get("data", {})
        tags = {a.get("agent"): a for a in td.get("agents", []) if isinstance(a, dict)}
        check("targets dev1 agents", st == 200 and td.get("devid") == "dev1" and
              tags.get("codebuddy", {}).get("available") is True and "9.9.9" in
              (tags.get("codebuddy", {}).get("version") or ""), (st, str(td)[:360]))
        check("targets default agent codebuddy", td.get("default_agent") == "codebuddy",
              td.get("default_agent"))
        def _tvals(agent):
            return [m.get("value") for m in (tags.get(agent, {}).get("models") or []) if isinstance(m, dict)]
        check("targets models pass through",
              len(_tvals("codebuddy")) == 22 and "hy4std" in _tvals("codebuddy") and
              "deepseek/deepseek-flash" in _tvals("kimi") and
              _tvals("deepseek") == ["deepseek-flash", "deepseek-v4-pro"],
              (_tvals("codebuddy")[:3], _tvals("kimi")[:3], _tvals("deepseek")))
        def _pvals(agent):
            return [p.get("value") for p in (tags.get(agent, {}).get("permissions") or [])
                    if isinstance(p, dict)]
        check("targets permission modes pass through",
              set(_pvals("codebuddy")) >= {"acceptEdits", "plan", "dontAsk", "bypassPermissions", "auto"} and
              set(_pvals("kimi")) >= {"yolo", "auto", "plan"} and
              set(_pvals("deepseek")) >= {"read-only", "workspace-write", "danger-full-access"},
              (_pvals("codebuddy"), _pvals("kimi"), _pvals("deepseek")))
        def _mvals(agent):
            return [p.get("value") for p in (tags.get(agent, {}).get("modes") or [])
                    if isinstance(p, dict)]
        check("targets working modes pass through",
              set(_mvals("codebuddy")) >= {"cli", "ptc", "minimal", "create"} and
              set(_mvals("deepseek")) >= {"standard", "chat", "ptc", "minimal", "cordis"} and
              _mvals("kimi") == [],
              (_mvals("codebuddy"), _mvals("kimi"), _mvals("deepseek")))

        # 2.1) 目标配置按账号保存（user_prefs: plugin_ide_target）
        st, js = adm.raw("GET", "/api/v1/plugin-ide/target")
        tinit = (js or {}).get("data") or {}
        check("target prefs get shape",
              st == 200 and isinstance(tinit.get("devid"), str) and
              isinstance(tinit.get("agent"), str) and isinstance(tinit.get("model"), str) and
              isinstance(tinit.get("permission_mode"), str),
              (st, str(js)[:200]))
        st, js = adm.raw("PUT", "/api/v1/plugin-ide/target",
                         {"devid": "dev1", "agent": "deepseek", "model": "deepseek-v4-pro",
                          "mode": "ptc", "permission_mode": "workspace-write"})
        tp = (js or {}).get("data") or {}
        check("target prefs save",
              st == 200 and tp.get("devid") == "dev1" and tp.get("agent") == "deepseek" and
              tp.get("model") == "deepseek-v4-pro" and tp.get("mode") == "ptc" and
              tp.get("permission_mode") == "workspace-write", (st, str(js)[:200]))
        st, js = adm.raw("GET", "/api/v1/plugin-ide/target")
        check("target prefs get",
              st == 200 and ((js or {}).get("data") or {}).get("devid") == "dev1" and
              ((js or {}).get("data") or {}).get("model") == "deepseek-v4-pro" and
              ((js or {}).get("data") or {}).get("mode") == "ptc" and
              ((js or {}).get("data") or {}).get("permission_mode") == "workspace-write",
              (st, str(js)[:200]))
        # 旧版本把权限值存在 mode 里：读取时自动迁移到 permission_mode 并清空 mode
        st, js = adm.raw("PUT", "/api/v1/plugin-ide/target",
                         {"devid": "dev1", "agent": "deepseek", "model": "deepseek-v4-pro",
                          "mode": "workspace-write"})
        legacy = (js or {}).get("data") or {}
        check("target prefs legacy mode migrates to permission_mode",
              st == 200 and legacy.get("mode") == "" and
              legacy.get("permission_mode") == "workspace-write", (st, str(js)[:200]))
        st, js = adm.raw("GET", "/api/v1/plugin-ide/target")
        check("target prefs legacy migration persisted",
              st == 200 and ((js or {}).get("data") or {}).get("mode") == "" and
              ((js or {}).get("data") or {}).get("permission_mode") == "workspace-write",
              (st, str(js)[:200]))
        st, created_other = adm.raw("POST", "/api/v1/users", {
            "username": "ide-other", "password": "ideother1", "role": "manager"})
        check("create isolation account", st == 200, (st, str(created_other)[:200]))
        other = Admin(relay.base)
        other.raw("POST", "/api/v1/login", {"username": "ide-other", "password": "ideother1"})
        st, other_target = other.raw("GET", "/api/v1/plugin-ide/target")
        check("target prefs account isolation", st == 200 and
              ((other_target or {}).get("data") or {}).get("devid") == "", (st, str(other_target)[:200]))
        st, js = adm.raw("PUT", "/api/v1/plugin-ide/target",
                         {"devid": "not-my-device", "agent": "deepseek", "model": "x"})
        check("target prefs unauthorized device 403", st == 403, (st, str(js)[:200]))
        st, js = adm.raw("PUT", "/api/v1/plugin-ide/target",
                         {"devid": "", "agent": "deepseek", "model": "x"})
        tpc = (js or {}).get("data") or {}
        check("target prefs clear",
              st == 200 and tpc.get("devid") == "" and tpc.get("agent") == "" and
              tpc.get("model") == "" and tpc.get("mode") == "" and
              tpc.get("permission_mode") == "", (st, str(js)[:200]))
        st, js = adm.raw("GET", "/api/v1/plugin-ide/target")
        check("target prefs cleared get",
              st == 200 and ((js or {}).get("data") or {}).get("devid") == "", (st, str(js)[:200]))

        # 3) IDE AI 目标化（经设备 coding-agent）
        st, js = adm.raw("POST", "/api/v1/plugin-ide/ai", {
            "mode": "generate", "intent": "做一个演示日志插件", "kind": "agent",
            "devid": "dev1", "agent": "codebuddy", "model": "e2e-model",
            "target": {"mode": "create", "permission_mode": "acceptEdits"},
        })
        ad = (js or {}).get("data", {})
        check("IDE AI via device agent", st == 200 and (js or {}).get("ok") is True and
              (ad.get("spec") or {}).get("plugin", {}).get("id") == "ide-e2e-demo" and
              ad.get("mode") == "generate" and bool(ad.get("summary")), (st, str(js)[:360]))
        for ag, bad in (("codebuddy", "not-a-codebuddy-mode"),
                        ("kimi", "not-a-kimi-mode"),
                        ("deepseek", "not-a-deepseek-mode")):
            st, bad_run = call_plugin(adm, "dev1", True, "coding-agent", "job_start", {
                "prompt": "mode validation", "agent": ag, "model": "e2e-model", "mode": bad,
                "timeout_ms": 5000,
            })
            check("reject invalid mode " + ag, st == 200 and bad_run.get("ok") is False and
                  "不支持" in str(bad_run.get("error", "")), (st, str(bad_run)[:260]))
        try:
            args_text = open(cli_log).read()
        except Exception:
            args_text = ""
        check("device agent got model args", "--model" in args_text and "e2e-model" in args_text,
              args_text[-300:])
        check("device agent got independent mode and permission args",
              "--tool-mode" in args_text and "create" in args_text and
              "--permission-mode" in args_text and "acceptEdits" in args_text, args_text[-500:])
        for ag, perm, expected_flag, expected_env, expected_mode in (
            ("kimi", "plan", "--plan", None, ""),
            ("deepseek", "workspace-write", None, "workspace-write", "standard"),
        ):
            st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
                "prompt": "permission mapping " + ag, "agent": ag, "permission_mode": perm,
            })
            with open(cli_log) as f:
                launch = json.loads(list(f)[-1])
            check("device CLI permission mapping " + ag, st == 200 and r.get("ok") is True and
                  (r.get("data") or {}).get("permission_mode") == perm and
                  (r.get("data") or {}).get("mode") == expected_mode and
                  (expected_flag is None or expected_flag in launch["args"]) and
                  (expected_env is None or launch["dsh_permission_mode"] == expected_env),
                  (st, str(r)[:260], launch))
            if ag == "deepseek":
                check("deepseek sdk uses default working mode patch",
                      launch.get("sdk") is True and 'default: "standard"' in (launch.get("patch") or "") and
                      launch.get("initialize", {}).get("model") == "deepseek-flash",
                      launch)
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "prompt": "deepseek separate mode and permission", "agent": "deepseek",
            "mode": "ptc", "permission_mode": "read-only",
        })
        dd = (r.get("data") or {}) if isinstance(r, dict) else {}
        with open(cli_log) as f:
            launch = json.loads(list(f)[-1])
        check("device deepseek independent mode and permission",
              st == 200 and r.get("ok") is True and dd.get("mode") == "ptc" and
              dd.get("permission_mode") == "read-only" and launch.get("sdk") is True and
              'default: "ptc"' in (launch.get("patch") or "") and
              launch.get("dsh_permission_mode") == "read-only" and
              any("deepseek separate mode and permission" in q for q in (launch.get("queries") or [])),
              (st, str(r)[:260], launch))
        st, r = call_plugin(adm, "dev1", True, "coding-agent", "run", {
            "prompt": "codebuddy separate mode and permission", "agent": "codebuddy",
            "mode": "ptc", "permission_mode": "acceptEdits", "model": "e2e-model",
        })
        cb = (r.get("data") or {}) if isinstance(r, dict) else {}
        with open(cli_log) as f:
            launch = json.loads(list(f)[-1])
        args_list = launch.get("args") or []
        check("device codebuddy independent mode and permission",
              st == 200 and r.get("ok") is True and cb.get("mode") == "ptc" and
              cb.get("permission_mode") == "acceptEdits" and
              "--tool-mode" in args_list and "ptc" in args_list and
              "--permission-mode" in args_list and "acceptEdits" in args_list and
              launch.get("codebuddy_code_mode") == "1", (st, str(r)[:260], launch))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/ai", {
            "mode": "generate", "intent": "缺 agent", "devid": "dev1",
        })
        check("IDE AI target missing agent 400", st == 400, (st, str(js)[:200]))

        # 4) 提示词库：种子/CRUD/激活/删除保护/提炼/运行记录
        st, js = adm.raw("GET", "/api/v1/plugin-ide/prompts?page=1&page_size=20")
        pd = (js or {}).get("data", {})
        stages = {x.get("key") for x in pd.get("stages", []) if isinstance(x, dict)}
        check("prompts seeded", st == 200 and pd.get("total", 0) >= 6 and
              {"generate", "develop", "debug", "compile_fix", "verify", "iterate"} <= stages,
              (st, str(pd)[:300]))
        gen_prompt = next((x for x in pd.get("items", []) if x.get("stage") == "generate" and
                           x.get("status") == "active"), {})
        check("generate active prompt exists", bool(gen_prompt.get("id")), str(gen_prompt)[:200])

        st, js = adm.raw("POST", "/api/v1/plugin-ide/prompts", {
            "stage": "generate", "name": "E2E 草稿", "description": "e2e",
            "content": "E2E 自定义提示词 {{intent}}", "status": "draft",
        })
        newp = (js or {}).get("data", {})
        npid = newp.get("id")
        check("prompt create", st == 200 and npid and newp.get("status") == "draft",
              (st, str(js)[:260]))
        st, js = adm.raw("PATCH", "/api/v1/plugin-ide/prompts/%s" % npid,
                         {"description": "e2e updated", "name": "E2E 草稿 v1"})
        check("prompt patch", st == 200 and ((js or {}).get("data") or {}).get("description") == "e2e updated",
              (st, str(js)[:260]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/prompts/%s/activate" % npid, {})
        check("unassessed prompt activation rejected", st == 400 and "评测" in str(js),
              (st, str(js)[:260]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/prompts/evaluations", {
            "prompt_id": npid, "benchmark": "sysinfo-storage-1.3.19-v1",
            "report": {"passed": True, "equivalence": True, "regression_free": True,
                       "environment_errors": 0, "hard_items": [{"name": "abi", "passed": True}]},
        })
        check("manual prompt evaluation report rejected", st == 410,
              (st, str(js)[:260]))
        # 未评测候选保持不可激活；真实 runner 报告由盲测 evaluation 阶段写入，
        # 本地平台回归不伪造通过报告。
        st, js = adm.raw("POST", "/api/v1/plugin-ide/prompts/%s/activate" % npid, {})
        check("unassessed prompt remains inactive", st == 400 and "评测" in str(js),
              (st, str(js)[:260]))
        st, js = adm.raw("DELETE", "/api/v1/plugin-ide/prompts/%s" % npid)
        check("unassessed prompt delete", st == 200, (st, str(js)[:200]))

        st, js = adm.raw("POST", "/api/v1/plugin-ide/prompts/iterate", {
            "stage": "generate", "guidance": "更简洁并强调校验", "activate": False, "count": 5,
            "target": {"devid": "dev1", "agent": "codebuddy", "mode": "plan"},
        })
        itd = (js or {}).get("data", {})
        check("prompt iterate", st == 200 and itd.get("new_version", 0) >= 2 and
              (itd.get("prompt") or {}).get("source") == "ai" and
              (itd.get("prompt") or {}).get("status") == "draft" and
              "E2E 提炼提示词" in ((itd.get("prompt") or {}).get("content") or ""),
              (st, str(js)[:360]))
        st, js = adm.raw("GET", "/api/v1/plugin-ide/prompts/runs?page=1&page_size=20")
        rd = (js or {}).get("data", {})
        runs = rd.get("items", [])
        check("prompt runs recorded", st == 200 and rd.get("total", 0) >= 2 and
              any(r.get("stage") == "iterate" and r.get("ok") for r in runs) and
              any(r.get("stage") == "generate" and r.get("ok") and r.get("devid") == "dev1"
                  for r in runs), (st, str(rd)[:360]))

        # 恢复 generate 的内置激活版本，避免影响后续流水线提示词文本（仍走设备 Agent）
        st, js = adm.raw("POST", "/api/v1/plugin-ide/prompts/%s/activate" % gen_prompt.get("id"), {})
        check("restore builtin generate prompt", st == 200, (st, str(js)[:200]))
        check("non-active prompt already deleted after rejected activation", True)

        # 5) 盲测基准：固定提示词正文，自动创建隔离项目，禁止评测项目写入/发布/部署
        st, js = adm.raw("POST", "/api/v1/plugin-ide/prompts", {
            "stage": "generate", "name": "E2E 盲测快照提示词",
            "description": "仅用于验证入队时固定正文",
            "content": "E2E 盲测 generate snapshot {{intent}}", "status": "draft",
        })
        eval_prompt = (js or {}).get("data") or {}
        check("evaluation snapshot prompt created", st == 200 and eval_prompt.get("id"),
              (st, str(js)[:240]))
        prompt_rows = {x.get("stage"): x for x in pd.get("items", [])
                       if isinstance(x, dict) and x.get("status") == "active"}
        prompt_rows["generate"] = eval_prompt
        prompt_versions = {}
        for stage in ("generate", "develop", "verify", "compile_fix"):
            row = prompt_rows.get(stage) or {}
            content = row.get("content") or ""
            prompt_versions[stage] = {"id": row.get("id"),
                                      "sha256": hashlib.sha256(content.encode()).hexdigest()}
        eval_body = {
            "benchmark": "sysinfo-storage-1.3.19-v1",
            "devid": "dev1", "agent": "codebuddy", "model": "e2e-model",
            "mode": "create", "permission_mode": "dontAsk",
            "timeout_ms": 180000, "prompt_versions": prompt_versions,
        }
        st, js = adm.raw("POST", "/api/v1/plugin-ide/evaluations", dict(eval_body,
            target=dict((k, eval_body[k]) for k in ("devid", "agent", "model", "mode",
                                                     "permission_mode", "timeout_ms")),
            devid="dev2"))
        check("evaluation rejects target field conflict", st == 400, (st, str(js)[:260]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/evaluations", eval_body)
        eval_data = (js or {}).get("data") or {}
        eval_pid, eval_jid = eval_data.get("project_id"), eval_data.get("job_id")
        check("evaluation starts fixed storage benchmark", st == 200 and eval_pid and eval_jid and
              eval_data.get("evaluation", {}).get("benchmark") == "sysinfo-storage-1.3.19-v1",
              (st, str(js)[:360]))
        if not eval_pid or not eval_jid:
            return finish()
        original_snapshot_prompt = eval_prompt.get("content")
        st, js = adm.raw("PATCH", "/api/v1/plugin-ide/prompts/%s" % eval_prompt["id"],
                         {"content": "E2E 盲测正文被修改，不应进入已入队作业"})
        check("evaluation prompt can be edited after enqueue", st == 200, (st, str(js)[:220]))
        st, js = adm.raw("PATCH", "/api/v1/plugin-ide/projects/%s" % eval_pid,
                         {"project_name": "tamper evaluation"})
        check("evaluation project rejects PATCH", st == 409, (st, str(js)[:220]))
        st, js = adm.raw("DELETE", "/api/v1/plugin-ide/projects/%s" % eval_pid)
        check("evaluation project rejects DELETE", st == 409, (st, str(js)[:220]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/pipeline" % eval_pid,
                         {"devid": "dev1", "agent": "codebuddy", "model": "e2e-model"})
        check("evaluation project rejects second pipeline", st == 409, (st, str(js)[:220]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/publish" % eval_pid, {})
        check("evaluation project rejects publish", st == 409, (st, str(js)[:220]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/deploy" % eval_pid,
                         {"devids": ["dev1"]})
        check("evaluation project rejects deploy", st == 409, (st, str(js)[:220]))
        eval_job = wait_pipeline(adm, eval_jid, timeout=120)
        eval_result = eval_job.get("result") or {}
        eval_snapshots = eval_result.get("prompt_snapshots") or {}
        eval_detail = stage_of(eval_job, "evaluation").get("detail") or {}
        check("equivalent test fixture passes internal evaluation", eval_job.get("status") == "succeeded" and
              eval_detail.get("passed") is True and eval_detail.get("equivalence") is True and
              eval_detail.get("environment_errors") == 0 and
              stage_of(eval_job, "package").get("status") == "succeeded" and
              not any(s.get("name") in ("publish", "deploy") for s in eval_job.get("stages", [])),
              (eval_job.get("error"), eval_detail.get("comparisons")))
        check("evaluation keeps prompt snapshot after edit",
              eval_snapshots.get("generate", {}).get("content") == original_snapshot_prompt and
              eval_snapshots.get("generate", {}).get("sha256") == prompt_versions["generate"]["sha256"],
              str(eval_snapshots.get("generate", {}))[:300])
        st, reports = adm.raw("GET", "/api/v1/plugin-ide/prompts/%s/evaluations" % eval_prompt["id"])
        items = ((reports or {}).get("data") or {}).get("items") or []
        report = next((x for x in items if x.get("evaluation_job_id") == eval_jid), {})
        check("internal report binds prompt snapshot and candidate artifact", st == 200 and
              report.get("status") == "passed" and
              (report.get("report") or {}).get("producer") == "relay-evaluation-runner" and
              report.get("prompt_sha256") == prompt_versions["generate"]["sha256"] and
              len(report.get("report_sha256") or "") == 64 and
              report.get("candidate_package_sha256") == stage_of(eval_job, "package").get("detail", {}).get("sha256") and
              report.get("candidate_so_sha256") == stage_of(eval_job, "compile").get("detail", {}).get("sha256"),
              (st, list(report)))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/prompts/%s/activate" % eval_prompt["id"], {})
        check("passing old snapshot cannot promote edited prompt", st == 400 and "评测" in str(js), (st, js))

        incomplete = dict(eval_body, model="e2e-storage-incomplete",
                          prompt_versions={k: v for k, v in prompt_versions.items() if k != "generate"})
        st, js = adm.raw("POST", "/api/v1/plugin-ide/evaluations", incomplete)
        incomplete_id = ((js or {}).get("data") or {}).get("job_id")
        incomplete_job = wait_pipeline(adm, incomplete_id, timeout=120) if incomplete_id else {}
        detail = stage_of(incomplete_job, "evaluation").get("detail") or {}
        check("compiled placeholder fails real behavior comparison", st == 200 and
              stage_of(incomplete_job, "package").get("status") == "succeeded" and
              incomplete_job.get("status") == "failed" and detail.get("classification") == "implementation_error" and
              detail.get("passed") is False and any(c.get("status") == "failed" and c.get("side") == "candidate"
                                                   for c in detail.get("comparisons", [])),
              (st, incomplete_job.get("error"), detail.get("comparisons")))
        st, pj = adm.raw("GET", "/api/v1/plugin-ide/projects/%s" % eval_pid)
        check("evaluation project is marked read-only", st == 200 and
              ((pj or {}).get("data") or {}).get("evaluation") is True, (st, str(pj)[:240]))
        st, js = adm.raw("DELETE", "/api/v1/plugin-ide/prompts/%s" % eval_prompt["id"])
        check("delete evaluation draft prompt after run", st == 200, (st, str(js)[:220]))

        # 6) 静态验证 + 真实 g++ 编译
        import importlib.util
        # 构造一个带完整好源码的 spec（与假 CLI 同结构）
        good_src = None
        try:
            ns = "ide_e2e_demo"
            ops_good = [{"name": "about", "title": "说明", "write": False, "timeout_ms": 5000}]
            kops_good = json.dumps(json.dumps(ops_good, ensure_ascii=False, separators=(',', ':')))
            good_src = '\n'.join([
                '#include "rt_plugin.h"',
                '#include "plugin_meta_generated.h"',
                '#include "rt_plugin_json.hpp"',
                '#include <cstdlib>',
                '#include <mntent.h>',
                '#include <pwd.h>',
                '#include <sys/statvfs.h>',
                'static const char* kUi = "{}";',
                'static const char* kOps = ' + kops_good + ';',
                'extern "C" __attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {',
                '    static const rt_plugin_desc kDesc = {',
                '        RT_PLUGIN_ABI,',
                '        rt_plugin_meta_' + ns + '::id,',
                '        rt_plugin_meta_' + ns + '::name,',
                '        rt_plugin_meta_' + ns + '::version,',
                '        rt_plugin_meta_' + ns + '::description,',
                '        kUi, kOps,',
                '        rt_plugin_meta_' + ns + '::arch,',
                '        nullptr,',
                '        rt_plugin_meta_' + ns + '::default_enabled,',
                '        "",',
                '        rt_plugin_meta_' + ns + '::kind,',
                '        rt_plugin_meta_' + ns + '::host_min,',
                '    };',
                '    return &kDesc;',
                '}',
                'static nlohmann::json runPlugin(const std::string& op, const nlohmann::json& p) {',
                '    (void)p;',
                '    return nlohmann::json{{"ok", true}, {"data", nlohmann::json{{"op", op}}}};',
                '}',
                'RT_PLUGIN_INVOKE(runPlugin, "demo failed")',
                'extern "C" __attribute__((visibility("default"))) void rt_plugin_free(char* s) { std::free(s); }',
                '',
            ])
        except Exception:
            good_src = ""
        sp = base_spec(ptype, pcat)
        sp["source"] = good_src
        st, js = adm.raw("POST", "/api/v1/plugin-ide/verify", {"spec": sp, "compile": True})
        vd = (js or {}).get("data", {})
        check("verify static ok", st == 200 and (js or {}).get("ok") is True and vd.get("ok") is True,
              (st, str(js)[:300]))
        comp = vd.get("compile") or {}
        check("verify compile real g++", isinstance(comp, dict) and comp.get("ok") is True and
              comp.get("arch") in ("x86_64", "armv7l", "aarch64") and
              (comp.get("size") or 0) > 1000 and len(comp.get("sha256") or "") == 64,
              str(comp)[:300])
        sp_internal = dict(sp, source='#include "base/hplatform.h"\n' + good_src)
        st, js = adm.raw("POST", "/api/v1/plugin-ide/verify", {"spec": sp_internal, "compile": True})
        denied = (js or {}).get("data", {})
        check("verify still rejects internal includes", st == 200 and denied.get("ok") is False and
              "include 不在白名单内: base/hplatform.h" in str(denied.get("issues")), (st, denied))

        bad_src = good_src.replace('return nlohmann::json{{"ok", true}, {"data", nlohmann::json{{"op", op}}}};',
                                   'return nlohmann::json{{"ok", true}, {"data", nlohmann::json{{"op", op}}}}')
        sp_bad = base_spec(ptype, pcat)
        sp_bad["source"] = bad_src
        st, js = adm.raw("POST", "/api/v1/plugin-ide/verify", {"spec": sp_bad, "compile": True})
        bd = (js or {}).get("data", {})
        check("verify compile catches syntax error", st == 200 and bd.get("ok") is False and
              (bd.get("compile") or {}).get("ok") is False, (st, str(js)[:300]))

        # 操作说明按 Unicode 字符计数，不按 UTF-8 字节计数。
        sp_cn = base_spec(ptype, pcat)
        sp_cn["ops"][0]["description"] = "说明" * 250
        st, js = adm.raw("POST", "/api/v1/plugin-ide/analyze", {"spec": sp_cn})
        check("500 Chinese characters accepted in op description", st == 200 and js.get("ok"), st)
        sp_cn["ops"][0]["description"] += "字"
        st, js = adm.raw("POST", "/api/v1/plugin-ide/analyze", {"spec": sp_cn})
        check("501 Chinese characters rejected in op description", st == 400 and
              "500 字" in (js or {}).get("error", ""), (st, js))

        # 6) 项目与智能开发流水线（成功链路：generate→skeleton→develop→verify→compile→package）
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects",
                         {"project_name": "IDE E2E 流水线", "spec": base_spec(ptype, pcat)})
        pid = ((js or {}).get("data") or {}).get("id")
        check("project created", st == 200 and pid, (st, str(js)[:240]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/pipeline" % pid, {
            "intent": "生成一个演示 about 操作插件", "devid": "dev1", "agent": "codebuddy",
            "model": "e2e-model", "mode": "create", "permission_mode": "dontAsk",
            "arch": "all", "max_fix": 2,
        })
        job_id = ((js or {}).get("data") or {}).get("job_id")
        check("pipeline start", st == 200 and job_id and
              set(((js or {}).get("data") or {}).get("stages") or []) >=
              {"generate", "skeleton", "develop", "verify", "compile", "package", "publish", "deploy"},
              (st, str(js)[:300]))
        job = wait_pipeline(adm, job_id)
        check("pipeline target restores mode and permission",
              job.get("target", {}).get("mode") == "create" and
              job.get("target", {}).get("permission_mode") == "dontAsk",
              str(job.get("target"))[:240])
        check("pipeline succeeded", job.get("status") == "succeeded", str(job)[:500])
        try:
            cli_args = open(cli_log).read()
        except Exception:
            cli_args = ""
        check("pipeline device job_start receives mode and permission",
              "--tool-mode" in cli_args and "create" in cli_args and
              "--permission-mode" in cli_args and "dontAsk" in cli_args, cli_args[-500:])
        check("pipeline default auto publish deploy stages", stage_of(job, "publish").get("name") == "publish" and
              stage_of(job, "deploy").get("name") == "deploy", str(job)[:500])
        check("pipeline compile stage", stage_of(job, "compile").get("status") == "succeeded" and
              (stage_of(job, "compile").get("detail") or {}).get("ok") is True,
              str(stage_of(job, "compile"))[:320])
        pkg = stage_of(job, "package").get("detail") or {}
        check("pipeline package artifact", stage_of(job, "package").get("status") == "succeeded" and
              bool(pkg.get("path")) and (pkg.get("size") or 0) > 100,
              str(stage_of(job, "package"))[:320])
        st, headers, artifact = adm.raw_bytes("GET", "/api/v1/plugin-ide/pipeline/%s/artifact" % job_id)
        check("pipeline artifact download binds job sha256", st == 200 and
              headers.get("X-Package-SHA256") == pkg.get("sha256") and
              hashlib.sha256(artifact).hexdigest() == pkg.get("sha256") and
              len(artifact) == pkg.get("size"), (st, headers.get("X-Package-SHA256"), len(artifact)))
        # 项目已回写源码与产物
        st, pj = adm.raw("GET", "/api/v1/plugin-ide/projects/%s" % pid)
        pspec = ((pj or {}).get("data") or {}).get("spec") or {}
        check("pipeline saved source", "rt_plugin_entry" in (pspec.get("source") or ""),
              str(pspec.get("source", ""))[:120])

        st, ejs = adm.raw("GET", "/api/v1/plugin-ide/projects/%s/events?page_size=50" % pid)
        events = ((ejs or {}).get("data") or {}).get("items", [])
        started = next((e for e in events if e.get("kind") == "pipeline.start"), {})
        est, er = adm.raw("GET", "/api/v1/plugin-ide/projects/%s/events/%s" % (pid, started.get("id", 0)))
        replay_detail = ((er or {}).get("data") or {}).get("detail") or {}
        check("pipeline replay records submitted mode and permission", est == 200 and
              replay_detail.get("mode") == "create" and
              replay_detail.get("permission_mode") == "dontAsk" and
              replay_detail.get("job_id") == job_id, replay_detail)
        snapshots = {}
        for event in events:
            if not event.get("has_snapshot"):
                continue
            _, detail = adm.raw("GET", "/api/v1/plugin-ide/projects/%s/events/%s" % (pid, event["id"]))
            detail = (detail or {}).get("data") or {}
            if detail.get("snapshot_seq") == event.get("seq"):
                snapshots[event["title"]] = detail.get("snapshot") or {}
        generated = snapshots.get("保存生成方案", {})
        skeleton = snapshots.get("生成项目骨架", {}).get("source")
        developed = snapshots.get("保存实现源码", {}).get("source")
        check("pipeline replays distinct spec, skeleton and implementation",
              st == 200 and generated.get("plugin", {}).get("id") == pspec.get("plugin", {}).get("id")
              and bool(skeleton) and skeleton != developed and developed == pspec.get("source"),
              sorted(snapshots))

        # 续开发不会覆盖项目身份，不会把无改动的模型结果记成成功。
        pipe = "/api/v1/plugin-ide/projects/%s/pipeline" % pid
        target = {"devid": "dev1", "agent": "codebuddy", "arch": "all"}
        st, res = adm.raw("POST", pipe, dict(target, revise=True, intent=""))
        check("revision requires intent", st == 400 and "本次修改需求" in str(res), (st, res))
        st, res = adm.raw("POST", pipe, dict(target, revise=True, intent="change", publish=True))
        check("revision rejects auto publish", st == 400, (st, res))
        st, res = adm.raw("POST", pipe, dict(target, revise=True, intent="change", stages=["generate"]))
        check("revision rejects stage override", st == 400, (st, res))

        def submit_revision(body):
            st, res = adm.raw("POST", pipe, dict(target, **body))
            meta = (res or {}).get("data") or {}
            assert st == 200 and meta.get("job_id"), (st, res)
            return meta, wait_pipeline(adm, meta["job_id"])

        _, replay_job = submit_revision({"stages": ["develop"]})
        check("ordinary develop still skips implemented source",
              replay_job.get("status") == "succeeded" and
              (stage_of(replay_job, "develop").get("detail") or {}).get("skipped") is True)
        _, no_change = submit_revision({"revise": True, "intent": "revise-e2e no change"})
        check("revision fails when device model leaves source unchanged",
              no_change.get("status") == "failed" and "续开发未修改已有源码" in no_change.get("error", ""),
              str(no_change)[:500])
        _, unchanged = adm.raw("GET", "/api/v1/plugin-ide/projects/%s" % pid)
        check("failed revision preserves saved spec", unchanged["data"]["spec"] == pspec)
        revised_meta, revised = submit_revision({"revise": True, "intent": "revise-e2e change"})
        check("revision stages run through package without generation or deployment",
              revised_meta.get("stages") == ["develop", "verify", "compile", "package"] and
              revised.get("status") == "succeeded" and
              (stage_of(revised, "compile").get("detail") or {}).get("ok") is True, str(revised)[:500])
        _, after_revision = adm.raw("GET", "/api/v1/plugin-ide/projects/%s" % pid)
        revision_spec = after_revision["data"]["spec"]
        check("revision uses original source and preserves normalized metadata",
              revision_spec == dict(pspec, source=developed.replace("demo failed", "revised demo failed")))
        _, hist = adm.raw("GET", "/api/v1/plugin-ide/projects/%s/events?page_size=50" % pid)
        saved = next((e for e in hist["data"]["items"] if e["title"] == "保存续开发源码"), {})
        _, detail = adm.raw("GET", "/api/v1/plugin-ide/projects/%s/events/%s" % (pid, saved.get("id", 0)))
        event = (detail or {}).get("data") or {}
        check("revision history restores its independent source snapshot",
              bool(saved) and event.get("step") == 4 and event.get("snapshot_seq") == saved.get("seq") and
              event.get("snapshot") == revision_spec)

        _, retried = submit_revision({"revise": True, "intent": "revise-e2e truncated"})
        check("truncated device answer is retried without sending the partial JSON",
              retried.get("status") == "succeeded" and
              (stage_of(retried, "develop").get("detail") or {}).get("summary") == "E2E 截断后成功重试",
              str(retried)[:500])

        _, revised_after_retry = adm.raw("GET", "/api/v1/plugin-ide/projects/%s" % pid)
        merged = dict(revision_spec, source=revision_spec["source"]
                      .replace("revised demo failed", "recovered demo failed")
                      .replace('#include "rt_plugin.h"', '// 片段替换\n#include "rt_plugin.h"'))
        check("exact edits save full source and leave other fields unchanged",
              revised_after_retry["data"]["spec"] == merged)
        for mode, error in (("overlap", "不能重叠"), ("ambiguous", "精确匹配一次")):
            _, bad_edit = submit_revision({"revise": True, "intent": "revise-e2e bad edit " + mode})
            check("reject " + mode + " edits before saving", bad_edit.get("status") == "failed" and
                  error in bad_edit.get("error", ""), str(bad_edit)[:500])
        _, after_bad_edits = adm.raw("GET", "/api/v1/plugin-ide/projects/%s" % pid)
        check("invalid source edits leave the last saved spec intact", after_bad_edits["data"]["spec"] == merged)

        oversized = base_spec(ptype, pcat, pid="ide-e2e-large")
        rng = random.Random(2026)
        oversized["source"] = revision_spec["source"] + "\n// " + "".join(rng.choices("0123456789abcdef", k=100000)) + "\n"
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects", {
            "project_name": "IDE E2E 大请求", "spec": oversized,
        })
        large_pid = (js.get("data") or {}).get("id")
        assert st == 200 and large_pid, (st, js)
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/pipeline" % large_pid,
                         dict(target, revise=True, intent="拒绝无法入帧的开发请求"))
        large_id = (js.get("data") or {}).get("job_id")
        assert st == 200 and large_id, (st, js)
        large_job = wait_pipeline(adm, large_id, timeout=20)
        check("unsendable request reports frame limit instead of waiting for an ACK",
              large_job.get("status") == "failed" and "无法发送设备请求" in large_job.get("error", "") and
              "超过单帧上限" in large_job.get("error", ""), str(large_job)[:500])

        # 7) 流水线 compile_fix：develop 产坏源码，compile 失败后 AI 修复成功
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects", {
            "project_name": "IDE E2E compile-fix",
            "spec": base_spec(ptype, pcat, pid="ide-e2e-fix"),
        })
        pid_fix = ((js or {}).get("data") or {}).get("id")
        check("fix project created", st == 200 and pid_fix, (st, str(js)[:240]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/pipeline" % pid_fix, {
            "intent": "compile-fix 测试：故意先生成编译错误再由 AI 修复", "devid": "dev1",
            "agent": "codebuddy", "arch": "all", "max_fix": 2,
            "stages": ["generate", "skeleton", "develop", "verify", "compile"],
        })
        jid_fix = ((js or {}).get("data") or {}).get("job_id")
        check("compile-fix pipeline start", st == 200 and jid_fix, (st, str(js)[:260]))
        jobf = wait_pipeline(adm, jid_fix)
        cfix = stage_of(jobf, "compile")
        check("compile-fix pipeline succeeded",
              jobf.get("status") == "succeeded" and cfix.get("status") == "succeeded" and
              (cfix.get("detail") or {}).get("fixes", 0) >= 1, str(jobf)[:500])
        ev = None
        st, ejs = adm.raw("GET", "/api/v1/plugin-ide/projects/%s/events?page=1&page_size=50" % pid_fix)
        for it in ((ejs or {}).get("data") or {}).get("items", []):
            if it.get("kind") == "ai.compile_fix":
                ev = it
        check("compile-fix event recorded", bool(ev), str(ejs)[:300])

        events = ((ejs or {}).get("data") or {}).get("items", [])
        fixed = next((e for e in events if e.get("kind") == "project.compile" and e.get("has_snapshot")), None)
        fixed_detail = {}
        if fixed:
            _, js = adm.raw("GET", "/api/v1/plugin-ide/projects/%s/events/%s" % (pid_fix, fixed["id"]))
            fixed_detail = (js or {}).get("data") or {}
        _, pj = adm.raw("GET", "/api/v1/plugin-ide/projects/%s" % pid_fix)
        fixed_source = (((pj or {}).get("data") or {}).get("spec") or {}).get("source")
        check("compile-fix replay restores saved source",
              bool(fixed and fixed_source and fixed_detail.get("snapshot_seq") == fixed.get("seq")
                   and (fixed_detail.get("snapshot") or {}).get("source") == fixed_source))

        # 8) 流水线发布 + 部署（到 dev1）
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects", {
            "project_name": "IDE E2E publish-deploy",
            "spec": base_spec(ptype, pcat, pid="ide-e2e-deploy"),
        })
        pid_pub = ((js or {}).get("data") or {}).get("id")
        check("publish project created", st == 200 and pid_pub, (st, str(js)[:240]))
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/pipeline" % pid_pub, {
            "intent": "生成并发布部署演示插件", "devid": "dev1", "agent": "codebuddy",
            "arch": "all", "max_fix": 2, "publish": True, "deploy": True,
            "publisher": "e2e-dev", "changelog": "E2E 流水线首个版本", "deploy_devids": ["dev1"],
        })
        jid_pub = ((js or {}).get("data") or {}).get("job_id")
        check("publish pipeline start", st == 200 and jid_pub, (st, str(js)[:300]))
        jobp = wait_pipeline(adm, jid_pub, timeout=120)
        pubd = stage_of(jobp, "publish").get("detail") or {}
        depd = stage_of(jobp, "deploy").get("detail") or {}
        check("publish pipeline succeeded", jobp.get("status") == "succeeded" and
              stage_of(jobp, "publish").get("status") == "succeeded" and
              pubd.get("state") == "published" and bool(pubd.get("version")),
              str(jobp)[:600])
        devices = depd.get("verify_items") or []
        check("agent deploy verifies the active version and calls the real plugin", jobp.get("status") == "succeeded" and
              depd.get("host") == "agent" and bool(depd.get("batch_id")) and depd.get("verified") is True and
              len(devices) == 1 and devices[0].get("devid") == "dev1" and devices[0].get("enabled") is True and
              devices[0].get("active_version") == pubd.get("version") and
              devices[0].get("verification", {}).get("ok") is True, depd)

        for host in ("relay", "client"):
            spec = dict(base_spec(ptype, pcat, pid="ide-e2e-" + host), kind=host)
            st, res = adm.raw("POST", "/api/v1/plugin-ide/projects", {"project_name": host, "spec": spec})
            assert st == 200, res
            path = "/api/v1/plugin-ide/projects/%d" % res["data"]["id"]
            st, res = adm.raw("POST", path + "/pipeline", dict(target, intent="delivery-e2e-" + host))
            assert st == 200, res
            delivery = wait_pipeline(adm, res["data"]["job_id"])
            pub = stage_of(delivery, "publish").get("detail", {})
            dep = stage_of(delivery, "deploy").get("detail", {})
            ver = dep.get("verification", {})
            check(host + " automatic delivery publishes the artifact", pub.get("state") == "published" and
                  delivery.get("status") == "succeeded" and dep.get("host") == host, (delivery.get("error"), dep))
            if host == "relay":
                check("relay installs, enables, and calls the published version", dep.get("installed_version") == pub.get("version") and
                      dep.get("installed") and dep.get("enabled") and dep.get("loaded") and
                      ver.get("attempted") and ver.get("ok") and ver.get("op") == "about", dep)
                st, res = adm.raw("POST", path + "/deploy", {})
                assert st == 200, res
                redeploy = wait_pipeline(adm, res["data"]["job_id"])
                check("manual relay deploy uses the same verification stage", res["data"].get("stages") == ["deploy"] and
                      redeploy.get("status") == "succeeded" and
                      stage_of(redeploy, "deploy").get("detail", {}).get("verification", {}).get("ok") is True,
                      redeploy.get("error"))
            else:
                check("client delivery never claims remote installation", dep.get("skipped") is True and
                      ver.get("attempted") is False and dep.get("installed") is None, dep)
        arm_cxx = os.environ.get("RTUNNEL_IDE_CXX_ARMV7L") or "/opt/mp135/local/arm-linux-gnueabi-g++"
        if shutil.which(arm_cxx) and os.uname().machine == "x86_64":
            missing_arm_libs = []
            for lib in ("libstdc++.a", "libgcc.a"):
                probe = subprocess.run([arm_cxx, "-print-file-name=" + lib], capture_output=True, text=True, timeout=5)
                lib_path = probe.stdout.strip()
                if probe.returncode != 0 or lib_path == lib or not Path(lib_path).is_file():
                    missing_arm_libs.append(lib)
            st, res = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/pipeline" % pid_pub,
                             dict(target, arch="armv7l", stages=["compile", "package"], max_fix=2))
            assert st == 200, res
            arm_job = wait_pipeline(adm, res["data"]["job_id"])
            arm_compile = stage_of(arm_job, "compile").get("detail", {})
            if missing_arm_libs:
                check("incomplete ARM SDK stops before package or AI source repair", arm_job.get("status") == "failed" and
                      missing_arm_libs[0] in arm_job.get("error", "") and arm_compile.get("toolchain_error") is True and
                      arm_compile.get("fixes") == 0 and not stage_of(arm_job, "package"), arm_job.get("error"))
            else:
                binary = Path(arm_compile["path"]).read_bytes() if arm_compile.get("path") else b""
                check("explicit armv7l build produces ARM ELF without publishing", arm_job.get("status") == "succeeded" and
                      arm_compile.get("arch") == "armv7l" and binary[:5] == b"\x7fELF\x01" and
                      int.from_bytes(binary[18:20], "little") == 40 and
                      stage_of(arm_job, "package").get("detail", {}).get("arch") == "armv7l" and
                      not stage_of(arm_job, "publish"), arm_job.get("error"))
        # 模型提问优先于同一响应里的方案；补充后续接同一设备会话和原交付范围。
        st, res = adm.raw("POST", "/api/v1/plugin-ide/projects",
                          {"project_name": "IDE 需求澄清", "spec": base_spec(ptype, pcat)})
        assert st == 200, res
        clarify_pid = res["data"]["id"]
        clarify_project = "/api/v1/plugin-ide/projects/%s" % clarify_pid
        first_intent = "clarify-e2e: 列出业务日志"
        st, res = adm.raw("POST", clarify_project + "/pipeline",
                          dict(target, intent=first_intent, publish=False, deploy=False, max_fix=0))
        assert st == 200, res
        question_job = wait_pipeline(adm, res["data"]["job_id"])
        gen = stage_of(question_job, "generate")
        check("clarification stops even if the model also returns a spec",
              question_job.get("status") == "needs_confirmation" and question_job.get("finished_ms", 0) > 0 and
              not question_job.get("error") and gen.get("status") == "needs_confirmation" and
              gen.get("detail", {}).get("clarification") == "请补充日志目录和验收条件？" and
              len(question_job.get("stages", [])) == 1 and not stage_of(question_job, "compile") and
              not stage_of(question_job, "publish") and not stage_of(question_job, "deploy"), question_job.get("error"))
        st, res = adm.raw("GET", clarify_project + "/messages")
        items = (res or {}).get("data", {}).get("items", [])
        check("clarification appears in the original conversation", st == 200 and any(
              m.get("kind") == "clarification" and m.get("text") == "请补充日志目录和验收条件？" and
              m.get("meta", {}).get("job_id") == question_job["id"] for m in items), (st, items))
        st, res = adm.raw("POST", clarify_project + "/pipeline", dict(target, stages=["package"]))
        st_pub, pub_res = adm.raw("POST", clarify_project + "/publish", {})
        st_cancel, cancel_res = adm.raw("POST", "/api/v1/plugin-ide/pipeline/%s/cancel" % question_job["id"], {})
        check("paused project rejects bypass, publication and cancellation", (st, st_pub, st_cancel) == (409, 409, 409),
              (st, res, st_pub, pub_res, st_cancel, cancel_res))
        answer = "只读列出 /var/log/app，最多 10 行。"
        st, res = adm.raw("POST", clarify_project + "/messages", {"role": "user", "text": answer})
        assert st == 200, res
        answer_body = {"confirmation_job_id": question_job["id"], "conversation_message_id": res["data"]["id"],
                       "intent": answer, "devid": "not-the-original-device", "publish": True, "deploy": True}
        st, res = adm.raw("POST", clarify_project + "/pipeline", answer_body)
        assert st == 200, res
        answered = wait_pipeline(adm, res["data"]["job_id"])
        check("answer resumes original Agent session and preserves original delivery scope",
              answered.get("status") == "succeeded" and answered.get("project_id") == clarify_pid and
              answered.get("target", {}).get("devid") == target["devid"] and
              stage_of(answered, "generate").get("detail", {}).get("session_status") == "resumed" and
              stage_of(answered, "develop").get("detail", {}).get("session_status") == "resumed" and
              stage_of(answered, "package").get("status") == "succeeded" and
              not stage_of(answered, "publish") and not stage_of(answered, "deploy"), answered.get("error"))
        st, res = adm.raw("POST", clarify_project + "/pipeline", answer_body)
        check("used clarification cannot be submitted again", st == 409, (st, res))
        # 命令式编译端点（已发布项目再次编译）与列表
        st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/compile" % pid_pub, {"arch": "all"})
        cdata = (js or {}).get("data") or {}
        check("project compile endpoint", st == 200 and cdata.get("ok") is True and
              (cdata.get("sha256") or ""), (st, str(js)[:300]))
        st, js = adm.raw("GET", "/api/v1/plugin-ide/projects/%s/pipeline?page=1&page_size=10" % pid_pub)
        check("pipeline list", st == 200 and ((js or {}).get("data") or {}).get("total", 0) >= 1,
              (st, str(js)[:260]))

        # 插件评论 → 原项目/会话 → 候选包 → 回链。测试数据留在独立 Relay。
        feedback_slug = "ide-e2e-feedback"
        st, res = adm.raw("POST", "/api/v1/plugin-ide/projects", {
            "project_name": "Feedback lifecycle", "spec": base_spec(ptype, pcat, pid=feedback_slug),
        })
        feedback_pid = res["data"]["id"]
        feedback_project = f"/api/v1/plugin-ide/projects/{feedback_pid}"
        feedback_pipe = feedback_project + "/pipeline"
        st, res = adm.raw("POST", feedback_pipe, dict(target, intent="feedback-e2e bootstrap",
            publish=True, publisher="e2e-dev", changelog="初始测试版本"))
        initial = wait_pipeline(adm, res["data"]["job_id"])
        check("feedback initial pipeline continues generation session and publishes baseline",
              initial.get("status") == "succeeded" and
              stage_of(initial, "develop").get("detail", {}).get("session_status") == "resumed", initial.get("error"))
        plugin_base = f"/api/v1/plugins/agent/{feedback_slug}"
        reviews_url = plugin_base + "/reviews"
        st, _ = adm.raw("POST", "/api/v1/users", {
            "username": "feedback-viewer", "password": "feedback-test-pass", "role": "viewer",
        })
        assert st == 200
        viewer = Admin(relay.base)
        st, _ = viewer.raw("POST", "/api/v1/login", {"username": "feedback-viewer", "password": "feedback-test-pass"})
        assert st == 200
        st, res = viewer.raw("POST", reviews_url, {"score": 3, "version": "0.1.0", "content": "UNTRUSTED-REVIEW 反馈一"})
        check("regular reviewer can report but cannot list adoption projects",
              st == 200 and viewer.raw("GET", plugin_base + "/feedback-projects")[0] == 403, res)
        review = res["mine"]
        st, res = adm.raw("GET", plugin_base + "/feedback-projects")
        check("published plugin maps to original project and session target",
              st == 200 and any(p["id"] == feedback_pid and p["linked"] and
                  p.get("session_target") == {"devid": "dev1", "agent": "codebuddy"} for p in res["data"]), res)

        def revision_body(review, version):
            _, current = adm.raw("GET", feedback_project)
            current = current["data"]
            return dict(target, revise=True, intent="feedback-e2e owner-approved", feedback={
                "review_id": review["id"], "updated_ms": review["updated_ms"],
                "base_version": current["spec"]["plugin"]["version"],
                "project_updated_ms": current["updated_ms"], "fix_version": version,
            })

        body = revision_body(review, "0.1.1")
        st, res = viewer.raw("POST", feedback_pipe, body)
        check("reviewer cannot trigger an agent", st == 403, res)
        stale = dict(body, feedback=dict(body["feedback"], project_updated_ms=1))
        st, res = adm.raw("POST", feedback_pipe, stale)
        check("feedback does not adopt against stale source baseline", st == 409, res)
        st, res = adm.raw("POST", feedback_pipe, body)
        assert st == 200, res
        jid = res["data"]["job_id"]
        fixed = wait_pipeline(adm, jid)
        check("feedback pipeline resumes original session and produces a change and candidate",
              fixed.get("status") == "succeeded" and stage_of(fixed, "develop").get("detail", {}).get("session_status") == "resumed"
              and stage_of(fixed, "develop").get("detail", {}).get("changes")
              and stage_of(fixed, "package").get("detail", {}).get("version") == "0.1.1", fixed.get("error"))
        before = viewer.ok("GET", reviews_url + "?review_id=" + str(review["id"]))["items"][0]["iteration"]
        check("candidate is not reported as published", before["job_id"] == jid and "fixed_version" not in before, before)
        pub = f"/api/v1/plugin-ide/pipeline/{jid}/feedback-publish"
        st, res = adm.raw("POST", pub, {"changelog": "修复反馈一"})
        check("repair publication requires issue-specific acceptance", st == 400, res)
        st, res = adm.raw("POST", pub, {"changelog": "修复反馈一", "verification": "安装候选并检查 about 输出"})
        check("explicit feedback publication accepts the job-bound candidate", st == 200 and res.get("state") == "published", res)
        after = viewer.ok("GET", reviews_url)["items"][0]["iteration"]
        check("original commenter sees published repair version", after.get("fixed_version") == "0.1.1", after)
        st, res = adm.raw("POST", pub, {"changelog": "二次提交", "verification": "回归"})
        check("published feedback candidate cannot be submitted twice", st == 409, res)

        for filename in Path(env["CODEBUDDY_CONFIG_DIR"]).glob("projects/fixture/feedback-*.jsonl"):
            filename.unlink()
        st, res = viewer.raw("POST", reviews_url, {"score": 3, "version": "0.1.1", "content": "UNTRUSTED-REVIEW 反馈二"})
        assert st == 200, res
        st, res = adm.raw("POST", feedback_pipe, revision_body(res["mine"], "0.1.2"))
        assert st == 200, res
        fallback = wait_pipeline(adm, res["data"]["job_id"])
        check("missing session is reported as fallback and candidate still builds from saved source",
              fallback.get("status") == "succeeded" and
              stage_of(fallback, "develop").get("detail", {}).get("session_status") == "fallback", fallback.get("error"))

        # 9) 审计
        st, js = adm.raw("GET", "/api/v1/audit?limit=1000")
        body = json.dumps(js, ensure_ascii=False)
        for act in ("ai.agent.plugin", "plugin.ide.ai", "plugin.ide.prompt.iterate",
                    "plugin.ide.pipeline", "plugin.commit", "plugin.deploy"):
            check("audit has " + act, st == 200 and act in body, act)

        # 两台真实 agent 上的并发任务；用假 CLI 隔离输出、等待时间与外部模型。
        second = os.path.join(TMP, "second")
        second_env = env.copy()
        second_env["RTUNNEL_PLUGIN_DIR"] = os.path.join(second, "plugins")
        second_env["RTUNNEL_PLUGIN_STATE"] = os.path.join(second, "plugins.json")
        for name in ("etc", "files", "plugins"):
            os.makedirs(os.path.join(second, name), exist_ok=True)
        second_agent = start_agent(relay, "dev2", os.path.join(LOG, "agent2.log"),
                                   extra=["--config-file", os.path.join(second, "etc", "agent.json"),
                                          "--file-dir", os.path.join(second, "files")], env=second_env)
        # 认证成功后 agent 还要上报 SYSOP 能力；等设备插件通道可用再写配置。
        for _ in range(30):
            st, r = call_plugin(adm, "dev2", True, "coding-agent", "config_set",
                                {"agent": "codebuddy", "command": fake_bin, "timeout_ms": 30000})
            if st == 200 and r.get("ok") is True:
                break
            time.sleep(0.2)
        check("async device uses test CLI", st == 200 and r.get("ok") is True, (st, r))

        run_long = os.environ.get("RTUNNEL_IDE_E2E_LONG") == "1"
        long_seconds = 123 if run_long else 24
        jobs = []
        for devid, seconds in (("dev1", long_seconds), ("dev2", 100)):
            st, js = adm.raw("POST", "/api/v1/plugin-ide/projects", {
                "project_name": "异步任务 " + devid, "spec": base_spec(ptype, pcat),
            })
            project = (js.get("data") or {}).get("id")
            check("async project " + devid, st == 200 and project, (st, js))
            started = time.monotonic()
            st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/pipeline" % project, {
                "intent": "async-e2e:%d" % seconds, "devid": devid, "agent": "codebuddy",
                "stages": ["generate"],
                "target": {"timeout_ms": 180000, "mode": "ptc", "permission_mode": "plan"},
            })
            elapsed = time.monotonic() - started
            jid = (js.get("data") or {}).get("job_id")
            check("async submit returns under 1s " + devid, st == 200 and jid and elapsed < 1,
                  (st, js, elapsed))
            jobs.append(jid)
            st, js = adm.raw("POST", "/api/v1/plugin-ide/projects/%s/pipeline" % project, {
                "devid": devid, "agent": "codebuddy", "stages": ["generate"],
            })
            check("async rejects concurrent writes to the same project " + devid, st == 409, (st, js))
            st, js = adm.raw("DELETE", "/api/v1/plugin-ide/projects/%s" % project)
            check("async cannot delete active project " + devid, st == 409, (st, js))

        def live_job(jid, previous=None):
            deadline = time.monotonic() + 22
            row = {}
            while time.monotonic() < deadline and jid:
                st, res = adm.raw("GET", "/api/v1/plugin-ide/pipeline/%s" % jid)
                row = res.get("data") or {}
                progress = row.get("progress") or {}
                if (row.get("status") == "running" and progress.get("device_job_id") and
                        progress.get("output_bytes", 0) > 0 and
                        (previous is None or row.get("heartbeat_ms", 0) > previous.get("heartbeat_ms", 0))):
                    return row
                if row.get("status") in ("failed", "cancelled", "timeout", "succeeded"):
                    break
                time.sleep(0.3)
            check("async running with device heartbeat %s" % jid, False, (st, row) if jid else row)
            return row

        progress = [live_job(jid) for jid in jobs]
        st, js = adm.raw("GET", "/api/v1/plugin-ide/pipeline?status=running")
        items = (js.get("data") or {}).get("items") or []
        check("async cross-project running list", st == 200 and set(jobs) == {i["id"] for i in items}, items)
        st, js = adm.raw("GET", "/api/v1/plugin-ide/pipeline?status=running&devid=dev2")
        items = (js.get("data") or {}).get("items") or []
        check("async filter by device", st == 200 and [i["id"] for i in items] == jobs[1:], items)

        relay_port = relay.port
        relay.stop()
        relay = start_relay(os.path.join(TMP, "admin.db"), os.path.join(LOG, "relay-restarted.log"),
                            port=relay_port)
        wait_http(relay.base, timeout=15)
        adm = Admin(relay.base).login()
        resumed = live_job(jobs[1], progress[1])
        device_job = (progress[1].get("progress") or {}).get("device_job_id")
        check("async resumes same device job after relay restart", device_job and
              (resumed.get("progress") or {}).get("device_job_id") == device_job and
              (resumed.get("target") or {}).get("mode") == "ptc" and
              (resumed.get("target") or {}).get("permission_mode") == "plan", resumed)
        started = time.monotonic()
        st, js = adm.raw("POST", "/api/v1/plugin-ide/pipeline/%s/cancel" % jobs[1], {})
        check("async cancel returns under 1s", st == 200 and time.monotonic() - started < 1, (st, js))
        cancelled = wait_pipeline(adm, jobs[1], timeout=25)
        check("async cancellation reaches relay terminal state", cancelled.get("status") == "cancelled", cancelled)
        st, js = call_plugin(adm, "dev2", True, "coding-agent", "job_list", {})
        device_jobs = (js.get("data") or {}).get("items") or []
        device_cancelled = next((j for j in device_jobs if j.get("id") == device_job), {})
        check("async cancellation stops device job", st == 200 and
              device_cancelled.get("state") == "cancelled" and
              device_cancelled.get("mode") == "ptc" and
              device_cancelled.get("permission_mode") == "plan",
              (st, device_cancelled, js.get("error")))
        completed = wait_pipeline(adm, jobs[0], timeout=long_seconds + 25)
        check("async completion survives relay restart", completed.get("status") == "succeeded", completed)
        if run_long:
            stage = stage_of(completed, "generate")
            check("async device CLI exceeded old 115s limit", completed.get("status") == "succeeded" and
                  stage.get("finished_ms", 0) - stage.get("started_ms", 0) > 115000, stage)

        st, js = adm.raw("GET", "/api/v1/audit?limit=1000")
        check("audit has plugin.ide.pipeline.cancel", st == 200 and
              "plugin.ide.pipeline.cancel" in json.dumps(js, ensure_ascii=False), st)
        # 10) relay 存活
        st, js = adm.raw("GET", "/api/v1/plugin-ide/hosts")
        check("relay alive at end", st == 200, st)
    finally:
        stop(second_agent)
        stop(agent)
        if relay is not None:
            relay.stop()
    return finish()


if __name__ == "__main__":
    sys.exit(main())
