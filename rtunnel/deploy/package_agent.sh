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
PLUGINS="${RTUNNEL_PKG_PLUGINS:-$DEPLOY/agent/plugins}"
# 设备包里的 client 必须与目标架构一致：它只是“自举/排障”用的附赠品，
# 塞错架构既不能执行又白白撑大包（x86_64 静态 client 压缩后约 300 KiB）。
#   RTUNNEL_PKG_CLIENT=<path>  指定要带进去的 client
#   RTUNNEL_PKG_CLIENT=0       完全不带
#   RTUNNEL_PKG_STRIP=0        不 strip（默认 strip --strip-all，包内二进制不带符号表）
#   RTUNNEL_STRIP=<path>       指定 strip；交叉编译用 <cross>strip（默认用本机 strip，
#                              交叉产物已 strip 过时会自动跳过）
# 不给时按目标架构在 agent/bin 和 relay/bin 里各找一次（宿主构建只更新后者）。

# 包内二进制架构必须与 RTUNNEL_ARCH 一致：build/deploy 是宿主/交叉共用的暂存目录，
# 宿主的 rtunnel-deploy 会覆盖 agent/bin 里的同名文件（曾经打出 ARM 包却带 x86_64 agent）。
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
    local want="$1" got
    got=$(bin_arch "$2")
    [ "$got" = "$want" ] || {
        echo "架构不匹配: $2 是 $got，包声明的 RTUNNEL_ARCH 是 $RTUNNEL_ARCH" >&2
        echo "  ARM 包：先跑 build_mp135.sh（它会把交叉产物放回 build/deploy/agent{,-web}）" >&2
        echo "  本机架构：显式指到宿主产物，例如" >&2
        echo "    RTUNNEL_PKG_AGENT=$ROOT/build_static/bin/rtunnel-agent-noweb \\" >&2
        echo "    RTUNNEL_PKG_AGENT_WEB=$ROOT/build_static/bin/rtunnel-agent \\" >&2
        echo "    RTUNNEL_ARCH=$want bash $0 <版本>" >&2
        exit 1
    }
}

# 包里的二进制必须自带依赖：build/bin 是共享构建（NEEDED libhv.so，RPATH 指向构建机
# 的 build/lib），打进包里设备上根本加载不到。而且 hv_version() 来自动态库，
# 所以连 --version 都会报成构建树当前版本 —— 曾经因此打出一串「标签是 1.4.145、
# 运行时自称 1.4.279」的包，install.sh 自检只在构建机上能过。
check_portable() {
    local so=""
    if command -v readelf >/dev/null 2>&1; then
        so=$(readelf -d "$1" 2>/dev/null | grep -o 'libhv\.so[^]]*' | head -1)
    fi
    [ -n "$so" ] || so=$(grep -ao 'libhv\.so' "$1" 2>/dev/null | head -1)
    [ -z "$so" ] || {
        echo "不可移植: $1 依赖 libhv.so（共享构建），设备上没有这个库" >&2
        echo "  改用静态构建产物（-DBUILD_SHARED=OFF），例如" >&2
        echo "    cmake -S . -B build_static -DBUILD_SHARED=OFF && cmake --build build_static --target rtunnel-agent rtunnel-agent-noweb" >&2
        echo "    RTUNNEL_PKG_AGENT=$ROOT/build_static/bin/rtunnel-agent-noweb \\" >&2
        echo "    RTUNNEL_PKG_AGENT_WEB=$ROOT/build_static/bin/rtunnel-agent \\" >&2
        echo "    RTUNNEL_ARCH=$WANT_ARCH bash $0 <版本>" >&2
        exit 1
    }
}
case "$RTUNNEL_ARCH" in arm|armv7l|armhf) WANT_ARCH=armv7l ;;
                      arm64|aarch64)    WANT_ARCH=aarch64 ;;
                      amd64|x86_64)     WANT_ARCH=x86_64 ;;
                      *)                WANT_ARCH="$RTUNNEL_ARCH" ;;
esac
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"

[ -x "$LITE" ] || { echo "缺少 $LITE，先构建 rtunnel-deploy" >&2; exit 1; }
case "$ARCH" in ''|*/*|*' '*) echo "架构不合法: $ARCH" >&2; exit 1 ;; esac

norm_arch() {
    case "$1" in
        x86_64|amd64) echo x86_64 ;;
        aarch64|arm64) echo aarch64 ;;
        arm|armv[0-9]*|armhf) echo arm ;;
        *) echo "$1" ;;
    esac
}

# 从 ELF 头判断架构；文件不存在/不是 ELF 就回 unknown
elf_arch() {
    local info
    info=$(file -b "$1" 2>/dev/null || true)
    case "$info" in
        *x86-64*) echo x86_64 ;;
        *aarch64*) echo aarch64 ;;
        *ARM*) echo arm ;;
        *) echo unknown ;;
    esac
}

# client 与 agent 一起进包，必须同架构。宿主构建只更新 relay/bin/rtunnel-client，
# 交叉构建只更新 agent/bin/rtunnel-client，所以按目标架构挑第一个能用的。
if [ -n "${RTUNNEL_PKG_CLIENT:-}" ]; then
    CLIENT="$RTUNNEL_PKG_CLIENT"
else
    CLIENT=""
    for cand in "$DEPLOY/agent/bin/rtunnel-client" "$DEPLOY/relay/bin/rtunnel-client"; do
        [ -x "$cand" ] || continue
        if [ "$(elf_arch "$cand")" = "$(norm_arch "$ARCH")" ]; then CLIENT="$cand"; break; fi
    done
    [ -n "$CLIENT" ] || CLIENT="$DEPLOY/agent/bin/rtunnel-client"   # 让它走下面的“跳过”提示
fi

# 包里的二进制一律去符号：Release 构建没有 -g，但 .symtab 还留着，裸文件里占 10%~16%。
# 压缩后只省 3%~4%，真正在意的是设备上的安装体积（嵌入式 flash）。
# 回溯不要指望设备上这份：要用同版本构建树里的产物（带符号）来符号化。
#   RTUNNEL_STRIP=<path>        指定 strip（交叉编译时用 <cross>strip）
#   RTUNNEL_PKG_STRIP=0         保留符号（现场排查用，包会大一点）
strip_pkg_bin() {
    local f="$1" tool=""
    [ "${RTUNNEL_PKG_STRIP:-1}" = 0 ] && return 0
    # 交叉产物常常已经 strip 过（build_mp135.sh 会做），没有 .symtab 就不必再动；
    # 否则用本机 strip 处理 ARM 文件会报 "Unable to recognise the format"。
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
        echo "  警告: $tool 处理不了 $(basename "$f")（架构不符？），保留符号；可设 RTUNNEL_STRIP=<cross>strip" >&2
    }
    return 0
}

# 交叉编译时用 qemu 跑目标二进制做版本自检，例如：
#   RTUNNEL_PKG_RUNNER="qemu-arm-static -L /opt/st/.../sysroots/cortexa7t2hf-neon-vfpv4-ostl-linux-gnueabi"
RUN=${RTUNNEL_PKG_RUNNER:-}
run_bin() {
    if [ -n "$RUN" ]; then
        $RUN "$1" "${@:2}"
    else
        "$1" "${@:2}"
    fi
}

VER="${1:-$(run_bin "$LITE" --version 2>/dev/null | tr -d '\r\n')}"
[ -n "$VER" ] || { echo "无法获取版本，请显式传入：$0 1.4.9" >&2; exit 1; }
case "$VER" in */*|*' '*) echo "版本号不合法: $VER" >&2; exit 1 ;; esac

[ -x "$HELPER" ] || { echo "缺少 root 辅助可执行文件: $HELPER" >&2; exit 1; }
check_arch "$WANT_ARCH" "$HELPER"
check_portable "$HELPER"
HELPER_ID=$(run_bin "$HELPER" --helper-id 2>/dev/null | tr -d '\r\n')
[ "${#HELPER_ID}" = 64 ] || { echo "root 辅助兼容标识无效" >&2; exit 1; }
HAVE_WEB=0
if [ -x "$WEB" ]; then
    webver=$(run_bin "$WEB" --version 2>/dev/null | tr -d '\r\n' || true)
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
    check_arch "$WANT_ARCH" "$src"
    check_portable "$src"
    cp "$src" "$d/bin/rtunnel-agent"
    chmod 0755 "$d/bin/rtunnel-agent"
    strip_pkg_bin "$d/bin/rtunnel-agent"
    # strip 之后再验一次：符号表是最不该影响运行的东西，验一次能挡住「strip 用错
    # 工具把文件改坏」这种情况（架构自检只看 ELF 头，改坏的头还是对的）。
    local got; got=$(run_bin "$d/bin/rtunnel-agent" --version 2>/dev/null | tr -d '\r\n')
    [ "$got" = "$VER" ] || { echo "agent 版本自检失败（strip 后）: $VER vs ${got:-?}" >&2; exit 1; }
    local agent_helper_id
    agent_helper_id=$(run_bin "$d/bin/rtunnel-agent" --helper-id 2>/dev/null | tr -d '\r\n')
    [ "$agent_helper_id" = "$HELPER_ID" ] || { echo "agent 与 root helper 兼容标识不同" >&2; exit 1; }
    cp "$HELPER" "$d/bin/rtunnel-agent-root"
    chmod 0755 "$d/bin/rtunnel-agent-root"
    strip_pkg_bin "$d/bin/rtunnel-agent-root"
    [ "$(run_bin "$d/bin/rtunnel-agent-root" --helper-id 2>/dev/null | tr -d '\r\n')" = "$HELPER_ID" ] || {
        echo "root helper strip 后兼容标识不匹配" >&2; exit 1;
    }
    cp "$SRC_DIR/agent-boot-check.sh" "$d/bin/agent-boot-check.sh"
    chmod 0755 "$d/bin/agent-boot-check.sh"
    if [ "${RTUNNEL_PKG_CLIENT:-}" = 0 ]; then
        :
    elif [ ! -x "$CLIENT" ]; then
        echo "  提示: 未带 rtunnel-client（$CLIENT 不存在）" >&2
    elif [ "$(elf_arch "$CLIENT")" != "$(norm_arch "$ARCH")" ]; then
        echo "  警告: $CLIENT 是 $(elf_arch "$CLIENT")，与目标 $ARCH 不符，跳过（要带请设 RTUNNEL_PKG_CLIENT）" >&2
    else
        check_arch "$WANT_ARCH" "$CLIENT"
        check_portable "$CLIENT"
        cp "$CLIENT" "$d/bin/rtunnel-client"
        chmod 0755 "$d/bin/rtunnel-client"
        strip_pkg_bin "$d/bin/rtunnel-client"
    fi
    cp "$SRC_DIR/install.sh" "$d/install.sh"
    chmod 0755 "$d/install.sh"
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
            strip_pkg_bin "$so"
        done < <(find "$d/plugins" -type f -name 'lib*.so')
    fi

    # 解压目录与包内入口统一为 bin/rtunnel-agent；variant 只体现在 tar 文件名
    printf '{"name":"rtunnel-agent","variant":"%s","version":"%s","arch":"%s","binary":"bin/rtunnel-agent","helper_id":"%s"}\n' \
        "$variant" "$VER" "$ARCH" "$HELPER_ID" > "$d/manifest.json"

    # 包内校验清单（install.sh 会执行 sha256sum -c）
    ( cd "$d" && find . -type f ! -name SHA256SUMS -printf '%P\n' | sort | xargs -r sha256sum > SHA256SUMS )

    # --format=ustar：设备侧解析器只认 ustar，长文件名用 prefix 字段
    tar --format=ustar -C "$STAGE" -cf - "$name" | gzip -9 -n > "$DEPLOY/packages/$file.tar.gz"
    ( cd "$DEPLOY/packages" && sha256sum "$file.tar.gz" > "$file.tar.gz.sha256" )
    echo "  $DEPLOY/packages/$file.tar.gz"
}

echo "打包版本 $VER ($ARCH)"
make_one lite "$LITE"
if [ "$HAVE_WEB" = 1 ]; then
    make_one web "$WEB"
else
    echo "只生成 lite 包（web 变体未构建或版本不符）" >&2
fi

ls -lh "$DEPLOY"/packages/rtunnel-agent-*.tar.gz
