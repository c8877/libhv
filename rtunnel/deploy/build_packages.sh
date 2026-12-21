#!/bin/bash
# 统一部署包生成入口（relay / agent / client 三端共用）。
#
# 前置：已构建对应构建维度的二进制（推荐直接用 rtunnel/deploy/build.sh 一步完成
# 编译 + 打包；本脚本也可以对已有产物单独打包）。
#
# 产物（<out> 默认 build/deploy/packages）：
#   rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz 及 .sha256
#   - 解压后顶层目录与包名（去掉 .tar.gz）一致；
#   - static：libhv.a 已链接进可执行文件，单文件运行；
#   - dynamic：包内带 lib/libhv.so，可执行文件 RPATH=$ORIGIN/../lib 动态加载。
#
# 用法：
#   ./rtunnel/deploy/build_packages.sh [VERSION] \
#       [--component all|relay|agent|client] [--variant all|lite|web] \
#       [--arch x86_64|armv7l|...] [--build-type debug|release] \
#       [--link static|dynamic] [--out DIR]
#
# 环境变量：
#   RTUNNEL_DEPLOY_DIR   默认构建产物/包根目录，默认 build/deploy
#   RTUNNEL_BUILD_DIR    构建目录（默认从产物路径推断，或 build_static/build_mp135）
#   RTUNNEL_RELAY_BIN    relay 二进制，默认 $RTUNNEL_DEPLOY_DIR/relay/bin/rtunnel-relay
#   RTUNNEL_CLIENT_BIN   client 二进制，默认 $RTUNNEL_DEPLOY_DIR/relay/bin/rtunnel-client
#   RTUNNEL_PKG_AGENT      agent lite（noweb）二进制
#   RTUNNEL_PKG_AGENT_WEB  agent web 二进制
#   RTUNNEL_PKG_HELPER     root 辅助可执行文件
#   RTUNNEL_PKG_CLIENT     要带进 agent 包的 client；=0 不带
#   RTUNNEL_PKG_PLUGINS    随包插件目录，默认 build/deploy/plugins-<arch>/plugins
#   RTUNNEL_LIBHV_SO       动态包的 libhv.so，默认 <构建目录>/lib/libhv.so
#   RTUNNEL_ARCH / RTUNNEL_BUILD_TYPE / RTUNNEL_LINK
#   RTUNNEL_PKG_RUNNER     交叉编译时用 qemu 跑目标二进制做 --version 自检
#   RTUNNEL_PKG_STRIP=0    不 strip（默认 strip）
#   RTUNNEL_STRIP          strip 路径，默认本机 strip（交叉产物已 strip 过则自动跳过）
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/rtunnel/deploy/lib/package_common.sh"

DEPLOY="${RTUNNEL_DEPLOY_DIR:-$ROOT/build/deploy}"
OUT=""
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
BUILD_TYPE="${RTUNNEL_BUILD_TYPE:-release}"
LINK="${RTUNNEL_LINK:-static}"
COMPONENT=all
VARIANT=all
VER=""

while [ $# -gt 0 ]; do
    case "$1" in
        --arch) ARCH=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --component) COMPONENT=$2; shift 2 ;;
        --variant) VARIANT=$2; shift 2 ;;
        --build-type) BUILD_TYPE=$2; shift 2 ;;
        --link) LINK=$2; shift 2 ;;
        -h|--help) sed -n '2,39p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "未知参数: $1" >&2; exit 2 ;;
        *) VER=$1; shift ;;
    esac
done

ARCH=$(pkg_norm_arch "$ARCH")
BUILD_TYPE=$(pkg_norm_build_type "$BUILD_TYPE")
LINK=$(pkg_norm_link "$LINK")
OUT="${OUT:-$DEPLOY/packages}"
case "$ARCH" in ''|unknown|*/*|*' '*) echo "架构不合法: $ARCH" >&2; exit 1 ;; esac
case "$COMPONENT" in all|relay|agent|client) ;;
    *) echo "component 只能是 all/relay/agent/client" >&2; exit 2 ;;
esac
case "$VARIANT" in all|lite|web) ;;
    *) echo "variant 只能是 all/lite/web" >&2; exit 2 ;;
esac

RELAY_BIN="${RTUNNEL_RELAY_BIN:-$DEPLOY/relay/bin/rtunnel-relay}"
if [ -n "${RTUNNEL_CLIENT_BIN:-}" ]; then
    CLIENT_BIN="$RTUNNEL_CLIENT_BIN"
else
    CLIENT_BIN="$DEPLOY/relay/bin/rtunnel-client"
    [ -x "$CLIENT_BIN" ] || CLIENT_BIN="$DEPLOY/agent/bin/rtunnel-client"
fi
LITE="${RTUNNEL_PKG_AGENT:-$DEPLOY/agent/bin/rtunnel-agent}"
WEB="${RTUNNEL_PKG_AGENT_WEB:-$DEPLOY/agent-web/bin/rtunnel-agent}"
HELPER="${RTUNNEL_PKG_HELPER:-$DEPLOY/agent/bin/rtunnel-agent-root}"

# 动态/静态构建目录：优先显式 RTUNNEL_BUILD_DIR，其次从二进制所在目录推断 ../lib
BUILD_DIR="${RTUNNEL_BUILD_DIR:-}"
if [ -z "$BUILD_DIR" ]; then
    for b in "${RTUNNEL_RELAY_BIN:-}" "${RTUNNEL_PKG_AGENT:-}" "${RTUNNEL_CLIENT_BIN:-}"; do
        [ -n "$b" ] && [ -d "$(dirname "$b")/../lib" ] && BUILD_DIR="$(cd "$(dirname "$b")/.." && pwd)" && break
    done
fi
if [ -z "$BUILD_DIR" ]; then
    case "$ARCH-$BUILD_TYPE-$LINK" in
        x86_64-release-static) BUILD_DIR="$ROOT/build_static" ;;
        armv7l-release-static) BUILD_DIR="$ROOT/build_mp135" ;;
        *) BUILD_DIR="$ROOT/build/$ARCH-$BUILD_TYPE-$LINK" ;;
    esac
fi

ARCH_HINT=("用统一构建入口：$ROOT/rtunnel/deploy/build.sh --component $COMPONENT --arch $ARCH --build-type $BUILD_TYPE --link $LINK")
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = relay ]; then
    [ -x "$RELAY_BIN" ] || { echo "缺少 $RELAY_BIN" >&2; exit 1; }
    pkg_check_arch "$ARCH" "$RELAY_BIN" "${ARCH_HINT[@]}"
    pkg_check_link "$LINK" "$RELAY_BIN" "${ARCH_HINT[@]}"
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = client ]; then
    [ -x "$CLIENT_BIN" ] || { echo "缺少 $CLIENT_BIN" >&2; exit 1; }
    pkg_check_arch "$ARCH" "$CLIENT_BIN" "${ARCH_HINT[@]}"
    pkg_check_link "$LINK" "$CLIENT_BIN" "${ARCH_HINT[@]}"
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = agent ]; then
    [ -x "$LITE" ] || [ -x "$WEB" ] || { echo "缺少 agent 二进制（$LITE / $WEB）" >&2; exit 1; }
    [ -x "$HELPER" ] || { echo "缺少 root 辅助可执行文件: $HELPER" >&2; exit 1; }
    pkg_check_arch "$ARCH" "$HELPER" "${ARCH_HINT[@]}"
fi

if [ -z "$VER" ]; then
    for cand in "$RELAY_BIN" "$CLIENT_BIN" "$LITE" "$WEB"; do
        if [ -x "$cand" ]; then
            VER="$(pkg_version_of "$cand" || true)"
            [ -n "$VER" ] && break
        fi
    done
fi
[ -n "$VER" ] || { echo "无法获取版本，请显式传入：$0 1.4.130" >&2; exit 1; }
pkg_check_version "$VER"

mkdir -p "$OUT"
STAGE="$(mktemp -d "$DEPLOY/.pkg.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

stage_lib() {  # component_stage_root
    [ "$LINK" = dynamic ] || return 0
    pkg_add_shared_lib "$BUILD_DIR" "$1" "$ARCH"
}

# ---------------------------------------------------------------- relay
build_relay() {
    local name d bin webdir libver
    name="$(pkg_package_name relay "" "$ARCH" "$BUILD_TYPE" "$LINK" "$VER")"
    d="$STAGE/$name"
    bin="$RELAY_BIN"
    webdir="$DEPLOY/relay/web/dist"
    mkdir -p "$d/bin" "$d/etc" "$d/service"
    cp "$bin" "$d/bin/rtunnel-relay"
    chmod 0755 "$d/bin/rtunnel-relay"
    pkg_strip_bin "$d/bin/rtunnel-relay"
    if [ -x "$CLIENT_BIN" ]; then
        cp "$CLIENT_BIN" "$d/bin/rtunnel-client"
        chmod 0755 "$d/bin/rtunnel-client"
        pkg_strip_bin "$d/bin/rtunnel-client"
    fi
    stage_lib "$d"
    cp "$ROOT/rtunnel/deploy/relay/install.sh" "$d/install.sh"
    chmod 0755 "$d/install.sh"
    cp "$ROOT/rtunnel/deploy/lib/install_common.sh" "$d/install_common.sh"
    cp "$ROOT/rtunnel/deploy/rt-bootstrap.sh" "$d/bin/rt-bootstrap.sh"
    chmod 0755 "$d/bin/rt-bootstrap.sh"
    cp "$ROOT/rtunnel/deploy/relay/restart.sh" "$d/bin/restart.sh"
    chmod 0755 "$d/bin/restart.sh"
    cp "$ROOT/rtunnel/deploy/rt-mcp.py" "$d/bin/rt-mcp.py"
    chmod 0755 "$d/bin/rt-mcp.py"
    cp "$ROOT/rtunnel/deploy/relay/install-boot.sh" "$d/bin/install-boot.sh"
    chmod 0755 "$d/bin/install-boot.sh"
    cp "$ROOT/rtunnel/deploy/relay/relay.args.example" "$d/etc/relay.args.example"
    cp "$ROOT/rtunnel/deploy/relay/rtunnel-relay.service" "$d/service/rtunnel-relay.service"
    if [ -d "$webdir" ] && [ -n "$(ls -A "$webdir" 2>/dev/null)" ]; then
        mkdir -p "$d/web/dist"
        cp -a "$webdir/." "$d/web/dist/"
    fi

    local got; got=$(pkg_version_of "$d/bin/rtunnel-relay")
    [ "$got" = "$VER" ] || { echo "relay 版本自检失败: $VER vs ${got:-?}" >&2; exit 1; }

    printf '{"name":"rtunnel-relay","version":"%s","arch":"%s","build_type":"%s","link_type":"%s","binary":"bin/rtunnel-relay","commit":"%s","built_at":"%s"}\n' \
        "$VER" "$ARCH" "$BUILD_TYPE" "$LINK" "$(pkg_commit)" "$(pkg_built_at)" > "$d/manifest.json"
    pkg_finish "$STAGE" "$name" "$name" "$OUT"
}

# ---------------------------------------------------------------- client
build_client() {
    local name d
    name="$(pkg_package_name client "" "$ARCH" "$BUILD_TYPE" "$LINK" "$VER")"
    d="$STAGE/$name"
    mkdir -p "$d/bin" "$d/etc" "$d/service"
    cp "$CLIENT_BIN" "$d/bin/rtunnel-client"
    chmod 0755 "$d/bin/rtunnel-client"
    pkg_strip_bin "$d/bin/rtunnel-client"
    stage_lib "$d"
    cp "$ROOT/rtunnel/deploy/client/install.sh" "$d/install.sh"
    chmod 0755 "$d/install.sh"
    cp "$ROOT/rtunnel/deploy/lib/install_common.sh" "$d/install_common.sh"
    cp "$ROOT/rtunnel/deploy/client/rtunnel-client-web" "$d/bin/rtunnel-client-web"
    chmod 0755 "$d/bin/rtunnel-client-web"
    cp "$ROOT/rtunnel/deploy/rt-bootstrap.sh" "$d/bin/rt-bootstrap.sh"
    chmod 0755 "$d/bin/rt-bootstrap.sh"
    cp "$ROOT/rtunnel/deploy/client/client.args.example" "$d/etc/client.args.example"
    cp "$ROOT/rtunnel/deploy/client/rtunnel-client-socks.service" "$d/service/rtunnel-client-socks.service"

    local got; got=$(pkg_version_of "$d/bin/rtunnel-client")
    [ "$got" = "$VER" ] || { echo "client 版本自检失败: $VER vs ${got:-?}" >&2; exit 1; }

    printf '{"name":"rtunnel-client","version":"%s","arch":"%s","build_type":"%s","link_type":"%s","binary":"bin/rtunnel-client","commit":"%s","built_at":"%s"}\n' \
        "$VER" "$ARCH" "$BUILD_TYPE" "$LINK" "$(pkg_commit)" "$(pkg_built_at)" > "$d/manifest.json"
    pkg_finish "$STAGE" "$name" "$name" "$OUT"
}

# ---------------------------------------------------------------- agent
AGENT_SRC_DIR="$ROOT/rtunnel/deploy/agent"

# 随包插件目录：按架构选统一 build_plugins.sh 产物，兼容旧暂存位置
if [ -z "${RTUNNEL_PKG_PLUGINS:-}" ]; then
    for cand in "$ROOT/build/deploy/plugins-$ARCH/plugins" "$DEPLOY/agent/plugins" \
                "$DEPLOY/agent-web/plugins"; do
        if [ -d "$cand" ] && find "$cand" -name 'lib*.so' -type f -print -quit 2>/dev/null | grep -q .; then
            PLUGINS="$cand"
            break
        fi
    done
fi
PLUGINS="${PLUGINS:-${RTUNNEL_PKG_PLUGINS:-$DEPLOY/agent/plugins}}"

# agent 包里的 client 只作自举/排障，按目标架构挑
if [ -n "${RTUNNEL_PKG_CLIENT:-}" ]; then
    AGENT_CLIENT="$RTUNNEL_PKG_CLIENT"
else
    AGENT_CLIENT=""
    for cand in "$DEPLOY/agent/bin/rtunnel-client" "$DEPLOY/relay/bin/rtunnel-client" \
                "$ROOT/build_static/bin/rtunnel-client"; do
        [ -x "$cand" ] || continue
        if [ "$(pkg_elf_arch "$cand")" = "$ARCH" ]; then AGENT_CLIENT="$cand"; break; fi
    done
    [ -n "$AGENT_CLIENT" ] || AGENT_CLIENT="$DEPLOY/agent/bin/rtunnel-client"
fi

AGENT_HELPER_ID=""
agent_preflight() {
    [ -x "$HELPER" ] || { echo "缺少 root 辅助可执行文件: $HELPER" >&2; exit 1; }
    pkg_check_arch "$ARCH" "$HELPER" "${ARCH_HINT[@]}"
    AGENT_HELPER_ID=$(pkg_run_bin "$HELPER" --helper-id 2>/dev/null | tr -d '\r\n')
    [ "${#AGENT_HELPER_ID}" = 64 ] || { echo "root 辅助兼容标识无效" >&2; exit 1; }
}

make_agent_one() {  # variant src
    local variant="$1" src="$2" name d got agent_helper_id so
    name="$(pkg_package_name agent "$variant" "$ARCH" "$BUILD_TYPE" "$LINK" "$VER")"
    d="$STAGE/$name"
    rm -rf "$d"
    mkdir -p "$d/bin" "$d/etc" "$d/service"
    echo "  $variant <- $src"
    pkg_check_arch "$ARCH" "$src" "${ARCH_HINT[@]}"
    pkg_check_link "$LINK" "$src" "${ARCH_HINT[@]}"
    cp "$src" "$d/bin/rtunnel-agent"
    chmod 0755 "$d/bin/rtunnel-agent"
    pkg_strip_bin "$d/bin/rtunnel-agent"
    cp "$HELPER" "$d/bin/rtunnel-agent-root"
    chmod 0755 "$d/bin/rtunnel-agent-root"
    pkg_strip_bin "$d/bin/rtunnel-agent-root"
    cp "$AGENT_SRC_DIR/agent-boot-check.sh" "$d/bin/agent-boot-check.sh"
    chmod 0755 "$d/bin/agent-boot-check.sh"
    if [ "${RTUNNEL_PKG_CLIENT:-}" = 0 ]; then
        :
    elif [ ! -x "$AGENT_CLIENT" ]; then
        echo "  提示: 未带 rtunnel-client（$AGENT_CLIENT 不存在）" >&2
    elif [ "$(pkg_elf_arch "$AGENT_CLIENT")" != "$ARCH" ]; then
        echo "  警告: $AGENT_CLIENT 是 $(pkg_elf_arch "$AGENT_CLIENT")，与目标 $ARCH 不符，跳过（要带请设 RTUNNEL_PKG_CLIENT）" >&2
    else
        pkg_check_arch "$ARCH" "$AGENT_CLIENT" "${ARCH_HINT[@]}"
        pkg_check_link "$LINK" "$AGENT_CLIENT" "${ARCH_HINT[@]}"
        cp "$AGENT_CLIENT" "$d/bin/rtunnel-client"
        chmod 0755 "$d/bin/rtunnel-client"
        pkg_strip_bin "$d/bin/rtunnel-client"
    fi
    stage_lib "$d"
    cp "$AGENT_SRC_DIR/install.sh" "$d/install.sh"
    chmod 0755 "$d/install.sh"
    cp "$ROOT/rtunnel/deploy/lib/install_common.sh" "$d/install_common.sh"
    cp "$ROOT/rtunnel/deploy/rt-bootstrap.sh" "$d/bin/rt-bootstrap.sh"
    chmod 0755 "$d/bin/rt-bootstrap.sh"
    cp "$AGENT_SRC_DIR/rtunnel-agent.json" "$d/etc/rtunnel-agent.json"
    cp "$AGENT_SRC_DIR/rtunnel-agent.service" "$d/service/rtunnel-agent.service"
    cp "$AGENT_SRC_DIR/rtunnel-agent-root.service" "$d/service/rtunnel-agent-root.service"

    # strip 之后再验一次：挡住 strip 用错工具把文件改坏
    got=$(pkg_run_bin "$d/bin/rtunnel-agent" --version 2>/dev/null | tr -d '\r\n')
    [ "$got" = "$VER" ] || { echo "agent 版本自检失败（strip 后）: $VER vs ${got:-?}" >&2; exit 1; }
    got=$(pkg_run_bin "$d/bin/rtunnel-agent" --helper-id 2>/dev/null | tr -d '\r\n')
    [ "$got" = "$AGENT_HELPER_ID" ] || { echo "agent 与 root helper 兼容标识不同" >&2; exit 1; }
    [ "$(pkg_run_bin "$d/bin/rtunnel-agent-root" --helper-id 2>/dev/null | tr -d '\r\n')" = "$AGENT_HELPER_ID" ] || {
        echo "root helper strip 后兼容标识不匹配" >&2; exit 1;
    }

    if [ -d "$PLUGINS" ] && [ -n "$(find "$PLUGINS" -name 'lib*.so' -type f -print -quit 2>/dev/null)" ]; then
        mkdir -p "$d/plugins"
        cp -a "$PLUGINS/." "$d/plugins/"
        while IFS= read -r so; do
            got=$(pkg_elf_arch "$so")
            [ "$got" = "$ARCH" ] || {
                echo "插件架构不符: $so 是 $got，目标是 $ARCH（先跑 build_plugins.sh --arch $ARCH）" >&2
                exit 1
            }
            pkg_strip_bin "$so"
        done < <(find "$d/plugins" -type f -name 'lib*.so')
    fi

    printf '{"name":"rtunnel-agent","variant":"%s","version":"%s","arch":"%s","build_type":"%s","link_type":"%s","binary":"bin/rtunnel-agent","helper_id":"%s","commit":"%s","built_at":"%s"}\n' \
        "$variant" "$VER" "$ARCH" "$BUILD_TYPE" "$LINK" "$AGENT_HELPER_ID" "$(pkg_commit)" "$(pkg_built_at)" > "$d/manifest.json"
    pkg_finish "$STAGE" "$name" "$name" "$OUT"
}

build_agent() {
    agent_preflight
    local have_web=0 webver
    if [ -x "$WEB" ]; then
        webver=$(pkg_run_bin "$WEB" --version 2>/dev/null | tr -d '\r\n' || true)
        if [ "$webver" = "$VER" ]; then
            have_web=1
        elif [ "${RTUNNEL_REQUIRE_WEB:-0}" = 1 ] || [ "$VARIANT" = web ]; then
            echo "web 版本不一致或无法执行: $VER vs ${webver:-无法执行}" >&2
            exit 1
        else
            echo "警告: $WEB 版本为 ${webver:-无法执行}，与 $VER 不符，跳过 web 包" >&2
        fi
    fi
    if [ "$VARIANT" = web ] && [ "$have_web" != 1 ]; then
        echo "缺少可用的 web 变体: $WEB" >&2; exit 1
    fi
    if [ "$VARIANT" = all ] || [ "$VARIANT" = lite ]; then
        [ -x "$LITE" ] || { echo "缺少 agent lite 变体: $LITE" >&2; exit 1; }
        make_agent_one lite "$LITE"
    fi
    if [ "$VARIANT" = all ] || [ "$VARIANT" = web ]; then
        if [ "$have_web" = 1 ]; then
            make_agent_one web "$WEB"
        elif [ "$VARIANT" = web ] || [ "${RTUNNEL_REQUIRE_WEB:-0}" = 1 ]; then
            echo "缺少可用的 web 变体: $WEB" >&2; exit 1
        else
            echo "警告: 跳过 web 变体（$WEB 不可用）" >&2
        fi
    fi
}

echo "打包 $COMPONENT 版本 $VER（$ARCH / $BUILD_TYPE / $LINK）-> $OUT"
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = relay ]; then
    build_relay
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = agent ]; then
    build_agent
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = client ]; then
    build_client
fi
ls -lh "$OUT"/rtunnel-*.tar.gz 2>/dev/null | tail -10 || true
