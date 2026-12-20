// 部署页「一键安装」：临时 atk + curl 命令。
//
// 目标机只需要 sh + curl，不需要 SSH、不需要预置 rtunnel-client：
//   curl -fsSL --pinnedpubkey 'sha256//...' 'https://<relay>/install/atk-xxx' | sh
// 令牌是 purpose='install' 的临时 atk，只能取这个脚本和安装包，不能调管理 API，
// 到期自动失效。设备 ID 用 MAC 生成，同一令牌可以在多台机器上装。
#include "core/admin_server.hpp"
#include "core/admin_util.hpp"
#include "core/api_reply.hpp"
#include "cpputil/json.hpp"
#include "common/shell_quote.hpp"
#include "common/token_util.hpp"
#include "common/url_encoding.hpp"
#include "common/sha256.hpp"
#include "common/logging.hpp"
#include "web/admin_tls.hpp"
#include "plugins/plugin_signer.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

// 文件仓库里的一层安装包（agent / client），由文件名解析出组件、版本、架构
struct RepoPkg {
    std::string component;   // agent / client
    std::string file;        // 文件名
    std::string path;        // 文件仓库里的绝对路径
    std::string version;
    std::string arch;
    std::string variant;     // 仅 agent：lite / web
    long long   size = 0;
};

bool installTokenShape(const std::string& t) {
    if (t.size() < 8 || t.size() > 128) return false;
    for (char c : t) {
        if (!isalnum((unsigned char)c) && c != '-' && c != '_') return false;
    }
    return true;
}

std::string lower(const std::string& s) {
    std::string out = s;
    for (auto& c : out) c = (char)tolower((unsigned char)c);
    return out;
}

// 架构别名：包名用的是构建机的 uname -m（armv7l / aarch64 / x86_64）
std::vector<std::string> archCandidates(const std::string& raw) {
    std::string a = lower(raw);
    if (a == "aarch64" || a == "arm64") return {"aarch64", "arm64"};
    if (a == "x86_64" || a == "amd64") return {"x86_64", "amd64"};
    if (a.rfind("arm", 0) == 0 || a == "armhf") return {"armv7l", "armv8l", "armv6l", "arm"};
    if (a == "i386" || a == "i486" || a == "i586" || a == "i686" || a == "x86") {
        return {"i686", "i386", "x86"};
    }
    return {a};
}

// 版本号按 . 分段数字比较，非数字段退化成字符串比较
int versionCmp(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        size_t ia = a.find('.', i), jb = b.find('.', j);
        std::string pa = a.substr(i, ia == std::string::npos ? std::string::npos : ia - i);
        std::string pb = b.substr(j, jb == std::string::npos ? std::string::npos : jb - j);
        bool na = !pa.empty() && std::all_of(pa.begin(), pa.end(), [](char c) { return isdigit((unsigned char)c); });
        bool nb = !pb.empty() && std::all_of(pb.begin(), pb.end(), [](char c) { return isdigit((unsigned char)c); });
        if (na && nb) {
            long long va = atoll(pa.c_str()), vb = atoll(pb.c_str());
            if (va != vb) return va < vb ? -1 : 1;
        } else {
            int c = pa.compare(pb);
            if (c != 0) return c < 0 ? -1 : 1;
        }
        if (ia == std::string::npos && jb == std::string::npos) break;
        i = ia == std::string::npos ? a.size() : ia + 1;
        j = jb == std::string::npos ? b.size() : jb + 1;
    }
    return 0;
}

// rtunnel-agent-<variant>-<version>-<arch>.tar.gz
bool parseAgentPkg(const std::string& name, RepoPkg& p) {
    const std::string prefix = "rtunnel-agent-";
    const std::string suffix = ".tar.gz";
    if (name.size() <= prefix.size() + suffix.size()) return false;
    if (name.compare(0, prefix.size(), prefix) != 0) return false;
    if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
    std::string stem = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= stem.size()) {
        size_t dash = stem.find('-', pos);
        parts.push_back(stem.substr(pos, dash == std::string::npos ? std::string::npos : dash - pos));
        if (dash == std::string::npos) break;
        pos = dash + 1;
    }
    if (parts.size() < 3) return false;
    p.variant = parts[0];
    if (p.variant != "lite" && p.variant != "web") return false;
    p.arch = parts.back();
    p.version = parts[parts.size() - 2];
    p.file = name;
    p.component = "agent";
    return true;
}

// rtunnel-client-<version>-<arch>.tar.gz
bool parseClientPkg(const std::string& name, RepoPkg& p) {
    const std::string prefix = "rtunnel-client-";
    const std::string suffix = ".tar.gz";
    if (name.size() <= prefix.size() + suffix.size()) return false;
    if (name.compare(0, prefix.size(), prefix) != 0) return false;
    if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
    std::string stem = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    size_t dash = stem.rfind('-');
    if (dash == std::string::npos || dash == 0 || dash + 1 >= stem.size()) return false;
    p.version = stem.substr(0, dash);
    p.arch = stem.substr(dash + 1);
    p.file = name;
    p.component = "client";
    return true;
}

// rtunnel-relay-<version>-<arch>.tar.gz
bool parseRelayPkg(const std::string& name, RepoPkg& p) {
    const std::string prefix = "rtunnel-relay-";
    const std::string suffix = ".tar.gz";
    if (name.size() <= prefix.size() + suffix.size()) return false;
    if (name.compare(0, prefix.size(), prefix) != 0) return false;
    if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
    std::string stem = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    size_t dash = stem.rfind('-');
    if (dash == std::string::npos || dash == 0 || dash + 1 >= stem.size()) return false;
    p.version = stem.substr(0, dash);
    p.arch = stem.substr(dash + 1);
    p.file = name;
    p.component = "relay";
    return true;
}

// 目录里的包只按文件名识别，agent / client / relay 都收；其它包忽略
bool parseRepoPkg(const std::string& name, RepoPkg& p) {
    return parseAgentPkg(name, p) || parseClientPkg(name, p) || parseRelayPkg(name, p);
}

void walkRepoPkgs(const std::string& dir, int depth, std::vector<RepoPkg>& out) {
    if (depth > 3) return;
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        if (de->d_name[0] == '.') continue;
        std::string name = de->d_name;
        std::string full = dir + "/" + name;
        struct stat st{};
        if (lstat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            walkRepoPkgs(full, depth + 1, out);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        RepoPkg p;
        if (!parseRepoPkg(name, p)) continue;
        p.path = full;
        p.size = (long long)st.st_size;
        out.push_back(p);
    }
    closedir(d);
}

// 扫 packages/ 下所有 agent / client 包（深度最多 3：<组件>/<版本>/<架构>/<文件>）
bool scanRepoPkgs(const std::string& file_dir, std::vector<RepoPkg>& out, std::string& err) {
    if (file_dir.empty()) { err = "文件仓库没配置"; return false; }
    std::string root = file_dir + "/packages";
    struct stat st{};
    if (stat(root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        err = "文件仓库里没有 packages/ 目录";
        return false;
    }
    walkRepoPkgs(root, 0, out);
    return true;
}

// 找到指定组件/架构的包：version 为空取最新；variant 只对 agent 有意义，空表示不限
bool findPkg(const std::string& file_dir, const std::string& component, const std::string& version,
             const std::string& req_arch, const std::string& variant, RepoPkg& out, std::string& err) {
    std::vector<RepoPkg> all;
    if (!scanRepoPkgs(file_dir, all, err)) return false;

    std::vector<std::string> cands = archCandidates(req_arch);
    for (const auto& arch : cands) {
        const RepoPkg* best = nullptr;
        for (const auto& p : all) {
            if (p.component != component || p.arch != arch) continue;
            if (!variant.empty() && p.variant != variant) continue;
            if (!version.empty() && p.version != version) continue;
            if (best == nullptr || versionCmp(p.version, best->version) > 0) best = &p;
        }
        if (best != nullptr) {
            out = *best;
            return true;
        }
    }
    if (!version.empty()) err = "没有 " + version + " 版本、" + req_arch + " 架构的 " + component + " 安装包";
    else if (!variant.empty()) err = "没有 " + variant + " 变体、" + req_arch + " 架构的 " + component + " 安装包";
    else err = "没有 " + req_arch + " 架构的 " + component + " 安装包";
    return false;
}


// 查询串值编码：只保留 unreserved 与 : , -，其余按 %XX 转义

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

// 目标机执行的安装脚本。只依赖 sh + curl + tar，不假设有 rtunnel-client。
const char* kInstallScript = R"SH(#!/bin/sh
# rtunnel-agent 一键安装（管理台部署页生成，令牌到期后失效）
#   curl -fsSL --pinnedpubkey 'sha256//...' 'https://<relay>/install/<atk>' | sh
set -eu

BASE=@BASE@
TOKEN=@TOKEN@
VARIANT=@VARIANT@
SERVER=@SERVER@
ALLOW=@ALLOW@
DTK=@DTK@
PIN=@PIN@
PLUGIN_PUBKEY=@PLUGIN_PUBKEY@

say() { printf '%s\n' "$*"; }
die() { printf '安装失败: %s\n' "$*" >&2; exit 1; }
if [ -n "$PIN" ]; then
    fetch() { curl -fsSL --pinnedpubkey "$PIN" "$@"; }
else
    fetch() { curl -fsSL "$@"; }
fi

[ "$(id -u)" = "0" ] || die "需要 root 权限，请用 sudo sh 重跑"
[ -n "$DTK" ] || die "安装令牌没有绑定设备令牌，请回管理台重新生成命令"

# 架构归一：与仓库里的包名一致（要在下载前决定取哪个包）
ARCH=$(uname -m)
case "$ARCH" in
    armv6l|armv7l|armv8l|arm|armhf) ARCH=armv7l ;;
    arm64) ARCH=aarch64 ;;
    amd64) ARCH=x86_64 ;;
esac

case "$VARIANT" in lite|web) ;; *) die "安装变体不对: $VARIANT" ;; esac

TMP=$(mktemp -d /tmp/rtunnel-install.XXXXXX) || die "mktemp 失败"
trap 'rm -rf "$TMP"' EXIT INT TERM

say "架构    : $ARCH"
say "变体    : $VARIANT"
say "relay   : $SERVER"

say "下载安装包…"
fetch --retry 2 --connect-timeout 10 -D "$TMP/pkg.hdr" \
    "$BASE/install/$TOKEN/pkg?arch=$ARCH" -o "$TMP/pkg.tar.gz" \
    || die "下载失败（令牌可能已过期，回管理台重新生成）"
WANT_SHA=$(sed -n 's/^[Xx]-[Pp]ackage-[Ss]ha256:[[:space:]]*//p' "$TMP/pkg.hdr" | tr -d '\r' | tail -1)
[ -n "$WANT_SHA" ] || die "安装包响应缺少 X-Package-SHA256 校验值"
GOT_SHA=$(sha256sum "$TMP/pkg.tar.gz" | awk '{print $1}')
[ "$GOT_SHA" = "$WANT_SHA" ] || die "安装包 sha256 校验失败"
tar -tzf "$TMP/pkg.tar.gz" >/dev/null 2>&1 || die "安装包不完整"
mkdir -p "$TMP/pkg"
tar -xzf "$TMP/pkg.tar.gz" --strip-components=1 -C "$TMP/pkg" || die "解压失败"

# 设备 ID 与指纹都取自包里这个 agent 自己：安装脚本不再复制一份取网卡/读
# machine-id 的规则，指纹因此不会因为「两处各算一份」而对不上。
say "读取设备指纹…"
FP_OUT=$("$TMP/pkg/bin/rtunnel-agent" --print-fingerprint 2>/dev/null) \
    || die "包里的 agent 不支持 --print-fingerprint，请先在管理台发布新版安装包"
FP_JSON=$(printf '%s\n' "$FP_OUT" | sed -n 's/^components //p' | head -1)
FP_HASH=$(printf '%s\n' "$FP_OUT" | sed -n 's/^fingerprint //p' | head -1)
FP_SRC=$(printf '%s\n' "$FP_OUT" | sed -n 's/^source //p' | head -1)
[ -n "$FP_JSON" ] || die "读取设备指纹失败（读不到 machine-id / DMI / MAC）"

DEVID=$(printf '%s' "$FP_JSON" | sed -n 's/.*"mac":"\([^"]*\)".*/\1/p' | tr -d ':-')
[ -n "$DEVID" ] || die "找不到网卡 MAC，无法生成设备 ID"

say "设备 ID : $DEVID"
say "设备指纹: $(printf '%s' "$FP_HASH" | cut -c1-16)…（$FP_SRC）"

# 登记：把 devid 拼进 agent 给的分量里，字段名与 relay 的 deviceInstallRegister 一致
REG_JSON=$(printf '{"devid":"%s",%s' "$DEVID" "${FP_JSON#\{}")
say "登记设备指纹…"
fetch --retry 2 --connect-timeout 10 -X POST \
    -H 'Content-Type: application/json' -d "$REG_JSON" \
    "$BASE/install/$TOKEN/register" -o "$TMP/register.json" \
    || die "设备登记失败（令牌可能已过期，回管理台重新生成）"

# 身份参数必须在 install.sh --start 之前落盘（agent 启动时会检查 --devid）。
# dtk 单独放 0600 文件，args 里只保存路径，避免明文出现在进程参数里。
PREFIX=/opt/rtunnel/agent
CONF_DIR=/opt/data/etc
mkdir -p "$CONF_DIR"
umask 077
printf '%s\n' "$DTK" > "$CONF_DIR/rtunnel-agent.token.new"
chmod 0600 "$CONF_DIR/rtunnel-agent.token.new"
mv -f "$CONF_DIR/rtunnel-agent.token.new" "$CONF_DIR/rtunnel-agent.token"
ARGS="--devid $DEVID --server $SERVER --dtk-file $CONF_DIR/rtunnel-agent.token"
if [ -n "$ALLOW" ]; then ARGS="$ARGS --allow $ALLOW"; fi
printf 'AGENT_ARGS="%s"\n' "$ARGS" > "$CONF_DIR/rtunnel-agent.args.new"
chmod 0600 "$CONF_DIR/rtunnel-agent.args.new"
mv -f "$CONF_DIR/rtunnel-agent.args.new" "$CONF_DIR/rtunnel-agent.args"
umask 022
# 插件包签名信任锚：之后 relay 下发的插件包都必须带这把私钥的签名才能安装
if [ -n "$PLUGIN_PUBKEY" ]; then
    printf '%s\n' "$PLUGIN_PUBKEY" > "$CONF_DIR/rtunnel-agent.plugin-pub.pem.new"
    chmod 0644 "$CONF_DIR/rtunnel-agent.plugin-pub.pem.new"
    mv -f "$CONF_DIR/rtunnel-agent.plugin-pub.pem.new" "$CONF_DIR/rtunnel-agent.plugin-pub.pem"
    say "已写入插件签名公钥: $CONF_DIR/rtunnel-agent.plugin-pub.pem"
fi

say "安装…"
sh "$TMP/pkg/install.sh" --pkg-dir "$TMP/pkg" --variant "$VARIANT" \
    --prefix "$PREFIX" --start || die "install.sh 失败"

if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then
    # 参数变了，已在跑的服务要重启才会用新的 devid
    systemctl restart rtunnel-agent || die "主 agent 重启失败"
    # 验收走 install.sh --check：版本/运行身份/helper 握手只有这一份判据
    sh "$TMP/pkg/install.sh" --pkg-dir "$TMP/pkg" --prefix "$PREFIX" \
        --check || die "安装验收失败（见上一条输出）"
    say "主 agent 与 root 辅助服务均已运行，priv=helper"
else
    say "非 systemd 环境：请手动启动 $PREFIX/bin/rtunnel-agent"
fi

say ""
say "完成：$DEVID 已安装并绑定设备指纹，回管理台设备列表看是否上线。"
)SH";

// relay 的一键安装：目标机是「另一台 relay」，不需要设备 ID / 指纹 / dtk。
// 管理台初始化令牌在目标机上生成并打印，不通过 URL 传递。
const char* kRelayInstallScript = R"SH(#!/bin/sh
# rtunnel-relay 一键安装（管理台部署页生成，令牌到期后失效）
#   curl -fsSL --pinnedpubkey 'sha256//...' 'https://<relay>/install/<atk>?component=relay' | sudo sh
set -eu

BASE=@BASE@
TOKEN=@TOKEN@
ADMIN=@ADMIN@
DATA_PORT=@DATA_PORT@
TLS=@TLS@
PIN=@PIN@

say() { printf '%s\n' "$*"; }
die() { printf '安装失败: %s\n' "$*" >&2; exit 1; }
if [ -n "$PIN" ]; then
    fetch() { curl -fsSL --pinnedpubkey "$PIN" "$@"; }
else
    fetch() { curl -fsSL "$@"; }
fi

[ "$(id -u)" = "0" ] || die "需要 root 权限，请用 sudo sh 重跑"
[ -n "$DATA_PORT" ] || die "缺少数据端口，请回管理台重新生成命令"
case "$DATA_PORT" in *[!0-9]*) die "数据端口不是数字: $DATA_PORT" ;; esac
[ -n "$ADMIN" ] || die "缺少管理台监听地址，请回管理台重新生成命令"

# 架构归一：与仓库里的包名一致（要在下载前决定取哪个包）
ARCH=$(uname -m)
case "$ARCH" in
    armv6l|armv7l|armv8l|arm|armhf) ARCH=armv7l ;;
    arm64) ARCH=aarch64 ;;
    amd64) ARCH=x86_64 ;;
esac

ADMIN_PORT=${ADMIN##*:}
case "$TLS" in 1) SCHEME=https ;; *) SCHEME=http ;; esac

say "架构    : $ARCH"
say "数据端口: $DATA_PORT"
say "管理台  : $ADMIN（$SCHEME）"

# relay 的 unit 以 rtunnel 用户运行；新机器没有这个用户时服务起不来
if ! id rtunnel >/dev/null 2>&1; then
    command -v useradd >/dev/null 2>&1 || die "缺少 useradd，请先建 rtunnel 系统用户"
    useradd -r -s /usr/sbin/nologin rtunnel || die "创建 rtunnel 用户失败"
    say "已创建系统用户 rtunnel"
fi

TMP=$(mktemp -d /tmp/rtunnel-relay-install.XXXXXX) || die "mktemp 失败"
trap 'rm -rf "$TMP"' EXIT INT TERM

say "下载安装包…"
fetch --retry 2 --connect-timeout 10 -D "$TMP/pkg.hdr" \
    "$BASE/install/$TOKEN/pkg?arch=$ARCH" -o "$TMP/pkg.tar.gz" \
    || die "下载失败（令牌可能已过期，回管理台重新生成）"
WANT_SHA=$(sed -n 's/^[Xx]-[Pp]ackage-[Ss]ha256:[[:space:]]*//p' "$TMP/pkg.hdr" | tr -d '\r' | tail -1)
[ -n "$WANT_SHA" ] || die "安装包响应缺少 X-Package-SHA256 校验值"
GOT_SHA=$(sha256sum "$TMP/pkg.tar.gz" | awk '{print $1}')
[ "$GOT_SHA" = "$WANT_SHA" ] || die "安装包 sha256 校验失败"
tar -tzf "$TMP/pkg.tar.gz" >/dev/null 2>&1 || die "安装包不完整"
mkdir -p "$TMP/pkg"
tar -xzf "$TMP/pkg.tar.gz" --strip-components=1 -C "$TMP/pkg" || die "解压失败"

# 管理台初始化令牌：在目标机生成，只打印一次；不回传到发起安装的那台 relay
if command -v openssl >/dev/null 2>&1; then
    ADMIN_TOKEN=$(openssl rand -hex 24)
else
    ADMIN_TOKEN=$(head -c 24 /dev/urandom | od -An -tx1 | tr -d ' \n')
fi
[ ${#ADMIN_TOKEN} -ge 32 ] || die "生成管理台令牌失败"

CONF_DIR=/etc/rtunnel
CONF=$CONF_DIR/relay.env
mkdir -p "$CONF_DIR"
# systemd 的 StateDirectory 会建这个目录；非 systemd 的 restart.sh 不会，
# 这里统一建好并交给 rtunnel，两种启动方式都能用同一份配置。
STATE_DIR=/var/lib/rtunnel/relay
mkdir -p "$STATE_DIR/files"
chown -R rtunnel:rtunnel "$STATE_DIR" 2>/dev/null || true
FRESH_CONF=0
if [ -f "$CONF" ]; then
    say "保留已有配置 $CONF（本次不写新令牌）"
    ADMIN_TOKEN=
else
    # 只写能覆盖 unit 默认值的项：端口、管理台监听、TLS、状态目录。
    ARGS="--admin-token $ADMIN_TOKEN --admin $ADMIN --port $DATA_PORT --admin-db $STATE_DIR/admin.db --admin-file-dir $STATE_DIR/files"
    if [ "$TLS" = "1" ]; then
        # 自签证书必须落在 rtunnel 可写的目录，默认相对路径在 prefix 下会失败
        ARGS="$ARGS --admin-tls-selfsigned --admin-tls-dir $STATE_DIR/tls"
    else
        # 非回环明文监听默认拒绝，只有显式请求 tls=0 才放行
        case "$ADMIN" in 127.0.0.1:*|localhost:*|\[::1\]:*|:*) ;; *) ARGS="$ARGS --admin-allow-plaintext" ;; esac
    fi
    umask 077
    printf 'RELAY_ARGS="%s"\n' "$ARGS" > "$CONF.new"
    mv -f "$CONF.new" "$CONF"
    umask 022
    FRESH_CONF=1
    say "已写配置 $CONF"
fi

say "安装…"
# 非 systemd 时 install.sh 会调 restart.sh，它从 RTUNNEL_RELAY_ARGS 读参数文件
RTUNNEL_RELAY_ARGS=$CONF sh "$TMP/pkg/install.sh" --start || die "install.sh 失败"

# 端口真的在监听才算成功：只 is-active 可能进程活着但配置错（端口被占/证书读不到）
CODE=$(curl -sk -o /dev/null -w '%{http_code}' --connect-timeout 3 \
    "$SCHEME://127.0.0.1:$ADMIN_PORT/" 2>/dev/null || true)
[ "$CODE" != "000" ] || die "管理台没有响应（$SCHEME://127.0.0.1:$ADMIN_PORT/${CODE:+，HTTP $CODE}）"

say ""
say "完成：relay 已安装并启动。"
say "  数据面   : 0.0.0.0:$DATA_PORT"
say "  管理台   : $SCHEME://<本机IP>:$ADMIN_PORT"
if [ -n "$ADMIN_TOKEN" ]; then
    say "  初始化令牌: $ADMIN_TOKEN"
    say "（令牌只显示这一次；首次打开管理台时用它初始化管理员账号）"
elif [ "$FRESH_CONF" = 0 ]; then
    say "  配置已存在，初始化令牌沿用 $CONF 里的 --admin-token"
fi
)SH";

// 请求来源：host 只允许主机名/IP 与端口，避免把 Host 头拼进 shell 脚本
bool installHost(const HttpContextPtr& ctx, std::string& host) {
    host = ctx->header("Host");
    if (host.empty() || host.size() > 128) return false;
    for (char c : host) {
        if (!isalnum((unsigned char)c) && c != '.' && c != ':' && c != '[' && c != ']' &&
            c != '-' && c != '_')
            return false;
    }
    return true;
}

bool installAuth(AdminDb& db, const HttpContextPtr& ctx, std::string& variant, long long& token_id,
                 long long& device_token_id, std::string& err) {
    std::string tok = ctx->param("token");
    if (!installTokenShape(tok)) { err = "bad token"; return false; }
    return db.adminTokenInstallAuth(AdminDb::sha256Hex(tok), AdminDb::nowMs(), variant, token_id,
                                    device_token_id, err);
}

// 登记接口的值：只允许能进 JSON 的常规字符，长度也限死
bool installSafeField(const std::string& s, size_t max) {
    if (s.size() > max) return false;
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool installSafeDevid(const std::string& s) {
    if (s.size() < 6 || s.size() > 96) return false;
    for (char c : s) {
        if (!isalnum((unsigned char)c) && c != '-' && c != '_' && c != ':' && c != '.') return false;
    }
    return true;
}

// 脚本里要写进 shell 的值：server 是 host:port，allow 是端口列表
bool installSafeServer(const std::string& s) {
    if (s.empty() || s.size() > 128 || s[0] == '-') return false;
    for (char c : s) {
        if (!isalnum((unsigned char)c) && c != '.' && c != ':' && c != '-' && c != '_' &&
            c != '[' && c != ']')
            return false;
    }
    return true;
}

bool installSafeAllow(const std::string& s) {
    if (s.size() > 200) return false;
    for (char c : s) {
        if (!isdigit((unsigned char)c) && c != ',' && c != '-') return false;
    }
    return true;
}

} // namespace

// GET /install/:token —— 安装脚本
void handleInstallScript(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string variant, err;
    long long token_id = 0, device_token_id = 0;
    if (!installAuth(*d.db, ctx, variant, token_id, device_token_id, err)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("安装令牌无效或已过期，请回管理台重新生成\n");
        return;
    }
    std::string host;
    if (!installHost(ctx, host)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("bad host\n");
        return;
    }
    std::string base = (adminReqIsHttps(ctx) ? "https://" : "http://") + host;

    // relay：目标机装的是另一个 relay，没有设备身份，走单独的脚本。
    if (variant == "relay") {
        std::string admin = ctx->param("admin");
        std::string data_port = ctx->param("data_port");
        std::string tls = ctx->param("tls");
        bool port_ok = !data_port.empty() && data_port.size() <= 5 &&
                       std::all_of(data_port.begin(), data_port.end(),
                                   [](char c) { return isdigit((unsigned char)c); });
        int pn = port_ok ? atoi(data_port.c_str()) : 0;
        if (!installSafeServer(admin) || !port_ok || pn < 1 || pn > 65535) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->response->content_type = TEXT_PLAIN;
            ctx->send("缺少或不合法的数据端口 / 管理台监听地址（用管理台重新生成命令）\n");
            return;
        }
        if (tls != "0" && tls != "1") {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->response->content_type = TEXT_PLAIN;
            ctx->send("tls 只能是 0 或 1\n");
            return;
        }
        std::string pin, perr;
        if (adminReqIsHttps(ctx) && !d.cfg->tls_active_cert.empty())
            admin_tls_cert_pin(d.cfg->tls_active_cert, pin, perr);
        std::string script = kRelayInstallScript;
        script = replaceAll(script, "@PIN@", rtshell::quote(pin));
        script = replaceAll(script, "@BASE@", rtshell::quote(base));
        script = replaceAll(script, "@TOKEN@", rtshell::quote(ctx->param("token")));
        script = replaceAll(script, "@ADMIN@", rtshell::quote(admin));
        script = replaceAll(script, "@DATA_PORT@", rtshell::quote(data_port));
        script = replaceAll(script, "@TLS@", rtshell::quote(tls));
        ctx->response->content_type = TEXT_PLAIN;
        ctx->response->headers["Content-Type"] = "text/x-shellscript; charset=utf-8";
        ctx->response->headers["Cache-Control"] = "no-store";
        ctx->send(script);
        return;
    }

    std::string server = ctx->param("server");
    std::string allow = ctx->param("allow");
    if (!installSafeServer(server)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("缺少或不合法的 relay 地址（用管理台重新生成命令）\n");
        return;
    }
    if (!installSafeAllow(allow)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("允许端口不合法\n");
        return;
    }

    // dtk 由命令带过来，服务端只存哈希；这里核对该 dtk 确实是这条安装令牌签发的，
    // 避免别人拿自己的安装令牌来借别的设备令牌。
    std::string dtk_plain = ctx->param("dtk");
    if (!rtutil::isDeviceToken(dtk_plain)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("命令缺少设备令牌，请回管理台重新生成\n");
        return;
    }
    if (!d.db->adminTokenDeviceMatches(device_token_id, AdminDb::sha256Hex(dtk_plain))) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("设备令牌与安装令牌不匹配，请回管理台重新生成\n");
        return;
    }

    std::string pin, perr;
    if (adminReqIsHttps(ctx) && !d.cfg->tls_active_cert.empty())
        admin_tls_cert_pin(d.cfg->tls_active_cert, pin, perr);
    std::string pubkey, pkerr;
    if (!pluginsign::publicKey(*d.cfg, pubkey, pkerr))
        logf_w_("[install] 生成插件签名公钥失败: %s", pkerr.c_str());
    std::string script = kInstallScript;
    script = replaceAll(script, "@PIN@", rtshell::quote(pin));
    script = replaceAll(script, "@PLUGIN_PUBKEY@", rtshell::quote(pubkey));
    script = replaceAll(script, "@BASE@", rtshell::quote(base));
    script = replaceAll(script, "@TOKEN@", rtshell::quote(ctx->param("token")));
    script = replaceAll(script, "@VARIANT@", rtshell::quote(variant));
    script = replaceAll(script, "@SERVER@", rtshell::quote(server));
    script = replaceAll(script, "@ALLOW@", rtshell::quote(allow));
    script = replaceAll(script, "@DTK@", rtshell::quote(dtk_plain));

    ctx->response->content_type = TEXT_PLAIN;
    ctx->response->headers["Content-Type"] = "text/x-shellscript; charset=utf-8";
    ctx->response->headers["Cache-Control"] = "no-store";
    ctx->send(script);
}

// POST /install/:token/register —— 目标机登记设备指纹
void handleInstallRegister(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string variant, err;
    long long token_id = 0, device_token_id = 0;
    if (!installAuth(*d.db, ctx, variant, token_id, device_token_id, err)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "安装令牌无效或已过期");
        return;
    }
    if (variant == "relay") {
        apiBad(ctx, "relay 安装不需要登记设备指纹");
        return;
    }
    json req;
    if (!reqObj(ctx, req)) return;

    std::string devid = req.value("devid", std::string());
    std::string arch = req.value("arch", std::string());
    std::string hostname = req.value("hostname", std::string());
    if (!installSafeDevid(devid)) { apiBad(ctx, "devid 不合法"); return; }
    if (!installSafeField(arch, 32) || !installSafeField(hostname, 96)) {
        apiBad(ctx, "arch/hostname 不合法");
        return;
    }
    // 分量本身由 relay 重新规范化+哈希，不信任客户端传的摘要
    std::string fp_out;
    std::string machine_id = req.value("machine_id", std::string());
    std::string product_uuid = req.value("product_uuid", std::string());
    std::string board_serial = req.value("board_serial", std::string());
    std::string product_serial = req.value("product_serial", std::string());
    std::string mac = req.value("mac", std::string());
    // 展示用的来源名与 agent 的 device_fp 保持一致（machine-id/dmi/mac）
    std::string source;
    if (!machine_id.empty()) source = "machine-id";
    if (!product_uuid.empty() || !board_serial.empty() || !product_serial.empty())
        source += source.empty() ? "dmi" : "+dmi";
    if (!mac.empty()) source += source.empty() ? "mac" : "+mac";
    if (!installSafeField(machine_id, 128) || !installSafeField(product_uuid, 128) ||
        !installSafeField(board_serial, 128) || !installSafeField(product_serial, 128) ||
        !installSafeField(mac, 64)) {
        apiBad(ctx, "指纹分量不合法");
        return;
    }
    if (!d.db->deviceInstallRegister(devid, token_id, req.dump(), arch, hostname, source, fp_out, err)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, err);
        return;
    }
    json out;
    out["ok"] = true;
    out["devid"] = devid;
    out["fingerprint"] = fp_out;
    out["variant"] = variant;
    writeAuditEx(d, "device.register", "install", devid, "ok",
            "variant=" + variant + " fp=" + fp_out.substr(0, 16));
    apiJson(ctx, out);
}

// GET /install/:token/pkg —— 安装包
void handleInstallPkg(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string variant, err;
    long long token_id = 0, device_token_id = 0;
    if (!installAuth(*d.db, ctx, variant, token_id, device_token_id, err)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "安装令牌无效或已过期");
        return;
    }
    std::string arch = ctx->param("arch");
    if (arch.empty()) arch = "x86_64";
    RepoPkg p;
    const char* component = (variant == "relay") ? "relay" : "agent";
    const char* want_variant = (variant == "relay") ? "" : variant.c_str();
    if (!findPkg(d.cfg->file_dir, component, "", arch, want_variant, p, err)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, err);
        return;
    }
    FILE* fp = fopen(p.path.c_str(), "rb");
    if (!fp) { apiError(ctx, HTTP_STATUS_NOT_FOUND, "安装包读不到"); return; }
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (n <= 0 || n > 64L * 1024 * 1024) {
        fclose(fp);
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "安装包大小异常");
        return;
    }
    hv::HttpResponseWriter* w = ctx->writer.get();
    if (!w) {
        fclose(fp);
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "no writer");
        return;
    }
    ctx->response->content_type = APPLICATION_OCTET_STREAM;
    ctx->response->headers["Content-Disposition"] = "attachment; filename=\"" + p.file + "\"";
    ctx->response->headers["Cache-Control"] = "no-store";
    // 包内容哈希：安装脚本据此校验下载结果，防止中间人/损坏替换
    ctx->response->headers["X-Package-SHA256"] = rtutil::sha256File(p.path);
    w->Begin();
    w->WriteStatus(HTTP_STATUS_OK);
    w->EndHeaders("Content-Length", (long long)n);
    char buf[64 * 1024];
    long left = n;
    while (left > 0) {
        size_t want = left > (long)sizeof(buf) ? sizeof(buf) : (size_t)left;
        size_t got = fread(buf, 1, want, fp);
        if (got == 0) break;
        if (w->WriteBody(buf, (int)got) < 0) break;
        left -= (long)got;
    }
    fclose(fp);
    w->End();
}

// GET /api/v1/deploy/download-options?component=agent|client
// 仓库里该组件已发布的版本与架构，供「直接下载」下拉选择
void handleDeployDownloadOptions(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string component = ctx->param("component");
    if (component.empty()) component = "agent";
    if (component != "agent" && component != "client" && component != "relay") {
        apiBad(ctx, "component 只能是 agent/client/relay");
        return;
    }
    std::vector<RepoPkg> all;
    std::string err;
    if (!scanRepoPkgs(d.cfg->file_dir, all, err)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, err);
        return;
    }
    std::vector<const RepoPkg*> list;
    for (const auto& p : all) {
        if (p.component == component) list.push_back(&p);
    }
    std::sort(list.begin(), list.end(), [](const RepoPkg* a, const RepoPkg* b) {
        int c = versionCmp(a->version, b->version);
        if (c != 0) return c > 0;                 // 版本新的在前
        if (a->arch != b->arch) return a->arch < b->arch;
        if (a->variant != b->variant) return a->variant < b->variant;
        return a->file < b->file;
    });
    json items = json::array();
    for (const RepoPkg* p : list) {
        json o;
        o["version"] = p->version;
        o["arch"] = p->arch;
        if (!p->variant.empty()) o["variant"] = p->variant;
        o["filename"] = p->file;
        o["size"] = p->size;
        items.push_back(std::move(o));
    }
    json j;
    j["component"] = component;
    j["items"] = std::move(items);
    apiJson(ctx, j);
}

// POST /api/v1/deploy/download —— 生成 600 秒有效的一次性安装包下载 URL
// body: {component: agent|client, version?: 空=最新, arch, variant?: 仅 agent}
void handleDeployPkgDownload(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    json req;
    if (!reqObj(ctx, req)) return;

    std::string component = req.value("component", std::string("agent"));
    if (component != "agent" && component != "client" && component != "relay") {
        apiBad(ctx, "component 只能是 agent/client/relay");
        return;
    }
    std::string variant;
    if (component == "agent") {
        variant = req.value("variant", std::string("web"));
        if (variant != "lite" && variant != "web") {
            apiBad(ctx, "variant 只能是 lite/web");
            return;
        }
    }
    std::string version = req.value("version", std::string());
    if (version.size() > 32) {
        apiBad(ctx, "版本号过长");
        return;
    }
    std::string arch = req.value("arch", std::string());
    if (arch.empty() || arch.size() > 32) {
        apiBad(ctx, "需要目标架构（如 x86_64 / aarch64 / armv7l）");
        return;
    }
    RepoPkg p;
    std::string err;
    if (!findPkg(d.cfg->file_dir, component, version, arch, variant, p, err)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, err);
        return;
    }

    std::string host;
    if (!installHost(ctx, host)) { apiBad(ctx, "bad host"); return; }
    std::string token = rtutil::newClientToken();
    if (token.size() < 8) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "随机数不可用");
        return;
    }
    token = "dl-" + token.substr(4);   // 独立前缀，避免看起来像接入令牌 rtk-
    long long ttl_ms = 600000;
    long long expires = AdminDb::nowMs() + ttl_ms;

    d.db->downloadTokenPurgeExpired(AdminDb::nowMs());
    if (!d.db->downloadTokenCreate(AdminDb::sha256Hex(token), p.path, p.file, expires,
                                   actor.username, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    std::string base = (adminReqIsHttps(ctx) ? "https://" : "http://") + host;
    std::string url = base + "/download/" + token + "?e=" + std::to_string(expires);

    json j;
    j["ok"] = true;
    j["url"] = url;
    j["component"] = p.component;
    j["filename"] = p.file;
    j["size"] = p.size;
    j["arch"] = p.arch;
    if (!p.variant.empty()) j["variant"] = p.variant;
    j["version"] = p.version;
    j["expires_at_ms"] = expires;
    j["ttl_seconds"] = 600;
    writeAudit(d, actor.username, "deploy.download_url",
               "package=" + p.file + " ttl=600s");
    apiJson(ctx, j);
}

// GET /download/:token?e=<expires> —— 一次性安装包（agent / client 同一个下载口）
void handlePkgDownload(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string token = ctx->param("token");
    if (!installTokenShape(token)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("下载链接无效\n");
        return;
    }
    long long expires = atoll(ctx->param("e").c_str());
    std::string path, name, err;
    if (!d.db->downloadTokenUse(AdminDb::sha256Hex(token), AdminDb::nowMs(), expires,
                                path, name, err)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send(err + "\n");
        return;
    }
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "安装包读不到");
        return;
    }
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (n <= 0 || n > 64L * 1024 * 1024) {
        fclose(fp);
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "安装包大小异常");
        return;
    }
    hv::HttpResponseWriter* w = ctx->writer.get();
    if (!w) {
        fclose(fp);
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "no writer");
        return;
    }
    ctx->response->content_type = APPLICATION_OCTET_STREAM;
    ctx->response->headers["Content-Disposition"] = "attachment; filename=\"" + name + "\"";
    ctx->response->headers["Cache-Control"] = "no-store";
    w->Begin();
    w->WriteStatus(HTTP_STATUS_OK);
    w->EndHeaders("Content-Length", (long long)n);
    char buf[64 * 1024];
    long left = n;
    while (left > 0) {
        size_t want = left > (long)sizeof(buf) ? sizeof(buf) : (size_t)left;
        size_t got = fread(buf, 1, want, fp);
        if (got == 0) break;
        if (w->WriteBody(buf, (int)got) < 0) break;
        left -= (long)got;
    }
    fclose(fp);
    w->End();
    writeAuditEx(d, "deploy.download", "agent", name, "ok", "one-time url");
}

// POST /api/v1/deploy/install-token —— 签发临时安装 atk 并返回 curl 命令
void handleDeployInstallToken(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    if (actor.token_id > 0) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "API Token 不能签发安装令牌"); return; }
    json req;
    if (!reqObj(ctx, req)) return;

    std::string component = req.value("component", std::string("agent"));
    if (component != "agent" && component != "relay") {
        apiBad(ctx, "component 只能是 agent/relay");
        return;
    }
    const bool relay = (component == "relay");

    std::string variant;
    std::string server, allow;
    std::string admin_addr, data_port, tls;
    if (relay) {
        variant = "relay";
        admin_addr = req.value("admin_addr", std::string("0.0.0.0:9443"));
        if (!installSafeServer(admin_addr)) {
            apiBad(ctx, "管理台监听地址不合法（host:port）");
            return;
        }
        long long port_n = req.value("data_port", 18443LL);
        if (port_n < 1 || port_n > 65535) {
            apiBad(ctx, "数据端口必须在 1~65535");
            return;
        }
        data_port = std::to_string(port_n);
        tls = req.value("tls", true) ? "1" : "0";
    } else {
        variant = req.value("variant", std::string("web"));
        if (variant != "lite" && variant != "web") { apiBad(ctx, "variant 只能是 lite/web"); return; }
        server = req.value("server", std::string());
        allow = req.value("allow", std::string());
        if (server.empty() || server.size() > 128 || server[0] == '-') {
            apiBad(ctx, "relay 地址必填（host:port）");
            return;
        }
        for (char c : server) {
            if (!isalnum((unsigned char)c) && c != '.' && c != ':' && c != '-' && c != '_' &&
                c != '[' && c != ']') {
                apiBad(ctx, "relay 地址不合法");
                return;
            }
        }
        if (allow.size() > 200) { apiBad(ctx, "允许端口过长"); return; }
        for (char c : allow) {
            if (!isdigit((unsigned char)c) && c != ',' && c != '-') { apiBad(ctx, "允许端口不合法"); return; }
        }
    }

    long long ttl_min = req.value("ttl_minutes", 30LL);
    if (ttl_min <= 0) ttl_min = 30;
    if (ttl_min > 1440) ttl_min = 1440;   // 最长 24 小时
    long long expires = AdminDb::nowMs() + ttl_min * 60000LL;

    d.db->adminTokenPurgeExpiredInstall(AdminDb::nowMs());
    std::string plain, dtk, out, err;
    std::string name = std::string("一键安装 ") + variant;
    if (!d.db->adminTokenCreateInstall(actor.id, actor.username, name, variant, expires,
                                     actor.username, plain, dtk, out, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    std::string host;
    if (!installHost(ctx, host)) { apiBad(ctx, "bad host"); return; }
    bool https = adminReqIsHttps(ctx);
    std::string base = (https ? "https://" : "http://") + host;
    std::string curl_tls;
    if (https && !d.cfg->tls_active_cert.empty()) {
        std::string pin, perr;
        if (admin_tls_cert_pin(d.cfg->tls_active_cert, pin, perr))
            curl_tls = " --pinnedpubkey " + rtshell::quote(pin);
    }
    std::string url, command;
    if (relay) {
        // relay 命令里不带设备令牌：目标机装的是另一台 relay，自己生成管理台初始化令牌。
        url = base + "/install/" + plain + "?component=relay&admin=" + rturl::encode(admin_addr, ":,") +
              "&data_port=" + rturl::encode(data_port, ":,") + "&tls=" + rturl::encode(tls, ":,");
        command = "curl -fsSL" + curl_tls + " " + rtshell::quote(url) + " | sudo sh";
    } else {
        // dtk 放在命令里：目标机取脚本时带回来，服务端核对哈希后写进设备。
        // 命令本身就是安装凭据，和 atk 一样不要贴到公开地方。
        url = base + "/install/" + plain + "?server=" + rturl::encode(server, ":,") +
              "&dtk=" + rturl::encode(dtk, ":,");
        if (!allow.empty()) url += "&allow=" + rturl::encode(allow, ":,");
        command = "curl -fsSL" + curl_tls + " " + rtshell::quote(url) + " | sh";
    }

    json j = json::parse(out, nullptr, false);
    if (j.is_discarded()) j = json::object();
    j["token"] = plain;
    j["url"] = url;
    j["command"] = command;
    j["expires_at_ms"] = expires;
    j["component"] = component;
    j["variant"] = variant;
    if (!relay) j["device_token"] = rtutil::tokenPrefix(dtk);
    writeAudit(d, actor.username, "deploy.install_token",
          "component=" + component + " variant=" + variant + " ttl=" + std::to_string(ttl_min) + "m");
    apiJson(ctx, j);
}
