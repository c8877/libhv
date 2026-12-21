#!/bin/bash
# 部署包脚本的公共段：架构识别、可移植性检查、strip、包收尾。
#
# 由 build_packages.sh（三端统一打包）与 build.sh（统一编译+打包）等 source。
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

# 构建形态与链接类型统一出口
pkg_norm_build_type() {
    case "${1:-release}" in
        debug|Debug|DEBUG)             echo debug ;;
        release|Release|RelWithDebInfo|MinSizeRel|RELEASE) echo release ;;
        *) echo "构建形态只能是 debug / release（当前 ${1:-}）" >&2; return 2 ;;
    esac
}

pkg_norm_link() {
    case "${1:-static}" in
        static|STATIC)   echo static ;;
        dynamic|shared|Dynamic|Shared) echo dynamic ;;
        *) echo "链接类型只能是 static / dynamic（当前 ${1:-}）" >&2; return 2 ;;
    esac
}

# 统一包名（也用作解压后顶层目录名）：
#   rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>
# 静态链接是默认形态，不加标记；动态链接追加 -dynamic 以区分同名包。
# 用法：pkg_package_name component variant arch build link version
pkg_package_name() {
    local name="rtunnel-$1"
    [ -n "$2" ] && name="$name-$2"
    name="$name-$3-$4"
    [ "$5" = dynamic ] && name="$name-dynamic"
    echo "$name-$6"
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

# 静态单文件检查：见到 libhv.so 依赖就直接拒。用法：pkg_check_portable FILE [提示行...]
pkg_check_portable() {
    local file="$1"; shift
    if ! pkg_depends_libhv "$file"; then return 0; fi
    echo "不可移植: $file 依赖 libhv.so（共享构建），目标机上加载不到" >&2
    local line
    for line in "$@"; do echo "  $line" >&2; done
    exit 1
}

# 是否依赖 libhv.so（动态链接构建的产物）。优先解析 ELF 动态段；不能对整文件
# 做字符串 grep——静态二进制里也可能出现 "libhv.so" 字面量（例如报错/日志文本）。
pkg_depends_libhv() {
    local file="$1" hit=""
    if command -v readelf >/dev/null 2>&1; then
        hit=$(readelf -d "$file" 2>/dev/null | grep -E 'NEEDED.*libhv\.so' | head -1 || true)
        [ -n "$hit" ] && return 0
        return 1
    fi
    grep -aq 'libhv\.so' "$file" 2>/dev/null && return 0
    return 1
}

# 按链接类型检查可执行文件：static 必须不依赖 libhv.so；dynamic 必须依赖它且
# RUNPATH/RPATH 指向 $ORIGIN/../lib（包内 bin/ 与 lib/ 同级，装机后也是 bin/ 与 lib/）。
pkg_check_link() {
    local want="$1" file="$2"; shift 2
    if [ "$want" = static ]; then
        pkg_depends_libhv "$file" && pkg_check_portable "$file" "$@"
        return 0
    fi
    if ! pkg_depends_libhv "$file"; then
        echo "链接类型不匹配: $file 不依赖 libhv.so，但打包声明为 dynamic" >&2
        local line
        for line in "$@"; do echo "  $line" >&2; done
        exit 1
    fi
    if command -v readelf >/dev/null 2>&1; then
        local rp
        rp=$(readelf -d "$file" 2>/dev/null | grep -E '\((RPATH|RUNPATH)\)' | head -1 || true)
        if ! printf '%s' "$rp" | grep -q '\$ORIGIN/\.\./lib'; then
            echo "动态库搜索路径不符合规范: $file 的 RPATH/RUNPATH 未包含 \$ORIGIN/../lib" >&2
            [ -n "$rp" ] && echo "  当前: $rp" >&2
            exit 1
        fi
    fi
    return 0
}

# 动态链接包必须带上与目标架构一致的 libhv.so 到 lib/。
# 用法：pkg_add_shared_lib BUILD_DIR STAGE_ROOT WANT_ARCH
pkg_add_shared_lib() {
    local build_dir="$1" stage_root="$2" want_arch="$3"
    local so=""
    for cand in "${RTUNNEL_LIBHV_SO:-}" \
                "${build_dir:+$build_dir/lib/libhv.so}" \
                "$ROOT/build/lib/libhv.so"; do
        if [ -n "$cand" ] && [ -f "$cand" ]; then so="$cand"; break; fi
    done
    if [ -z "$so" ]; then
        echo "缺少 libhv.so（dynamic 链接需要共享构建产物 lib/libhv.so）" >&2
        exit 1
    fi
    pkg_check_arch "$want_arch" "$so" "dynamic 构建需要目标架构的 libhv.so"
    mkdir -p "$stage_root/lib"
    cp "$so" "$stage_root/lib/libhv.so"
    chmod 0755 "$stage_root/lib/libhv.so"
    pkg_strip_lib "$stage_root/lib/libhv.so"
}

# 共享库去符号：用 --strip-unneeded，避免误删动态符号表
pkg_strip_lib() {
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
    "$tool" --strip-unneeded "$f" 2>/dev/null || {
        echo "  警告: $tool 处理不了 $(basename "$f")（架构不符？），保留符号；可设 RTUNNEL_STRIP=<cross>strip" >&2
    }
    return 0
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
