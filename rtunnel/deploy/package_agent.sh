#!/bin/bash
# 生成 OTA/手工部署包（agent）：
#   rtunnel-agent-lite-<ver>-<arch>.tar.gz
#   rtunnel-agent-web-<ver>-<arch>.tar.gz
#
# 包内结构（解压出一层 rtunnel-agent-<ver>-<arch>/）：
#   manifest.json          name/variant/version/arch/binary
#   SHA256SUMS             包内文件校验清单（install.sh 会核对）
#   install.sh
#   bin/rtunnel-agent      与 relay/client 同构的统一入口名
#   bin/agent-boot-check.sh
#   bin/rtunnel-client     设备侧自举/排障用（构建了才带）
#   etc/rtunnel-agent.json
#   service/rtunnel-agent.service
#
# 文件名保留 <lite|web> 以兼容 OTA 页面的选择逻辑；解压目录不带 variant。
# 版本默认取部署二进制的 --version，必须与 manifest 一致（设备侧会自检）。
# 架构默认取 uname -m；交叉编译时用 RTUNNEL_ARCH 指定目标架构。
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/rtunnel/deploy/lib/package_common.sh"

DEPLOY="${RTUNNEL_DEPLOY_DIR:-$ROOT/build/deploy}"
SRC_DIR="$ROOT/rtunnel/deploy/agent"
# 包里的 agent 二进制。默认取 build_mp135.sh 的交叉产物（ARM）。
# 宿主构建（rtunnel-deploy）不会往 build/deploy/agent{,-web} 写 agent —— 那两个目录
# 是交叉专用的暂存区，两边都写会互相覆盖（曾经打出 ARM 包却装着 x86_64 agent）。
# 所以在宿主机上打本机架构的包时必须显式指定产物：
#   RTUNNEL_PKG_AGENT=<path>      lite 变体（不内嵌本地页）
#   RTUNNEL_PKG_AGENT_WEB=<path>  web 变体（内嵌本地页）
# 宿主构建里两者分别是 build_static/bin/rtunnel-agent-noweb 和
# build_static/bin/rtunnel-agent（必须是静态构建：build/bin 依赖 libhv.so，设备上加载不到）。
LITE="${RTUNNEL_PKG_AGENT:-$DEPLOY/agent/bin/rtunnel-agent}"
WEB="${RTUNNEL_PKG_AGENT_WEB:-$DEPLOY/agent-web/bin/rtunnel-agent}"
HELPER="${RTUNNEL_PKG_HELPER:-$DEPLOY/agent/bin/rtunnel-agent-root}"
# 设备包里的 client 必须与目标架构一致：它只是“自举/排障”用的附赠品，
# 塞错架构既不能执行又白白撑大包（x86_64 静态 client 压缩后约 300 KiB）。
#   RTUNNEL_PKG_CLIENT=<path>  指定要带进去的 client
#   RTUNNEL_PKG_CLIENT=0       完全不带
#   RTUNNEL_PKG_STRIP=0        不 strip（默认 strip --strip-all，包内二进制不带符号表）
#   RTUNNEL_STRIP=<path>       指定 strip；交叉编译用 <cross>strip（默认用本机 strip，
#                              交叉产物已 strip 过时会自动跳过）
# 不给时按目标架构在 agent/bin 和 relay/bin 里各找一次（宿主构建只更新后者）。

ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
WANT_ARCH=$(pkg_norm_arch "$ARCH")
# 随包插件默认取统一构建入口（build_plugins.sh）按架构输出的目录；
# 兼容沿用旧的 <DEPLOY>/agent/plugins 暂存位置。
if [ -z "${RTUNNEL_PKG_PLUGINS:-}" ]; then
    for cand in "$ROOT/build/deploy/plugins-$WANT_ARCH/plugins" "$DEPLOY/agent/plugins" \
                "$DEPLOY/agent-web/plugins"; do
        if [ -d "$cand" ] && find "$cand" -name 'lib*.so' -type f -print -quit 2>/dev/null | grep -q .; then
            PLUGINS="$cand"
            break
        fi
    done
fi
PLUGINS="${PLUGINS:-${RTUNNEL_PKG_PLUGINS:-$DEPLOY/agent/plugins}}"
ARCH_HINT=("ARM 包：先跑 build_mp135.sh（它会把交叉产物放回 build/deploy/agent{,-web}）"
           "本机架构：显式指到宿主静态产物，例如"
           "  RTUNNEL_PKG_AGENT=$ROOT/build_static/bin/rtunnel-agent-noweb"
           "  RTUNNEL_PKG_AGENT_WEB=$ROOT/build_static/bin/rtunnel-agent"
           "  RTUNNEL_ARCH=$WANT_ARCH bash $0 <版本>")

[ -x "$LITE" ] || { echo "缺少 $LITE，先构建 rtunnel-deploy" >&2; exit 1; }
case "$ARCH" in ''|*/*|*' '*) echo "架构不合法: $ARCH" >&2; exit 1 ;; esac

# client 与 agent 一起进包，必须同架构。宿主构建只更新 relay/bin/rtunnel-client，
# 交叉构建只更新 agent/bin/rtunnel-client，所以按目标架构挑第一个能用的。
if [ -n "${RTUNNEL_PKG_CLIENT:-}" ]; then
    CLIENT="$RTUNNEL_PKG_CLIENT"
else
    CLIENT=""
    for cand in "$DEPLOY/agent/bin/rtunnel-client" "$DEPLOY/relay/bin/rtunnel-client"; do
        [ -x "$cand" ] || continue
        if [ "$(pkg_elf_arch "$cand")" = "$WANT_ARCH" ]; then CLIENT="$cand"; break; fi
    done
    [ -n "$CLIENT" ] || CLIENT="$DEPLOY/agent/bin/rtunnel-client"   # 让它走下面的“跳过”提示
fi

# 交叉编译时用 qemu 跑目标二进制做版本自检，例如：
#   RTUNNEL_PKG_RUNNER="qemu-arm-static -L /opt/st/.../sysroots/cortexa7t2hf-neon-vfpv4-ostl-linux-gnueabi"
VER="${1:-$(pkg_version_of "$LITE")}"
[ -n "$VER" ] || { echo "无法获取版本，请显式传入：$0 1.4.9" >&2; exit 1; }
pkg_check_version "$VER"

[ -x "$HELPER" ] || { echo "缺少 root 辅助可执行文件: $HELPER" >&2; exit 1; }
pkg_check_arch "$WANT_ARCH" "$HELPER" "${ARCH_HINT[@]}"
pkg_check_portable "$HELPER" "RTUNNEL_PKG_HELPER=$ROOT/build_static/bin/rtunnel-agent-root"
HELPER_ID=$(pkg_run_bin "$HELPER" --helper-id 2>/dev/null | tr -d '\r\n')
[ "${#HELPER_ID}" = 64 ] || { echo "root 辅助兼容标识无效" >&2; exit 1; }
HAVE_WEB=0
if [ -x "$WEB" ]; then
    webver=$(pkg_run_bin "$WEB" --version 2>/dev/null | tr -d '\r\n' || true)
    if [ "$webver" = "$VER" ]; then
        HAVE_WEB=1
    elif [ "${RTUNNEL_REQUIRE_WEB:-0}" = 1 ]; then
        echo "web 版本不一致: $VER vs ${webver:-无法执行}" >&2
        exit 1
    else
        echo "警告: $WEB 版本为 ${webver:-无法执行}，与 $VER 不符，跳过 web 包（交叉编译请设 RTUNNEL_PKG_RUNNER）" >&2
    fi
fi

mkdir -p "$DEPLOY/packages"
STAGE="$(mktemp -d "$DEPLOY/.pkg.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

make_one() {
    local variant="$1" src="$2"
    local name="rtunnel-agent-$VER-$ARCH"           # 解压后的目录
    local file="rtunnel-agent-$variant-$VER-$ARCH"  # tar.gz 基名（OTA 按它选变体）
    local d="$STAGE/$name"
    rm -rf "$d"
    mkdir -p "$d/bin" "$d/etc" "$d/service"
    echo "  $variant <- $src"
    pkg_check_arch "$WANT_ARCH" "$src" "${ARCH_HINT[@]}"
    pkg_check_portable "$src" "RTUNNEL_PKG_AGENT=$ROOT/build_static/bin/rtunnel-agent-noweb"
    cp "$src" "$d/bin/rtunnel-agent"
    chmod 0755 "$d/bin/rtunnel-agent"
    pkg_strip_bin "$d/bin/rtunnel-agent"
    # strip 之后再验一次：符号表是最不该影响运行的东西，验一次能挡住「strip 用错
    # 工具把文件改坏」这种情况（架构自检只看 ELF 头，改坏的头还是对的）。
    local got; got=$(pkg_run_bin "$d/bin/rtunnel-agent" --version 2>/dev/null | tr -d '\r\n')
    [ "$got" = "$VER" ] || { echo "agent 版本自检失败（strip 后）: $VER vs ${got:-?}" >&2; exit 1; }
    local agent_helper_id
    agent_helper_id=$(pkg_run_bin "$d/bin/rtunnel-agent" --helper-id 2>/dev/null | tr -d '\r\n')
    [ "$agent_helper_id" = "$HELPER_ID" ] || { echo "agent 与 root helper 兼容标识不同" >&2; exit 1; }
    cp "$HELPER" "$d/bin/rtunnel-agent-root"
    chmod 0755 "$d/bin/rtunnel-agent-root"
    pkg_strip_bin "$d/bin/rtunnel-agent-root"
    [ "$(pkg_run_bin "$d/bin/rtunnel-agent-root" --helper-id 2>/dev/null | tr -d '\r\n')" = "$HELPER_ID" ] || {
        echo "root helper strip 后兼容标识不匹配" >&2; exit 1;
    }
    cp "$SRC_DIR/agent-boot-check.sh" "$d/bin/agent-boot-check.sh"
    chmod 0755 "$d/bin/agent-boot-check.sh"
    if [ "${RTUNNEL_PKG_CLIENT:-}" = 0 ]; then
        :
    elif [ ! -x "$CLIENT" ]; then
        echo "  提示: 未带 rtunnel-client（$CLIENT 不存在）" >&2
    elif [ "$(pkg_elf_arch "$CLIENT")" != "$WANT_ARCH" ]; then
        echo "  警告: $CLIENT 是 $(pkg_elf_arch "$CLIENT")，与目标 $ARCH 不符，跳过（要带请设 RTUNNEL_PKG_CLIENT）" >&2
    else
        pkg_check_arch "$WANT_ARCH" "$CLIENT" "${ARCH_HINT[@]}"
        pkg_check_portable "$CLIENT" "RTUNNEL_PKG_CLIENT=$ROOT/build_static/bin/rtunnel-client"
        cp "$CLIENT" "$d/bin/rtunnel-client"
        chmod 0755 "$d/bin/rtunnel-client"
        pkg_strip_bin "$d/bin/rtunnel-client"
    fi
    cp "$SRC_DIR/install.sh" "$d/install.sh"
    chmod 0755 "$d/install.sh"
    cp "$ROOT/rtunnel/deploy/lib/install_common.sh" "$d/install_common.sh"
    cp "$ROOT/rtunnel/deploy/rt-bootstrap.sh" "$d/bin/rt-bootstrap.sh"
    chmod 0755 "$d/bin/rt-bootstrap.sh"
    cp "$SRC_DIR/rtunnel-agent.json" "$d/etc/rtunnel-agent.json"
    cp "$SRC_DIR/rtunnel-agent.service" "$d/service/rtunnel-agent.service"
    cp "$SRC_DIR/rtunnel-agent-root.service" "$d/service/rtunnel-agent-root.service"

    # 随包插件：目录结构与 /opt/rtunnel/agent/plugins 一致，agent 从 bin/../plugins 找。
    if [ -d "$PLUGINS" ] && [ -n "$(find "$PLUGINS" -name 'lib*.so' -type f -print -quit 2>/dev/null)" ]; then
        mkdir -p "$d/plugins"
        cp -a "$PLUGINS/." "$d/plugins/"
        while IFS= read -r so; do
            # 插件与 agent 必须同架构：防止把上一次另一种架构构建的暂存目录塞进包里
            got=$(pkg_elf_arch "$so")
            [ "$got" = "$WANT_ARCH" ] || {
                echo "插件架构不符: $so 是 $got，目标是 $WANT_ARCH（先跑 build_plugins.sh --arch $WANT_ARCH）" >&2
                exit 1
            }
            pkg_strip_bin "$so"
        done < <(find "$d/plugins" -type f -name 'lib*.so')
    fi

    # 解压目录与包内入口统一为 bin/rtunnel-agent；variant 只体现在 tar 文件名
    printf '{"name":"rtunnel-agent","variant":"%s","version":"%s","arch":"%s","binary":"bin/rtunnel-agent","helper_id":"%s","commit":"%s","built_at":"%s"}\n' \
        "$variant" "$VER" "$ARCH" "$HELPER_ID" "$(pkg_commit)" "$(pkg_built_at)" > "$d/manifest.json"

    pkg_finish "$STAGE" "$name" "$file" "$DEPLOY/packages"
}

echo "打包版本 $VER ($ARCH)"
make_one lite "$LITE"
if [ "$HAVE_WEB" = 1 ]; then
    make_one web "$WEB"
else
    echo "只生成 lite 包（web 变体未构建或版本不符）" >&2
fi

ls -lh "$DEPLOY"/packages/rtunnel-agent-*.tar.gz
