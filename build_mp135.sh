#!/bin/bash
# 兼容入口：ARM 交叉编译 + 打包已并入 rtunnel/deploy/build.sh。
# 新流程统一用：
#   ./rtunnel/deploy/build.sh --arch armv7l --build-type release --link static
# 本脚本保留为 armv7l / release / static 的快捷方式。
set -e
cd "$(dirname "$0")"

if [ ! -f rtunnel/shared/web/cm-editor.bundle.js ] && command -v npm >/dev/null 2>&1; then
    (cd rtunnel/relay/admin/web && npm run build:editor)
fi

exec bash rtunnel/deploy/build.sh \
    --component all --arch armv7l --build-type release --link static "$@"
