#!/bin/bash
# 设备视图 UI 测试（管理台 + 设备本地页）
#
# 用法:
#   tests/ui/run-ui.sh                 # 跑全部
#   tests/ui/run-ui.sh admin/smoke     # 只跑一个
#   tests/ui/run-ui.sh local/page local/metrics
#   tests/ui/run-ui.sh list            # 列出可用用例
#
# 依赖: 已构建的 build/bin/rtunnel-{relay,agent}、管理台 dist、node + playwright。
# 通过直连本机进程跑，不需要 relay 部署，也不需要令牌。
set -uo pipefail

UI_DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$UI_DIR/../../.." && pwd)
BIN=${RTUNNEL_BIN:-$ROOT/build/bin}
DIST=${RTUNNEL_ADMIN_DIST:-$ROOT/rtunnel/relay/admin/web/dist}

SUITES=(
  admin/smoke
  admin/home
  admin/dashboard
  admin/deploy
  admin/deploy-quick
  admin/lan-plugins
  admin/tables
  admin/tasks
  admin/devices
  admin/device-mgmt
  admin/agent-upgrade
  admin/device-nav
  admin/ui-nav
  admin/batch
  admin/a11y
  admin/mobile
  admin/proc-net
  admin/plugins
  admin/plugin-center-ui
  admin/plugin-center-kinds
  admin/plugin-detail
  admin/plugins-cards
  admin/plugin-platform
  admin/plugin-platform-open
  admin/plugin-docs
  admin/plugin-ide
  admin/plugin-upgrade
  admin/plugin-svc
  admin/plugin-bus
  admin/plugin-interact
  admin/plugin-net-variant
  admin/plugin-grid-check
  admin/plugin-ixd
  admin/plugin-host
  admin/plugin-sec
  admin/plugin-proc-snapshot
  admin/plugin-proc
  admin/plugin-dev
  admin/plugin-serial
  admin/plugin-storage
  admin/plugin-coding-agent
  admin/ai-assist
  admin/files
  admin/forms
  admin/metrics
  admin/relay-list
  admin/usage
  admin/tenants
  admin/operations
  admin/playbooks
  admin/assistant
  admin/ai-stream
  admin/ai-empty
  admin/ai-session
  admin/guide
  admin/events
  admin/alerts
  admin/resilience
  admin/audit
  admin/settings
  admin/relay-update
  admin/security
  admin/certs
  admin/billing
  admin/terminal
  local/page
  local/metrics
  client/web
)

if [ "${1:-}" = "list" ]; then
  printf '%s\n' "${SUITES[@]}"
  exit 0
fi

# ---- 依赖检查 -------------------------------------------------------------
missing=0
for f in "$BIN/rtunnel-relay" "$BIN/rtunnel-agent" "$BIN/rtunnel-client"; do
  if [ ! -x "$f" ]; then
    echo "缺少可执行文件: $f" >&2
    missing=1
  fi
done
if [ ! -f "$DIST/index.html" ]; then
  echo "缺少管理台构建产物: $DIST/index.html" >&2
  echo "先执行: cd rtunnel/relay/admin/web && npm run build" >&2
  missing=1
fi
command -v node >/dev/null || { echo "缺少 node" >&2; missing=1; }
command -v python3 >/dev/null || { echo "缺少 python3（用于挑端口/建库）" >&2; missing=1; }
[ "$missing" = 0 ] || exit 2

if node -e "require('playwright')" >/dev/null 2>&1; then
  :
else
  GLOBAL_MODULES=$(npm root -g 2>/dev/null || true)
  if [ -n "$GLOBAL_MODULES" ] && NODE_PATH="$GLOBAL_MODULES" node -e "require('playwright')" >/dev/null 2>&1; then
    export NODE_PATH="$GLOBAL_MODULES"
  else
    echo "找不到 playwright。安装：npm i -g playwright && npx playwright install chromium" >&2
    exit 2
  fi
fi

# ---- 参数 ----------------------------------------------------------------
RUN=()
if [ $# -eq 0 ]; then
  RUN=("${SUITES[@]}")
else
  for want in "$@"; do
    want=${want%.js}
    hit=""
    for s in "${SUITES[@]}"; do
      if [ "$s" = "$want" ] || [ "$(basename "$s")" = "$want" ]; then
        hit=$s
        break
      fi
    done
    if [ -z "$hit" ]; then
      echo "未知用例: $want（可用: ${SUITES[*]}）" >&2
      exit 2
    fi
    RUN+=("$hit")
  done
fi

# ---- 临时目录与端口 -------------------------------------------------------
free_port() {
  python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1]);s.close()'
}

T=$(mktemp -d "${TMPDIR:-/tmp}/rtunnel-ui.XXXXXX")
RP=$(free_port)
AP=$(free_port)
LP=$(free_port)
CP=$(free_port)
CP2=$(free_port)
FPORT=$(free_port)
ART="$T/artifacts"
mkdir -p "$T/files/dir1" "$T/files2" "$ART" "$T/certs"

# 证书页要有一个本机 CA，签出来的证书才是同源的
openssl ecparam -genkey -name prime256v1 -out "$T/ca.key" 2>/dev/null
openssl req -x509 -new -key "$T/ca.key" -sha256 -days 3650 \
  -subj "/CN=rtunnel-ui-ca" -out "$T/ca.crt" 2>/dev/null

printf 'aaa' > "$T/files/a.txt"
printf 'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb' > "$T/files/b.txt"
printf '{"k":[1,2],"s":"x"}' > "$T/files/c.json"
printf 'hello' > "$T/files2/other.txt"

AGENT_PID=""
AGENT2_PID=""
CLIENT_PID=""
CLIENT2_PID=""
RELAY_PID=""
PTY_PIDS=()

cleanup() {
  local rc=$?
  for p in "${PTY_PIDS[@]}"; do kill "$p" 2>/dev/null; done
  [ -n "$CLIENT2_PID" ] && kill "$CLIENT2_PID" 2>/dev/null
  [ -n "$CLIENT_PID" ] && kill "$CLIENT_PID" 2>/dev/null
  [ -n "$AGENT2_PID" ] && kill "$AGENT2_PID" 2>/dev/null
  [ -n "$AGENT_PID" ] && kill "$AGENT_PID" 2>/dev/null
  [ -n "$RELAY_PID" ] && kill "$RELAY_PID" 2>/dev/null
  wait 2>/dev/null
  if [ $rc -ne 0 ] || [ "${UI_KEEP:-0}" = "1" ]; then
    echo "日志与截图保留在: $T"
    echo "--- relay.log ---"; tail -15 "$T/relay.log" 2>/dev/null
    echo "--- agent.log ---"; tail -15 "$T/agent.log" 2>/dev/null
    echo "--- client.log ---"; tail -15 "$T/client.log" 2>/dev/null
    echo "--- client2.log ---"; tail -10 "$T/client2.log" 2>/dev/null
  else
    rm -rf "$T"
  fi
}
trap cleanup EXIT
# 被 timeout/CI 取消时也要走同一套清理，否则临时目录和日志会悄悄留下
trap 'exit 143' TERM INT

# ---- 启动 relay + 两台 agent ---------------------------------------------
echo "临时目录 $T  relay=$AP admin=$AP local=$LP client=$CP client2=$CP2"

# 串口用例要真实的 tty：起两个守护进程各持有自己的 PTY，把 slave 路径给 agent。
# master 侧做回环（读到什么写回什么），让串口控制台能验证双向收发。
mkpty() {
  local out=$1
  python3 - "$out" <<'PY' &
import os, pty, sys, threading, time
out = sys.argv[1]
m, s = pty.openpty()
open(out, 'w').write(os.ttyname(s))
def echo():
    while True:
        try:
            d = os.read(m, 1024)
            if d:
                os.write(m, d)
        except OSError:
            break
threading.Thread(target=echo, daemon=True).start()
try:
    while True:
        time.sleep(3600)
except KeyboardInterrupt:
    pass
PY
  PTY_PIDS+=($!)
  for _ in $(seq 1 50); do [ -s "$out" ] && break; sleep 0.1; done
}
mkpty "$T/tty1.path"
mkpty "$T/tty2.path"
TTY1=$(cat "$T/tty1.path" 2>/dev/null)
TTY2=$(cat "$T/tty2.path" 2>/dev/null)
[ -n "$TTY1" ] && [ -n "$TTY2" ] || { echo "创建测试 PTY 失败" >&2; exit 3; }

cat > "$T/agent.json" <<JSON
{
  "allow": [22],
  "allow_tty": ["$TTY1", "$TTY2"],
  "shell": true,
  "ota": false,
  "reboot": true,
  "poweroff": true,
  "file_dir": "$T/files",
  "fs_enabled": true,
  "fs_root": "$T/files",
  "fs_rw": true,
  "local_web": "127.0.0.1:$LP",
  "web_token": "uitokloc",
  "metrics": {
    "series": [
      { "series": "cpu", "enabled": true, "interval_sec": 1, "points": 120 },
      { "series": "mem", "enabled": true, "interval_sec": 1, "points": 120 },
      { "series": "load", "enabled": true, "interval_sec": 1, "points": 120 },
      { "series": "proc:1:cpu", "enabled": true, "interval_sec": 1, "points": 120 },
      { "series": "proc:1:mem", "enabled": true, "interval_sec": 1, "points": 120 }
    ]
  }
}
JSON

cat > "$T/agent2.json" <<JSON
{
  "allow": [22],
  "allow_tty": ["$TTY1"],
  "shell": true,
  "ota": false,
  "file_dir": "$T/files2",
  "fs_enabled": true,
  "fs_root": "$T/files2",
  "fs_rw": true,
  "local_web": false,
  "metrics": { "series": [ { "series": "cpu", "enabled": true, "interval_sec": 5, "points": 60 } ] }
}
JSON

"$BIN/rtunnel-relay" --host 127.0.0.1 --port "$RP" \
  --admin "127.0.0.1:$AP" --admin-token t0k \
  --admin-db "$T/a.db" --admin-file-dir "$T/files" \
  --admin-ca-cert "$T/ca.crt" --admin-ca-key "$T/ca.key" --admin-cert-dir "$T/certs" \
  --admin-docroot "$DIST" >"$T/relay.log" 2>&1 &
RELAY_PID=$!

sleep 0.8

# 管理面就绪 + 首次 setup
ready=0
for _ in $(seq 1 50); do
  if curl -fsS -o /dev/null "http://127.0.0.1:$AP/" 2>/dev/null; then ready=1; break; fi
  sleep 0.2
done
if [ "$ready" != 1 ]; then
  echo "relay 管理面未启动" >&2
  exit 3
fi
curl -fsS -X POST -H 'Content-Type: application/json' \
  -d '{"token":"t0k","username":"admin","password":"pass12345"}' \
  "http://127.0.0.1:$AP/api/v1/setup" >/dev/null

# 设备准入只认 dtk + 指纹（与一键安装等价）：先给两台测试设备登记，
# 否则 agent 会被 relay 以 "device token required" 拒绝。
FP=$("$BIN/rtunnel-agent" --print-fingerprint 2>/dev/null | sed -n 's/^fingerprint //p')
if [ -z "$FP" ]; then
  echo "拿不到设备指纹，无法准备测试设备" >&2
  exit 3
fi
DTK1="dtk-$(printf '1%.0s' $(seq 1 64))"
DTK2="dtk-$(printf '2%.0s' $(seq 1 64))"
python3 - "$T/a.db" "$FP" "$DTK1" "$DTK2" <<'PY'
import hashlib, sqlite3, sys, time
db_path, fp, dtk1, dtk2 = sys.argv[1:5]
db = sqlite3.connect(db_path)
now = int(time.time() * 1000)
for devid, dtk in (('uitest', dtk1), ('uitest2', dtk2)):
    cur = db.execute(
        "insert into admin_tokens(user_id,username,name,token_hash,token_prefix,status,"
        "expires_at_ms,created_by,created_ms,purpose,variant) "
        "values(1,'admin',?,?,?,'active',0,'ui-test',?,'device','web')",
        ('UI 测试设备 ' + devid, hashlib.sha256(dtk.encode()).hexdigest(), dtk[:12], now))
    db.execute(
        "insert or replace into device_creds(devid,dtk_id,fingerprint,arch,hostname,fp_source,"
        "registered_ms,bound_ms,fp_mismatch_ms,fp_mismatch_count) "
        "values(?,?,?,'x86_64','ui-test','machine-id+mac',?,?,0,0)",
        (devid, cur.lastrowid, fp, now, now))
db.commit()
PY

# 插件运行时目录必须按测试实例隔离：默认会按 config-file 推导到 /tmp/plugins，
# 多个测试进程/多次运行会共用同一份版本目录，安装时互相踩文件。
export RTUNNEL_PLUGIN_DIR="$T/plugins"
# 串口用例用 PTY 模拟串口，真机上不列 /dev/pts
export RTUNNEL_SERIAL_ALLOW_PTS=1
export RTUNNEL_PLUGIN_STATE="$T/plugins.json"

"$BIN/rtunnel-agent" --server 127.0.0.1 --port "$RP" --devid uitest --dtk "$DTK1" \
  --config-file "$T/agent.json" >"$T/agent.log" 2>&1 &
AGENT_PID=$!

"$BIN/rtunnel-agent" --server 127.0.0.1 --port "$RP" --devid uitest2 --dtk "$DTK2" \
  --config-file "$T/agent2.json" >"$T/agent2.log" 2>&1 &
AGENT2_PID=$!

# 等两台设备上线（用登录会话，setup 令牌只在初始化前有效）
curl -fsS -c "$T/cookie" -X POST -H 'Content-Type: application/json' \
  -d '{"username":"admin","password":"pass12345"}' \
  "http://127.0.0.1:$AP/api/v1/login" >/dev/null
online=0
for _ in $(seq 1 50); do
  n=$(curl -fsS -b "$T/cookie" "http://127.0.0.1:$AP/api/v1/agents" 2>/dev/null \
      | python3 -c 'import json,sys
try:
    d=json.load(sys.stdin)
except Exception:
    print(0); raise SystemExit
print(len([a for a in d if a.get("online")]))' 2>/dev/null)
  if [ "${n:-0}" -ge 2 ]; then online=1; break; fi
  sleep 0.3
done
if [ "$online" != 1 ]; then
  echo "设备未全部上线" >&2
  exit 3
fi

# 采样配置已迁到设备插件 sysinfo-metrics：通过插件调用下发一套，
# 保证本地页有系统指标 + 一个进程指标。
curl -fsS -b "$T/cookie" -X POST -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call_write","params":{"id":"sysinfo-metrics","op":"series_set","params":{"series":[
       {"series":"cpu","enabled":true,"interval_sec":1,"points":120},
       {"series":"mem","enabled":true,"interval_sec":1,"points":120},
       {"series":"load","enabled":true,"interval_sec":1,"points":120},
       {"series":"proc:1:cpu","enabled":true,"interval_sec":1,"points":120},
       {"series":"proc:1:mem","enabled":true,"interval_sec":1,"points":120}]}}}' \
  "http://127.0.0.1:$AP/api/v1/agents/uitest/plugin" >/dev/null
curl -fsS -b "$T/cookie" -X POST -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call_write","params":{"id":"sysinfo-metrics","op":"series_set","params":{"series":[
       {"series":"cpu","enabled":true,"interval_sec":5,"points":60}]}}}' \
  "http://127.0.0.1:$AP/api/v1/agents/uitest2/plugin" >/dev/null
sleep 0.5

# A 侧控制台：独立客户端进程 + 一个真实的 rtk- 令牌，用例从页面里填地址连接。
CACC=$(curl -fsS -b "$T/cookie" -X POST -H 'Content-Type: application/json' \
  -d '{"username":"uiclient","display_name":"UI 客户端"}' \
  "http://127.0.0.1:$AP/api/v1/client-accounts" \
  | python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])')
CTOK=$(curl -fsS -b "$T/cookie" -X POST -H 'Content-Type: application/json' \
  -d '{"name":"ui-test"}' \
  "http://127.0.0.1:$AP/api/v1/client-accounts/$CACC/tokens" \
  | python3 -c 'import json,sys; print(json.load(sys.stdin)["token"])')
[ -n "$CACC" ] && [ -n "$CTOK" ] || { echo "创建接入令牌失败" >&2; exit 3; }
# 接入账号默认零权限：建一个只含测试设备的组，客户端才能从 relay 看到设备。
CGID=$(curl -fsS -b "$T/cookie" -X POST -H 'Content-Type: application/json' \
  -d '{"name":"ui-client-console","description":"UI 测试用","resources":["device.view","device.port","device.tty.read","device.tty.write"],"devices":["uitest","uitest2"],"ports":"*"}' \
  "http://127.0.0.1:$AP/api/v1/permission/groups" \
  | python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])')
[ -n "$CGID" ] || { echo "创建客户端权限组失败" >&2; exit 3; }
curl -fsS -b "$T/cookie" -X PUT -H 'Content-Type: application/json' \
  -d "{\"ids\":[$CGID]}" \
  "http://127.0.0.1:$AP/api/v1/client-accounts/$CACC/perm-groups" >/dev/null
sleep 0.5
# 客户端插件目录按测试实例隔离，并准备 client-netprobe 安装包供控制台上传安装用例使用
UI_CLIENT_PLUGIN_DIR="$T/client-plugins"
mkdir -p "$UI_CLIENT_PLUGIN_DIR"
CLIENT_PLUGIN_SRC=""
for cand in \
  "$(cd "$BIN/.." && pwd)/plugins/client/client-netprobe" \
  "$ROOT/build/deploy/plugins-client-x86_64/plugins/client/client-netprobe" \
  "$ROOT/build/deploy/plugins-client-armv7l/plugins/client/client-netprobe" \
  "$ROOT/build/rtunnel-x86_64-release-dynamic/plugins/client/client-netprobe" \
  "$ROOT/build/rtunnel-x86_64-release-dynamic/plugins/client/client-netprobe/plugins/client/client-netprobe"; do
  if [ -f "$cand/libclient-netprobe.so" ] && [ -f "$cand/plugin.json" ]; then CLIENT_PLUGIN_SRC="$cand"; break; fi
done
UI_CLIENT_PLUGIN_PKG=""
if [ -n "$CLIENT_PLUGIN_SRC" ]; then
  UI_CLIENT_PLUGIN_PKG="$T/client-netprobe.tar.gz"
  tar -czf "$UI_CLIENT_PLUGIN_PKG" -C "$CLIENT_PLUGIN_SRC" libclient-netprobe.so plugin.json README.md
fi
"$BIN/rtunnel-client" --web "127.0.0.1:$CP" --web-token uitok --db "$T/client.db" \
  --plugin-dir "$UI_CLIENT_PLUGIN_DIR" \
  >"$T/client.log" 2>&1 &
CLIENT_PID=$!
for _ in $(seq 1 50); do
  if curl -fsS -o /dev/null 2>/dev/null -H 'X-Rtunnel-Token: uitok' "http://127.0.0.1:$CP/api/v1/status"; then break; fi
  sleep 0.2
done

# 第二个 client：验证「另一个客户端占用同一串口」时 agent 会拒绝（本地预检查管不到对端）
"$BIN/rtunnel-client" --web "127.0.0.1:$CP2" --web-token uitok2 --db "$T/client2.db" \
  >"$T/client2.log" 2>&1 &
CLIENT2_PID=$!
for _ in $(seq 1 50); do
  if curl -fsS -o /dev/null 2>/dev/null -H 'X-Rtunnel-Token: uitok2' "http://127.0.0.1:$CP2/api/v1/status"; then break; fi
  sleep 0.2
done

# 任务样本：任务列表和 OTA 页需要多行才能验证排序。
# 统一任务表里逐 kind 的差异都在 payload/progress，devid/file_name 是生成列。
python3 - "$T/a.db" <<'PY'
import json, sqlite3, sys, time
db = sqlite3.connect(sys.argv[1])
now = int(time.time() * 1000)
rows = [
    ('ui-1', 'uitest', 'file', '', 'charlie.bin', 3000, '/tmp/charlie.bin', 'success', 0, now - 30000, now - 20000),
    ('ui-2', 'uitest', 'file', '', 'alpha.bin', 1000, '/tmp/alpha.bin', 'failed', 1, now - 20000, now - 10000),
    ('ui-3', 'uitest2', 'file', '', 'bravo.bin', 2000, '/tmp/bravo.bin', 'running', 0, now - 10000, 0),
    ('ui-4', 'uitest', 'ota', '1.0.0', 'fw-a.tar.gz', 400, '/tmp/fw-a.tar.gz', 'success', 0, now - 9000, now - 8000),
    ('ui-5', 'uitest2', 'ota', '1.1.0', 'fw-b.tar.gz', 500, '/tmp/fw-b.tar.gz', 'failed', 1, now - 8000, now - 7000),
]
for batch, devid, kind, ver, name, size, path, status, attempt, created, finished in rows:
    payload = json.dumps({'file': name, 'size': size, 'dir': path, 'version': ver})
    progress = json.dumps({'sent': size})
    db.execute(
        'INSERT INTO tasks(kind,batch_id,target,payload,progress,status,attempt,created_ms,finished_ms) '
        'VALUES(?,?,?,?,?,?,?,?,?)',
        (kind, batch, devid, payload, progress, status, attempt, created, finished))
db.commit()
db.close()
PY

# ---- 跑用例 --------------------------------------------------------------
export A="http://127.0.0.1:$AP"
export UI_FILES="$T/files"
export UI_CLIENT_PLUGIN_PKG
export UI_CLIENT_PLUGIN_DIR
export L="http://127.0.0.1:$LP"
export LTOK=uitokloc
export C="http://127.0.0.1:$CP"
export C2="http://127.0.0.1:$CP2"
export C2TOK=uitok2
export CTOK RP FPORT TTY1 TTY2
export T ART DEV=uitest DEV2=uitest2
export UI_ARTIFACTS="$ART"

# 单个用例的硬超时：用例忘了关浏览器会让 node 一直不退出，
# 整个套件就停在那里。超时按失败处理并提示原因。
SUITE_TIMEOUT=${UI_SUITE_TIMEOUT:-120}

rc=0
for s in "${RUN[@]}"; do
  echo
  echo "=== $s ==="
  timeout "$SUITE_TIMEOUT" node "$UI_DIR/$s.js"
  code=$?
  if [ $code -ne 0 ]; then
    rc=1
    if [ $code -eq 124 ]; then
      echo "--- $s 超时（${SUITE_TIMEOUT}s）：用例结束但没有退出，检查是否漏了 browser.close() ---"
    else
      echo "--- $s 失败 ---"
    fi
  fi
done

echo
if [ $rc -eq 0 ]; then
  echo "全部用例通过（${RUN[*]}）"
else
  echo "有失败用例"
fi
exit $rc
