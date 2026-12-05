#!/bin/bash
# 构建 relay / client 部署包（agent 包由 package_agent.sh 生成）。
#
# 前置：已执行 rtunnel-deploy（或至少产出 build/deploy/{relay,agent}/bin）。
# 产物：<out>/rtunnel-<component>-<ver>-<arch>.tar.gz 与 .sha256
#
# 用法：
#   ./deploy/build_packages.sh [VERSION] [--arch ARCH] [--out DIR] [--component all|relay|client]
#
# 部署包只发静态单文件：二进制必须不依赖 libhv.so（BUILD_SHARED=OFF 的构建）。
# 动态链接的包在设备上加载不到 libhv.so，起不来；而且 --version 由动态库提供，
# 版本自检在构建机能过、到设备就失败。脚本会拦，别绕过。
#
# 环境变量：
#   RTUNNEL_DEPLOY_DIR  构建产物目录，默认 build/deploy
#   RTUNNEL_RELAY_BIN   relay 二进制，默认 $RTUNNEL_DEPLOY_DIR/relay/bin/rtunnel-relay
#   RTUNNEL_CLIENT_BIN  client 二进制，默认 $RTUNNEL_DEPLOY_DIR/relay/bin/rtunnel-client
#   RTUNNEL_ARCH        目标架构，默认 uname -m
#   RTUNNEL_PKG_RUNNER  交叉编译时用 qemu 跑目标二进制做 --version 自检
#   RTUNNEL_PKG_STRIP=0 不 strip（默认 strip --strip-all）
#   RTUNNEL_STRIP       strip 路径，默认本机 strip（交叉产物已 strip 过则自动跳过）
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
DEPLOY="${RTUNNEL_DEPLOY_DIR:-$ROOT/build/deploy}"
OUT=""
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
COMPONENT=all
VER=""

while [ $# -gt 0 ]; do
    case "$1" in
        --arch) ARCH=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --component) COMPONENT=$2; shift 2 ;;
        -h|--help) sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "未知参数: $1" >&2; exit 2 ;;
        *) VER=$1; shift ;;
    esac
done

OUT="${OUT:-$DEPLOY/packages}"
case "$ARCH" in ''|*/*|*' '*) echo "架构不合法: $ARCH" >&2; exit 1 ;; esac
case "$COMPONENT" in all|relay|client) ;; *) echo "component 只能是 all/relay/client（agent 用 package_agent.sh）" >&2; exit 2 ;; esac

RUN=${RTUNNEL_PKG_RUNNER:-}
run_bin() {
    if [ -n "$RUN" ]; then $RUN "$1" "${@:2}"; else "$1" "${@:2}"; fi
}
ver_of() {
    run_bin "$1" --version 2>/dev/null | tr -d '\r\n'
}

RELAY_BIN="${RTUNNEL_RELAY_BIN:-$DEPLOY/relay/bin/rtunnel-relay}"
# client 取 relay/ 下那份（宿主构建产物）。agent/bin 是交叉构建目录（build_mp135.sh
# 写 ARM 版），宿主打包时读它会把 ARM 二进制塞进 x86_64 包——架构检查会拦，但没必要先踩。
# 显式给了 RTUNNEL_CLIENT_BIN 就不再回退：回退可能悄悄换成一个架构对、但是共享构建的文件。
if [ -n "${RTUNNEL_CLIENT_BIN:-}" ]; then
    CLIENT_BIN="$RTUNNEL_CLIENT_BIN"
else
    CLIENT_BIN="$DEPLOY/relay/bin/rtunnel-client"
    [ -x "$CLIENT_BIN" ] || CLIENT_BIN="$DEPLOY/agent/bin/rtunnel-client"
fi

# 包内二进制架构必须与 --arch 一致：build/deploy 是宿主/交叉共用的暂存目录，
# 谁后跑谁覆盖，曾经打出过 x86_64 的 relay 包却塞着 ARM client。
want_arch() {
    case "$ARCH" in
        arm|armv7l|armhf) echo armv7l ;;
        arm64|aarch64)    echo aarch64 ;;
        amd64|x86_64)     echo x86_64 ;;
        *)                echo "$ARCH" ;;
    esac
}
bin_arch() {
    local m
    m=$(od -An -tu2 -j18 -N2 "$1" 2>/dev/null | tr -d ' \n')
    case "$m" in
        62)  echo x86_64 ;;
        40)  echo armv7l ;;
        183) echo aarch64 ;;
        3)   echo i386 ;;
        *)   echo unknown ;;
    esac
}
check_arch() {
    local want got
    want=$(want_arch)
    got=$(bin_arch "$1")
    [ "$got" = "$want" ] || {
        echo "架构不匹配: $1 是 $got，包声明的 --arch 是 $ARCH" >&2
        echo "  宿主包先跑 rtunnel-deploy（build_static）；ARM 包先跑 build_mp135.sh" >&2
        exit 1
    }
}

# 部署包只发静态单文件：见到 libhv.so 依赖就直接拒，不产出装不上的包
check_portable() {
    if readelf -d "$1" 2>/dev/null | grep -q 'libhv\.so'; then
        echo "不可移植: $1 依赖 libhv.so（BUILD_SHARED=ON 的产物），目标机上加载不到" >&2
        echo "  用静态构建重新产出：" >&2
        echo "    cmake -S $ROOT -B $ROOT/build_static -DBUILD_SHARED=OFF -DRTUNNEL_ADMIN_WEB=ON" >&2
        echo "    cmake --build $ROOT/build_static --target rtunnel-deploy" >&2
        echo "  或直接指到静态产物：" >&2
        echo "    RTUNNEL_RELAY_BIN=$ROOT/build_static/bin/rtunnel-relay-embedded \\" >&2
        echo "    RTUNNEL_CLIENT_BIN=$ROOT/build_static/bin/rtunnel-client $0 <版本>" >&2
        exit 1
    fi
}

# 包里的二进制一律去符号：Release 没有 -g，但 .symtab 还留着（裸文件 10%~16%）。
# rtunnel-deploy 组装暂存目录时已经 strip 过；但如果直接把 RTUNNEL_*_BIN 指到
# build_static/bin（常见做法），拿到的就是带符号的原始产物，所以打包时再兜一次。
#   RTUNNEL_PKG_STRIP=0  保留符号；RTUNNEL_STRIP=<path> 指定 strip
strip_pkg_bin() {
    local f="$1" tool=""
    [ "${RTUNNEL_PKG_STRIP:-1}" = 0 ] && return 0
    if command -v readelf >/dev/null 2>&1 && ! readelf -S "$f" 2>/dev/null | grep -q '\.symtab'; then
        return 0
    fi
    if [ -n "${RTUNNEL_STRIP:-}" ]; then
        tool="$RTUNNEL_STRIP"
    elif [ -n "${RTUNNEL_CROSS:-}" ] && command -v "${RTUNNEL_CROSS}strip" >/dev/null 2>&1; then
        tool="${RTUNNEL_CROSS}strip"
    else
        tool="$(command -v strip || true)"
    fi
    [ -n "$tool" ] || { echo "  警告: 找不到 strip，保留符号（可设 RTUNNEL_STRIP）" >&2; return 0; }
    "$tool" --strip-all "$f" 2>/dev/null || {
        echo "  警告: $tool 处理不了 $(basename "$f")（架构不符？），保留符号" >&2
    }
    return 0
}

if [ "$COMPONENT" = all ] || [ "$COMPONENT" = relay ]; then
    [ -x "$RELAY_BIN" ] || { echo "缺少 $RELAY_BIN，先构建 rtunnel-deploy（含 relay 变体）" >&2; exit 1; }
    check_arch "$RELAY_BIN"
    check_portable "$RELAY_BIN"
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = client ]; then
    [ -x "$CLIENT_BIN" ] || { echo "缺少 $CLIENT_BIN，先构建 rtunnel-deploy" >&2; exit 1; }
    check_arch "$CLIENT_BIN"
    check_portable "$CLIENT_BIN"
fi

if [ -z "$VER" ]; then
    if [ -x "$RELAY_BIN" ]; then VER="$(ver_of "$RELAY_BIN")"; elif [ -x "$CLIENT_BIN" ]; then VER="$(ver_of "$CLIENT_BIN")"; fi
fi
[ -n "$VER" ] || { echo "无法获取版本，请显式传入：$0 1.4.130" >&2; exit 1; }
case "$VER" in */*|*' '*) echo "版本号不合法: $VER" >&2; exit 1 ;; esac

mkdir -p "$OUT"
STAGE="$(mktemp -d "$DEPLOY/.pkg.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

finish() {
    local dir="$1" file="$2"
    ( cd "$dir/$file" && find . -type f ! -name SHA256SUMS -printf '%P\n' | sort | xargs -r sha256sum > SHA256SUMS )
    tar --format=ustar -C "$dir" -cf - "$file" | gzip -9 -n > "$OUT/$file.tar.gz"
    ( cd "$OUT" && sha256sum "$file.tar.gz" > "$file.tar.gz.sha256" )
    echo "  $OUT/$file.tar.gz"
}

# ---------------------------------------------------------------- relay
build_relay() {
    local name="rtunnel-relay-$VER-$ARCH"
    local d="$STAGE/$name"
    local bin="$RELAY_BIN"
    # 内嵌前端时部署目录里没有 web/；否则带上磁盘前端
    local webdir="$DEPLOY/relay/web/dist"
    mkdir -p "$d/bin" "$d/etc" "$d/service"
    cp "$bin" "$d/bin/rtunnel-relay"
    chmod 0755 "$d/bin/rtunnel-relay"
    strip_pkg_bin "$d/bin/rtunnel-relay"
    if [ -x "$CLIENT_BIN" ]; then
        cp "$CLIENT_BIN" "$d/bin/rtunnel-client"
        chmod 0755 "$d/bin/rtunnel-client"
        strip_pkg_bin "$d/bin/rtunnel-client"
    fi
    cp "$ROOT/rtunnel/deploy/relay/install.sh" "$d/install.sh"
    chmod 0755 "$d/install.sh"
    cp "$ROOT/rtunnel/deploy/rt-bootstrap.sh" "$d/bin/rt-bootstrap.sh"
    chmod 0755 "$d/bin/rt-bootstrap.sh"
    # 无 systemd 环境（容器、/tmp 手工部署）用它重启
    cp "$ROOT/rtunnel/deploy/relay/restart.sh" "$d/bin/restart.sh"
    chmod 0755 "$d/bin/restart.sh"
    # MCP server：把管理 API 暴露成工具（只读优先），装在 relay 侧最顺手
    cp "$ROOT/rtunnel/deploy/rt-mcp.py" "$d/bin/rt-mcp.py"
    chmod 0755 "$d/bin/rt-mcp.py"
    # 无 systemd 环境的开机自启（crontab）
    cp "$ROOT/rtunnel/deploy/relay/install-boot.sh" "$d/bin/install-boot.sh"
    chmod 0755 "$d/bin/install-boot.sh"
    cp "$ROOT/rtunnel/deploy/relay/relay.args.example" "$d/etc/relay.args.example"
    cp "$ROOT/rtunnel/deploy/relay/rtunnel-relay.service" "$d/service/rtunnel-relay.service"
    if [ -d "$webdir" ] && [ -n "$(ls -A "$webdir" 2>/dev/null)" ]; then
        mkdir -p "$d/web/dist"
        cp -a "$webdir/." "$d/web/dist/"
    fi

    local got; got=$(ver_of "$d/bin/rtunnel-relay")
    [ "$got" = "$VER" ] || { echo "relay 版本自检失败: $VER vs ${got:-?}" >&2; exit 1; }

    printf '{"name":"rtunnel-relay","version":"%s","arch":"%s","binary":"bin/rtunnel-relay"}\n' \
        "$VER" "$ARCH" > "$d/manifest.json"
    finish "$STAGE" "$name"
}

# ---------------------------------------------------------------- client
build_client() {
    local name="rtunnel-client-$VER-$ARCH"
    local d="$STAGE/$name"
    mkdir -p "$d/bin" "$d/etc" "$d/service"
    cp "$CLIENT_BIN" "$d/bin/rtunnel-client"
    chmod 0755 "$d/bin/rtunnel-client"
    strip_pkg_bin "$d/bin/rtunnel-client"
    cp "$ROOT/rtunnel/deploy/client/install.sh" "$d/install.sh"
    chmod 0755 "$d/install.sh"
    # 一键起本地 Web 控制台：默认 0.0.0.0:15111 + 随机 --web-token
    cp "$ROOT/rtunnel/deploy/client/rtunnel-client-web" "$d/bin/rtunnel-client-web"
    chmod 0755 "$d/bin/rtunnel-client-web"
    cp "$ROOT/rtunnel/deploy/rt-bootstrap.sh" "$d/bin/rt-bootstrap.sh"
    chmod 0755 "$d/bin/rt-bootstrap.sh"
    cp "$ROOT/rtunnel/deploy/client/client.args.example" "$d/etc/client.args.example"
    cp "$ROOT/rtunnel/deploy/client/rtunnel-client-socks.service" "$d/service/rtunnel-client-socks.service"

    local got; got=$(ver_of "$d/bin/rtunnel-client")
    [ "$got" = "$VER" ] || { echo "client 版本自检失败: $VER vs ${got:-?}" >&2; exit 1; }

    printf '{"name":"rtunnel-client","version":"%s","arch":"%s","binary":"bin/rtunnel-client"}\n' \
        "$VER" "$ARCH" > "$d/manifest.json"
    finish "$STAGE" "$name"
}

echo "打包版本 $VER ($ARCH) -> $OUT"
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = relay ]; then
    build_relay
fi
if [ "$COMPONENT" = all ] || [ "$COMPONENT" = client ]; then
    build_client
fi
ls -lh "$OUT"/rtunnel-{relay,client}-*.tar.gz 2>/dev/null || true
