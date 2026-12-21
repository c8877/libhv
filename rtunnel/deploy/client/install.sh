#!/bin/sh
# rtunnel-client 安装/升级脚本（部署包内唯一入口）。
#
# 客户端没有必须常驻的服务：装完只是把二进制放到 /opt/rtunnel/client，
# 并在 /usr/local/bin 下建软链。需要常驻 SOCKS 时再装可选的 unit。
#
#   sudo sh install.sh                      # 在解压目录里，零参数
#   install.sh --pkg-dir DIR [--prefix P] [--bin-dir D] [--start|--restart] [--no-units]
#   install.sh --rollback [--prefix P]
#   install.sh --status   [--prefix P]
#
# 退出码: 0 成功, 2 参数错误, 3 权限不足, 4 无可回滚版本/缺文件,
#         5 包校验失败, 6 版本降级且未加 --force
set -eu

# 公共安装原语（随包分发）：包目录里取，缺了再退到已安装的 prefix，供 --status/--rollback 用。
_inst_dir=$(cd "$(dirname "$0")" 2>/dev/null && pwd) || _inst_dir=
if [ -n "$_inst_dir" ] && [ -f "$_inst_dir/install_common.sh" ]; then
    . "$_inst_dir/install_common.sh"
elif [ -f /opt/rtunnel/client/install_common.sh ]; then
    . /opt/rtunnel/client/install_common.sh
else
    echo "缺少 install_common.sh：请用包目录里的 install.sh（不要单独拷贝脚本）" >&2
    exit 2
fi

PREFIX=${RTUNNEL_CLIENT_PREFIX:-/opt/rtunnel/client}
BIN_DIR=${RTUNNEL_CLIENT_BIN_DIR:-/usr/local/bin}
CONF_DIR=${RTUNNEL_CONF_DIR:-}
CONF=client.env
UNIT=rtunnel-client-socks.service

PKG_DIR=
ACTION=install
START=0
RESTART=0
UNITS=1
FORCE=0
[ "${RTUNNEL_INSTALL_NO_UNITS:-0}" = "1" ] && UNITS=0

usage() {
    cat <<'EOF'
用法（在解压出来的安装包目录里直接执行即可，不需要任何参数）:
  sudo sh install.sh
  sudo sh install.sh --prefix DIR [--bin-dir D] [--no-units] [--force]
  sudo sh install.sh --rollback [--prefix P]
  sudo sh install.sh --status   [--prefix P]

默认行为:
  包目录  取 install.sh 所在目录（有 manifest.json 即可），不用 --pkg-dir
  版本    取 manifest.json 的 version；架构校验也用它

--start/--restart  安装后启用并启动可选 SOCKS 服务（未装 unit 时忽略）
--no-units         只装二进制/配置，不碰 systemd（测试/容器用）
--bin-dir          软链目录，默认 /usr/local/bin（无写权限时自动跳过）
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --pkg-dir) PKG_DIR=$2; shift 2 ;;
        --prefix) PREFIX=$2; shift 2 ;;
        --bin-dir) BIN_DIR=$2; shift 2 ;;
        --start) START=1; shift ;;
        --restart) RESTART=1; shift ;;
        --no-units) UNITS=0; shift ;;
        --force) FORCE=1; shift ;;
        --rollback) ACTION=rollback; shift ;;
        --status) ACTION=status; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage >&2; exit 2 ;;
    esac
done

BIN=$PREFIX/bin
STATE=$PREFIX/state

# 临时前缀（测试/容器）默认把配置放在 prefix 下
if [ "$PREFIX" = "/opt/rtunnel/client" ]; then
    [ -n "$CONF_DIR" ] || CONF_DIR=/etc/rtunnel
else
    [ -n "$CONF_DIR" ] || CONF_DIR=$PREFIX/etc
fi

if [ "$(id -u)" != 0 ] && [ "$PREFIX" = "/opt/rtunnel/client" ]; then
    echo "需要 root 安装到 $PREFIX" >&2
    exit 3
fi

show_status() {
    cur=$(inst_current_target "$BIN/rtunnel-client")
    echo "prefix:   $PREFIX"
    echo "current:  ${cur:-未安装}"
    if [ -f "$STATE/previous" ]; then
        echo "previous: $(cut -f1 "$STATE/previous")"
    fi
    if [ -L "$BIN_DIR/rtunnel-client" ]; then
        echo "link:     $BIN_DIR/rtunnel-client -> $(readlink "$BIN_DIR/rtunnel-client")"
    fi
}

if [ "$ACTION" = status ]; then
    show_status
    exit 0
fi

if [ "$ACTION" = rollback ]; then
    inst_rollback "$BIN" rtunnel-client "$STATE/previous" || exit 4
    exit 0
fi

# ---------------------------------------------------------------- 包自定位
# `sudo sh install.sh`（在解压目录里）不要求任何参数：包目录取脚本所在目录，
# 版本/架构取 manifest.json。部署作业与 rt-bootstrap 仍显式传 --pkg-dir，行为不变。
if [ -z "$PKG_DIR" ]; then
    script_dir=$(cd "$(dirname "$0")" 2>/dev/null && pwd) || script_dir=
    if [ -n "$script_dir" ] && [ -f "$script_dir/manifest.json" ] && [ -f "$script_dir/bin/rtunnel-client" ]; then
        PKG_DIR=$script_dir
    elif [ -f "$PWD/manifest.json" ] && [ -f "$PWD/bin/rtunnel-client" ]; then
        PKG_DIR=$PWD
    fi
fi
[ -n "$PKG_DIR" ] || {
    echo "这里没有安装包（缺少 manifest.json 与 bin/rtunnel-client）。" >&2
    if [ -f "$BIN/rtunnel-client" ]; then
        echo "当前安装状态:" >&2
        show_status >&2
    fi
    echo "  · 首次安装：把发布包解压后，进包目录执行 sudo sh install.sh" >&2
    echo "  · 已安装的机器升级：$PREFIX/rt-bootstrap.sh --component client --version latest" >&2
    echo "  · 只看当前版本：sudo sh install.sh --status" >&2
    exit 2
}

[ -f "$PKG_DIR/manifest.json" ] || { echo "包内缺少 manifest.json" >&2; exit 4; }
[ -f "$PKG_DIR/bin/rtunnel-client" ] || { echo "包内缺少 bin/rtunnel-client" >&2; exit 4; }
[ -f "$PKG_DIR/install.sh" ] || { echo "包内缺少 install.sh" >&2; exit 4; }

M_NAME=$(inst_manifest_field "$PKG_DIR" name)
M_VERSION=$(inst_manifest_field "$PKG_DIR" version)
M_ARCH=$(inst_manifest_field "$PKG_DIR" arch)
[ "$M_NAME" = "rtunnel-client" ] || { echo "manifest name 不是 rtunnel-client: $M_NAME" >&2; exit 5; }
[ -n "$M_VERSION" ] && [ -n "$M_ARCH" ] || { echo "manifest 缺少 version/arch" >&2; exit 5; }

HOST_ARCH=$(uname -m)
if [ "${RTUNNEL_IGNORE_ARCH:-0}" != 1 ] && [ "$M_ARCH" != "$HOST_ARCH" ]; then
    echo "架构不匹配: 包 $M_ARCH，本机 $HOST_ARCH" >&2
    exit 5
fi

inst_verify_sums "$PKG_DIR" || {
    echo "包内文件 sha256 校验失败" >&2
    exit 5
}

chmod 0755 "$PKG_DIR/bin/rtunnel-client"
got=$("$PKG_DIR/bin/rtunnel-client" --version 2>/dev/null | tr -d '\r\n' || true)
[ "$got" = "$M_VERSION" ] || { echo "版本自检失败: 期望 $M_VERSION，实际 ${got:-无法执行}" >&2; exit 5; }

CUR_TARGET=$(inst_current_target "$BIN/rtunnel-client")
CUR_TARGET=${CUR_TARGET##*/}
CUR_VER=$(inst_version_of "$CUR_TARGET" rtunnel-client)
inst_refuse_downgrade "$CUR_VER" "$M_VERSION" "$FORCE" || exit 6

mkdir -p "$BIN" "$STATE" "$PREFIX/service" "$CONF_DIR"
inst_install_lib "$PKG_DIR" "$PREFIX" || { echo "安装 libhv.so 失败" >&2; exit 4; }

NEW_TARGET=rtunnel-client-$M_VERSION
tmp=$BIN/.$NEW_TARGET.tmp.$$
cp "$PKG_DIR/bin/rtunnel-client" "$tmp"
chmod 0755 "$tmp"
mv -f "$tmp" "$BIN/$NEW_TARGET"

cp "$PKG_DIR/install.sh" "$PREFIX/install.sh"
chmod 0755 "$PREFIX/install.sh"
cp "$PKG_DIR/install_common.sh" "$PREFIX/install_common.sh"
chmod 0644 "$PREFIX/install_common.sh"
# 一键 Web 控制台启动脚本：不属于版本化二进制，随包更新覆盖
if [ -f "$PKG_DIR/bin/rtunnel-client-web" ]; then
    cp "$PKG_DIR/bin/rtunnel-client-web" "$BIN/rtunnel-client-web"
    chmod 0755 "$BIN/rtunnel-client-web"
fi
# 自举脚本副本：设备上可继续用同一个脚本升级其它组件
if [ -f "$PKG_DIR/bin/rt-bootstrap.sh" ]; then
    cp "$PKG_DIR/bin/rt-bootstrap.sh" "$PREFIX/rt-bootstrap.sh"
    chmod 0755 "$PREFIX/rt-bootstrap.sh"
fi

if [ ! -f "$CONF_DIR/$CONF" ]; then
    if [ -f "$PKG_DIR/etc/client.args.example" ]; then
        cp "$PKG_DIR/etc/client.args.example" "$CONF_DIR/$CONF"
    else
        printf 'RT="https://127.0.0.1:9443"\nATK_FILE="/etc/rtunnel/atk"\n' > "$CONF_DIR/$CONF"
    fi
    chmod 0600 "$CONF_DIR/$CONF"
    echo "配置已安装: $CONF_DIR/$CONF"
fi

# 可选 SOCKS unit：包内带了才安装；--start/--restart 时启用
if [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    if [ -f "$PKG_DIR/service/$UNIT" ]; then
        sed -e "s|@PREFIX@|$PREFIX|g" "$PKG_DIR/service/$UNIT" > "$PREFIX/service/$UNIT"
        if ! cmp -s "$PREFIX/service/$UNIT" "/etc/systemd/system/$UNIT"; then
            cp "$PREFIX/service/$UNIT" "/etc/systemd/system/$UNIT"
            systemctl daemon-reload >/dev/null 2>&1 || true
        fi
        if [ "$START" = 1 ] || [ "$RESTART" = 1 ]; then
            systemctl enable "$UNIT" >/dev/null 2>&1 || true
            systemctl restart "$UNIT" || true
        fi
    fi
fi

if [ -n "$CUR_TARGET" ] && [ "$CUR_TARGET" != "$NEW_TARGET" ]; then
    printf '%s\t%s\n' "$CUR_TARGET" "$UNIT" > "$STATE/previous"
else
    rm -f "$STATE/previous"
fi

inst_switch_link "$BIN" rtunnel-client "$NEW_TARGET"

# /usr/local/bin 软链：目录不可写时只提示，不影响安装
if [ -n "$BIN_DIR" ] && [ -d "$BIN_DIR" ] && [ -w "$BIN_DIR" ]; then
    inst_switch_link "$BIN_DIR" rtunnel-client "$BIN/rtunnel-client" || rm -f "$BIN_DIR/.rtunnel-client.$$"
    if [ -x "$BIN/rtunnel-client-web" ]; then
        inst_switch_link "$BIN_DIR" rtunnel-client-web "$BIN/rtunnel-client-web" || rm -f "$BIN_DIR/.rtunnel-client-web.$$"
    fi
fi

keep2=$(cut -f1 "$STATE/previous" 2>/dev/null || true)
inst_prune "$BIN" "rtunnel-client-*" "$NEW_TARGET" "$keep2" rtunnel-client-web

echo "INSTALLED=$BIN/$NEW_TARGET"
