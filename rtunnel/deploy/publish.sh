#!/bin/bash
# 把 build_packages.sh（或 build.sh）生成的部署包发布到 relay 文件仓库。
#
# 仓库布局：
#   packages/<component>/<version>/<arch>/<pkg>.tar.gz(+.sha256)
#   packages/<component>/latest/<arch>-<build>-<link>.json              （relay/client）
#   packages/<component>/latest/<arch>-<variant>-<build>-<link>.json    （agent）
#   另外 release/static 会写兼容旧客户端的指针：
#   packages/<component>/latest/<arch>.json                            （relay/client）
#   packages/<component>/latest/<arch>-<variant>.json                  （agent）
#
# 包名：rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz
# 幂等：同 sha256 的包重复发布会跳过（rtunnel-client repo put 的默认行为）。
#
# 用法：
#   ./deploy/publish.sh --version 1.4.130 --arch x86_64 [--component all|relay|agent|client|plugin]
#                       [--kind all|agent|relay|client]
#                       [--variant all|lite|web] [--build-type debug|release]
#                       [--link static|dynamic] [--dir build/deploy/packages]
#                       [--rt https://host:9443] [--atk-file F] [--insecure] [--client BIN]
#
# plugin 组件走 publish_plugins.sh（rtunnel-client plugin publish）：插件版本来自各插件
# plugin.json，不随 rtunnel 版本号走，因此只发插件时可以省略 --version；--component all
# 在主程序包之外也会顺带发布 build/deploy/plugins-<kind>-<arch> 下已构建的插件（没有产物则跳过）。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/rtunnel/deploy/lib/package_common.sh"
VER=""
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
BUILD_TYPE="${RTUNNEL_BUILD_TYPE:-release}"
LINK="${RTUNNEL_LINK:-static}"
COMPONENT=all
KIND=${RTUNNEL_PLUGIN_KIND:-all}
VARIANT=all
PKG_DIR="${RTUNNEL_DEPLOY_DIR:-$ROOT/build/deploy}/packages"
RT="${RT:-}"
ATK_FILE="${ATK_FILE:-}"
INSECURE=0
CLIENT="${RTUNNEL_CLIENT:-}"

while [ $# -gt 0 ]; do
    case "$1" in
        --version) VER=$2; shift 2 ;;
        --arch) ARCH=$2; shift 2 ;;
        --build-type) BUILD_TYPE=$2; shift 2 ;;
        --link) LINK=$2; shift 2 ;;
        --component) COMPONENT=$2; shift 2 ;;
        --kind) KIND=$2; shift 2 ;;
        --variant) VARIANT=$2; shift 2 ;;
        --dir) PKG_DIR=$2; shift 2 ;;
        --rt) RT=$2; shift 2 ;;
        --atk-file) ATK_FILE=$2; shift 2 ;;
        --insecure) INSECURE=1; shift ;;
        --client) CLIENT=$2; shift 2 ;;
        -h|--help) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 2 ;;
    esac
done

ARCH=$(pkg_norm_arch "$ARCH")
BUILD_TYPE=$(pkg_norm_build_type "$BUILD_TYPE")
LINK=$(pkg_norm_link "$LINK")
case "$COMPONENT" in
    all|relay|agent|client|plugin) ;;
    plugins) COMPONENT=plugin ;;
    *) echo "component 只能是 all/relay/agent/client/plugin" >&2; exit 2 ;;
esac
case "$VARIANT" in all|lite|web) ;; *) echo "variant 只能是 all/lite/web" >&2; exit 2 ;; esac
case "$KIND" in all|agent|relay|client) ;; *) echo "kind 只能是 all/agent/relay/client" >&2; exit 2 ;; esac
if [ "$COMPONENT" != plugin ]; then
    [ -n "$VER" ] || { echo "缺少 --version" >&2; exit 2; }
fi
[ -n "$RT" ] || { echo "缺少 --rt（或环境变量 RT）" >&2; exit 2; }
[ -n "$ATK_FILE" ] || { echo "缺少 --atk-file（或环境变量 ATK_FILE）" >&2; exit 2; }

# 优先用已安装/指定 client，回退到构建目录（优先静态/release 产物）
# 注意不要把旧暂存目录 build/deploy/agent/bin 放在前面：交叉构建后那里可能是 ARM 产物，
# 发布脚本需要能在本机执行的 client。
if [ -z "$CLIENT" ]; then
    for cand in "$ROOT/build_static/bin/rtunnel-client" \
                "$ROOT/build/deploy/agent/bin/rtunnel-client"; do
        if [ -x "$cand" ]; then CLIENT="$cand"; break; fi
    done
    [ -n "$CLIENT" ] || CLIENT=rtunnel-client
fi

COMMON=(--rt "$RT" --atk-file "$ATK_FILE")
[ "$INSECURE" = 1 ] && COMMON+=(--insecure)

# 插件发布：复用 publish_plugins.sh（薄壳转 rtunnel-client plugin publish），
# 版本取自各插件 plugin.json，按 kind 与架构取 build/deploy/plugins-<kind>-<arch>。
publish_plugins() {
    local want="${1:-$KIND}"
    local kinds=()
    if [ "$want" = all ]; then kinds=(agent relay client); else kinds=("$want"); fi
    local did=0 k pdir args=()
    for k in "${kinds[@]}"; do
        pdir="$ROOT/build/deploy/plugins-$k-$ARCH"
        [ -d "$pdir/plugins" ] || continue
        args=(--kind "$k" --build-dir "$pdir" --arch "$ARCH" --rt "$RT" --atk-file "$ATK_FILE")
        [ -n "$CLIENT" ] && args+=(--client "$CLIENT")
        [ "$INSECURE" = 1 ] && args+=(--insecure)
        bash "$ROOT/rtunnel/deploy/publish_plugins.sh" "${args[@]}"
        did=1
    done
    [ "$did" = 1 ] || echo "跳过插件发布：缺少 $ROOT/build/deploy/plugins-<kind>-$ARCH/plugins（先跑 build.sh --component plugin|all）" >&2
    return 0
}

if [ "$COMPONENT" = plugin ]; then
    publish_plugins
    echo "完成：plugin ($ARCH)"
    exit 0
fi

repo() { "$CLIENT" repo "$@" "${COMMON[@]}"; }

sha256_of() {
    sha256sum "$1" | awk '{print $1}'
}

# 上传一个文件并输出 sha256
put_one() {
    local dir="$1" file="$2"
    repo put --dir "$dir" --file "$file" --quiet
}

# 生成并上传 latest 指针；最后上传，避免指向半截文件
put_latest() {
    local comp="$1" name="$2" file="$3" extra="$4"
    local tmp; tmp=$(mktemp)
    local sha; sha=$(sha256_of "$PKG_DIR/$file")
    # published_at 取包文件时间而不是当前时间：同一版本重复发布时 latest
    # 内容不变，才能整份跳过（否则每次都会因为时间戳重写指针）
    local at; at=$(date -u -r "$PKG_DIR/$file" +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || date -u +%Y-%m-%dT%H:%M:%SZ)
    printf '{"component":"%s","version":"%s","arch":"%s"%s,"build_type":"%s","link_type":"%s","file":"%s","sha256":"%s","published_at":"%s"}\n' \
        "$comp" "$VER" "$ARCH" "$extra" "$BUILD_TYPE" "$LINK" "$file" "$sha" "$at" > "$tmp"
    repo put --dir "packages/$comp/latest" --file "$tmp" --name "$name" --quiet
    rm -f "$tmp"
}

publish_pkg() {
    local comp="$1" file="$2"
    local src="$PKG_DIR/$file"
    [ -f "$src" ] || { echo "缺少 $src" >&2; return 1; }
    local dir="packages/$comp/$VER/$ARCH"
    repo mkdir --dir "$dir" >/dev/null
    echo "发布 $comp/$VER/$ARCH/$file ($BUILD_TYPE/$LINK)"
    put_one "$dir" "$src"
    if [ -f "$src.sha256" ]; then
        put_one "$dir" "$src.sha256"
    fi
}

did=0
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = relay ]; then
    f="$(pkg_package_name relay "" "$ARCH" "$BUILD_TYPE" "$LINK" "$VER").tar.gz"
    publish_pkg relay "$f"
    put_latest relay "$ARCH-$BUILD_TYPE-$LINK.json" "$f" ""
    if [ "$BUILD_TYPE" = release ] && [ "$LINK" = static ]; then
        put_latest relay "$ARCH.json" "$f" ""
    fi
    did=1
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = client ]; then
    f="$(pkg_package_name client "" "$ARCH" "$BUILD_TYPE" "$LINK" "$VER").tar.gz"
    publish_pkg client "$f"
    put_latest client "$ARCH-$BUILD_TYPE-$LINK.json" "$f" ""
    if [ "$BUILD_TYPE" = release ] && [ "$LINK" = static ]; then
        put_latest client "$ARCH.json" "$f" ""
    fi
    did=1
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = agent ]; then
    for v in lite web; do
        if [ "$VARIANT" != all ] && [ "$VARIANT" != "$v" ]; then continue; fi
        f="$(pkg_package_name agent "$v" "$ARCH" "$BUILD_TYPE" "$LINK" "$VER").tar.gz"
        if [ ! -f "$PKG_DIR/$f" ]; then
            [ "$VARIANT" = "$v" ] && { echo "缺少 $PKG_DIR/$f" >&2; exit 1; }
            continue
        fi
        publish_pkg agent "$f"
        put_latest agent "$ARCH-$v-$BUILD_TYPE-$LINK.json" "$f" ",\"variant\":\"$v\""
        if [ "$BUILD_TYPE" = release ] && [ "$LINK" = static ]; then
            put_latest agent "$ARCH-$v.json" "$f" ",\"variant\":\"$v\""
        fi
    done
    did=1
fi

[ "$did" = 1 ] || { echo "没有可发布的组件" >&2; exit 1; }
if [ "$COMPONENT" = all ]; then
    if compgen -G "$ROOT/build/deploy/plugins-*-$ARCH/plugins" >/dev/null 2>&1; then
        publish_plugins "$KIND"
    else
        echo "跳过插件发布：缺少 $ROOT/build/deploy/plugins-<kind>-$ARCH/plugins（先跑 build.sh --component plugin|all）"
    fi
fi
echo "完成：$COMPONENT $VER ($ARCH / $BUILD_TYPE / $LINK)"
