#!/bin/bash
# 交叉编译 STM32MP135 的 rtunnel-agent（带/不带本地 Web 两个变体）
#   不带 Web -> build/deploy/agent/bin/rtunnel-agent
#   带 Web   -> build/deploy/agent-web/bin/rtunnel-agent
set -e
cd "$(dirname "$0")"
. /opt/mp135/local/stm32mp135.env

# CodeMirror 编辑器组件（本地页从 /assets/cm-editor.js 加载，需内嵌进二进制）
if command -v npm >/dev/null 2>&1; then
    (cd rtunnel/relay/admin/web && npm run build:editor)
else
    echo "error: 需要 npm 构建 cm-editor.bundle.js（本地页编辑功能依赖它）" >&2
    exit 1
fi

cmake -S . -B build_mp135 \
    -DCMAKE_TOOLCHAIN_FILE=cmake/mp135.toolchain.cmake \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DBUILD_SHARED=OFF -DBUILD_STATIC=ON \
    -DBUILD_EXAMPLES=OFF -DBUILD_UNITTEST=OFF \
    -DWITH_OPENSSL=ON -DWITH_HTTP=ON -DWITH_EVPP=ON \
    -DWITH_RPC=OFF -DWITH_MQTT=OFF -DWITH_KCP=OFF -DWITH_NGHTTP2=OFF \
    -DRTUNNEL_AGENT_WEB=ON -DHV_SECTION_GC=ON

# client 一起交叉编译：包里的 bin/rtunnel-client 是设备侧自举/排障用的，
# 必须是目标架构。以前这一步只换 agent，build/deploy/agent/bin/rtunnel-client
# 还留着上一次宿主构建的 x86_64 版本，打包时被塞进 ARM 包（压缩后约 300 KiB），
# 既跑不起来又把 lite 包撑到 500 KiB。
cmake --build build_mp135 -j"$(nproc)" --target rtunnel-agent rtunnel-agent-noweb rtunnel-agent-root rtunnel-client \
    rtunnel_sysop_host_plugin rtunnel_sysop_proc_plugin rtunnel_sysop_svc_plugin rtunnel_sysop_sec_plugin \
    rtunnel_sysop_net_plugin rtunnel_sysop_dev_plugin rtunnel_sysinfo_proc_plugin rtunnel_sysinfo_net_plugin \
    rtunnel_sysinfo_storage_plugin rtunnel_lan_scan_plugin rtunnel_lan_nmap_plugin

mkdir -p build/deploy/agent/bin build/deploy/agent/service \
         build/deploy/agent-web/bin build/deploy/agent-web/service
install -m 0755 build_mp135/bin/rtunnel-agent-noweb build/deploy/agent/bin/rtunnel-agent
install -m 0755 build_mp135/bin/rtunnel-agent-root  build/deploy/agent/bin/rtunnel-agent-root
install -m 0755 build_mp135/bin/rtunnel-agent       build/deploy/agent-web/bin/rtunnel-agent
"${STRIP}" --strip-all build/deploy/agent/bin/rtunnel-agent
"${STRIP}" --strip-all build/deploy/agent/bin/rtunnel-agent-root
"${STRIP}" --strip-all build/deploy/agent-web/bin/rtunnel-agent
if [ -x build_mp135/bin/rtunnel-client ]; then
    install -m 0755 build_mp135/bin/rtunnel-client build/deploy/agent/bin/rtunnel-client
    "${STRIP}" --strip-all build/deploy/agent/bin/rtunnel-client
else
    echo "warning: 没有 build_mp135/bin/rtunnel-client，包里不带 client" >&2
    rm -f build/deploy/agent/bin/rtunnel-client
fi
# 插件：源码树里的 plugin.json/README.md 与交叉产物一起收集，两份变体共用
bash rtunnel/deploy/stage_plugins.sh build_mp135 build/deploy/agent/plugins
bash rtunnel/deploy/stage_plugins.sh build_mp135 build/deploy/agent-web/plugins
while IFS= read -r so; do
    "${STRIP}" --strip-all "$so"
done < <(find build/deploy/agent/plugins build/deploy/agent-web/plugins -type f -name 'lib*.so')
install -m 0644 rtunnel/deploy/agent/rtunnel-agent.service     build/deploy/agent/service/rtunnel-agent.service
install -m 0644 rtunnel/deploy/agent/rtunnel-agent.service     build/deploy/agent-web/service/rtunnel-agent.service
file build/deploy/agent/bin/rtunnel-agent build/deploy/agent-web/bin/rtunnel-agent \
     build/deploy/agent/bin/rtunnel-client

# 两份可拷贝部署包：rtunnel-agent-lite-<ver>.tar.gz / rtunnel-agent-web-<ver>.tar.gz
# 架构必须显式给，否则包名会按宿主写成 x86_64，实际装的却是 ARM 二进制；
# ARM 二进制在本机跑不起来（宿主没有 /lib/ld-linux-armhf.so.3），
# 用 qemu + 编译器 sysroot 跑 --version 做版本自检。
SYSROOT="$("${CC}" -print-sysroot)"
RTUNNEL_ARCH="${RTUNNEL_ARCH:-armv7l}" \
RTUNNEL_PKG_RUNNER="${RTUNNEL_PKG_RUNNER:-qemu-arm-static -L $SYSROOT}" \
    bash rtunnel/deploy/package_agent.sh
