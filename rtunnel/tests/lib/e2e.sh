#!/bin/bash
# shell e2e 的公共脚手架：起 relay / 起 agent / 初始化管理员与登录 / 清理。
#
# 用法（在脚本里，set -euo pipefail 之后）：
#   . "$(dirname "$0")/lib/e2e.sh"
#   e2e_init proc                 # 校验二进制、建临时目录、注册 EXIT 清理
#   e2e_start_relay               # 分配 RP/AP，起 relay，等 0.6s
#   e2e_start_agent tproc --config-file "$T/agent.json"
#   e2e_login                     # setup + login，cookie 在 $E2E_COOKIE
#
# 约定：
#   - 全部产物落在 $T，日志 $T/{relay,agent}.log；
#   - 额外要收的进程用 e2e_track <pid>，清理时一并 kill；
#   - 额外清理（ipcrm 之类）实现 e2e_cleanup_hook，清理时会被调用。
#
# 只做“搭环境”，断言留在各脚本里：这几套用例的价值就是断言写得具体，
# 抽成通用断言反而看不出在测什么。

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
BIN="${RTUNNEL_BIN:-$ROOT/build/bin}"
RELAY="$BIN/rtunnel-relay"
AGENT="$BIN/rtunnel-agent"

e2e_cleanup_hook() { :; }

e2e_cleanup() {
    local pid
    for pid in ${E2E_PIDS[@]+"${E2E_PIDS[@]}"}; do kill "$pid" 2>/dev/null || true; done
    [ -n "${AGENT_PID:-}" ] && kill "$AGENT_PID" 2>/dev/null || true
    [ -n "${RELAY_PID:-}" ] && kill "$RELAY_PID" 2>/dev/null || true
    wait 2>/dev/null || true
    e2e_cleanup_hook
    [ -n "${T:-}" ] && rm -rf "$T"
    return 0
}

e2e_track() { E2E_PIDS+=("$1"); }

e2e_init() {  # e2e_init <用例名>
    local name=${1:?e2e_init 需要用例名}
    [ -x "$RELAY" ] || { echo "缺少 $RELAY，先构建 rtunnel-relay" >&2; exit 1; }
    [ -x "$AGENT" ] || { echo "缺少 $AGENT，先构建 rtunnel-agent" >&2; exit 1; }
    T=$(mktemp -d "/tmp/rtunnel-${name}-e2e.XXXXXX")
    RELAY_PID=
    AGENT_PID=
    E2E_PIDS=()
    E2E_DB="$T/a.db"
    E2E_COOKIE="$T/c"
    E2E_FILES="$T/files"
    mkdir -p "$E2E_FILES"
    trap e2e_cleanup EXIT
}

e2e_free_port() {
    python3 -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1]);s.close()'
}

e2e_start_relay() {  # [token] [relay 额外参数...]
    local token=${1:-t0k}
    shift || true
    RP=$(e2e_free_port)
    AP=$(e2e_free_port)
    "$RELAY" --host 127.0.0.1 --port "$RP" --admin "127.0.0.1:$AP" --admin-token "$token" \
        --admin-db "$E2E_DB" --admin-file-dir "$E2E_FILES" "$@" >"$T/relay.log" 2>&1 &
    RELAY_PID=$!
    sleep 0.6
}

e2e_start_agent() {  # <devid> [agent 额外参数...]
    local devid=${1:?e2e_start_agent 需要 devid}
    shift || true
    DTK=$(python3 "$ROOT/rtunnel/tests/dev_cred.py" "$E2E_DB" "$devid")
    "$AGENT" --server 127.0.0.1 --port "$RP" --devid "$devid" --dtk "$DTK" \
        --file-root "$T/f" --file-dir "$T/f" "$@" >"$T/agent.log" 2>&1 &
    AGENT_PID=$!
    sleep 1.0
}

e2e_login() {  # [token] [user] [pass]
    local token=${1:-t0k} user=${2:-admin} pass=${3:-pass12345}
    A="http://127.0.0.1:$AP"
    curl -fsS -X POST -H 'Content-Type: application/json' \
        -d "{\"token\":\"$token\",\"username\":\"$user\",\"password\":\"$pass\"}" \
        "$A/api/v1/setup" >/dev/null
    curl -fsS -c "$E2E_COOKIE" -X POST -H 'Content-Type: application/json' \
        -d "{\"username\":\"$user\",\"password\":\"$pass\"}" \
        "$A/api/v1/login" >/dev/null
}
