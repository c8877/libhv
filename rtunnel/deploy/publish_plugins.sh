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
#                               [--client BIN] [--deploy dev1,dev2]
#                               [--insecure] [--dry] [--allow-unstripped]
#
# 默认架构按 uname -m；x86_64 取 build_static/plugins，armv7l 取 build_mp135/plugins。
# --ids 不填时发 rtunnel/agent/plugins 下的全部插件（不再维护一份手写清单）。
# --version 不填时用各插件 plugin.json 里的版本。
#
# 发布链路的唯一规范入口是 deploy/build_plugins.sh：它统一 -Os、strip 并校验导出符号，
# 产物在 build/deploy/plugins-<arch>/，把 --build-dir 指过去即可。本脚本拒绝带 .symtab
# 的 .so（--allow-unstripped 才放行），避免把调试构建发到设备上。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/rtunnel/deploy/lib/package_common.sh"
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
BUILD=""
IDS=""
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
        --client) CLIENT=$2; shift 2 ;;
        --deploy) DEPLOY=$2; shift 2 ;;
        --insecure) INSECURE=1; shift ;;
        --dry) DRY=1; shift ;;
        --allow-unstripped) ALLOW_UNSTRIPPED=1; shift ;;
        -h|--help) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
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

# 架构名与打包脚本同一份映射（package_common.sh）；这里只决定默认构建目录。
ARCH=$(pkg_norm_arch "$ARCH")
case "$ARCH" in
    x86_64) BUILD="${BUILD:-$ROOT/build_static}" ;;
    armv7l) BUILD="${BUILD:-$ROOT/build_mp135}" ;;
    *) BUILD="${BUILD:-$ROOT/build}" ;;
esac
BUILD="${BUILD%/}"
[ -d "$BUILD/plugins" ] || { echo "找不到构建产物目录: $BUILD/plugins" >&2; exit 3; }

# 插件清单以源码目录为准：新增插件不用再回来改这里的默认值。
if [ -z "$IDS" ]; then
    _ids=()
    for d in "$ROOT/rtunnel/agent/plugins"/*/; do
        [ -f "$d/plugin.json" ] && _ids+=("$(basename "$d")")
    done
    [ ${#_ids[@]} -gt 0 ] || { echo "找不到插件源码目录" >&2; exit 3; }
    IDS=$(IFS=,; echo "${_ids[*]}")
fi

if [ "$DRY" != 1 ] && [ -z "$ATK" ]; then
    ATK="$(head -n 1 "$ATK_FILE" | tr -d '\r\n')"
    [ -n "$ATK" ] || { echo "令牌文件为空: $ATK_FILE" >&2; exit 2; }
fi

CURL=(curl -sS --max-time 120)
[ "$INSECURE" = 1 ] && CURL+=(-k)
AUTH=(-H "Authorization: Bearer $ATK")

# 二进制上传统一走 rtunnel-client repo put（分片、断点、sha256 跳过、TLS 处理一套实现），
# 脚本里不再手拼 curl；只有 commit 这类 JSON 调用用 curl。
CLIENT="${CLIENT:-${RTUNNEL_CLIENT:-}}"
if [ -z "$CLIENT" ]; then
    if [ -x "$ROOT/build_static/bin/rtunnel-client" ]; then
        CLIENT="$ROOT/build_static/bin/rtunnel-client"
    else
        CLIENT=rtunnel-client
    fi
fi
if [ "$DRY" != 1 ]; then
    command -v "$CLIENT" >/dev/null 2>&1 || [ -x "$CLIENT" ] || {
        echo "找不到 rtunnel-client（用 --client 或 RTUNNEL_CLIENT 指定）" >&2; exit 2;
    }
fi
CLIENT_TLS=()
[ "$INSECURE" = 1 ] && CLIENT_TLS+=(--insecure)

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
# client 只接受 --atk 或 --atk-file；内联 --atk 时落一份 0600 临时文件，避免令牌
# 出现在进程列表里。
if [ -z "${ATK_FILE:-}" ] || [ ! -r "${ATK_FILE:-/nonexistent}" ]; then
    (umask 077; printf '%s\n' "$ATK" > "$tmp/atk")
    ATK_FILE="$tmp/atk"
fi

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
    # 发布出去的 .so 必须是 strip 过的：带 .symtab 的包体积大 3~6 倍，符号还会
    # 进设备上的崩溃回溯，两个构建之间没法比对。用 deploy/build_plugins.sh 出包。
    if [ "${ALLOW_UNSTRIPPED:-0}" != 1 ] && LC_ALL=C readelf -S "$so" 2>/dev/null | grep -q '\.symtab'; then
        echo "skip $id: 未 strip，先跑 deploy/build_plugins.sh --arch $ARCH" >&2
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
    # 二进制上传统一走 rtunnel-client repo put：分片、断点续传、同 sha256 跳过、
    # TLS CA 校验全在 client 里，脚本不再手拼 multipart/octet-stream 请求。
    if ! "$CLIENT" repo put --rt "$RT" --atk-file "$ATK_FILE" --dir "$inc" \
            --file "$so" "${CLIENT_TLS[@]}" --quiet >"$tmp/up.out" 2>"$tmp/up.err"; then
        echo "失败: $(head -c 200 "$tmp/up.err" | tr '\n' ' ')"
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
