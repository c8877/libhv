#!/bin/bash
# 把构建出来的插件发布到 relay 插件仓库（上传 .so → 入库，可选批量安装）。
#
# 和 publish.sh 一样只认 ATK，不需要管理台账号密码：
#   RT=https://host:9443 ATK_FILE=/etc/rtunnel/atk ./deploy/publish_plugins.sh
#
# 仓库布局由 relay 生成：plugins/<id>/<version>/<arch>/
# 上传只写 plugins/_incoming/，commit 时校验 ELF 并生成 plugin.json / README.md / tar.gz。
#
# 用法：
#   ./deploy/publish_plugins.sh [--arch ARCH] [--build-dir DIR] [--ids a,b]
#                               [--version V] [--rt URL] [--atk T | --atk-file F]
#                               [--deploy dev1,dev2] [--insecure] [--dry]
#
# 默认架构按 uname -m；x86_64 取 build_static/plugins，armv7l 取 build_mp135/plugins。
# --version 不填时用各插件 plugin.json 里的版本。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
BUILD=""
IDS="sysop-host,sysop-proc,sysop-svc,sysop-sec,sysop-net,sysop-dev,sysinfo-proc,sysinfo-net,sysinfo-storage"
VER=""
RT="${RT:-}"
ATK_FILE="${ATK_FILE:-}"
ATK="${ATK:-}"
DEPLOY=""
INSECURE=0
DRY=0

while [ $# -gt 0 ]; do
    case "$1" in
        --arch) ARCH=$2; shift 2 ;;
        --build-dir) BUILD=$2; shift 2 ;;
        --ids) IDS=$2; shift 2 ;;
        --version) VER=$2; shift 2 ;;
        --rt) RT=$2; shift 2 ;;
        --atk) ATK=$2; shift 2 ;;
        --atk-file) ATK_FILE=$2; shift 2 ;;
        --deploy) DEPLOY=$2; shift 2 ;;
        --insecure) INSECURE=1; shift ;;
        --dry) DRY=1; shift ;;
        -h|--help) sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 2 ;;
    esac
done

if [ "$DRY" != 1 ]; then
    [ -n "$RT" ] || { echo "缺少 --rt（或环境变量 RT）" >&2; exit 2; }
    if [ -z "$ATK" ]; then
        [ -n "$ATK_FILE" ] || { echo "缺少 --atk / --atk-file（或环境变量 ATK / ATK_FILE）" >&2; exit 2; }
        [ -r "$ATK_FILE" ] || { echo "读不到令牌文件: $ATK_FILE" >&2; exit 2; }
    fi
fi

case "$ARCH" in
    x86_64|amd64) BUILD="${BUILD:-$ROOT/build_static}"; ARCH=x86_64 ;;
    armv7l|armhf) BUILD="${BUILD:-$ROOT/build_mp135}"; ARCH=armv7l ;;
    *) BUILD="${BUILD:-$ROOT/build}" ;;
esac
BUILD="${BUILD%/}"
[ -d "$BUILD/plugins" ] || { echo "找不到构建产物目录: $BUILD/plugins" >&2; exit 3; }

if [ "$DRY" != 1 ] && [ -z "$ATK" ]; then
    ATK="$(head -n 1 "$ATK_FILE" | tr -d '\r\n')"
    [ -n "$ATK" ] || { echo "令牌文件为空: $ATK_FILE" >&2; exit 2; }
fi

CURL=(curl -sS --max-time 120)
[ "$INSECURE" = 1 ] && CURL+=(-k)
AUTH=(-H "Authorization: Bearer $ATK")

commit_body() {  # id ver arch dir name label desc changelog docfile
    python3 - "$@" <<'PY'
import json, sys
pid, ver, arch, d, name, label, desc, changelog, docfile = sys.argv[1:10]
try:
    doc = open(docfile, encoding='utf-8').read()
except OSError:
    doc = ''
print(json.dumps({'id': pid, 'version': ver, 'arch': arch, 'dir': d, 'name': name,
                  'label': label, 'description': desc, 'changelog': changelog, 'doc': doc}))
PY
}

deploy_body() {  # id ver arch devids
    python3 - "$@" <<'PY'
import json, sys
pid, ver, arch, devs = sys.argv[1:5]
print(json.dumps({'action': 'install', 'id': pid, 'version': ver, 'arch': arch,
                  'devids': [x for x in devs.split(',') if x]}))
PY
}

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

n_ok=0
n_fail=0
declare -a staged=()

for id in ${IDS//,/ }; do
    dir="$BUILD/plugins/$id"
    so="$dir/lib$id.so"
    meta="$dir/plugin.json"
    if [ ! -f "$so" ] || [ ! -f "$meta" ]; then
        echo "skip $id: 缺少 $so 或 plugin.json" >&2
        continue
    fi
    ver="${VER:-$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("version",""))' "$meta")}"
    [ -n "$ver" ] || { echo "skip $id: plugin.json 没有 version" >&2; continue; }
    label="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("name",""))' "$meta")"
    desc="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("description",""))' "$meta")"
    chg="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("changelog",""))' "$meta")"
    doc="$dir/README.md"

    if [ "$DRY" = 1 ]; then
        echo "dry $id $ver ($ARCH) $(du -h "$so" | cut -f1)"
        staged+=("$id $ver")
        continue
    fi

    inc="plugins/_incoming/pub-$id-$ARCH-$(date +%s)"
    echo -n "上传 $id $ver ($ARCH) ... "
    code=$("${CURL[@]}" -o "$tmp/up.json" -w '%{http_code}' -X POST "${AUTH[@]}" \
        -H 'Content-Type: application/octet-stream' --data-binary @"$so" \
        "$RT/api/v1/plugins/upload/$(basename "$so")?dir=$inc")
    if [ "$code" != "200" ]; then
        echo "失败 HTTP $code: $(head -c 160 "$tmp/up.json")"
        n_fail=$((n_fail + 1))
        continue
    fi
    echo -n "入库 ... "
    commit_body "$id" "$ver" "$ARCH" "$inc" "$(basename "$so")" "${label:-$id}" "$desc" "$chg" "$doc" > "$tmp/body.json"
    code=$("${CURL[@]}" -o "$tmp/commit.json" -w '%{http_code}' -X POST "${AUTH[@]}" \
        -H 'Content-Type: application/json' --data-binary @"$tmp/body.json" \
        "$RT/api/v1/plugins/commit")
    if [ "$code" != "200" ]; then
        echo "失败 HTTP $code: $(head -c 200 "$tmp/commit.json")"
        n_fail=$((n_fail + 1))
        continue
    fi
    grep -q '"ok":true' "$tmp/commit.json" || { echo "失败: $(head -c 200 "$tmp/commit.json")"; n_fail=$((n_fail + 1)); continue; }
    echo "ok"
    n_ok=$((n_ok + 1))
    staged+=("$id $ver")
done

echo "入库 $n_ok 个，失败 $n_fail 个"

if [ -n "$DEPLOY" ] && [ "$DRY" != 1 ] && [ "$n_ok" -gt 0 ]; then
    for item in "${staged[@]}"; do
        set -- $item
        deploy_body "$1" "$2" "$ARCH" "$DEPLOY" > "$tmp/deploy.json"
        code=$("${CURL[@]}" -o "$tmp/dep.json" -w '%{http_code}' -X POST "${AUTH[@]}" \
            -H 'Content-Type: application/json' --data-binary @"$tmp/deploy.json" \
            "$RT/api/v1/plugins/deploy")
        if [ "$code" = "200" ]; then
            echo "部署 $1 $2 -> $DEPLOY: $(head -c 120 "$tmp/dep.json")"
        else
            echo "部署 $1 $2 失败 HTTP $code: $(head -c 160 "$tmp/dep.json")" >&2
        fi
    done
fi

[ "$n_fail" = 0 ]
