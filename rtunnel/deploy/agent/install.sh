#!/bin/sh
# rtunnel-agent 安装/升级脚本。
# root 安装会停止旧 helper 并更新独立可执行文件；OTA 不修改 unit/helper，
# ACK 后主进程退出并由 systemd Restart=always 拉起，手工安装用 --start。
#
#   install.sh --pkg-dir DIR --variant lite|web --version VER [--prefix DIR]
#   install.sh --rollback [--prefix DIR]
#   install.sh --status [--prefix DIR]
set -eu

# 公共安装原语（随包分发）：包目录里取，缺了再退到已安装的 prefix，供 --status/--rollback 用。
_inst_dir=$(cd "$(dirname "$0")" 2>/dev/null && pwd) || _inst_dir=
if [ -n "$_inst_dir" ] && [ -f "$_inst_dir/install_common.sh" ]; then
    . "$_inst_dir/install_common.sh"
elif [ -f /opt/rtunnel/agent/install_common.sh ]; then
    . /opt/rtunnel/agent/install_common.sh
else
    echo "缺少 install_common.sh：请用包目录里的 install.sh（不要单独拷贝脚本）" >&2
    exit 2
fi

# 精简系统的非登录 shell（ssh 执行命令、systemd 拉起）PATH 往往只有 /usr/bin:/bin，
# 而 useradd/setcap 在 /usr/sbin 下。不补 PATH 时这些调用直接 127，被 `|| true` 吞掉，
# 最后 unit 里的 User= 指向不存在的账号：systemd 报 217/USER，部署侧只看到「设备没上线」
# （2026-12-05 enplus-yf13x-emmc 上就是这样，useradd 在 /usr/sbin，PATH 里没有）。
PATH="$PATH:/usr/local/sbin:/usr/sbin:/sbin"
export PATH

# 设备上的 umask 不一定是 022：部分厂商镜像 / 登录 shell 是 002，mkdir 会建出 0775，
# 后面的 root 目录检查（组可写就拒绝）就会把脚本自己刚建的目录判成不安全，
# 而且目录留在机器上，之后每次重试都在预检阶段失败（2026-12-08 enplus 新板就是）。
# 这里统一收窄，创建出来的文件/目录默认 0644/0755。
umask 022

PREFIX=/opt/rtunnel/agent
CONF_DIR=${RTUNNEL_CONF_DIR:-/opt/data/etc}
CONF=rtunnel-agent.json
UNIT=rtunnel-agent.service
ROOT_UNIT=rtunnel-agent-root.service
ROOT_BIN=/opt/rtunnel/agent-root/bin/rtunnel-agent-root

PKG_DIR=
VARIANT=
VERSION=
ACTION=install
START=0
START_SET=0
UNITS=1
# 首次接入参数：不给就只装文件，等设备被管理台接入后再启动
RELAY_ARG=
DTK_ARG=
DTK_FILE_ARG=
ALLOW_ARG=
DEVID_ARG=
# 容器/临时前缀安装时可用环境变量彻底跳过 unit 操作
[ "${RTUNNEL_INSTALL_NO_UNITS:-0}" = "1" ] && UNITS=0

usage() {
    cat <<'EOF'
用法（在解压出来的安装包目录里直接执行即可，不需要任何参数）:
  sudo sh install.sh
  sudo sh install.sh --relay HOST:PORT --dtk-file FILE [--allow 22,80]   # 首次接入
  sudo sh install.sh --no-units [--prefix DIR]                          # 只装文件（测试用）
  sudo sh install.sh --rollback | --status [--prefix DIR]
  sudo sh install.sh --check [--prefix DIR] [--version VER]             # 安装验收（部署侧也调它）

默认行为:
  包目录  取 install.sh 所在目录（有 manifest.json 即可），不用 --pkg-dir
  变体    取 manifest.json 的 variant，不用 --variant
  版本    取 manifest.json 的 version，不用 --version
  启动    设备已接入（有 rtunnel-agent.args）时自动安装并启动/重启

首次接入需要 relay 地址与设备令牌（dtk），二选一:
  1) 管理台「部署 → 一键安装」生成命令，一条命令完成下载+登记+安装；
  2) 已经拿到安装包时，用 install.sh --relay ... --dtk ... 就地接入。

--start     强制安装后启动服务（OTA 不要传）
--no-units  只装二进制/配置，不碰 systemd（测试用）
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --pkg-dir) PKG_DIR=$2; shift 2 ;;
        --variant) VARIANT=$2; shift 2 ;;
        --version) VERSION=$2; shift 2 ;;
        --prefix) PREFIX=$2; shift 2 ;;
        --relay|--server) RELAY_ARG=$2; shift 2 ;;
        --dtk) DTK_ARG=$2; shift 2 ;;
        --dtk-file) DTK_FILE_ARG=$2; shift 2 ;;
        --allow) ALLOW_ARG=$2; shift 2 ;;
        --devid) DEVID_ARG=$2; shift 2 ;;
        --start) START=1; START_SET=1; shift ;;
        --no-units) UNITS=0; shift ;;
        --rollback) ACTION=rollback; shift ;;
        --status) ACTION=status; shift ;;
        --check) ACTION=check; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage >&2; exit 2 ;;
    esac
done

BIN=$PREFIX/bin
STATE=$PREFIX/state

# A/B 槽位：软链指向当前槽，新版本写入空闲槽；每个槽的版本/变体/helper_id
# 记录在 state/slot-a|b（第一行 version<TAB>variant<TAB>helper_id）。
slot_meta_field() {  # target field_no
    case "$1" in
        rtunnel-agent-a) _mf=$STATE/slot-a ;;
        rtunnel-agent-b) _mf=$STATE/slot-b ;;
        *) return 0 ;;
    esac
    [ -f "$_mf" ] || return 0
    cut -f"$2" "$_mf" 2>/dev/null | head -n 1
}

# 状态文件写入：root 装过的文件属主是 root，OTA 以运行用户执行时直接覆盖会
# Permission denied，先删旧文件再写；写完由安装流程统一交给运行用户。
state_write() {
    # $1 文件名，$2 内容（printf 格式已展开）
    rm -f "$1" 2>/dev/null || true
    printf '%s' "$2" > "$1" 2>/dev/null || echo "警告: 无法写 $1" >&2
}

# 两条 unit 固定使用 rtunnel；安装期的路径检查也按这个账号判断可写性。
RUN_USER=${RTUNNEL_AGENT_USER:-rtunnel}
[ "$RUN_USER" = rtunnel ] || { echo "unit 固定使用 rtunnel，不能设置 RTUNNEL_AGENT_USER=$RUN_USER" >&2; exit 2; }

# 特权执行路径是否可被运行用户改写。
# root 安装时优先以目标用户实测（用户尚未创建时按权限位推断）；
# 非 root OTA 的当前进程就是运行用户，直接 test -w。
path_writable_by_agent() {
    if [ "$(id -u)" != 0 ]; then
        [ -w "$1" ]
        return $?
    fi
    if id -u "$RUN_USER" >/dev/null 2>&1; then
        su -s /bin/sh "$RUN_USER" -c "test -w '$1'" >/dev/null 2>&1
        return $?
    fi
    mode=$(stat -c %a "$1" 2>/dev/null) || return 0
    [ $((0$mode & 0002)) -ne 0 ] && return 0
    [ $((0$mode & 0020)) -ne 0 ] && [ "$(stat -c %g "$1" 2>/dev/null)" != 0 ] && return 0
    return 1
}

# 由 root 管理、绝不能交给运行用户的目录：root 拥有且组/其他不可写。
root_owned_dir() {
    [ ! -L "$1" ] || return 1
    uid=$(stat -c %u "$1" 2>/dev/null) && mode=$(stat -c %a "$1" 2>/dev/null) || return 1
    [ "$uid" = 0 ] && [ $((0$mode & 0022)) -eq 0 ]
}

# 已存在的 root 目录：属主是 root 就收掉多出来的组/其他写权限再判；
# 属主不是 root（或软链）仍算不安全——那意味着别人能替换 helper。
# 旧版本脚本在 umask 002 的机器上会留下 0775 的 agent-root，必须能自愈，
# 否则每次重装都卡在同一条检查上。
ensure_root_dir() {
    [ ! -L "$1" ] && [ -d "$1" ] || return 1
    [ "$(stat -c %u "$1" 2>/dev/null)" = 0 ] || return 1
    chmod 0755 "$1" 2>/dev/null || true
    root_owned_dir "$1"
}

# 安装验收：二进制可执行、版本对得上、两条 unit 在跑且运行身份正确、helper 握手通过。
# 安装后的自检、部署作业、内嵌安装脚本都走这一份（`install.sh --check`），
# 别再在各处各写一套判据 —— 判据分叉时「装成功了没有」会有四个答案。
accept_check() {
    _av=$("$BIN/rtunnel-agent" --version 2>/dev/null | tr -d '\r\n' || true)
    if [ -z "$_av" ]; then
        echo "验收失败：$BIN/rtunnel-agent 无法执行或没有版本号" >&2
        return 7
    fi
    if [ -n "$VERSION" ] && [ "$_av" != "$VERSION" ]; then
        echo "验收失败：设备在跑 $_av，期望 $VERSION" >&2
        return 7
    fi
    if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
        systemctl is-active --quiet "$UNIT" || { echo "验收失败：$UNIT 未运行" >&2; return 7; }
        systemctl is-active --quiet "$ROOT_UNIT" || { echo "验收失败：$ROOT_UNIT 未运行" >&2; return 7; }
        [ "$(systemctl show -p User --value "$UNIT")" = "$RUN_USER" ] || {
            echo "验收失败：$UNIT 的运行用户不是 $RUN_USER" >&2
            return 7
        }
        [ "$(systemctl show -p User --value "$ROOT_UNIT")" = root ] || {
            echo "验收失败：$ROOT_UNIT 的运行用户不是 root" >&2
            return 7
        }
        if [ "$(id -u)" = 0 ] && id -u "$RUN_USER" >/dev/null 2>&1; then
            su -s /bin/sh "$RUN_USER" -c "$BIN/rtunnel-agent --check-helper" >/dev/null 2>&1 || {
                echo "验收失败：以 $RUN_USER 身份调 $BIN/rtunnel-agent --check-helper 不通过" \
                     "（root 辅助服务不可用，或与主程序不兼容）" >&2
                return 7
            }
        else
            "$BIN/rtunnel-agent" --check-helper || {
                echo "验收失败：$BIN/rtunnel-agent --check-helper 不通过" >&2
                return 7
            }
        fi
    fi
    echo "ACCEPT=ok version=$_av"
    return 0
}

# 临时前缀（测试/容器）默认把配置放在 prefix 下，正常安装仍用设备数据分区
if [ "$PREFIX" != "/opt/rtunnel/agent" ] && [ -z "${RTUNNEL_CONF_DIR:-}" ]; then
    CONF_DIR=$PREFIX/etc
fi

# 标准路径也允许运行用户自己升级（OTA 就是它以非 root 跑）。
# 真正需要 root 的只有「装 unit / 建用户 / 改配置属主」，这些在非 root 时跳过；
# 这里只拦住「目录都写不了」的情况，避免半途失败留下半套文件。
if [ "$(id -u)" != 0 ] && [ "$PREFIX" = "/opt/rtunnel/agent" ]; then
    if [ ! -d "$PREFIX" ] || [ ! -w "$PREFIX" ]; then
        echo "需要 root 或对 $PREFIX 的写权限" >&2
        exit 3
    fi
fi

if [ "$ACTION" = status ]; then
    cur=$(inst_current_target "$BIN/rtunnel-agent")
    cur=${cur##*/}
    echo "prefix:   $PREFIX"
    if [ -n "$cur" ]; then
        cur_ver=$(slot_meta_field "$cur" 1)
        cur_var=$(slot_meta_field "$cur" 2)
        if [ -z "$cur_ver" ]; then
            cur_ver=$("$BIN/rtunnel-agent" --version 2>/dev/null | tr -d '\r\n' || true)
        fi
        echo "current:  $cur${cur_ver:+ ($cur_ver${cur_var:+, $cur_var})}"
    else
        echo "current:  未安装"
    fi
    if [ -f "$STATE/previous" ]; then
        prev=$(cut -f1 "$STATE/previous")
        prev_ver=$(slot_meta_field "$prev" 1)
        echo "previous: $prev${prev_ver:+ ($prev_ver)}"
    fi
    if [ -f "$STATE/pending" ]; then
        echo "pending:  $(cat "$STATE/pending")"
    fi
    exit 0
fi

if [ "$ACTION" = check ]; then
    # 没显式给版本时用包里的 manifest：验收的语义是「设备现在跑的 == 刚装的这包」
    if [ -z "$VERSION" ] && [ -n "$PKG_DIR" ] && [ -f "$PKG_DIR/manifest.json" ]; then
        VERSION=$(inst_manifest_field "$PKG_DIR" version)
    fi
    accept_check || exit 7
    exit 0
fi

if [ "$ACTION" = rollback ]; then
    old_cur=$(inst_current_target "$BIN/rtunnel-agent")
    old_cur=${old_cur##*/}
    inst_rollback "$BIN" rtunnel-agent "$STATE/previous" || exit 4
    new_cur=$(inst_current_target "$BIN/rtunnel-agent")
    new_cur=${new_cur##*/}
    if [ -n "$old_cur" ] && [ "$old_cur" != "$new_cur" ]; then
        state_write "$STATE/previous" "$(printf '%s\t%s\n' "$old_cur" "$UNIT")"
    fi
    rm -f "$STATE/pending"
    echo "已回滚到 $(inst_current_target "$BIN/rtunnel-agent")；执行 systemctl restart $UNIT 生效"
    exit 0
fi

# ---------------------------------------------------------------- 包自定位
# `sudo sh install.sh`（在解压目录里）不再要求任何参数：包目录取脚本所在目录，
# 变体/版本取 manifest.json。参数仍然可用，部署作业（传 --pkg-dir 等）行为不变。
if [ -z "$PKG_DIR" ]; then
    script_dir=$(cd "$(dirname "$0")" 2>/dev/null && pwd) || script_dir=
    if [ -n "$script_dir" ] && [ -f "$script_dir/manifest.json" ] && [ -f "$script_dir/bin/rtunnel-agent" ]; then
        PKG_DIR=$script_dir
    elif [ -f "$PWD/manifest.json" ] && [ -f "$PWD/bin/rtunnel-agent" ]; then
        PKG_DIR=$PWD
    fi
fi
[ -n "$PKG_DIR" ] || {
    echo "找不到安装包：请在解压出来的包目录里执行 install.sh，或用 --pkg-dir 指定" >&2
    exit 2
}

if [ -z "$VARIANT" ]; then
    VARIANT=$(inst_manifest_field "$PKG_DIR" variant)
fi
[ -n "$VARIANT" ] || { echo "包内 manifest.json 没有 variant，请用 --variant 指定 lite|web" >&2; exit 2; }
case "$VARIANT" in lite|web) ;; *) echo "variant 必须是 lite 或 web" >&2; exit 2 ;; esac

# 版本可以从 manifest.json 取；OTA 会显式传 --version
if [ -z "$VERSION" ]; then
    VERSION=$(inst_manifest_field "$PKG_DIR" version)
fi
[ -n "$VERSION" ] || { echo "缺少 --version，且 manifest.json 里没有版本" >&2; exit 2; }

# A/B 槽位：写入当前软链没指向的那一槽（旧版本化实体存在时视为未占槽，写 a）
CUR_TARGET=$(inst_current_target "$BIN/rtunnel-agent")
CUR_TARGET=${CUR_TARGET##*/}
case "$CUR_TARGET" in
    rtunnel-agent-a) NEW_TARGET=rtunnel-agent-b ;;
    *) NEW_TARGET=rtunnel-agent-a ;;
esac
SRC=$PKG_DIR/bin/rtunnel-agent
[ -f "$SRC" ] || { echo "包内缺少 bin/rtunnel-agent" >&2; exit 4; }
[ -f "$PKG_DIR/etc/$CONF" ] || { echo "包内缺少 etc/$CONF" >&2; exit 4; }
[ -f "$PKG_DIR/service/$UNIT" ] || { echo "包内缺少 service/$UNIT" >&2; exit 4; }
[ -f "$PKG_DIR/bin/rtunnel-agent-root" ] || { echo "包内缺少 bin/rtunnel-agent-root" >&2; exit 4; }
[ -f "$PKG_DIR/service/$ROOT_UNIT" ] || { echo "包内缺少 service/$ROOT_UNIT" >&2; exit 4; }

chmod 0755 "$SRC" 2>/dev/null || true
got=$("$SRC" --version 2>/dev/null | tr -d '\r\n' || true)
[ "$got" = "$VERSION" ] || { echo "版本自检失败: 期望 $VERSION，实际 ${got:-无法执行}" >&2; exit 5; }
HELPER_ID=$("$SRC" --helper-id 2>/dev/null | tr -d '\r\n' || true)
ROOT_ID=$("$PKG_DIR/bin/rtunnel-agent-root" --helper-id 2>/dev/null | tr -d '\r\n' || true)
[ "${#HELPER_ID}" = 64 ] && [ "$ROOT_ID" = "$HELPER_ID" ] || {
    echo "主进程与 root helper 兼容标识不一致" >&2; exit 4;
}
# 非 root OTA 不触碰 root 可执行文件；检查必须早于任何安装写入。
if [ "$(id -u)" != 0 ] && [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] &&
   [ "$PREFIX" = /opt/rtunnel/agent ]; then
    [ "${RTUNNEL_INSTALL_NO_ROOT_HELPER:-0}" != 1 ] || {
        echo "不能在 OTA 时关闭 root 辅助服务；请通过部署页以 root 重装" >&2; exit 5;
    }
    [ ! -L "/etc/systemd/system/$ROOT_UNIT" ] &&
    cmp -s "$PKG_DIR/service/$ROOT_UNIT" "/etc/systemd/system/$ROOT_UNIT" &&
    [ "$(stat -c %u "/etc/systemd/system/$ROOT_UNIT" 2>/dev/null)" = 0 ] || {
        echo "root 辅助 unit 不匹配或路径不安全；请通过部署页以 root 重装 agent" >&2; exit 5;
    }
    # 只要求运行用户改不了这条路径，不要求 /opt 等祖先归 root：
    # 允许由管理员拥有的 /opt（如 755 admin:admin），只要 rtunnel 无写权限。
    for p in /opt /opt/rtunnel /opt/rtunnel/agent-root /opt/rtunnel/agent-root/bin /opt/rtunnel/agent-root/lib "$ROOT_BIN"; do
        [ ! -L "$p" ] && ! path_writable_by_agent "$p" || {
            echo "root 辅助程序执行路径不安全：$p；请通过部署页以 root 重装" >&2; exit 5;
        }
    done
    [ "$(stat -c %u "$ROOT_BIN" 2>/dev/null)" = 0 ] || {
        echo "root 辅助程序属主不是 root；请通过部署页以 root 重装" >&2; exit 5;
    }
    [ "$("$ROOT_BIN" --helper-id 2>/dev/null)" = "$HELPER_ID" ] || {
        echo "root 辅助程序需要升级；请通过部署页以 root 重装 agent，OTA 未切换" >&2; exit 5;
    }
    "$SRC" --check-helper || {
        echo "root 辅助服务不可用或与目标主进程不兼容；请通过部署页以 root 重装 agent" >&2; exit 5;
    }
fi

# 校验包内所有文件后再安装；安装阶段不信任单独声明的版本或兼容指纹。
# agent 包必须带校验清单（INST_SUMS_REQUIRED=1），缺清单直接拒绝。
INST_SUMS_REQUIRED=1
inst_verify_sums "$PKG_DIR" || {
    echo "包内文件 sha256 校验失败或缺少校验清单" >&2
    exit 4
}

# ---------------------------------------------------------------- 接入参数
# 设备准入只认 dtk + 指纹（见 docs/relay/deploy.md）。args 由三处之一写入：
# 管理台一键安装、部署作业、或本脚本的 --relay/--dtk（给已经拿到安装包的人用）。
# 插件目录：随包插件在 $PREFIX/plugins（只读），现场安装的版本在数据区。
# /opt/data 是 root:rtunnel 0750，必须在这里把可写目录建好并交给 rtunnel，
# 否则 agent 无法安装/切换插件（状态文件也放在这个目录里）。
DATA_ROOT=$(dirname "$CONF_DIR")
if [ -d "$DATA_ROOT" ]; then
    # $DATA_ROOT 本身是 root:rtunnel 0750，运行用户不能在里面新建目录；
    # 文件服务根与插件目录必须在这里建好并交给它，否则 relay 推包会 mkdir 失败
    # （插件批量安装报「设备未开启文件写入」，实际是文件根目录不存在）。
    install -d -m 0755 -o "$RUN_USER" -g "$RUN_USER" "$DATA_ROOT/plugins" 2>/dev/null || true
    install -d -m 0755 -o "$RUN_USER" -g "$RUN_USER" "$DATA_ROOT/files" 2>/dev/null || true
    install -d -m 0755 -o "$RUN_USER" -g "$RUN_USER" "$DATA_ROOT/files/plugins" 2>/dev/null || true
    install -d -m 0755 -o "$RUN_USER" -g "$RUN_USER" "$DATA_ROOT/files/plugins/stage" 2>/dev/null || true
    # 旧版本把每个插件每个版本的部署包都堆在 stage 根目录，升级时顺手清空；
    # 新版本按 plugins/stage/<id>/<ver>/ 存放且安装后即删，不会再堆积。
    if [ -d "$DATA_ROOT/files/plugins/stage" ]; then
        rm -rf "$DATA_ROOT/files/plugins/stage"/* 2>/dev/null || true
    fi
    install -d -m 0755 -o "$RUN_USER" -g "$RUN_USER" "$CONF_DIR/plugins" 2>/dev/null || true
fi

ARGS_FILE=${RTUNNEL_ARGS_FILE:-$CONF_DIR/rtunnel-agent.args}
TOKEN_FILE=${RTUNNEL_TOKEN_FILE:-$CONF_DIR/rtunnel-agent.token}

enrolled() {
    [ -s "$ARGS_FILE" ] || return 1
    grep -q -- '--server' "$ARGS_FILE" 2>/dev/null || return 1
    grep -q -- '--dtk-file' "$ARGS_FILE" 2>/dev/null
}

# 首次接入：就地写 args + 0600 的 dtk 文件，之后 START 自动打开。
# devid 不是必填：agent 省略 --devid 时用网卡 MAC，与一键安装取的值一致。
if [ -n "$RELAY_ARG$DTK_ARG$DTK_FILE_ARG" ]; then
    [ "$(id -u)" = 0 ] || { echo "写入接入配置需要 root" >&2; exit 3; }
    [ -n "$RELAY_ARG" ] || { echo "缺少 --relay HOST:PORT" >&2; exit 5; }
    case "$RELAY_ARG" in -*) echo "relay 地址不合法: $RELAY_ARG" >&2; exit 5 ;; esac
    [ -n "$DTK_ARG$DTK_FILE_ARG" ] || { echo "缺少设备令牌：用 --dtk 或 --dtk-file" >&2; exit 5; }

    if [ -n "$DTK_FILE_ARG" ]; then
        [ -s "$DTK_FILE_ARG" ] || { echo "dtk 文件不存在或为空: $DTK_FILE_ARG" >&2; exit 5; }
        dtk_value=$(tr -d '\r\n' < "$DTK_FILE_ARG")
    else
        dtk_value=$(printf '%s' "$DTK_ARG" | tr -d '\r\n')
    fi
    case "$dtk_value" in dtk-*) ;; *) echo "设备令牌格式不对（应以 dtk- 开头）" >&2; exit 5 ;; esac

    mkdir -p "$CONF_DIR"
    umask 077
    printf '%s\n' "$dtk_value" > "$TOKEN_FILE.tmp.$$"
    mv -f "$TOKEN_FILE.tmp.$$" "$TOKEN_FILE"
    ag="--server $RELAY_ARG --dtk-file $TOKEN_FILE"
    [ -n "$DEVID_ARG" ] && ag="--devid $DEVID_ARG $ag"
    [ -n "$ALLOW_ARG" ] && ag="$ag --allow $ALLOW_ARG"
    printf 'AGENT_ARGS="%s"\n' "$ag" > "$ARGS_FILE.tmp.$$"
    mv -f "$ARGS_FILE.tmp.$$" "$ARGS_FILE"
    umask 022
    echo "接入参数已写入: $ARGS_FILE"
fi

# 没显式给 --start：已接入的设备默认装上就启动/重启（重装后不启动等于装了个旧的）
if [ "$START_SET" = 0 ] && [ "$UNITS" = 1 ] && [ "$(id -u)" = 0 ] && [ -d /run/systemd/system ] && enrolled; then
    START=1
fi

if [ "$START" = 1 ] && [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    enrolled || {
        echo "设备还没有接入参数（$ARGS_FILE），无法启动服务。" >&2
        echo "  · 管理台「部署 → 一键安装」生成一条命令直接跑；或" >&2
        echo "  · 已拿到安装包时：sudo sh install.sh --relay HOST:PORT --dtk-file <dtk 文件>" >&2
        exit 5
    }
fi

# root 安装更新 helper 时必须带 --start：不能停止旧服务后留在未启动状态。
# 首次安装没有旧服务可停，允许不带（只装文件，等接入后由一条命令启动）。
if [ "$(id -u)" = 0 ] && [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] &&
   [ "$PREFIX" = /opt/rtunnel/agent ] && [ "$START" != 1 ] && [ -e "$BIN/rtunnel-agent" ]; then
    echo "更新已有安装必须启动服务：加 --start（部署页会自动传入）" >&2
    exit 5
fi

# 老版 root unit 从可写的主程序目录启动；安装器触碰主目录前先停止它。
# root helper 新路径必须预先检查，避免停服务后才发现目录由普通用户控制。
if [ "$(id -u)" = 0 ] && [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] &&
   [ "$PREFIX" = /opt/rtunnel/agent ]; then
    if [ "${RTUNNEL_INSTALL_NO_ROOT_HELPER:-0}" != 1 ]; then
        # 祖先目录（/opt、/opt/rtunnel）只要运行用户写不了即可，允许管理员拥有；
        # /opt/rtunnel/agent-root 及以下由本脚本创建，必须归 root 且组/其他不可写。
        for dir in /opt /opt/rtunnel; do
            [ ! -L "$dir" ] || { echo "root helper 路径含软链：$dir" >&2; exit 1; }
            [ ! -e "$dir" ] || [ -d "$dir" ] || { echo "root helper 路径不是目录：$dir" >&2; exit 1; }
            [ ! -e "$dir" ] || ! path_writable_by_agent "$dir" || {
                echo "运行用户可改写 root helper 路径：$dir" >&2; exit 1;
            }
        done
        for dir in /opt/rtunnel/agent-root /opt/rtunnel/agent-root/bin /opt/rtunnel/agent-root/lib; do
            [ ! -e "$dir" ] || ensure_root_dir "$dir" || {
                echo "root helper 目录属主/权限不安全：$dir（需要 root 拥有，且组/其他不可写）" >&2
                echo "  若属主不是 root，请先 chown -R root:root /opt/rtunnel/agent-root 后重试" >&2
                exit 1
            }
        done
        [ ! -L "$ROOT_BIN" ] || { echo "root helper 可执行文件不能是软链" >&2; exit 1; }
    fi
    # 首次安装（例如 relay 主机）没有这个 unit，stop 会报 not loaded；只在已安装时停。
    if systemctl cat "$ROOT_UNIT" >/dev/null 2>&1; then
        systemctl stop "$ROOT_UNIT" || { echo "无法停止旧 root helper" >&2; exit 1; }
    fi
fi

mkdir -p "$BIN" "$STATE" "$PREFIX/service"

OLD_TARGET=$CUR_TARGET

# 1. A/B 槽位：先写临时名再 rename，绝不覆盖正在执行的 inode
inst_install_lib "$PKG_DIR" "$PREFIX" || { echo "安装 libhv.so 失败" >&2; exit 4; }
tmp=$BIN/.$NEW_TARGET.tmp.$$
cp "$SRC" "$tmp"
chmod 0755 "$tmp"
mv -f "$tmp" "$BIN/$NEW_TARGET"

# 2. 启动计数脚本；install.sh 自己也留一份，方便设备上 --status/--rollback
cp "$PKG_DIR/bin/agent-boot-check.sh" "$BIN/agent-boot-check.sh"
chmod 0755 "$BIN/agent-boot-check.sh"
cp "$PKG_DIR/install.sh" "$PREFIX/install.sh"
chmod 0755 "$PREFIX/install.sh"
cp "$PKG_DIR/install_common.sh" "$PREFIX/install_common.sh"
chmod 0644 "$PREFIX/install_common.sh"
# 自举脚本副本：设备上可继续用同一个脚本升级其它组件
if [ -f "$PKG_DIR/bin/rt-bootstrap.sh" ]; then
    cp "$PKG_DIR/bin/rt-bootstrap.sh" "$PREFIX/rt-bootstrap.sh"
    chmod 0755 "$PREFIX/rt-bootstrap.sh"
fi
# 自举副本：设备上用它下载后续升级包（包里带了才装）
if [ -f "$PKG_DIR/bin/rtunnel-client" ]; then
    cp "$PKG_DIR/bin/rtunnel-client" "$BIN/.rtunnel-client.tmp.$$"
    chmod 0755 "$BIN/.rtunnel-client.tmp.$$"
    mv -f "$BIN/.rtunnel-client.tmp.$$" "$BIN/rtunnel-client"
fi

# 随包插件：整体替换 plugins 目录，避免升级后残留上一版已删除的插件。
# 现场安装的插件在 /opt/data/plugins（优先于这里），不受影响。
if [ -d "$PKG_DIR/plugins" ]; then
    if [ -d "$PREFIX/plugins" ]; then
        mv "$PREFIX/plugins" "$PREFIX/plugins.old.$$" 2>/dev/null || true
    fi
    cp -a "$PKG_DIR/plugins" "$PREFIX/plugins"
    chmod -R a+rX "$PREFIX/plugins"
    # 旧版本用 BusyBox 不支持的 find -delete 清理，目录会一直残留；统一用 rm -rf，
    # 并顺手清掉历史上遗留的 plugins.old.*（随包插件只保留当前这一份）。
    rm -rf "$PREFIX/plugins.old.$$"
    for old in "$PREFIX"/plugins.old.*; do
        [ -d "$old" ] && rm -rf "$old"
    done
fi

# 3. 配置：不存在才装，已有配置不覆盖。
#    配置目录归 root:运行用户（只读），OTA 以运行用户跑时不能写，这里跳过 ——
#    新增的配置键由程序内的默认值兜住，不需要升级时改文件。
mkdir -p "$CONF_DIR" 2>/dev/null || true
if [ "$(id -u)" = 0 ]; then
    if [ ! -f "$CONF_DIR/$CONF" ]; then
        cp "$PKG_DIR/etc/$CONF" "$CONF_DIR/$CONF"
        echo "配置已安装: $CONF_DIR/$CONF"
    fi
    # 参考副本，便于以后对比新增键，不参与运行
    cp "$PKG_DIR/etc/$CONF" "$CONF_DIR/$CONF.dist"
else
    [ -f "$CONF_DIR/$CONF" ] || echo "警告: 缺少 $CONF_DIR/$CONF（非 root 无法安装）" >&2
fi

# 3.5 设备指纹落盘。
#     /sys/class/dmi/id/* 是 0400 root：root 装的时候能读到，降权后的 agent
#     运行时读不到。若运行时再采一次，摘要就和安装时算的不一样，AUTH 会一直
#     指纹不匹配。所以安装期（root）采一次写文件，运行时只读文件。
FP_FILE=${RTUNNEL_FP_FILE:-$CONF_DIR/rtunnel-agent.fp}
if [ "$(id -u)" = 0 ]; then
    # --print-fingerprint 输出三行，第二行 components 是分量 JSON
    fp=$("$BIN/$NEW_TARGET" --print-fingerprint 2>/dev/null | sed -n 's/^components //p' || true)
    if [ -n "$fp" ]; then
        printf '%s\n' "$fp" > "$FP_FILE.tmp.$$"
        chmod 0644 "$FP_FILE.tmp.$$"
        mv -f "$FP_FILE.tmp.$$" "$FP_FILE"
        echo "设备指纹已落盘: $FP_FILE"
    else
        echo "警告: 无法计算设备指纹，agent 会在运行时现场采集（降权后可能读不到 DMI）" >&2
    fi
elif [ ! -s "$FP_FILE" ]; then
    echo "警告: 非 root 安装且没有 $FP_FILE；agent 只能以当前用户权限现场采集指纹，" >&2
    echo "      如果运行时权限变了（例如以 root 装、普通用户跑），AUTH 会指纹不匹配。" >&2
fi

# 3.6 运行用户、目录归属与特权白名单。
#     unit 里 `User=` 决定进程身份。OTA 靠 Restart=always 生效，无须提权。
#     重启/关机若安装了 sudo，仍须输入密码并由 sudo -S 校验。
#     nmap 的 cap_net_raw 直接加在 nmap 可执行文件上，不经过 sudo。
#     远程命令和终端会以这个用户身份执行 —— 这是降权的主要目的。
# root 侧独立二进制绝不从 rtunnel 可写路径运行；先停掉旧 unit，防止旧版通过
# __quit 或 systemd 重启旧的 /opt/rtunnel/agent/bin/rtunnel-agent。
if [ "$(id -u)" = 0 ] && [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] &&
   [ "$PREFIX" = /opt/rtunnel/agent ]; then
    if [ "${RTUNNEL_INSTALL_NO_ROOT_HELPER:-0}" != 1 ]; then
        mkdir -p /opt/rtunnel/agent-root/bin /opt/rtunnel/agent-root/lib
        # mkdir 的权限受 umask 影响；这里显式收紧，避免刚建完就被下面的检查判成不安全
        chmod 0755 /opt/rtunnel/agent-root /opt/rtunnel/agent-root/bin /opt/rtunnel/agent-root/lib 2>/dev/null || true
        for dir in /opt/rtunnel/agent-root /opt/rtunnel/agent-root/bin /opt/rtunnel/agent-root/lib; do
            ensure_root_dir "$dir" || {
                echo "root helper 目录属主/权限不安全：$dir（需要 root 拥有，且组/其他不可写）" >&2
                exit 1
            }
        done
        if [ -f "$PKG_DIR/lib/libhv.so" ]; then
            tmp_root_lib=/opt/rtunnel/agent-root/lib/.libhv.so.tmp.$$
            install -o root -g root -m 0755 "$PKG_DIR/lib/libhv.so" "$tmp_root_lib"
            mv -f "$tmp_root_lib" /opt/rtunnel/agent-root/lib/libhv.so
        fi
        [ ! -e /opt/rtunnel ] || ! path_writable_by_agent /opt/rtunnel || {
            echo "运行用户可改写 root helper 路径：/opt/rtunnel" >&2; exit 1;
        }
        # 旧 helper 属主/权限不对（早期版本按运行用户装过）不能卡住升级：
        # 下面用 install -o root -g root -m 0755 写临时文件再原子 rename，装完还要再校验一次。
        if [ -e "$ROOT_BIN" ]; then
            uid=$(stat -c %u "$ROOT_BIN")
            mode=$(stat -c %a "$ROOT_BIN")
            if [ "$uid" != 0 ] || [ $((0$mode & 0022)) -ne 0 ]; then
                echo "旧 root helper 属主/权限不安全（uid=$uid mode=$mode），按新包覆盖" >&2
            fi
        fi
        tmp_root=$ROOT_BIN.tmp.$$
        # 旧程序可能仍在其他服务引用，保留其 inode；仅通过原子 rename 切换新文件。
        install -o root -g root -m 0755 "$PKG_DIR/bin/rtunnel-agent-root" "$tmp_root"
        mv -f "$tmp_root" "$ROOT_BIN"
        # 清理异常中断留下的临时副本；根辅助程序只保留当前这一份可执行文件
        rm -f /opt/rtunnel/agent-root/bin/.rtunnel-agent-root.* /opt/rtunnel/agent-root/bin/rtunnel-agent-root.tmp.* 2>/dev/null || true
        [ ! -L "$ROOT_BIN" ] && [ "$(stat -c %u "$ROOT_BIN")" = 0 ] || {
            echo "root helper 二进制属主不安全" >&2; exit 1;
        }
        [ "$("$ROOT_BIN" --helper-id)" = "$HELPER_ID" ] || {
            echo "root helper 安装后兼容标识不匹配" >&2; exit 1;
        }
    fi
fi
if [ "$(id -u)" = 0 ]; then
    if ! id -u "$RUN_USER" >/dev/null 2>&1; then
        # nologin 的位置各系统不同（Debian/Ubuntu 在 /usr/sbin，BusyBox 系常在 /sbin），
        # 挑一个存在的；都找不到就退到 /bin/false，保证账号能建出来。
        NOLOGIN=/usr/sbin/nologin
        [ -x "$NOLOGIN" ] || NOLOGIN=/sbin/nologin
        [ -x "$NOLOGIN" ] || NOLOGIN=/bin/false
        USERADD=$(command -v useradd || true)
        if [ -z "$USERADD" ] || ! "$USERADD" -r -d "$PREFIX" -s "$NOLOGIN" "$RUN_USER" >/dev/null 2>&1; then
            # unit 里写死了 User=$RUN_USER。账号建不出来还继续装，只会得到一个
            # 217/USER 循环重启的服务——部署页面等 40 秒后报「AUTH 被拒或地址不通」，
            # 把真正原因完全盖住。这里直接失败，让人先解决账号。
            if [ "$UNITS" = 1 ] && [ -d /run/systemd/system ]; then
                echo "错误: 无法创建运行用户 $RUN_USER（useradd: ${USERADD:-未找到}）" >&2
                echo "      unit 里的 User= 固定为 rtunnel；请创建该账号后重试。" >&2
                exit 1
            fi
        fi
    fi
    if id -u "$RUN_USER" >/dev/null 2>&1; then
        # 主程序目录归运行用户（OTA 要切软链、写 state）；root helper 在独立 root 目录。
        # 配置只给读取权限（能力 JSON 由运行中的 agent 写回）。
        chown -R "$RUN_USER:$RUN_USER" "$PREFIX"
        chown root:"$RUN_USER" "$CONF_DIR" 2>/dev/null || true
        # 组可写：运行用户要能在配置目录里建临时文件再 rename，保证配置原子替换
        # （之前只能原地截断写，掉电可能留下半截 JSON）。root 文件本身仍是 0640。
        chmod 0770 "$CONF_DIR" 2>/dev/null || true
        # 设备数据分区默认 0700 root：运行用户连门都进不去。
        # 目录给「可进入」而不是可写，只有文件服务的工作目录归运行用户。
        DATA_ROOT=$(dirname "$CONF_DIR")
        if [ -d "$DATA_ROOT" ] && [ "$DATA_ROOT" != "$PREFIX" ]; then
            chown root:"$RUN_USER" "$DATA_ROOT" 2>/dev/null || true
            chmod 0750 "$DATA_ROOT" 2>/dev/null || true
        fi
        for d in "$DATA_ROOT/files"; do
            [ -d "$d" ] && chown -R "$RUN_USER:$RUN_USER" "$d" 2>/dev/null || true
        done
        for f in "$CONF_DIR/$CONF" "$CONF_DIR/$CONF.dist" "$CONF_DIR/rtunnel-agent.fp" \
                 "$CONF_DIR/rtunnel-agent.args" "$CONF_DIR/rtunnel-agent.token"; do
            [ -f "$f" ] || continue
            chown root:"$RUN_USER" "$f" 2>/dev/null || true
            chmod 0640 "$f" 2>/dev/null || true
        done
        # 唯一的例外：能力配置要能被运行中的 agent 写回去。
        # 否则 relay 下发的 caps / relay 地址列表只在内存里生效，重启即回退
        # （ack 里会带 persisted=false）。目录本身仍不可写：改不了 args/指纹/令牌。
        if [ -f "$CONF_DIR/$CONF" ]; then
            chown "$RUN_USER:$RUN_USER" "$CONF_DIR/$CONF" 2>/dev/null || true
            chmod 0640 "$CONF_DIR/$CONF" 2>/dev/null || true
        fi
        echo "运行用户: $RUN_USER"

        SYSCTL=/bin/systemctl
        SETCAP=$(command -v setcap || true)
        SUDOERS=/etc/sudoers.d/rtunnel-agent
        if [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] && [ -d /etc/sudoers.d ] &&
           command -v visudo >/dev/null 2>&1; then
            {
                echo "# 由 rtunnel-agent 的 install.sh 生成；OTA 通过 Restart=always，不授予服务重启。"
                # 不带 NOPASSWD：agent 用 sudo -S 校验密码后才执行
                echo "$RUN_USER ALL=(root) $SYSCTL reboot, $SYSCTL poweroff"
            } > "$SUDOERS.tmp.$$"
            chmod 0440 "$SUDOERS.tmp.$$"
            if visudo -cf "$SUDOERS.tmp.$$" >/dev/null 2>&1; then
                mv -f "$SUDOERS.tmp.$$" "$SUDOERS"
            else
                rm -f "$SUDOERS.tmp.$$"
                echo "sudoers 校验失败，电源操作无法授权" >&2
                exit 1
            fi
        elif [ -f "$SUDOERS" ]; then
            echo "不能校验旧 sudoers，无法移除历史免密服务重启权限" >&2
            exit 1
        fi
        # nmap 的 SYN 扫描要 raw socket；装的时候就给它，免得非 root 后扫不了
        NMAP=$(command -v nmap || true)
        if [ -n "$NMAP" ] && [ -n "$SETCAP" ]; then
            setcap cap_net_raw,cap_net_admin+ep "$NMAP" 2>/dev/null ||
                echo "提示: 给 nmap 加 cap_net_raw 失败，SYN 扫描会退化为 connect 扫描" >&2
        fi
    fi
fi

# 4. unit：root 安装更新/启用两条 unit；非 root（OTA）不碰 unit。
#    root 安装 helper 时会先停止旧进程，再启动并校验新进程。
#    unit 结构变更（比如加 User=）只能走部署页面重装。
if [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    if [ "$(id -u)" = 0 ]; then
        cp "$PKG_DIR/service/$UNIT" "$PREFIX/service/$UNIT"
        if ! cmp -s "$PREFIX/service/$UNIT" "/etc/systemd/system/$UNIT"; then
            cp "$PREFIX/service/$UNIT" "/etc/systemd/system/$UNIT"
            systemctl daemon-reload
        fi
        systemctl enable "$UNIT"

        # root 辅助服务：只在 agent 以普通用户运行时需要。
        # 它让「系统运维」的控制操作有 root 权限，同时远程命令/终端仍是 $RUN_USER。
        if [ "$RUN_USER" != "root" ] && [ "${RTUNNEL_INSTALL_NO_ROOT_HELPER:-0}" != "1" ] &&
           [ "$PREFIX" = /opt/rtunnel/agent ]; then
            cp "$PKG_DIR/service/$ROOT_UNIT" "$PREFIX/service/$ROOT_UNIT"
            if ! cmp -s "$PREFIX/service/$ROOT_UNIT" "/etc/systemd/system/$ROOT_UNIT"; then
                cp "$PREFIX/service/$ROOT_UNIT" "/etc/systemd/system/$ROOT_UNIT"
                systemctl daemon-reload
            fi
            systemctl enable "$ROOT_UNIT"
            echo "已安装 root 辅助服务: $ROOT_UNIT"
        elif [ -f "/etc/systemd/system/$ROOT_UNIT" ] &&
             { [ "$RUN_USER" = "root" ] || [ "${RTUNNEL_INSTALL_NO_ROOT_HELPER:-0}" = "1" ]; }; then
            # agent 本身就是 root（或显式关闭）时不需要辅助进程，停掉避免白占资源
            systemctl disable --now "$ROOT_UNIT" >/dev/null 2>&1 || true
        fi
    else
        echo "提示: 非 root，跳过 unit 安装与 daemon-reload" >&2
    fi
fi

# 5. 状态：pending 先落盘，symlink 是事务提交点
if [ -n "$OLD_TARGET" ] && [ "$OLD_TARGET" != "$NEW_TARGET" ]; then
    state_write "$STATE/previous" "$(printf '%s\t%s\n' "$OLD_TARGET" "$UNIT")"
    state_write "$STATE/pending" "$(printf '%s\t%s\t0\t0\n' "$OLD_TARGET" "$NEW_TARGET")"
else
    rm -f "$STATE/previous" "$STATE/pending"
fi
state_write "$STATE/unit" "$(printf '%s\n' "$UNIT")"
case "$NEW_TARGET" in
    rtunnel-agent-a) slot_meta=$STATE/slot-a ;;
    rtunnel-agent-b) slot_meta=$STATE/slot-b ;;
    *) slot_meta= ;;
esac
[ -n "$slot_meta" ] && state_write "$slot_meta" "$(printf '%s\t%s\t%s\n' "$VERSION" "$VARIANT" "$HELPER_ID")"
if [ "$(id -u)" = 0 ] && [ "$RUN_USER" != root ] && id -u "$RUN_USER" >/dev/null 2>&1; then
    chown -R "$RUN_USER:$RUN_USER" "$STATE" 2>/dev/null || true
fi

# 6. 原子切换软链（mv 覆盖 symlink 走 rename，不存在空窗期）
inst_switch_link "$BIN" rtunnel-agent "$NEW_TARGET"

# 7. 清理：只保留当前和上一个（回滚只需这两个）
inst_prune "$BIN" "rtunnel-agent-*-*" "$NEW_TARGET" "$OLD_TARGET"

echo "INSTALLED=$BIN/$NEW_TARGET"

if [ "$START" = 1 ]; then
    if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
        if [ "$(id -u)" = 0 ] && [ "$RUN_USER" != "root" ] &&
           [ "${RTUNNEL_INSTALL_NO_ROOT_HELPER:-0}" != 1 ] &&
           [ "$PREFIX" = /opt/rtunnel/agent ]; then
            # 重装中停止过旧进程，enable --now 会重新启动 root 二进制。
            systemctl enable --now "$ROOT_UNIT"
        fi
        # enable --now 对已在跑的服务不会换二进制：升级后必须 restart 才生效。
        systemctl enable "$UNIT"
        if systemctl is-active --quiet "$UNIT"; then
            systemctl restart "$UNIT"
        else
            systemctl start "$UNIT"
        fi
        # 版本/运行身份/helper 握手统一由 accept_check 判（与 --check 同一份判据）。
        accept_check || exit 1
    else
        echo "非 systemd 环境，请手动启动: $BIN/rtunnel-agent"
    fi
else
    # 只装了文件、还没有接入参数：把下一步说清楚，别让人停在「装完了然后呢」
    if ! enrolled; then
        echo ""
        echo "文件已安装，设备还没有接入 relay。任选一种继续："
        echo "  1) 管理台「部署 → 一键安装」生成命令，在设备上执行（下载+登记+启动一次完成）"
        echo "  2) 已有 dtk 时：sudo sh $PREFIX/install.sh --relay HOST:PORT --dtk-file <文件>"
    fi
fi
