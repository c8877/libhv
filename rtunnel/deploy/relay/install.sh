#!/bin/sh
# rtunnel-relay 安装/升级脚本（部署包内唯一入口）。
#
#   sudo sh install.sh                      # 在解压目录里，零参数
#   install.sh --pkg-dir DIR [--prefix P] [--start|--restart] [--no-units] [--force]
#   install.sh --rollback [--prefix P] [--restart]
#   install.sh --status   [--prefix P]
#
# 启动策略（都不给 --start/--restart 时）：
#   已有配置的机器装完自动重启——否则装的是新二进制、跑的还是旧进程；
#   首次安装只落文件并提示先改 --admin-token，不自动起（默认令牌是占位值）。
#
# 退出码: 0 成功, 2 参数错误, 3 权限不足, 4 无可回滚版本/缺文件,
#         5 包校验失败, 6 版本降级且未加 --force, 7 重启后健康检查失败已回滚
set -eu

# 公共安装原语（随包分发）：包目录里取，缺了再退到已安装的 prefix，供 --status/--rollback 用。
_inst_dir=$(cd "$(dirname "$0")" 2>/dev/null && pwd) || _inst_dir=
if [ -n "$_inst_dir" ] && [ -f "$_inst_dir/install_common.sh" ]; then
    . "$_inst_dir/install_common.sh"
elif [ -f /opt/rtunnel/relay/install_common.sh ]; then
    . /opt/rtunnel/relay/install_common.sh
else
    echo "缺少 install_common.sh：请用包目录里的 install.sh（不要单独拷贝脚本）" >&2
    exit 2
fi

PREFIX=${RTUNNEL_RELAY_PREFIX:-/opt/rtunnel/relay}
RUN_USER=rtunnel
STATE_DIR=${RTUNNEL_RELAY_STATE_DIR:-}
CONF_DIR=${RTUNNEL_CONF_DIR:-}
CONF=relay.env
UNIT=rtunnel-relay.service

PKG_DIR=
ACTION=install
START=0
START_SET=0
RESTART=0
UNITS=1
FORCE=0
BOOT=0
# 容器/临时前缀安装时可用环境变量彻底跳过 unit 操作
[ "${RTUNNEL_INSTALL_NO_UNITS:-0}" = "1" ] && UNITS=0

usage() {
    cat <<'EOF'
用法（在解压出来的安装包目录里直接执行即可，不需要任何参数）:
  sudo sh install.sh
  sudo sh install.sh --prefix DIR [--no-units] [--force]   # 非默认路径 / 只装文件
  sudo sh install.sh --rollback [--prefix P] [--restart]
  sudo sh install.sh --status   [--prefix P]

默认行为:
  包目录  取 install.sh 所在目录（有 manifest.json 即可），不用 --pkg-dir
  版本    取 manifest.json 的 version；架构校验也用它
  启动    已有 $CONF_DIR/relay.env 的机器装完自动重启；首次安装只落文件

--start     首次安装时 enable --now 服务
--restart   显式重启服务；重启后健康检查失败会自动回滚
--no-units  只装二进制/配置，不碰 systemd（测试用）
--boot      无 systemd 时装 crontab：@reboot 启动 + 每 5 分钟存活看护
--force     允许安装比当前更低的版本
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --pkg-dir) PKG_DIR=$2; shift 2 ;;
        --prefix) PREFIX=$2; shift 2 ;;
        --start) START=1; START_SET=1; shift ;;
        --restart) RESTART=1; START_SET=1; shift ;;
        --no-units) UNITS=0; shift ;;
        --boot) BOOT=1; shift ;;
        --force) FORCE=1; shift ;;
        --rollback) ACTION=rollback; shift ;;
        --status) ACTION=status; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage >&2; exit 2 ;;
    esac
done

BIN=$PREFIX/bin
STATE=$PREFIX/state

# 临时前缀（测试/容器）默认把配置和状态放在 prefix 下，避免写 /etc /var
if [ "$PREFIX" = "/opt/rtunnel/relay" ]; then
    [ -n "$CONF_DIR" ] || CONF_DIR=/etc/rtunnel
    [ -n "$STATE_DIR" ] || STATE_DIR=/var/lib/rtunnel/relay
else
    [ -n "$CONF_DIR" ] || CONF_DIR=$PREFIX/etc
    [ -n "$STATE_DIR" ] || STATE_DIR=$PREFIX/var
fi

# 配置已存在 = 这台机器以前装过（升级），装完要重启才会用新二进制。
CONF_EXISTED=0
[ -f "$CONF_DIR/$CONF" ] && CONF_EXISTED=1

# 标准路径也允许运行用户自己升级（relay 自更新就是以 rtunnel 跑）。
# 真正需要 root 的只有「装 unit / 建运行用户 / 改配置属主」；非 root 时跳过这些，
# 只拦住目录写不了的情况，避免半途失败留下半套文件。
if [ "$(id -u)" != 0 ] && [ "$PREFIX" = "/opt/rtunnel/relay" ]; then
    if [ ! -d "$PREFIX" ] || [ ! -w "$PREFIX" ]; then
        echo "需要 root 或对 $PREFIX 的写权限（先用 root 重装一次新版安装器，会把安装目录交给 rtunnel）" >&2
        exit 3
    fi
fi

# 状态既给 --status，也给「在已安装的机器上直接跑 install.sh」——后者最常见。
show_status() {
    cur=$(inst_current_target "$BIN/rtunnel-relay")
    cur_name=${cur##*/}
    ver=
    if [ -n "$cur_name" ] && [ -x "$BIN/rtunnel-relay" ]; then
        ver=$("$BIN/rtunnel-relay" --version 2>/dev/null | tr -d '\r\n' || true)
    fi
    echo "prefix:   $PREFIX"
    if [ -n "$cur_name" ]; then
        echo "current:  $cur_name${ver:+ ($ver)}"
    else
        echo "current:  未安装"
    fi
    if [ -f "$STATE/previous" ]; then
        echo "previous: $(cut -f1 "$STATE/previous")"
    fi
    if [ -f "/etc/systemd/system/$UNIT" ] && command -v systemctl >/dev/null 2>&1; then
        echo "service:  $(systemctl is-active "$UNIT" 2>/dev/null || true)"
    elif [ -f "$PREFIX/service/$UNIT" ] && [ -d /run/systemd/system ]; then
        echo "service:  已装未启用（unit 在 $PREFIX/service，未装到 /etc/systemd/system）"
    else
        p=$(pidof rtunnel-relay 2>/dev/null || pgrep -x rtunnel-relay 2>/dev/null || true)
        echo "process:  ${p:-未运行}"
    fi
}

if [ "$ACTION" = status ]; then
    show_status
    exit 0
fi

# RELAY_ARGS 里实际生效的数据端口与管理台端口（只用于冲突提示与日志，不参与启动）
conf_args() {
    [ -r "$CONF_DIR/$CONF" ] || return 0
    sed -n 's/^RELAY_ARGS="\(.*\)"$/\1/p' "$CONF_DIR/$CONF" | head -1
}

conf_ports() {
    local a port admin
    a=$(conf_args)
    port=$(printf '%s\n' "$a" | tr ' ' '\n' | awk '/^--port$/{getline; print; exit}')
    admin=$(printf '%s\n' "$a" | tr ' ' '\n' | awk '/^--admin$/{getline; print; exit}')
    echo "${port:-18443}"
    case "$admin" in
        *:*) echo "${admin##*:}" ;;
        *) echo 9443 ;;
    esac
}

# 谁在监听这个端口（root 才能看到 pid；非 root 会退化成 "*"）
port_owner() {
    ss -ltnp 2>/dev/null | awk -v p=":$1 " '$0 ~ p && /users:\(\(/ {print $NF; exit}' |
        sed 's/^users://'
}

# 取 RELAY_ARGS 里某个开关后面跟的值（没写就空）。
conf_value() {
    conf_args | tr ' ' '\n' | awk -v k="$1" 'prev == k { print; exit } { prev = $0 }'
}

conf_has() {
    conf_args | tr ' ' '\n' | grep -qx -- "$1"
}

# 服务以 User=rtunnel 运行，运行时目录必须归它所有；systemd 只保证 StateDirectory，
# files / tls 这些子目录要安装器建。自签证书的目录规则与 relay 一致：
# 显式 --admin-tls-dir 优先，否则落在库文件旁边（relay 1.6.142 起）。
ensure_runtime_dirs() {
    [ "$(id -u)" = 0 ] || return 0
    local own=root:root d
    id rtunnel >/dev/null 2>&1 && own=rtunnel:rtunnel
    for d in "$STATE_DIR" "$(conf_value --admin-file-dir)"; do
        [ -n "$d" ] || continue
        [ -d "$d" ] || mkdir -p "$d" || continue
        chown "$own" "$d" 2>/dev/null || true
        chmod 0750 "$d" 2>/dev/null || true
    done
    [ -d "$STATE_DIR/files" ] || mkdir -p "$STATE_DIR/files" 2>/dev/null || true
    chown "$own" "$STATE_DIR/files" 2>/dev/null || true
    chmod 0750 "$STATE_DIR/files" 2>/dev/null || true
    if conf_has --admin-tls-selfsigned; then
        d=$(conf_value --admin-tls-dir)
        [ -n "$d" ] || d=$STATE_DIR/admin-tls
        [ -d "$d" ] || mkdir -p "$d" 2>/dev/null || true
        chown "$own" "$d" 2>/dev/null || true
        chmod 0700 "$d" 2>/dev/null || true
    fi
}

# RELAY_ARGS 在 ExecStart 里排在 unit 默认值之后，会覆盖 --admin-db/--admin-file-dir。
# 指向 /tmp 的配置在重启后必然丢库（设备要重新登记），所以在启动前点明。
precheck_conf() {
    local a
    a=$(conf_args)
    [ -n "$a" ] || return 0
    case "$a" in
        *" /tmp/"*)
            echo "注意：$CONF_DIR/$CONF 的 RELAY_ARGS 指向 /tmp，重启后库与证书会丢。" >&2
            echo "      改成 $STATE_DIR 下的路径，或删掉这些参数让 unit 默认值生效。" >&2
            ;;
    esac
    if conf_has --admin-tls-selfsigned && ! conf_has --admin-tls-dir; then
        echo "      自签证书将生成到 $STATE_DIR/admin-tls（库文件旁边）" >&2
    fi
}

# 启动前把「端口被别的进程占着」点明：这是 systemd 安装失败最常见的原因，
# 让 systemctl 报出来的 "address already in use" 变成可执行的下一步。
precheck_ports() {
    [ "$UNITS" = 1 ] || return 0
    command -v ss >/dev/null 2>&1 || return 0
    local p own main
    main=$(systemctl show -p MainPID --value "$UNIT" 2>/dev/null || true)
    for p in $(conf_ports); do
        own=$(port_owner "$p")
        [ -n "$own" ] || continue
        case "$own" in
            *"pid=$main,"*) continue ;;    # 本服务自己在用
        esac
        echo "注意：端口 $p 已被其它进程占用：$(port_owner_detail "$p")" >&2
        echo "      $UNIT 抢不到端口会直接退出；先停掉占用者（sudo kill <pid>）再 --restart。" >&2
    done
}

# 占用者的身份信息：只给 pid 不够，另一份 relay（/tmp 部署或 crontab 拉起的）
# 看起来和本服务一模一样，要能区分「谁需要被停掉」。
port_owner_detail() {
    local own pid
    own=$(port_owner "$1")
    [ -n "$own" ] || return 0
    pid=$(printf '%s\n' "$own" | sed -n 's/.*pid=\([0-9][0-9]*\).*/\1/p')
    printf '%s' "$own"
    if [ -n "$pid" ]; then
        printf '  user=%s' "$(ps -o user= -p "$pid" 2>/dev/null | tr -d ' ')"
        printf '  cmd=%s' "$(tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null | cut -c1-120)"
    fi
}

# 失败时给最近日志；journal 读不到（非 root）就跳过，不要用空输出冒充原因。
unit_fail_hint() {
    local p own log
    echo "--- $UNIT 最近日志" >&2
    log=$(journalctl -u "$UNIT" -n 15 --no-pager 2>/dev/null || true)
    printf '%s\n' "$log" | tail -15 >&2
    # 参数被当成一整个 argv 传给进程时，relay 只打 Usage 就退出——这条比翻 journal 好定位。
    case "$log" in
        *Usage:*)
            echo "relay 拒绝了命令行参数（未知选项或缺值）。检查 $CONF_DIR/$CONF 的 RELAY_ARGS，" >&2
            echo "以及 $(basename "$UNIT") 的 ExecStart 是否写成 \$RELAY_ARGS（\${RELAY_ARGS} 不会被拆开）" >&2
            ;;
    esac
    case "$log" in
        *"Permission denied"*)
            echo "服务以 User=rtunnel 运行，但日志里的目录/文件它写不了。" >&2
            echo "  · 自签证书：确认 --admin-tls-dir 指向 $STATE_DIR 下的目录（不写则默认落在库文件旁边）" >&2
            echo "  · 库/文件仓库：确认 $STATE_DIR 及其子目录属主是 rtunnel:rtunnel" >&2
            ;;
    esac
    command -v ss >/dev/null 2>&1 || return 0
    for p in $(conf_ports); do
        own=$(port_owner "$p")
        [ -n "$own" ] || continue
        echo "端口 $p 当前仍被占用：$(port_owner_detail "$p")" >&2
    done
}

# systemd 的 start/restart 在 Type=simple 下只要进程 fork 出来就返回 0，
# 端口冲突这种「起来就死、on-failure 又重拉」的服务会被单次采样撞成 active
# （本次 softsever 就误报了「已启动」）。这里要求：active 稳定 2 秒、MainPID 非 0、
# 两次读到的 MainPID 相同——崩溃重启循环过不了第三关。
unit_settled() {
    local i=0 p1 p2
    while [ "$i" -lt 15 ]; do
        systemctl is-active --quiet "$UNIT" && break
        sleep 1
        i=$((i + 1))
    done
    systemctl is-active --quiet "$UNIT" || return 1
    sleep 2
    systemctl is-active --quiet "$UNIT" || return 1
    p1=$(systemctl show -p MainPID --value "$UNIT" 2>/dev/null)
    sleep 1
    p2=$(systemctl show -p MainPID --value "$UNIT" 2>/dev/null)
    [ -n "$p1" ] && [ "$p1" != 0 ] && [ "$p1" = "$p2" ]
}

# 健康检查：有 systemd 用单元状态；没有就交给同目录的 restart.sh（随包安装），
# 两者都没有才报错——不能静默返回 0，否则 --start/--restart 会假装成功。
restart_unit() {
    if [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
        # 上一轮失败后单元会进入 start-limit（"Start request repeated too quickly"），
        # 不清掉这个状态时 restart 会直接失败，误导成「装坏了」。
        systemctl reset-failed "$UNIT" >/dev/null 2>&1 || true
        systemctl restart "$UNIT" || return 1
        unit_settled && return 0
        unit_fail_hint
        return 1
    fi
    if [ -x "$PREFIX/restart.sh" ]; then
        "$PREFIX/restart.sh" --prefix "$PREFIX" || return 1
        return 0
    fi
    echo "非 systemd 环境且缺少 $PREFIX/restart.sh，请手动启动: $BIN/rtunnel-relay" >&2
    return 1
}

if [ "$ACTION" = rollback ]; then
    inst_rollback "$BIN" rtunnel-relay "$STATE/previous" || exit 4
    if [ "$RESTART" = 1 ]; then
        restart_unit || { echo "回滚后服务仍未起来，请检查 journalctl -u $UNIT" >&2; exit 7; }
    fi
    exit 0
fi

# ---------------------------------------------------------------- 包自定位
# `sudo sh install.sh`（在解压目录里）不要求任何参数：包目录取脚本所在目录，
# 版本/架构取 manifest.json。部署作业与 rt-bootstrap 仍显式传 --pkg-dir，行为不变。
if [ -z "$PKG_DIR" ]; then
    script_dir=$(cd "$(dirname "$0")" 2>/dev/null && pwd) || script_dir=
    if [ -n "$script_dir" ] && [ -f "$script_dir/manifest.json" ] && [ -f "$script_dir/bin/rtunnel-relay" ]; then
        PKG_DIR=$script_dir
    elif [ -f "$PWD/manifest.json" ] && [ -f "$PWD/bin/rtunnel-relay" ]; then
        PKG_DIR=$PWD
    fi
fi
[ -n "$PKG_DIR" ] || {
    echo "这里没有安装包（缺少 manifest.json 与 bin/rtunnel-relay）。" >&2
    if [ -f "$BIN/rtunnel-relay" ]; then
        echo "当前安装状态:" >&2
        show_status >&2
    fi
    echo "  · 首次安装：把发布包解压后，进包目录执行 sudo sh install.sh" >&2
    echo "  · 已安装的机器升级：$PREFIX/rt-bootstrap.sh --component relay --version latest --start" >&2
    echo "  · 只看当前版本：sudo sh install.sh --status" >&2
    exit 2
}

[ -f "$PKG_DIR/manifest.json" ] || { echo "包内缺少 manifest.json" >&2; exit 4; }
[ -f "$PKG_DIR/bin/rtunnel-relay" ] || { echo "包内缺少 bin/rtunnel-relay" >&2; exit 4; }
[ -f "$PKG_DIR/install.sh" ] || { echo "包内缺少 install.sh" >&2; exit 4; }

M_NAME=$(inst_manifest_field "$PKG_DIR" name)
M_VERSION=$(inst_manifest_field "$PKG_DIR" version)
M_ARCH=$(inst_manifest_field "$PKG_DIR" arch)
[ "$M_NAME" = "rtunnel-relay" ] || { echo "manifest name 不是 rtunnel-relay: $M_NAME" >&2; exit 5; }
[ -n "$M_VERSION" ] && [ -n "$M_ARCH" ] || { echo "manifest 缺少 version/arch" >&2; exit 5; }

# 架构校验：交叉打包时可用 RTUNNEL_IGNORE_ARCH=1 跳过
HOST_ARCH=$(uname -m)
if [ "${RTUNNEL_IGNORE_ARCH:-0}" != 1 ] && [ "$M_ARCH" != "$HOST_ARCH" ]; then
    echo "架构不匹配: 包 $M_ARCH，本机 $HOST_ARCH" >&2
    exit 5
fi

# 包内文件校验（SHA256SUMS 清单，缺清单视为通过）
inst_verify_sums "$PKG_DIR" || { echo "包内文件 sha256 校验失败" >&2; exit 5; }

chmod 0755 "$PKG_DIR/bin/rtunnel-relay"

got=$("$PKG_DIR/bin/rtunnel-relay" --version 2>/dev/null | tr -d '\r\n' || true)
[ "$got" = "$M_VERSION" ] || { echo "版本自检失败: 期望 $M_VERSION，实际 ${got:-无法执行}" >&2; exit 5; }

# 拒绝降级（除非 --force）：槽位布局下版本从当前软链指向的二进制读取
CUR_TARGET=$(inst_current_target "$BIN/rtunnel-relay")
CUR_TARGET=${CUR_TARGET##*/}
CUR_VER=
case "$CUR_TARGET" in
    rtunnel-relay-a|rtunnel-relay-b)
        if [ -x "$BIN/rtunnel-relay" ]; then
            CUR_VER=$("$BIN/rtunnel-relay" --version 2>/dev/null | tr -d '\r\n' || true)
        fi
        ;;
    rtunnel-relay-*) CUR_VER=$(inst_version_of "$CUR_TARGET" rtunnel-relay) ;;
esac
inst_refuse_downgrade "$CUR_VER" "$M_VERSION" "$FORCE" || exit 6

mkdir -p "$BIN" "$STATE" "$PREFIX/service" "$CONF_DIR" "$STATE_DIR"

# 安装在二进制同一前缀下，不依赖 SQLite 路径或启动工作目录。
if [ -d "$PKG_DIR/benchmarks" ]; then
    mkdir -p "$PREFIX/benchmarks"
    cp -a "$PKG_DIR/benchmarks/." "$PREFIX/benchmarks/"
fi

# 动态链接包随包带 lib/libhv.so：装到 prefix/lib（启动器和自更新都以 rtunnel 运行）
inst_install_lib "$PKG_DIR" "$PREFIX" || { echo "安装 libhv.so 失败" >&2; exit 4; }

# 1. A/B 槽位：写当前软链没指向的那一槽；先写临时名再 rename，绝不覆盖正在执行的 inode
case "$CUR_TARGET" in
    rtunnel-relay-a) NEW_TARGET=rtunnel-relay-b ;;
    *) NEW_TARGET=rtunnel-relay-a ;;
esac
tmp=$BIN/.$NEW_TARGET.tmp.$$
cp "$PKG_DIR/bin/rtunnel-relay" "$tmp"
chmod 0755 "$tmp"
mv -f "$tmp" "$BIN/$NEW_TARGET"

# 2. 自举副本：relay 包自带 rtunnel-client，换机器/升级不再依赖 curl
if [ -f "$PKG_DIR/bin/rtunnel-client" ]; then
    cp "$PKG_DIR/bin/rtunnel-client" "$BIN/.rtunnel-client.tmp.$$"
    chmod 0755 "$BIN/.rtunnel-client.tmp.$$"
    mv -f "$BIN/.rtunnel-client.tmp.$$" "$BIN/rtunnel-client"
fi

# 3. install.sh 复制到 prefix，设备上日常 --status/--rollback 无需保留包目录
cp "$PKG_DIR/install.sh" "$PREFIX/install.sh"
chmod 0755 "$PREFIX/install.sh"
cp "$PKG_DIR/install_common.sh" "$PREFIX/install_common.sh"
chmod 0644 "$PREFIX/install_common.sh"
# 自举脚本副本：设备上可继续用同一个脚本升级其它组件
if [ -f "$PKG_DIR/bin/rt-bootstrap.sh" ]; then
    cp "$PKG_DIR/bin/rt-bootstrap.sh" "$PREFIX/rt-bootstrap.sh"
    chmod 0755 "$PREFIX/rt-bootstrap.sh"
fi
# 无 systemd 环境的重启脚本（有 systemd 时仍用 systemctl）
if [ -f "$PKG_DIR/bin/restart.sh" ]; then
    cp "$PKG_DIR/bin/restart.sh" "$PREFIX/restart.sh"
    chmod 0755 "$PREFIX/restart.sh"
fi
# MCP server：把管理 API 暴露成 AI 工具（默认只读）
if [ -f "$PKG_DIR/bin/rt-mcp.py" ]; then
    mkdir -p "$PREFIX/deploy"
    cp "$PKG_DIR/bin/rt-mcp.py" "$PREFIX/deploy/rt-mcp.py"
    chmod 0755 "$PREFIX/deploy/rt-mcp.py"
fi
# 无 systemd 环境的开机自启（crontab @reboot + 存活看护）
if [ -f "$PKG_DIR/bin/install-boot.sh" ]; then
    cp "$PKG_DIR/bin/install-boot.sh" "$PREFIX/install-boot.sh"
    chmod 0755 "$PREFIX/install-boot.sh"
fi

# 4. 配置：不存在才装
if [ ! -f "$CONF_DIR/$CONF" ]; then
    if [ -f "$PKG_DIR/etc/relay.args.example" ]; then
        cp "$PKG_DIR/etc/relay.args.example" "$CONF_DIR/$CONF"
    else
        printf 'RELAY_ARGS="--admin-token change-me"\n' > "$CONF_DIR/$CONF"
    fi
    chmod 0600 "$CONF_DIR/$CONF"
    echo "配置已安装: $CONF_DIR/$CONF（记得改 --admin-token）"
fi

# 5. unit：渲染 prefix/state/前端参数后安装，只 enable 不 start（非 root 跳过）
if [ "$UNITS" = 1 ] && [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    if [ "$(id -u)" = 0 ]; then
        if [ -f "$PKG_DIR/service/$UNIT" ]; then
            front_args=
            if [ -d "$PREFIX/web/dist" ]; then
                front_args="--admin-docroot $PREFIX/web/dist"
            fi
            sed -e "s|@PREFIX@|$PREFIX|g" \
                -e "s|@STATE_DIR@|$STATE_DIR|g" \
                -e "s|@FRONTEND_ARGS@|$front_args|g" \
                "$PKG_DIR/service/$UNIT" > "$PREFIX/service/$UNIT"
            if ! cmp -s "$PREFIX/service/$UNIT" "/etc/systemd/system/$UNIT"; then
                cp "$PREFIX/service/$UNIT" "/etc/systemd/system/$UNIT"
                systemctl daemon-reload >/dev/null 2>&1 || true
            fi
            systemctl enable "$UNIT" >/dev/null 2>&1 || true
        fi
    else
        echo "提示: 非 root，跳过 unit 安装与 daemon-reload" >&2
    fi
    if ! id rtunnel >/dev/null 2>&1; then
        echo "提示: 系统里没有 rtunnel 用户，unit 以该用户运行；可执行 useradd -r -s /usr/sbin/nologin rtunnel" >&2
    fi
fi

# 6. 记录回滚点：软链切换才是事务提交点
state_write() {
    rm -f "$1" 2>/dev/null || true
    printf '%s' "$2" > "$1" 2>/dev/null || echo "警告: 无法写 $1" >&2
}
rm -f "$STATE/pending" 2>/dev/null || true
if [ -n "$CUR_TARGET" ] && [ "$CUR_TARGET" != "$NEW_TARGET" ]; then
    state_write "$STATE/previous" "$(printf '%s\t%s\n' "$CUR_TARGET" "$UNIT")"
else
    rm -f "$STATE/previous" 2>/dev/null || true
fi
state_write "$STATE/unit" "$(printf '%s\n' "$UNIT")"

# 7. 原子切换软链
inst_switch_link "$BIN" rtunnel-relay "$NEW_TARGET"

# 8. 清理迁移遗留的版本化实体，保留 A/B 两个槽位与回滚点
keep2=$(cut -f1 "$STATE/previous" 2>/dev/null || true)
for f in "$BIN"/rtunnel-relay-*; do
    [ -f "$f" ] || continue
    b=${f##*/}
    case "$b" in rtunnel-relay-a|rtunnel-relay-b) continue ;; esac
    [ "$b" = "$NEW_TARGET" ] && continue
    [ -n "$keep2" ] && [ "$b" = "$keep2" ] && continue
    rm -f "$f"
done

# 运行用户要能自行升级：bin/state/安装脚本交给 rtunnel（root 安装时做一次）
if [ "$(id -u)" = 0 ] && id -u "$RUN_USER" >/dev/null 2>&1; then
    chown "$RUN_USER:$RUN_USER" "$PREFIX" "$PREFIX/service" 2>/dev/null || true
    chown -R "$RUN_USER:$RUN_USER" "$BIN" "$STATE" 2>/dev/null || true
    [ -d "$PREFIX/benchmarks" ] && chown -R "$RUN_USER:$RUN_USER" "$PREFIX/benchmarks" 2>/dev/null || true
    [ -d "$PREFIX/lib" ] && chown -R "$RUN_USER:$RUN_USER" "$PREFIX/lib" 2>/dev/null || true
    [ -d "$PREFIX/deploy" ] && chown -R "$RUN_USER:$RUN_USER" "$PREFIX/deploy" 2>/dev/null || true
    for f in "$PREFIX/install.sh" "$PREFIX/install_common.sh" "$PREFIX/rt-bootstrap.sh" \
             "$PREFIX/restart.sh" "$PREFIX/install-boot.sh"; do
        [ -f "$f" ] && chown "$RUN_USER:$RUN_USER" "$f" 2>/dev/null || true
    done
fi

echo "INSTALLED=$BIN/$NEW_TARGET"

# 没显式给 --start/--restart 时：升级（配置已存在）自动重启，否则装完还是旧进程在跑。
# 首次安装不自动起——配置里还是占位令牌，先让人改掉再开服务。
if [ "$START_SET" = 0 ] && [ "$START" = 0 ] && [ "$RESTART" = 0 ] && [ "$UNITS" = 1 ] &&
   [ "$(id -u)" = 0 ] && [ "$CONF_EXISTED" = 1 ] &&
   { [ -d /run/systemd/system ] || [ -x "$PREFIX/restart.sh" ]; }; then
    RESTART=1
fi
if [ "$START_SET" = 0 ] && [ "$CONF_EXISTED" = 0 ]; then
    echo "首次安装：先改 $CONF_DIR/$CONF 里的 --admin-token，再执行 sudo sh install.sh --start"
fi

if [ "$START" = 1 ]; then
    precheck_conf
    precheck_ports
    ensure_runtime_dirs
    if restart_unit; then
        echo "已启动 $UNIT"
    else
        if [ -f "$STATE/previous" ]; then
            echo "启动失败，回滚到上一版" >&2
            if inst_rollback "$BIN" rtunnel-relay "$STATE/previous"; then
                restart_unit || true
            fi
        else
            echo "启动失败；这是首次安装，没有可回滚的版本，已保留 $BIN/$NEW_TARGET" >&2
            echo "修好上面的错误后执行: sudo sh $PREFIX/install.sh --restart" >&2
        fi
        exit 7
    fi
elif [ "$RESTART" = 1 ]; then
    precheck_conf
    precheck_ports
    ensure_runtime_dirs
    if restart_unit; then
        echo "已重启 $UNIT"
    else
        if [ -f "$STATE/previous" ]; then
            echo "重启后健康检查失败，回滚到上一版" >&2
            if inst_rollback "$BIN" rtunnel-relay "$STATE/previous"; then
                if restart_unit; then
                    echo "已回滚并恢复运行" >&2
                fi
            fi
        else
            echo "重启后健康检查失败；没有可回滚的版本，已保留 $BIN/$NEW_TARGET" >&2
            echo "修好上面的错误后执行: sudo sh $PREFIX/install.sh --restart" >&2
        fi
        exit 7
    fi
fi

# 9. 无 systemd 的自启：显式 --boot 才动 crontab；没加就提示，不擅自改用户计划任务
if [ "$BOOT" = 1 ] && [ "$UNITS" = 1 ] && { [ ! -d /run/systemd/system ] || ! command -v systemctl >/dev/null 2>&1; }; then
    if [ -x "$PREFIX/install-boot.sh" ]; then
        "$PREFIX/install-boot.sh" --prefix "$PREFIX" --log "$PREFIX/relay.log"
    else
        echo "包内缺少 install-boot.sh，无法安装开机自启" >&2
        exit 8
    fi
elif [ "$UNITS" = 1 ] && [ "$START" = 1 ] && { [ ! -d /run/systemd/system ] || ! command -v systemctl >/dev/null 2>&1; }; then
    echo "提示: 非 systemd 环境，重启后不会自启；补一条 $0 --boot --prefix $PREFIX" >&2
fi
