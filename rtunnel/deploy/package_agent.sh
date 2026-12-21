#!/bin/bash
# 兼容入口：agent 打包已并入统一入口 build_packages.sh。
# 新流程请用：
#   ./rtunnel/deploy/build.sh --component agent --arch <arch> --build-type <debug|release> --link <static|dynamic>
# 或对已有产物：
#   ./rtunnel/deploy/build_packages.sh --component agent ...
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VER=""
while [ $# -gt 0 ]; do
    case "$1" in
        -h|--help)
            echo "用法: $0 [VERSION]  （环境变量与 build_packages.sh 相同）"
            echo "  RTUNNEL_ARCH / RTUNNEL_BUILD_TYPE / RTUNNEL_LINK / RTUNNEL_PKG_AGENT / RTUNNEL_PKG_AGENT_WEB / RTUNNEL_PKG_HELPER / RTUNNEL_PKG_PLUGINS / RTUNNEL_PKG_CLIENT"
            exit 0 ;;
        *) VER=$1; shift ;;
    esac
done

args=(--component agent
      --arch "${RTUNNEL_ARCH:-$(uname -m)}"
      --build-type "${RTUNNEL_BUILD_TYPE:-release}"
      --link "${RTUNNEL_LINK:-static}")
if [ -n "${RTUNNEL_DEPLOY_DIR:-}" ]; then
    args+=(--out "$RTUNNEL_DEPLOY_DIR/packages")
fi
[ -n "$VER" ] && args+=("$VER")
exec bash "$ROOT/rtunnel/deploy/build_packages.sh" "${args[@]}"
