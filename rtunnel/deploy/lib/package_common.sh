#!/bin/bash
# 部署包脚本的公共段：架构识别、可移植性检查、strip、包收尾。
#
# 由 build_packages.sh（relay/client）与 package_agent.sh（agent）source。
# 这里只放与组件无关的逻辑；组件专属的报错提示由调用方传进来。
#
# 约定：
#   - 架构统一出口是 pkg_norm_arch：armv6l/armv7l/armv8l/armhf 一律记 armv7l；
#   - ELF 架构只看 e_machine，不依赖 file 命令的本地化输出；
#   - 任何检查失败直接退出 1（脚本都在 set -e 下跑）。

# 名字 → 包/目录使用的架构名
pkg_norm_arch() {
    case "${1:-}" in
        arm|armv6l|armv7l|armv8l|armhf) echo armv7l ;;
        arm64|aarch64)                  echo aarch64 ;;
        amd64|x86_64)                   echo x86_64 ;;
        i386|i486|i586|i686|x86)        echo i386 ;;
        *)                              echo "${1:-unknown}" ;;
    esac
}

# ELF 头 e_machine → 架构名（文件不存在/不是 ELF 时为 unknown）
pkg_elf_arch() {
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

# 包内二进制架构必须与声明一致。用法：pkg_check_arch WANT FILE [提示行...]
pkg_check_arch() {
    local want="$1" file="$2"; shift 2
    local got; got=$(pkg_elf_arch "$file")
    if [ "$got" = "$want" ]; then return 0; fi
    echo "架构不匹配: $file 是 $got，期望 $want" >&2
    local line
    for line in "$@"; do echo "  $line" >&2; done
    exit 1
}

# 部署包只发静态单文件：见到 libhv.so 依赖就直接拒。用法：pkg_check_portable FILE [提示行...]
pkg_check_portable() {
    local file="$1"; shift
    local so=""
    if command -v readelf >/dev/null 2>&1; then
        so=$(readelf -d "$file" 2>/dev/null | grep -o 'libhv\.so[^]]*' | head -1 || true)
    fi
    if [ -z "$so" ]; then
        so=$(grep -ao 'libhv\.so' "$file" 2>/dev/null | head -1 || true)
    fi
    if [ -z "$so" ]; then return 0; fi
    echo "不可移植: $file 依赖 libhv.so（共享构建），目标机上加载不到" >&2
    local line
    for line in "$@"; do echo "  $line" >&2; done
    exit 1
}

# 去符号：已经 strip 过的不再动（交叉产物常由 build_mp135.sh 预先 strip）。
#   RTUNNEL_PKG_STRIP=0  保留符号
#   RTUNNEL_STRIP=<path> 指定 strip
#   RTUNNEL_CROSS=<prefix> 交叉工具链前缀，自动用 <prefix>strip
pkg_strip_bin() {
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
        echo "  警告: $tool 处理不了 $(basename "$f")（架构不符？），保留符号；可设 RTUNNEL_STRIP=<cross>strip" >&2
    }
    return 0
}

# 交叉编译时用 qemu 跑目标二进制做版本自检（RTUNNEL_PKG_RUNNER="qemu-arm-static -L ..."）
pkg_run_bin() {
    if [ -n "${RTUNNEL_PKG_RUNNER:-}" ]; then
        $RTUNNEL_PKG_RUNNER "$@"
    else
        "$@"
    fi
}

pkg_version_of() {
    pkg_run_bin "$1" --version 2>/dev/null | tr -d '\r\n'
}

pkg_check_version() {
    case "${1:-}" in
        ''|*/*|*' ') echo "版本号不合法: ${1:-空}" >&2; exit 1 ;;
    esac
}

# 构建来源：版本号是提交序号，同一版本可能对应不同代码（中间夹了别的提交），
# 发布记录与现场排障靠 commit 区分是哪一次构建。
pkg_commit() {
    git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown
}
pkg_built_at() { date -u +%Y-%m-%dT%H:%M:%SZ; }

# 包收尾：SHA256SUMS（install.sh 会核对）→ ustar tar.gz → 外层 .sha256
# 解压目录名与 tar 基名不一定相同（agent 的 lite/web 共用目录名、文件名带变体）。
pkg_finish() {  # stage dirname filename outdir
    local stage="$1" dir="$2" file="$3" out="$4"
    ( cd "$stage/$dir" && find . -type f ! -name SHA256SUMS -printf '%P\n' | sort | xargs -r sha256sum > SHA256SUMS )
    tar --format=ustar -C "$stage" -cf - "$dir" | gzip -9 -n > "$out/$file.tar.gz"
    ( cd "$out" && sha256sum "$file.tar.gz" > "$file.tar.gz.sha256" )
    echo "  $out/$file.tar.gz"
}
