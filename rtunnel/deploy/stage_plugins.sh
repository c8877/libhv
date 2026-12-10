#!/bin/bash
# 把构建出来的插件收集成部署目录：<out>/<id>/{lib<id>.so,plugin.json,README.md}
#
#   stage_plugins.sh <build-dir> <out-dir>
#
# 插件元数据（plugin.json / README.md）以源码树 rtunnel/agent/plugins/<id> 为准，
# 二进制取 <build-dir>/plugins/<id>/lib<id>.so，避免把说明文档也塞进 CMake。
# 输出目录会被整体重建，上一次构建留下、这一次已删除的插件不会残留到包里。
set -e
BUILD="$1"
OUT="$2"
[ -n "$BUILD" ] && [ -n "$OUT" ] || { echo "用法: stage_plugins.sh <build-dir> <out-dir>" >&2; exit 2; }

SRC="$(cd "$(dirname "$0")/../agent/plugins" && pwd)"
[ -d "$SRC" ] || { echo "找不到插件源码目录: $SRC" >&2; exit 3; }

mkdir -p "$OUT"
find "$OUT" -mindepth 1 -depth -delete 2>/dev/null || true

n=0
for d in "$SRC"/*/; do
    id="$(basename "$d")"
    [ -f "$SRC/$id/plugin.json" ] || continue
    [ -f "$BUILD/plugins/$id/lib$id.so" ] || {
        echo "缺少构建产物: $BUILD/plugins/$id/lib$id.so" >&2
        exit 4
    }
    mkdir -p "$OUT/$id"
    cp "$BUILD/plugins/$id/lib$id.so" "$OUT/$id/"
    cp "$SRC/$id/plugin.json" "$OUT/$id/"
    [ -f "$SRC/$id/README.md" ] && cp "$SRC/$id/README.md" "$OUT/$id/"
    n=$((n + 1))
done

[ "$n" -gt 0 ] || { echo "没有可打包的插件" >&2; exit 5; }
echo "staged $n plugins -> $OUT"
