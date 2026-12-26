#!/bin/bash
# rtunnel 统一编译 + 打包入口：所有组件、架构、构建形态、链接类型走同一套参数。
#
# 支持维度：
#   组件   relay | agent | client | plugin | all（agent 再分 lite / web 变体）
#   架构   x86_64 | armv7l（armv7l 使用 cmake/mp135.toolchain.cmake 交叉编译）
#   形态   debug | release
#   链接   static（libhv.a 链进可执行文件，单文件运行）
#          dynamic（依赖 lib/libhv.so，RPATH=$ORIGIN/../lib，包内自带库）
#   plugin 独立分发：编译 rtunnel-plugins 并按 kind 暂存到 build/deploy/plugins-<kind>-<arch>/，
#          不随 rtunnel-<component>-... 的版本号/链接类型命名（版本在 plugin.json）
#
# 包名：rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz
# 产物默认放在 build/deploy/packages/，同时生成 .sha256。
#
# 用法：
#   ./rtunnel/deploy/build.sh [--component all|relay|agent|client|plugin]
#        [--kind all|agent|relay|client]
#        [--arch x86_64|armv7l] [--build-type debug|release]
#        [--link static|dynamic] [--variant all|lite|web]
#        [--version VER] [--out DIR] [--build-dir DIR] [--jobs N] [--no-package]
#
# 环境变量：
#   RTUNNEL_BUILD_DIR    指定构建目录；默认见下方 build_dir_for()
#   RTUNNEL_PKG_RUNNER   交叉版本自检 runner（armv7l 默认自动用 qemu-arm-static + sysroot）
#   RTUNNEL_STRIP        交叉 strip 路径（armv7l 默认自动用工具链 strip）
#   RTUNNEL_PKG_STRIP=0  打包时不 strip
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/rtunnel/deploy/lib/package_common.sh"

COMPONENT=all
KIND=${RTUNNEL_PLUGIN_KIND:-all}
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
BUILD_TYPE="${RTUNNEL_BUILD_TYPE:-release}"
LINK="${RTUNNEL_LINK:-static}"
VARIANT=all
VER=""
OUT=""
BUILD_DIR="${RTUNNEL_BUILD_DIR:-}"
JOBS="$(nproc 2>/dev/null || echo 4)"
NO_PACKAGE=0

usage() { sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
    case "$1" in
        --component) COMPONENT=$2; shift 2 ;;
        --kind) KIND=$2; shift 2 ;;
        --arch) ARCH=$2; shift 2 ;;
        --build-type) BUILD_TYPE=$2; shift 2 ;;
        --link) LINK=$2; shift 2 ;;
        --variant) VARIANT=$2; shift 2 ;;
        --version) VER=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --build-dir) BUILD_DIR=$2; shift 2 ;;
        --jobs) JOBS=$2; shift 2 ;;
        --no-package) NO_PACKAGE=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage >&2; exit 2 ;;
    esac
done

ARCH=$(pkg_norm_arch "$ARCH")
BUILD_TYPE=$(pkg_norm_build_type "$BUILD_TYPE")
LINK=$(pkg_norm_link "$LINK")
case "$COMPONENT" in all|relay|agent|client|plugin) ;;
    plugins) COMPONENT=plugin ;;
    *) echo "component 只能是 all/relay/agent/client/plugin" >&2; exit 2 ;;
esac
case "$VARIANT" in all|lite|web) ;;
    *) echo "variant 只能是 all/lite/web" >&2; exit 2 ;;
esac
case "$KIND" in all|agent|relay|client) ;;
    *) echo "kind 只能是 all/agent/relay/client" >&2; exit 2 ;;
esac
case "$ARCH" in
    x86_64) ;;
    armv7l)
        TOOLCHAIN="$ROOT/cmake/mp135.toolchain.cmake"
        [ -f "$TOOLCHAIN" ] || { echo "缺少交叉工具链描述: $TOOLCHAIN" >&2; exit 3; }
        CROSS_DIR="${MP135_TOOLCHAIN_DIR:-/opt/mp135/local}"
        CROSS_GCC="$CROSS_DIR/arm-linux-gnueabi-gcc"
        [ -x "$CROSS_GCC" ] || { echo "缺少 ARM 交叉编译器: $CROSS_GCC" >&2; exit 3; }
        CROSS_SYSROOT="$("$CROSS_GCC" -print-sysroot 2>/dev/null || true)"
        if [ -z "${RTUNNEL_STRIP:-}" ] && [ -x "$CROSS_DIR/arm-linux-gnueabi-strip" ]; then
            RTUNNEL_STRIP="$CROSS_DIR/arm-linux-gnueabi-strip"
        fi
        if [ -z "${RTUNNEL_PKG_RUNNER:-}" ]; then
            command -v qemu-arm-static >/dev/null 2>&1 || {
                echo "缺少 qemu-arm-static：交叉打包需要用 qemu 跑目标二进制做版本自检" >&2; exit 3;
            }
            [ -n "$CROSS_SYSROOT" ] || { echo "无法获取 ARM sysroot" >&2; exit 3; }
            RTUNNEL_PKG_RUNNER="qemu-arm-static -L $CROSS_SYSROOT"
        fi
        ;;
    *) echo "架构只支持 x86_64 / armv7l（当前 $ARCH）" >&2; exit 2 ;;
esac

# 默认构建目录：x86_64/armv7l 的 release+static 沿用历史目录，避免重复全量构建；
# 其它维度各自独立目录，互不覆盖。
if [ -z "$BUILD_DIR" ]; then
    case "$ARCH-$BUILD_TYPE-$LINK" in
        x86_64-release-static) BUILD_DIR="$ROOT/build_static" ;;
        armv7l-release-static) BUILD_DIR="$ROOT/build_mp135" ;;
        *) BUILD_DIR="$ROOT/build/rtunnel-$ARCH-$BUILD_TYPE-$LINK" ;;
    esac
fi
BUILD_DIR="${BUILD_DIR%/}"

CMAKE_TYPE=Release
[ "$BUILD_TYPE" = debug ] && CMAKE_TYPE=Debug
IS_SHARED=OFF; IS_STATIC=ON
if [ "$LINK" = dynamic ]; then IS_SHARED=ON; IS_STATIC=OFF; fi
GC=OFF
[ "$BUILD_TYPE" = release ] && GC=ON

# 页面内嵌资源检查（relay 内嵌管理台、agent 内嵌本地页）
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = relay ]; then
    if [ ! -f "$ROOT/rtunnel/relay/admin/web/dist/index.html" ]; then
        echo "缺少管理台前端 dist：先执行 (cd rtunnel/relay/admin/web && npm run build)" >&2
        exit 3
    fi
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = agent ]; then
    if [ ! -f "$ROOT/rtunnel/agent/web/index.html" ]; then
        echo "缺少设备本地页：先执行 (cd rtunnel/relay/admin/web && npm run build:local)" >&2
        exit 3
    fi
fi

CMAKE_ARGS=(
    -DCMAKE_BUILD_TYPE="$CMAKE_TYPE"
    -DBUILD_SHARED="$IS_SHARED"
    -DBUILD_STATIC="$IS_STATIC"
    -DBUILD_EXAMPLES=OFF
    -DBUILD_UNITTEST=OFF
    -DWITH_OPENSSL=ON
    -DWITH_HTTP=ON
    -DWITH_EVPP=ON
    -DWITH_RPC=OFF
    -DWITH_MQTT=OFF
    -DWITH_KCP=OFF
    -DWITH_NGHTTP2=OFF
    -DRTUNNEL_ADMIN=ON
    -DRTUNNEL_ADMIN_WEB=ON
    -DRTUNNEL_AGENT_WEB=ON
    -DHV_SECTION_GC="$GC"
    -DRTUNNEL_DEPLOY_DIR="$ROOT/build/deploy"
)
[ "$ARCH" = armv7l ] && CMAKE_ARGS+=(-DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN")

echo "配置 $ARCH / $BUILD_TYPE / $LINK -> $BUILD_DIR"
cmake -S "$ROOT" -B "$BUILD_DIR" "${CMAKE_ARGS[@]}" >/dev/null

TARGETS=()
case "$COMPONENT" in
    relay)  TARGETS=(rtunnel-relay-embedded rtunnel-client) ;;
    client) TARGETS=(rtunnel-client) ;;
    agent)  TARGETS=(rtunnel-agent rtunnel-agent-noweb rtunnel-agent-root rtunnel-plugins) ;;
    plugin) if [ "$KIND" = all ]; then TARGETS=(rtunnel-plugins); else TARGETS=("rtunnel-plugins-$KIND"); fi ;;
    all)    TARGETS=(rtunnel-relay-embedded rtunnel-client rtunnel-agent rtunnel-agent-noweb
                     rtunnel-agent-root rtunnel-plugins) ;;
esac
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = relay ]; then
    TARGETS+=(rtunnel_agent_sysinfo_storage_plugin rtunnel-sysinfo-storage-abi-runner
              rtunnel-sysinfo-storage-fixture-preload rtunnel-sysinfo-storage-bad-fixture)
fi
echo "编译 ${#TARGETS[@]} 个目标（-j$JOBS）"
cmake --build "$BUILD_DIR" -j"$JOBS" --target "${TARGETS[@]}"

if [ "$NO_PACKAGE" = 1 ]; then
    echo "仅编译完成：$BUILD_DIR/bin"
    exit 0
fi

# 插件统一收集（agent 包随包插件）：复用当前构建目录，产物按架构归档
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = agent ] || [ "$COMPONENT" = plugin ]; then
    PLUGIN_ENV=()
    [ -n "${RTUNNEL_STRIP:-}" ] && PLUGIN_ENV+=(RTUNNEL_STRIP="$RTUNNEL_STRIP")
    env "${PLUGIN_ENV[@]}" bash "$ROOT/rtunnel/deploy/build_plugins.sh" \
        --kind "$KIND" --arch "$ARCH" --build-dir "$BUILD_DIR" \
        --out-base "$ROOT/build/deploy" --quiet
    if [ "$COMPONENT" = plugin ]; then
        if [ "$KIND" = all ]; then
            echo "插件产物: $ROOT/build/deploy/plugins-{agent,relay,client}-$ARCH"
        else
            echo "插件产物: $ROOT/build/deploy/plugins-$KIND-$ARCH"
        fi
        exit 0
    fi
fi

if [ -z "$VER" ]; then
    for cand in "$BUILD_DIR/bin/rtunnel-relay-embedded" "$BUILD_DIR/bin/rtunnel-relay" \
                "$BUILD_DIR/bin/rtunnel-client" "$BUILD_DIR/bin/rtunnel-agent-noweb" \
                "$BUILD_DIR/bin/rtunnel-agent"; do
        [ -x "$cand" ] || continue
        VER="$(pkg_version_of "$cand" || true)"
        [ -n "$VER" ] && break
    done
fi
[ -n "$VER" ] || { echo "无法获取版本，请用 --version 指定" >&2; exit 1; }
pkg_check_version "$VER"

PKG_ENV=(
    RTUNNEL_ARCH="$ARCH"
    RTUNNEL_BUILD_TYPE="$BUILD_TYPE"
    RTUNNEL_LINK="$LINK"
    RTUNNEL_BUILD_DIR="$BUILD_DIR"
    RTUNNEL_LIBHV_SO="$BUILD_DIR/lib/libhv.so"
    RTUNNEL_RELAY_BIN="$BUILD_DIR/bin/rtunnel-relay-embedded"
    RTUNNEL_CLIENT_BIN="$BUILD_DIR/bin/rtunnel-client"
    RTUNNEL_PKG_AGENT="$BUILD_DIR/bin/rtunnel-agent-noweb"
    RTUNNEL_PKG_AGENT_WEB="$BUILD_DIR/bin/rtunnel-agent"
    RTUNNEL_PKG_HELPER="$BUILD_DIR/bin/rtunnel-agent-root"
    RTUNNEL_PKG_PLUGINS="$ROOT/build/deploy/plugins-agent-$ARCH/plugins"
)
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = agent ]; then
    PKG_ENV+=(RTUNNEL_REQUIRE_WEB=1)
fi
[ -n "${RTUNNEL_PKG_RUNNER:-}" ] && PKG_ENV+=(RTUNNEL_PKG_RUNNER="$RTUNNEL_PKG_RUNNER")
[ -n "${RTUNNEL_STRIP:-}" ] && PKG_ENV+=(RTUNNEL_STRIP="$RTUNNEL_STRIP")
[ -n "${RTUNNEL_PKG_STRIP:-}" ] && PKG_ENV+=(RTUNNEL_PKG_STRIP="$RTUNNEL_PKG_STRIP")

PKG_ARGS=(--component "$COMPONENT" --variant "$VARIANT"
          --arch "$ARCH" --build-type "$BUILD_TYPE" --link "$LINK")
[ -n "$OUT" ] && PKG_ARGS+=(--out "$OUT")
env "${PKG_ENV[@]}" bash "$ROOT/rtunnel/deploy/build_packages.sh" "$VER" "${PKG_ARGS[@]}"
