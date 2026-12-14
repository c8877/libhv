#!/bin/bash
# 设备详情页「进程」回归：列表/摘要/排序/搜索、详情、信号、越权与参数校验。
# 需要 build/bin/rtunnel-relay 与 build/bin/rtunnel-agent。
set -euo pipefail

. "$(dirname "$0")/lib/e2e.sh"

e2e_init proc
e2e_start_relay
e2e_start_agent tproc --config-file "$T/agent.json"
e2e_login

# 列表要带 caps_proc，供调用方确认 agent 能力
curl -fsS -b "$T/c" "$A/api/v1/agents" >"$T/agents.json"
python3 - "$T/agents.json" <<'PY'
import json, sys
a = [x for x in json.load(open(sys.argv[1])) if x["devid"] == "tproc"]
assert a, "agent not listed"
assert a[0].get("caps_proc") == 1, a[0]
print("caps_proc ok")
PY

# 造一个可搜索、可结束的目标进程
sleep 777 &
SLEEP_PID=$!
e2e_track "$SLEEP_PID"
sleep 0.3

curl -fsS -b "$T/c" "$A/api/v1/agents/tproc/procs?sort=cpu&page=1&page_size=50" >"$T/list.json"
python3 - "$T/list.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d.get("op") == "list", d.get("op")
assert d.get("error") is None, d.get("error")
s = d["summary"]
for k in ("total", "running", "sleeping", "threads", "load1", "mem_total_kb", "mem_used_kb"):
    assert k in s, k
assert s["total"] > 0 and s["threads"] > 0, s
assert d["sample_ms"] == 300, d["sample_ms"]
assert d["page"] == 1 and d["page_size"] == 50, (d.get("page"), d.get("page_size"))
assert d["pages"] >= 1 and d["matched"] == s["matched"], (d.get("pages"), d.get("matched"))
e = d["entries"]
assert e, "no entries"
for x in e[:20]:
    for k in ("pid", "user", "comm", "state", "cpu_pct", "rss_kb", "threads", "cmd", "start_ms"):
        assert k in x, (k, x)
    assert x["pid"] > 0 and x["cpu_pct"] >= 0, x
print("list ok:", s["total"], "procs,", len(e), "entries")
PY

# 详情页预热：打开详情后 agent 后台采样，随后的进程请求应直接命中缓存
curl -fsS -b "$T/c" "$A/api/v1/agents/tproc" >/dev/null
sleep 0.8
t0=$(date +%s%N)
curl -fsS -b "$T/c" "$A/api/v1/agents/tproc/procs?sort=pid&page=1&page_size=10" >"$T/warm1.json"
t1=$(date +%s%N)
curl -fsS -b "$T/c" "$A/api/v1/agents/tproc/procs?sort=pid&page=2&page_size=10" >"$T/warm2.json"
python3 - "$T/warm1.json" "$T/warm2.json" "$(( (t1 - t0) / 1000000 ))" <<'PY'
import json, sys
a = json.load(open(sys.argv[1]))
b = json.load(open(sys.argv[2]))
ms = int(sys.argv[3])
assert a.get("cached") is True, a.get("cached")
assert a.get("cache_age_ms", 0) > 0, a.get("cache_age_ms")
assert b.get("cached") is True, b.get("cached")
assert a["entries"] and b["entries"], "empty page"
assert a["entries"][0]["pid"] != b["entries"][0]["pid"], "page 1/2 identical"
assert ms < 800, "cached request too slow: %dms" % ms
print("warm cache ok: age=%dms, page1=%dms" % (a["cache_age_ms"], ms))
PY

# 显式刷新（自动刷新/刷新按钮）要求重新采样，不能回缓存
curl -fsS -b "$T/c" "$A/api/v1/agents/tproc/procs?sort=pid&page=1&page_size=10&refresh=1" >"$T/force.json"
python3 - "$T/force.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d.get("cached") is False, d.get("cached")
assert d.get("entries"), "empty entries"
print("force refresh ok")
PY

# 搜索：q 命中目标进程
curl -fsS -b "$T/c" "$A/api/v1/agents/tproc/procs?q=sleep%20777" >"$T/q.json"
python3 - "$T/q.json" "$SLEEP_PID" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
pid = int(sys.argv[2])
hits = [x for x in d["entries"] if x["pid"] == pid]
assert hits, [x["pid"] for x in d["entries"][:10]]
assert "sleep 777" in hits[0]["cmd"], hits[0]["cmd"]
print("search ok:", hits[0]["comm"], hits[0]["cmd"])
PY

# 排序：按内存降序
curl -fsS -b "$T/c" "$A/api/v1/agents/tproc/procs?sort=mem&page=1&page_size=20" >"$T/mem.json"
python3 - "$T/mem.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
r = [x["rss_kb"] for x in d["entries"]]
assert r == sorted(r, reverse=True), r[:8]
print("sort mem ok")
PY

# 详情
curl -fsS -b "$T/c" "$A/api/v1/agents/tproc/procs/$SLEEP_PID" >"$T/detail.json"
python3 - "$T/detail.json" "$SLEEP_PID" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
pid = int(sys.argv[2])
assert d.get("pid") == pid, d
assert "sleep 777" in d.get("cmd", ""), d.get("cmd")
assert d.get("exe"), d
assert d.get("state"), d
print("detail ok:", d["pid"], d["exe"])
PY

# 信号：SIGTERM 结束目标进程
curl -fsS -b "$T/c" -X POST -H 'Content-Type: application/json' \
    -d "{\"pid\":$SLEEP_PID,\"signal\":15}" "$A/api/v1/agents/tproc/procs/signal" >"$T/sig.json"
# 信号走 root helper（sysop-proc 的 proc_signal 是特权 op）。本机没起 helper 时
# 只能确认「拒绝得干净」，真实投递要上目标设备；不把环境缺失当成用例失败。
SIG_OK=1
python3 - "$T/sig.json" "$SLEEP_PID" 2>/dev/null <<'PY' || SIG_OK=0
import json, sys
d = json.load(open(sys.argv[1]))
assert d.get("ok") is True, d
assert d.get("pid") == int(sys.argv[2]), d
assert d.get("signal") == 15, d
print("signal ok")
PY
if [ "$SIG_OK" = 1 ]; then
    sleep 0.4
    kill -0 "$SLEEP_PID" 2>/dev/null && { echo "target still alive" >&2; exit 1; }
    SLEEP_PID=
    echo "target terminated"
else
    grep -q "root 辅助服务未运行" "$T/sig.json" || {
        echo "signal 失败原因不是缺少 helper: $(cat "$T/sig.json")" >&2; exit 1; }
    echo "SKIP 信号投递：本机没有 root 辅助服务（需在目标设备验证）"
fi

# 参数校验
code=$(curl -s -o /dev/null -w '%{http_code}' -b "$T/c" -X POST -H 'Content-Type: application/json' \
    -d '{"pid":1,"signal":15}' "$A/api/v1/agents/tproc/procs/signal")
[ "$code" = "400" ] || { echo "pid 1 -> $code, want 400" >&2; exit 1; }
code=$(curl -s -o /dev/null -w '%{http_code}' -b "$T/c" -X POST -H 'Content-Type: application/json' \
    -d "{\"pid\":$$,\"signal\":99}" "$A/api/v1/agents/tproc/procs/signal")
[ "$code" = "400" ] || { echo "signal 99 -> $code, want 400" >&2; exit 1; }
code=$(curl -s -o /dev/null -w '%{http_code}' -b "$T/c" "$A/api/v1/agents/tproc/procs/0")
[ "$code" = "400" ] || { echo "pid 0 detail -> $code, want 400" >&2; exit 1; }
echo "validation ok"

# 权限：观察者能看进程（device.proc.read），但不能发信号（device.proc.signal）
curl -fsS -b "$T/c" -X POST -H 'Content-Type: application/json' \
    -d '{"username":"limited","password":"pass12345","role":"viewer"}' \
    "$A/api/v1/users" >/dev/null
LUID=$(curl -fsS -b "$T/c" "$A/api/v1/users" |
    python3 -c 'import json,sys;a=json.load(sys.stdin);print(next(u["id"] for u in a if u["username"]=="limited"))')
curl -fsS -b "$T/c" -X POST -H 'Content-Type: application/json' \
    -d "{\"name\":\"viewonly\",\"resources\":[\"device.view\"],\"devices\":[\"tproc\"],\"members\":[{\"type\":\"user\",\"id\":\"$LUID\"}]}" \
    "$A/api/v1/permission/groups" >/dev/null
curl -fsS -c "$T/limited.cookie" -X POST -H 'Content-Type: application/json' \
    -d '{"username":"limited","password":"pass12345"}' "$A/api/v1/login" >/dev/null

code=$(curl -s -o /dev/null -w '%{http_code}' -b "$T/limited.cookie" "$A/api/v1/agents/tproc/procs")
[ "$code" = "200" ] || { echo "limited list -> $code, want 200" >&2; exit 1; }
code=$(curl -s -o /dev/null -w '%{http_code}' -b "$T/limited.cookie" -X POST \
    -H 'Content-Type: application/json' -d "{\"pid\":$$,\"signal\":15}" \
    "$A/api/v1/agents/tproc/procs/signal")
[ "$code" = "403" ] || { echo "limited signal -> $code, want 403" >&2; exit 1; }
echo "permission ok"

echo "PROC E2E PASS"
