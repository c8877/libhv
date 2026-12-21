#!/bin/sh
# 三个 install.sh（agent / relay / client）共用的安装原语。
#
# 只放与组件无关的部分；unit、路径、权限、插件等仍由各自脚本处理。
# 由三个 install.sh 以 `. "$(dirname "$0")/install_common.sh"` 方式引入，
# 打包时随包复制到包根目录，安装后复制到 $PREFIX 下（供 --status/--rollback 用）。
#
# 退出码约定（与 install.sh 保持一致）：
#   0 成功 / 4 无可回滚版本或缺文件 / 5 包校验失败 / 6 版本降级且未加 --force

# manifest.json 里的字符串字段（不依赖 jq，只取需要的字段）
inst_manifest_field() {  # pkg_dir key
    [ -f "$1/manifest.json" ] || return 0
    sed -n 's/.*"'"$2"'"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$1/manifest.json" | head -1
}

# 包内文件校验。默认缺少 SHA256SUMS 视为通过（老包），INST_SUMS_REQUIRED=1 时失败。
inst_verify_sums() {  # pkg_dir
    if [ -f "$1/SHA256SUMS" ]; then
        ( cd "$1" && sha256sum -c SHA256SUMS >/dev/null ) || return 5
        return 0
    fi
    if [ "${INST_SUMS_REQUIRED:-0}" = 1 ]; then return 5; fi
    return 0
}

# 软链当前指向的文件名（没装时为空）
inst_current_target() {  # link_path
    readlink "$1" 2>/dev/null || true
}

# 从版本化文件名解析版本号：inst_version_of rtunnel-relay-1.6.10 rtunnel-relay
# agent 包名/目录名多一段 variant（rtunnel-agent-web-<arch>-<build>[-dynamic]-<ver>），由调用方拼前缀。
inst_version_of() {  # basename prefix
    case "$1" in
        "$2"-*) echo "${1#"$2"-}" ;;
        *) echo "" ;;
    esac
}

# 拒绝降级：当前版本比目标高时返回 6（force=1 时放行）。
inst_refuse_downgrade() {  # cur_ver new_ver force
    [ "$3" = 1 ] && return 0
    [ -n "$1" ] || return 0
    [ "$1" = "$2" ] && return 0
    lower=$(printf '%s\n%s\n' "$1" "$2" | sort -V | head -1)
    if [ "$lower" = "$2" ]; then
        echo "拒绝降级: 当前 $1 -> 目标 $2（加 --force 可覆盖）" >&2
        return 6
    fi
    return 0
}

# 原子切换软链：mv 覆盖 symlink 走 rename，不存在空窗期。
inst_switch_link() {  # bin_dir link_name target
    tmp="$1/.$2.$$"
    rm -f "$tmp"
    ln -s "$3" "$tmp" && mv -f "$tmp" "$1/$2"
}

# 回滚到 state/previous 记录的目标。previous 第一列是版本化文件名。
inst_rollback() {  # bin_dir link_name previous_file
    prev=$(cut -f1 "$3" 2>/dev/null || true)
    if [ -z "$prev" ] || [ ! -f "$1/$prev" ]; then
        echo "回滚目标不存在: ${prev:-无}" >&2
        return 4
    fi
    inst_switch_link "$1" "$2" "$prev" || return 4
    echo "已切换到 $prev"
    return 0
}

# 动态链接包随包带 lib/libhv.so，安装到 <prefix>/lib/（可执行文件 RPATH=$ORIGIN/../lib）。
# 静态包没有 lib/ 目录，调用是空操作；旧 prefix 残留的 libhv.so 对静态二进制无影响。
inst_install_lib() {  # pkg_dir prefix
    [ -f "$1/lib/libhv.so" ] || return 0
    mkdir -p "$2/lib" || return 0
    tmp="$2/lib/.libhv.so.tmp.$$"
    if cp "$1/lib/libhv.so" "$tmp" && chmod 0755 "$tmp" && mv -f "$tmp" "$2/lib/libhv.so"; then
        return 0
    fi
    rm -f "$tmp"
    return 1
}

# 只保留当前与上一个：其余同名版本化文件删除。
# extra 参数是“不是版本化二进制、不能删”的名字（如 rtunnel-client-web）。
inst_prune() {  # bin_dir glob keep1 keep2 [protected...]
    bin_dir=$1 glob=$2 keep1=$3 keep2=$4
    shift 4
    for f in "$bin_dir"/$glob; do
        [ -f "$f" ] || continue
        b=${f##*/}
        case "$b" in .*) continue ;; esac
        [ "$b" = "$keep1" ] && continue
        [ -n "$keep2" ] && [ "$b" = "$keep2" ] && continue
        protected=0
        for n in "$@"; do
            [ "$b" = "$n" ] && protected=1 && break
        done
        [ "$protected" = 1 ] && continue
        rm -f "$f"
    done
    return 0
}
