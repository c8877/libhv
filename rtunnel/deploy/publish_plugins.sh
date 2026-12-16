#!/bin/bash
# 把构建出来的插件发布到 relay 插件仓库（上传 .so → 入库，可选批量安装）。
#
# 只是 rtunnel-client plugin publish 的薄壳：上传、分片续传、sha 跳过、入库
# 与批量部署都在 client 里实现，脚本不再使用 curl + python3。
#
#   RT=https://host:9443 ATK_FILE=/etc/rtunnel/atk ./deploy/publish_plugins.sh
#
# 仓库布局由 relay 生成：plugins/<id>/<version>/<arch>/
# 上传只写 plugins/_incoming/，commit 时校验 ELF 并生成 plugin.json / README.md / tar.gz。
# 发布只需要 plugin.write（不再绕道文件仓库的 repo.write）。
#
# 用法：
#   ./deploy/publish_plugins.sh [--arch ARCH] [--build-dir DIR] [--ids a,b]
#                               [--version V] [--rt URL] [--atk T | --atk-file F]
#                               [--client BIN] [--deploy dev1,dev2]
#                               [--insecure] [--dry] [--allow-unstripped]
#
# 默认架构按 uname -m；构建产物默认取 build/deploy/plugins-<arch>（由
# deploy/build_plugins.sh 统一产出，已 strip 并校验导出符号/架构）。
# --ids 不填时发 rtunnel/agent/plugins 下的全部插件；--version 不填时用各插件
# plugin.json 里的版本。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/rtunnel/deploy/lib/package_common.sh"
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
BUILD_DIR=""
IDS=""
VER=""
RT="${RT:-}"
ATK_FILE="${ATK_FILE:-}"
ATK="${ATK:-}"
DEPLOY=""
CLIENT="${CLIENT:-${RTUNNEL_CLIENT:-}}"
INSECURE=0
DRY=0
ALLOW_UNSTRIPPED=0
QUIET=0

while [ $# -gt 0 ]; do
    case "$1" in
        --arch) ARCH=$2; shift 2 ;;
        --build-dir) BUILD_DIR=$2; shift 2 ;;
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
        --quiet) QUIET=1; shift ;;
        -h|--help) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 2 ;;
    esac
done

ARCH=$(pkg_norm_arch "$ARCH")
if [ -z "$BUILD_DIR" ]; then
    if [ -d "$ROOT/build/deploy/plugins-$ARCH/plugins" ]; then
        BUILD_DIR="$ROOT/build/deploy/plugins-$ARCH"
    else
        case "$ARCH" in
            x86_64) BUILD_DIR="$ROOT/build_static" ;;
            armv7l) BUILD_DIR="$ROOT/build_mp135" ;;
            *) BUILD_DIR="$ROOT/build" ;;
        esac
    fi
fi
BUILD_DIR="${BUILD_DIR%/}"
[ -d "$BUILD_DIR/plugins" ] || { echo "找不到构建产物目录: $BUILD_DIR/plugins" >&2; exit 3; }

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
    [ -n "$RT" ] || { echo "缺少 --rt（或环境变量 RT）" >&2; exit 2; }
    if [ -z "$ATK" ] && [ -z "$ATK_FILE" ]; then
        echo "缺少 --atk / --atk-file（或环境变量 ATK / ATK_FILE）" >&2; exit 2
    fi
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
# 内联 --atk 时落一份 0600 临时文件，避免令牌出现在进程列表里。
if [ "$DRY" != 1 ] && [ -n "$ATK" ] && { [ -z "$ATK_FILE" ] || [ ! -r "$ATK_FILE" ]; }; then
    (umask 077; printf '%s\n' "$ATK" > "$tmp/atk")
    ATK_FILE="$tmp/atk"
fi

ARGS=(publish --build-dir "$BUILD_DIR" --arch "$ARCH")
[ -n "$IDS" ] && ARGS+=(--ids "$IDS")
[ -n "$VER" ] && ARGS+=(--version "$VER")
[ -n "$DEPLOY" ] && ARGS+=(--deploy "$DEPLOY")
[ "$INSECURE" = 1 ] && ARGS+=(--insecure)
[ "$DRY" = 1 ] && ARGS+=(--dry)
[ "$ALLOW_UNSTRIPPED" = 1 ] && ARGS+=(--allow-unstripped)
[ "$QUIET" = 1 ] && ARGS+=(--quiet)
if [ "$DRY" != 1 ]; then
    ARGS+=(--rt "$RT" --atk-file "$ATK_FILE")
fi

exec "$CLIENT" plugin "${ARGS[@]}"
