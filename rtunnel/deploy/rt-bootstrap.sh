#!/bin/bash
# rt-bootstrap.sh —— 在目标机上用 rtunnel-client 完成“下载 → 校验 → 解包 → 安装”。
#
# 前置：机器上已有一个可用的 rtunnel-client（首次用 scp/镜像预置），并且有
# 可读的 atk- 令牌文件（只需 repo.read；发布机才有 repo.write）。
#
#   rt-bootstrap.sh --component relay|client [--version latest|1.4.130]
#   rt-bootstrap.sh --component agent      # 仅升级：设备必须已由一键安装接入
#                   [--arch $(uname -m)] [--variant web|lite]
#                   [--build-type release|debug] [--link static|dynamic]
#                   [--rt URL] [--atk-file F] [--insecure] [--tls-ca F]
#                   [--client BIN] [--workdir DIR] [--prefix P]
#                   [--start|--restart] [--boot] [--keep]
#   rt-bootstrap.sh --component C --status
#   rt-bootstrap.sh --component C --rollback [--restart]
#
# 退出码: 0 成功, 2 参数错误, 3 缺少 client/令牌, 4 下载或解包失败,
#         5 校验失败, 其余透传 install.sh 的退出码。
set -eu

COMPONENT=
VERSION=latest
ARCH=$(uname -m)
VARIANT=web
BUILD_TYPE="${RTUNNEL_BUILD_TYPE:-release}"
LINK="${RTUNNEL_LINK:-static}"
RT="${RT:-}"
ATK_FILE="${ATK_FILE:-}"
TLS_CA=""
INSECURE=0
CLIENT="${RTUNNEL_CLIENT:-}"
WORKDIR="${RTUNNEL_BOOTSTRAP_WORKDIR:-/tmp/rtunnel-bootstrap}"
PREFIX=""
ACTION=install
START=0
RESTART=0
BOOT=0
KEEP=0
NO_UNITS=0

usage() {
    sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --component) COMPONENT=$2; shift 2 ;;
        --version) VERSION=$2; shift 2 ;;
        --arch) ARCH=$2; shift 2 ;;
        --variant) VARIANT=$2; shift 2 ;;
        --build-type) BUILD_TYPE=$2; shift 2 ;;
        --link) LINK=$2; shift 2 ;;
        --rt) RT=$2; shift 2 ;;
        --atk-file) ATK_FILE=$2; shift 2 ;;
        --tls-ca) TLS_CA=$2; shift 2 ;;
        --insecure) INSECURE=1; shift ;;
        --client) CLIENT=$2; shift 2 ;;
        --workdir) WORKDIR=$2; shift 2 ;;
        --prefix) PREFIX=$2; shift 2 ;;
        --start) START=1; shift ;;
        --restart) RESTART=1; shift ;;
        --boot) BOOT=1; shift ;;
        --keep) KEEP=1; shift ;;
        --no-units) NO_UNITS=1; shift ;;
        --status) ACTION=status; shift ;;
        --rollback) ACTION=rollback; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage >&2; exit 2 ;;
    esac
done

case "$COMPONENT" in relay|agent|client) ;; *) echo "--component 必须是 relay/agent/client" >&2; exit 2 ;; esac
case "$VARIANT" in lite|web) ;; *) echo "--variant 只能是 lite/web" >&2; exit 2 ;; esac
case "$BUILD_TYPE" in debug|release) ;; *) echo "--build-type 只能是 debug/release" >&2; exit 2 ;; esac
case "$LINK" in static|dynamic) ;; *) echo "--link 只能是 static/dynamic" >&2; exit 2 ;; esac

if [ -z "$PREFIX" ]; then
    case "$COMPONENT" in
        relay) PREFIX=/opt/rtunnel/relay ;;
        agent) PREFIX=/opt/rtunnel/agent ;;
        client) PREFIX=/opt/rtunnel/client ;;
    esac
fi

# 设备首次接入必须由管理台签发 dtk 并登记指纹；这个脚本只负责换包，
# 所以只在设备已经有身份参数时才允许安装 agent。
if [ "$COMPONENT" = agent ] && [ "$ACTION" = install ]; then
    ARGS_FILE=${RTUNNEL_ARGS_FILE:-/opt/data/etc/rtunnel-agent.args}
    if ! grep -q -- '--dtk' "$ARGS_FILE" 2>/dev/null; then
        echo "首次接入设备请用管理台「部署 → 一键安装」；rt-bootstrap 只用于升级已接入的设备" >&2
        exit 2
    fi
fi

# ---- 运维子命令：交给已安装的 install.sh
if [ "$ACTION" = status ] || [ "$ACTION" = rollback ]; then
    if [ ! -x "$PREFIX/install.sh" ]; then
        echo "未安装（$PREFIX/install.sh 不存在），没有可查询/回滚的版本" >&2
        exit 4
    fi
    if [ "$ACTION" = status ]; then
        exec "$PREFIX/install.sh" --status --prefix "$PREFIX"
    fi
    set -- --rollback --prefix "$PREFIX"
    [ "$RESTART" = 1 ] && set -- "$@" --restart
    exec "$PREFIX/install.sh" "$@"
fi

# ---- 定位 client
if [ -z "$CLIENT" ]; then
    if command -v rtunnel-client >/dev/null 2>&1; then
        CLIENT=rtunnel-client
    else
        echo "找不到 rtunnel-client：用 --client 指定，或先预置到 PATH" >&2
        exit 3
    fi
fi

REPO=(--rt "$RT")
[ -n "$RT" ] || { echo "缺少 --rt（或环境变量 RT）" >&2; exit 2; }
[ -n "$ATK_FILE" ] || { echo "缺少 --atk-file（或环境变量 ATK_FILE）" >&2; exit 2; }
REPO+=(--atk-file "$ATK_FILE")
[ "$INSECURE" = 1 ] && REPO+=(--insecure)
[ -n "$TLS_CA" ] && REPO+=(--tls-ca "$TLS_CA")

repo() { "$CLIENT" repo "$@" "${REPO[@]}"; }

json_get() {
    sed -n 's/.*"'"$2"'"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$1" | head -1
}

mkdir -p "$WORKDIR"
TMP=$(mktemp -d "$WORKDIR/.run.XXXXXX")
cleanup() {
    [ "$KEEP" = 1 ] || rm -rf "$TMP"
}
trap cleanup EXIT

# 包名：rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>
pkg_file_name() {  # component variant arch build link version
    local n="rtunnel-$1"
    [ -n "$2" ] && n="$n-$2"
    n="$n-$3-$4"
    [ "$5" = dynamic ] && n="$n-dynamic"
    echo "$n-$6.tar.gz"
}

# ---- 解析 latest（文件指针与包同仓库，sha256 由发布机写入）
COMP=$COMPONENT
if [ "$VERSION" = latest ]; then
    if [ "$COMP" = agent ]; then
        LATEST_NEW="packages/agent/latest/$ARCH-$VARIANT-$BUILD_TYPE-$LINK.json"
        LATEST_OLD="packages/agent/latest/$ARCH-$VARIANT.json"
    else
        LATEST_NEW="packages/$COMP/latest/$ARCH-$BUILD_TYPE-$LINK.json"
        LATEST_OLD="packages/$COMP/latest/$ARCH.json"
    fi
    got_latest=0
    if repo get --dir "$(dirname "$LATEST_NEW")" --name "$(basename "$LATEST_NEW")" \
               --out "$TMP/latest.json" --quiet 2>/dev/null; then
        got_latest=1
    elif [ "$BUILD_TYPE" = release ] && [ "$LINK" = static ]; then
        # 兼容旧仓库：只有 <arch>.json / <arch>-<variant>.json
        repo get --dir "$(dirname "$LATEST_OLD")" --name "$(basename "$LATEST_OLD")" \
                 --out "$TMP/latest.json" --quiet && got_latest=1
    fi
    [ "$got_latest" = 1 ] || { echo "读取 latest 指针失败（$LATEST_NEW）" >&2; exit 4; }
    VERSION=$(json_get "$TMP/latest.json" version)
    FILE=$(json_get "$TMP/latest.json" file)
    WANT_SHA=$(json_get "$TMP/latest.json" sha256)
    [ -n "$VERSION" ] && [ -n "$FILE" ] || { echo "latest 指针缺字段" >&2; exit 4; }
else
    case "$COMP" in
        agent) FILE="$(pkg_file_name agent "$VARIANT" "$ARCH" "$BUILD_TYPE" "$LINK" "$VERSION")" ;;
        *) FILE="$(pkg_file_name "$COMP" "" "$ARCH" "$BUILD_TYPE" "$LINK" "$VERSION")" ;;
    esac
    WANT_SHA=""
fi

echo "组件 $COMP 版本 $VERSION 架构 $ARCH 构建 $BUILD_TYPE 链接 $LINK"

# ---- 下载（显式版本时兼容旧包名）
PKG_DIR="packages/$COMP/$VERSION/$ARCH"
if ! repo get --dir "$PKG_DIR" --name "$FILE" --out "$TMP/$FILE" --resume --quiet 2>/dev/null; then
    if [ "$VERSION" != latest ] && [ "$BUILD_TYPE" = release ] && [ "$LINK" = static ]; then
        case "$COMP" in
            relay) OLD_FILE="rtunnel-relay-$VERSION-$ARCH.tar.gz" ;;
            client) OLD_FILE="rtunnel-client-$VERSION-$ARCH.tar.gz" ;;
            agent) OLD_FILE="rtunnel-agent-$VARIANT-$VERSION-$ARCH.tar.gz" ;;
            *) OLD_FILE="" ;;
        esac
        if [ -n "$OLD_FILE" ] && repo get --dir "$PKG_DIR" --name "$OLD_FILE" --out "$TMP/$OLD_FILE" --resume --quiet 2>/dev/null; then
            FILE="$OLD_FILE"
        else
            echo "下载失败: packages/$COMP/$VERSION/$ARCH/$FILE" >&2; exit 4
        fi
    else
        echo "下载失败: packages/$COMP/$VERSION/$ARCH/$FILE" >&2; exit 4
    fi
fi

# ---- 校验：优先与 latest 指针比对，其次与随包 .sha256 比对
got=$(sha256sum "$TMP/$FILE" | awk '{print $1}')
if [ -n "$WANT_SHA" ]; then
    [ "$got" = "$WANT_SHA" ] || { echo "sha256 不匹配（latest 指针）: $got vs $WANT_SHA" >&2; exit 5; }
else
    if repo get --dir "$PKG_DIR" --name "$FILE.sha256" --out "$TMP/$FILE.sha256" --quiet 2>/dev/null; then
        want=$(awk '{print $1}' "$TMP/$FILE.sha256")
        [ "$got" = "$want" ] || { echo "sha256 不匹配（.sha256）: $got vs $want" >&2; exit 5; }
    else
        echo "警告: 没有 $FILE.sha256，只有传输层校验" >&2
    fi
fi

# ---- 解包
EXDIR="$TMP/ex"
mkdir -p "$EXDIR"
tar -xzf "$TMP/$FILE" -C "$EXDIR" || { echo "解包失败: $FILE" >&2; exit 4; }
PKGROOT="$EXDIR/${FILE%.tar.gz}"
if [ ! -f "$PKGROOT/manifest.json" ]; then
    # 目录名与预期不同（如旧包）：找第一个带 manifest.json 的一级目录
    PKGROOT=
    for d in "$EXDIR"/*; do
        [ -d "$d" ] && [ -f "$d/manifest.json" ] && PKGROOT=$d && break
    done
fi
[ -n "$PKGROOT" ] && [ -f "$PKGROOT/manifest.json" ] || { echo "包内没有 manifest.json" >&2; exit 4; }

# ---- 安装
set -- --pkg-dir "$PKGROOT" --prefix "$PREFIX"
case "$COMP" in
    agent) set -- "$@" --variant "$VARIANT" --version "$VERSION" ;;
esac
[ "$START" = 1 ] && set -- "$@" --start
[ "$RESTART" = 1 ] && set -- "$@" --restart
[ "$BOOT" = 1 ] && set -- "$@" --boot
[ "$NO_UNITS" = 1 ] && set -- "$@" --no-units
echo "执行 $PKGROOT/install.sh $*"
sh "$PKGROOT/install.sh" "$@"
