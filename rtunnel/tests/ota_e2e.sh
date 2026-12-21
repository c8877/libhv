#!/bin/bash
# OTA 本机回归：relay + 管理 API + 文件上传 + distributions + tar.gz 安装 + 重启确认。
# 需要先构建 relay 和部署包：
#   cmake --build build --target rtunnel-relay
#   ./deploy/package_agent.sh <ver>
#
# 用法：bash tests/ota_e2e.sh [包目录] [版本]
# 环境：RTUNNEL_BIN 默认 build/bin；RTUNNEL_ARCH 默认 uname -m
set -euo pipefail

. "$(dirname "$0")/lib/e2e.sh"

PKGDIR="${1:-$ROOT/build/deploy/packages}"
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
VER="${2:-}"

if [ -z "$VER" ]; then
    pkg=$(ls -1t "$PKGDIR"/rtunnel-agent-lite-"${ARCH}"-release-*.tar.gz 2>/dev/null | head -1 || true)
    [ -n "$pkg" ] || { echo "缺少 $PKGDIR/rtunnel-agent-lite-$ARCH-release-*.tar.gz，先打包" >&2; exit 1; }
    VER=$(basename "$pkg" | sed -E "s/^rtunnel-agent-lite-${ARCH}-release-(.+)\.tar\.gz$/\1/")
fi
PKG="$PKGDIR/rtunnel-agent-lite-$ARCH-release-$VER.tar.gz"
[ -f "$PKG" ] || { echo "缺少 $PKG" >&2; exit 1; }

# relay 判 OTA 成功的条件里带 helper_ok（见 deploy/dist_scheduler.cpp 的 confirming 阶段）：
# 设备必须跑着 root 辅助服务。本用例在本机起 agent，非 root 时 helper 起不来，
# 任务会一直停在 running —— 那不是安装失败，而是这台机器给不出确认凭据。
if [ "$(id -u)" != 0 ] || [ ! -d /run/systemd/system ]; then
    echo "SKIP ota_e2e：需要 root + systemd（relay 的 OTA 确认要求 helper_ok）"
    exit 0
fi

e2e_init ota
E2E_DB="$T/admin.db"
E2E_COOKIE="$T/cookie"
E2E_FILES="$T/repo"
mkdir -p "$T/agent" "$T/etc" "$T/repo"
tar -C "$T" -xzf "$PKG"
PKGROOT="$T/$(tar -tzf "$PKG" | awk -F/ 'NR==1{print $1}')"
RTUNNEL_CONF_DIR="$T/etc" sh "$PKGROOT/install.sh" \
    --pkg-dir "$PKGROOT" --variant lite --version "$VER" --prefix "$T/agent" --no-units >/dev/null
SLOT0=$(readlink "$T/agent/bin/rtunnel-agent")
[ "$SLOT0" = "rtunnel-agent-a" ] || { echo "initial slot mismatch: $SLOT0"; exit 1; }

echo "== relay $RP / admin $AP"
e2e_start_relay admintok

echo "== agent"
DTK=$(python3 "$ROOT/rtunnel/tests/dev_cred.py" "$E2E_DB" otae2e)
RTUNNEL_AGENT_PREFIX="$T/agent" "$T/agent/bin/rtunnel-agent" \
    --server 127.0.0.1 --port "$RP" --devid otae2e --dtk "$DTK" \
    --file-dir "$E2E_FILES" --allow-ota --config-file "$T/etc/rtunnel-agent.json" \
    >"$T/agent.log" 2>&1 &
AGENT_PID=$!
sleep 0.8
e2e_login admintok
curl -fsS -b "$T/cookie" -X POST "http://127.0.0.1:$AP/api/v1/files/agent?action=mkdir" >/dev/null
curl -fsS -b "$T/cookie" -X POST --data-binary @"$PKG" \
    "http://127.0.0.1:$AP/api/v1/files/$(basename "$PKG")?dir=agent" >/dev/null

echo "== create ota task (force reinstall $VER)"
RESP=$(curl -fsS -b "$T/cookie" -X POST -H 'Content-Type: application/json' \
    -d "{\"file\":\"agent/$(basename "$PKG")\",\"kind\":\"ota\",\"version\":\"$VER\",\"devids\":[\"otae2e\"],\"force\":true,\"max_retries\":0}" \
    "http://127.0.0.1:$AP/api/v1/distributions")
BATCH=$(python3 -c 'import json,sys;print(json.loads(sys.argv[1]).get("batch_id",""))' "$RESP")

ST=?
for _ in $(seq 1 60); do
    S=$(curl -fsS -b "$T/cookie" \
        "http://127.0.0.1:$AP/api/v1/distributions?kind=ota&batch=$BATCH")
    ST=$(python3 -c 'import json,sys;d=json.loads(sys.argv[1]);a=d.get("items") or [];print(a[0]["status"] if a else "?")' "$S" 2>/dev/null || echo '?')
    case "$ST" in success|failed|timeout|conflict|unsupported|canceled) break ;; esac
    sleep 1
done

echo "status: $ST"
[ "$ST" = "success" ] || { echo "OTA failed"; tail -30 "$T/agent.log"; exit 1; }
[ "$(readlink "$T/agent/bin/rtunnel-agent")" = "rtunnel-agent-b" ] || { echo "symlink mismatch"; exit 1; }
[ "$("$T/agent/bin/rtunnel-agent" --version)" = "$VER" ] || { echo "version mismatch"; exit 1; }
[ ! -f "$T/agent/state/pending" ] || { echo "pending not cleared"; exit 1; }
[ "$(cut -f1 "$T/agent/state/slot-b")" = "$VER" ] || { echo "slot-b metadata missing"; exit 1; }
curl -fsS -b "$T/cookie" "http://127.0.0.1:$AP/api/v1/agents" | grep -q "\"$VER\"" || {
    echo "relay did not report $VER"; exit 1
}

echo "OTA E2E PASS ($VER, $ARCH)"

echo "== negative: wrong arch package must fail without touching symlink"
WRONG="$T/rtunnel-agent-lite-mips64-release-$VER"
cp -a "$PKGROOT" "$WRONG"
sed -i "s/\"arch\":\"$ARCH\"/\"arch\":\"mips64\"/" "$WRONG/manifest.json"
tar --format=ustar -C "$T" -cf - "$(basename "$WRONG")" | gzip -9 -n >"$T/wrong.tar.gz"
curl -fsS -b "$T/cookie" -X POST --data-binary @"$T/wrong.tar.gz" \
    "http://127.0.0.1:$AP/api/v1/files/rtunnel-agent-lite-mips64-release-$VER.tar.gz?dir=agent" >/dev/null
RESP=$(curl -fsS -b "$T/cookie" -X POST -H 'Content-Type: application/json' \
    -d "{\"file\":\"agent/rtunnel-agent-lite-mips64-release-$VER.tar.gz\",\"kind\":\"ota\",\"version\":\"$VER\",\"devids\":[\"otae2e\"],\"force\":true,\"max_retries\":0}" \
    "http://127.0.0.1:$AP/api/v1/distributions")
BATCH=$(python3 -c 'import json,sys;print(json.loads(sys.argv[1]).get("batch_id",""))' "$RESP")
ST=?
for _ in $(seq 1 30); do
    S=$(curl -fsS -b "$T/cookie" \
        "http://127.0.0.1:$AP/api/v1/distributions?kind=ota&batch=$BATCH")
    ST=$(python3 -c 'import json,sys;d=json.loads(sys.argv[1]);a=d.get("items") or [];print(a[0]["status"] if a else "?")' "$S" 2>/dev/null || echo '?')
    case "$ST" in success|failed|timeout|conflict|unsupported|canceled) break ;; esac
    sleep 1
done
echo "wrong-arch status: $ST"
[ "$ST" = "failed" ] || { echo "wrong arch was not rejected"; exit 1; }
[ "$(readlink "$T/agent/bin/rtunnel-agent")" = "rtunnel-agent-b" ] || { echo "symlink changed"; exit 1; }
echo "WRONG ARCH REJECT PASS"
