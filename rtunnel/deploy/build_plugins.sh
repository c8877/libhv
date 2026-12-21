#!/bin/bash
# 插件的统一构建入口：编译 → 校验 → strip → 暂存成可发布的目录。
#
#   ./rtunnel/deploy/build_plugins.sh [--arch x86_64|armv7l] [--build-dir DIR]
#                                     [--out DIR] [--no-strip] [--quiet]
#
# 产物（默认 build/deploy/plugins-<arch>/）：
#   plugins/<id>/lib<id>.so   strip --strip-all 后的插件
#   plugins/<id>/plugin.json  版本与元数据（源码树原样）
#   plugins/<id>/README.md    说明文档
#   manifest.json             id/版本/架构/大小/sha256，发布与审计用它核对
#
# 规范要点（见 docs/design/plugin-dev.md §8）：
#   * 优化级别由 CMake 统一固定为 -Os（非 Debug），不跟宿主 CMAKE_BUILD_TYPE 走；
#   * 发布/进包的一律是 strip 过的文件，构建树保留符号供 UI 用例与回溯；
#   * 每个 .so 必须只导出 rt_plugin_{entry,invoke,free}，且不依赖 libhv.so；
#   * 架构由 --arch 决定，交叉构建用 build_mp135，宿主用 build_static。
#
# 发布：本脚本只负责产物，上传/入库/批量部署仍是
#   ./rtunnel/deploy/publish.sh --component plugin --arch <arch>
#   ./rtunnel/deploy/publish_plugins.sh --build-dir <out> --arch <arch> [--deploy ...]
# 统一构建入口 ./rtunnel/deploy/build.sh --component plugin --arch <arch> 会配置构建目录、
# 调本脚本并输出同一位置；agent 打包也会自动收集这里。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/rtunnel/deploy/lib/package_common.sh"
SRC="$ROOT/rtunnel/agent/plugins"
ARCH="${RTUNNEL_ARCH:-$(uname -m)}"
BUILD=""
OUT=""
STRIP_BIN="${RTUNNEL_STRIP:-}"
DO_STRIP=1
QUIET=0

while [ $# -gt 0 ]; do
    case "$1" in
        --arch) ARCH=$2; shift 2 ;;
        --build-dir) BUILD=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --no-strip) DO_STRIP=0; shift ;;
        --quiet) QUIET=1; shift ;;
        -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 2 ;;
    esac
done

# 架构名走 pkg_norm_arch（与打包脚本同一份映射），只在这里决定构建目录与 strip 工具。
ARCH=$(pkg_norm_arch "$ARCH")
case "$ARCH" in
    x86_64) BUILD="${BUILD:-$ROOT/build_static}"
            [ -n "$STRIP_BIN" ] || STRIP_BIN=strip ;;
    armv7l) BUILD="${BUILD:-$ROOT/build_mp135}"
            [ -n "$STRIP_BIN" ] || STRIP_BIN=arm-linux-gnueabi-strip ;;
    *) echo "架构只支持 x86_64 / armv7l（当前 $ARCH）" >&2; exit 2 ;;
esac
BUILD="${BUILD%/}"
OUT="${OUT:-$ROOT/build/deploy/plugins-$ARCH}"

[ -f "$BUILD/CMakeCache.txt" ] || {
    echo "构建目录还没配置: $BUILD" >&2
    echo "  x86_64: cmake -S $ROOT -B $BUILD -DBUILD_SHARED=OFF -DRTUNNEL_ADMIN_WEB=ON" >&2
    echo "  armv7l: ./build_mp135.sh（会一并配置 build_mp135）" >&2
    exit 3
}
[ -d "$SRC" ] || { echo "找不到插件源码目录: $SRC" >&2; exit 3; }
command -v "$STRIP_BIN" >/dev/null 2>&1 || {
    echo "找不到 strip 工具: $STRIP_BIN（交叉构建先 . /opt/mp135/local/stm32mp135.env）" >&2
    exit 3
}

IDS=()
for d in "$SRC"/*/; do
    id="$(basename "$d")"
    [ -f "$SRC/$id/plugin.json" ] || continue
    IDS+=("$id")
done
[ ${#IDS[@]} -gt 0 ] || { echo "没有可构建的插件" >&2; exit 4; }

[ "$QUIET" = 1 ] || echo "构建 ${#IDS[@]} 个插件：$BUILD ($ARCH)"
# 插件 target 由 CMake 的 rtunnel_add_plugin() 统一登记，聚合目标 rtunnel-plugins
# 包含全部插件；不要再在这里拼 target 名清单（新增插件只需加一次函数调用）。
cmake --build "$BUILD" -j"$(nproc 2>/dev/null || echo 4)" --target rtunnel-plugins >/dev/null

mkdir -p "$OUT/plugins"
find "$OUT/plugins" -mindepth 1 -depth -delete 2>/dev/null || true

verify_one() {  # $1=id $2=so
    local id=$1 so=$2 got
    got=$(pkg_elf_arch "$so")
    [ "$got" = "unknown" ] && { echo "$id: 不是 ELF 文件（或读不出 e_machine）" >&2; return 1; }
    [ "$got" = "$ARCH" ] || { echo "$id: 架构是 $got，与 --arch $ARCH 不符" >&2; return 1; }

    if [ "$DO_STRIP" = 1 ] && LC_ALL=C readelf -S "$so" 2>/dev/null | grep -q '\.symtab'; then
        echo "$id: 仍有 .symtab，strip 失败" >&2
        return 1
    fi

    local syms
    syms=$(LC_ALL=C readelf --dyn-syms -W "$so" | awk '$5=="GLOBAL" && $7!="UND" {print $8}')
    for need in rt_plugin_entry rt_plugin_invoke rt_plugin_free; do
        echo "$syms" | grep -qx "$need" || { echo "$id: 缺少导出符号 $need" >&2; return 1; }
    done
    local extra
    extra=$(echo "$syms" | grep -v '^rt_plugin_' || true)
    [ -z "$extra" ] || { echo "$id: 多导出符号（应只留 rt_plugin_*）：$(echo "$extra" | tr '\n' ' ')" >&2; return 1; }

    if LC_ALL=C readelf -dW "$so" | grep -q 'libhv\.so'; then
        echo "$id: 依赖 libhv.so，设备上没有这个库" >&2
        return 1
    fi
    return 0
}

n=0
fail=0
rows=()
for id in "${IDS[@]}"; do
    so="$BUILD/plugins/$id/lib$id.so"
    [ -f "$so" ] || { echo "$id: 缺少构建产物 $so" >&2; fail=$((fail + 1)); continue; }
    mkdir -p "$OUT/plugins/$id"
    cp "$so" "$OUT/plugins/$id/"
    if [ "$DO_STRIP" = 1 ]; then
        "$STRIP_BIN" --strip-all "$OUT/plugins/$id/lib$id.so"
    fi
    if ! verify_one "$id" "$OUT/plugins/$id/lib$id.so"; then
        fail=$((fail + 1))
        continue
    fi
    cp "$SRC/$id/plugin.json" "$OUT/plugins/$id/"
    [ -f "$SRC/$id/README.md" ] && cp "$SRC/$id/README.md" "$OUT/plugins/$id/"
    size=$(stat -c %s "$OUT/plugins/$id/lib$id.so")
    sha=$(sha256sum "$OUT/plugins/$id/lib$id.so" | awk '{print $1}')
    ver=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("version",""))' "$SRC/$id/plugin.json")
    rows+=("$id|$ver|$size|$sha")
    n=$((n + 1))
    [ "$QUIET" = 1 ] || printf '  %-16s %-8s %8s B\n' "$id" "$ver" "$size"
done

python3 - "$OUT/manifest.json" "$ARCH" "$n" "${rows[@]}" <<'PY'
import json, sys, time
path, arch, n, *rows = sys.argv[1:]
items = []
for r in rows:
    pid, ver, size, sha = r.split("|")
    items.append({"id": pid, "version": ver, "arch": arch,
                  "size": int(size), "sha256": sha, "file": f"plugins/{pid}/lib{pid}.so"})
json.dump({"arch": arch, "count": int(n), "built_at": int(time.time()), "plugins": items},
          open(path, "w"), ensure_ascii=False, indent=2)
open(path, "a").write("\n")
PY

[ "$fail" = 0 ] || { echo "有 $fail 个插件没通过校验" >&2; exit 5; }
echo "产物: $OUT（$n 个插件，已 strip 并校验）"
[ "$QUIET" = 1 ] || cat <<EOF
发布/入库/批量部署：
  RT=https://<relay>:9443 ATK_FILE=<令牌文件> ./rtunnel/deploy/publish_plugins.sh \\
     --build-dir $OUT --arch $ARCH [--ids <id,...>] [--deploy <devid,...>] --insecure
EOF
