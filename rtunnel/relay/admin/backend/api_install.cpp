// 部署页「一键安装」：临时 atk + curl 命令。
//
// 目标机只需要 sh + curl，不需要 SSH、不需要预置 rtunnel-client：
//   curl -fsSLk 'https://<relay>/install/atk-xxx' | sh
// 令牌是 purpose='install' 的临时 atk，只能取这个脚本和安装包，不能调管理 API，
// 到期自动失效。设备 ID 用 MAC 生成，同一令牌可以在多台机器上装。
#include "admin_server.hpp"
#include "admin_util.hpp"
#include "api_reply.hpp"
#include "cpputil/json.hpp"
#include "common/token_util.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

struct AgentPkg {
    std::string file;     // 文件名
    std::string path;     // 文件仓库里的绝对路径
    std::string version;
    std::string arch;
    std::string variant;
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
bool parseAgentPkg(const std::string& name, AgentPkg& p) {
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
    return true;
}

void walkAgentPkgs(const std::string& dir, int depth, std::vector<AgentPkg>& out) {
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
            walkAgentPkgs(full, depth + 1, out);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        AgentPkg p;
        if (!parseAgentPkg(name, p)) continue;
        p.path = full;
        p.size = (long long)st.st_size;
        out.push_back(p);
    }
    closedir(d);
}

// 找到该架构该变体的最新包；返回 false 表示仓库里没有
bool findAgentPkg(const std::string& file_dir, const std::string& req_arch,
                  const std::string& variant, AgentPkg& out, std::string& err) {
    if (file_dir.empty()) { err = "文件仓库没配置"; return false; }
    std::string root = file_dir + "/packages";
    struct stat st{};
    if (stat(root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        err = "文件仓库里没有 packages/ 目录";
        return false;
    }
    std::vector<AgentPkg> all;
    walkAgentPkgs(root, 0, all);

    std::vector<std::string> cands = archCandidates(req_arch);
    for (const auto& arch : cands) {
        const AgentPkg* best = nullptr;
        for (const auto& p : all) {
            if (p.variant != variant || p.arch != arch) continue;
            if (best == nullptr || versionCmp(p.version, best->version) > 0) best = &p;
        }
        if (best != nullptr) {
            out = *best;
            return true;
        }
    }
    err = "没有 " + variant + " 变体、" + req_arch + " 架构的 agent 安装包";
    return false;
}

std::string shellQuote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

// 查询串值编码：只保留 unreserved 与 : , -，其余按 %XX 转义
std::string queryEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' || c == ':' || c == ',') {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0xF];
        }
    }
    return out;
}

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
#   curl -fsSLk 'https://<relay>/install/<atk>' | sh
set -eu

BASE=@BASE@
TOKEN=@TOKEN@
VARIANT=@VARIANT@
SERVER=@SERVER@
ALLOW=@ALLOW@
DTK=@DTK@

say() { printf '%s\n' "$*"; }
die() { printf '安装失败: %s\n' "$*" >&2; exit 1; }

[ "$(id -u)" = "0" ] || die "需要 root 权限，请用 sudo sh 重跑"
[ -n "$DTK" ] || die "安装令牌没有绑定设备令牌，请回管理台重新生成命令"

# 只保留能安全放进 JSON 的字符；与 agent/common/device_fp 的规范化一致
clean() { printf '%s' "$1" | tr -cd 'A-Za-z0-9._:/-' | tr 'A-F' 'a-f' | cut -c1-128; }
read_first() {
    for f in "$@"; do
        [ -r "$f" ] || continue
        v=$(head -n1 "$f" 2>/dev/null | tr -d ' \t\r\n')
        if [ -n "$v" ]; then printf '%s' "$v"; return 0; fi
    done
    return 0
}

# 架构归一：与仓库里的包名一致
ARCH=$(uname -m)
case "$ARCH" in
    armv6l|armv7l|armv8l|arm|armhf) ARCH=armv7l ;;
    arm64) ARCH=aarch64 ;;
    amd64) ARCH=x86_64 ;;
esac

# 设备 ID = MAC：取第一个真实网卡的 MAC，跳过容器/虚拟设备
MAC=""
for f in /sys/class/net/*/address; do
    [ -r "$f" ] || continue
    n=${f#/sys/class/net/}
    n=${n%/address}
    case "$n" in
        lo|docker*|veth*|br-*|virbr*|cni*|flannel*|tun*|tap*|wg*|tailscale*|zt*) continue ;;
    esac
    a=$(tr 'A-F' 'a-f' < "$f" 2>/dev/null | tr -d ' \n')
    case "$a" in ""|00:00:00:00:00:00) continue ;; esac
    MAC=$a
    break
done
[ -n "$MAC" ] || die "找不到网卡 MAC，无法生成设备 ID"

DEVID=$(printf '%s' "$MAC" | tr -d ':-')

# 设备指纹分量：machine-id / DMI / MAC。agent 启动时会用同样的分量重算，
# 这里先登记，relay 才能把 dtk 和这台机器绑定起来。
FP_MACHINE_ID=$(clean "$(read_first /etc/machine-id /var/lib/dbus/machine-id)")
FP_PRODUCT_UUID=$(clean "$(read_first /sys/class/dmi/id/product_uuid)")
FP_BOARD_SERIAL=$(clean "$(read_first /sys/class/dmi/id/board_serial)")
FP_PRODUCT_SERIAL=$(clean "$(read_first /sys/class/dmi/id/product_serial)")
FP_HOSTNAME=$(clean "$(hostname 2>/dev/null || true)")
FP_MAC=$(clean "$MAC")

case "$VARIANT" in lite|web) ;; *) die "安装变体不对: $VARIANT" ;; esac

TMP=$(mktemp -d /tmp/rtunnel-install.XXXXXX) || die "mktemp 失败"
trap 'rm -rf "$TMP"' EXIT INT TERM

say "设备 ID : $DEVID"
say "架构    : $ARCH"
say "变体    : $VARIANT"
say "relay   : $SERVER"

# 先把设备指纹登记到 relay：这之后 dtk 才和这台机器绑定
REG_JSON=$(printf '{"devid":"%s","arch":"%s","hostname":"%s","machine_id":"%s","product_uuid":"%s","board_serial":"%s","product_serial":"%s","mac":"%s"}' \
    "$DEVID" "$ARCH" "$FP_HOSTNAME" "$FP_MACHINE_ID" "$FP_PRODUCT_UUID" \
    "$FP_BOARD_SERIAL" "$FP_PRODUCT_SERIAL" "$FP_MAC")
say "登记设备指纹…"
curl -fsSLk --retry 2 --connect-timeout 10 -X POST \
    -H 'Content-Type: application/json' -d "$REG_JSON" \
    "$BASE/install/$TOKEN/register" -o "$TMP/register.json" \
    || die "设备登记失败（令牌可能已过期，回管理台重新生成）"
FP=$(sed -n 's/.*"fingerprint"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$TMP/register.json" | head -1)
if [ -n "$FP" ]; then
    say "设备指纹: $(printf '%s' "$FP" | cut -c1-16)…"
else
    say "设备指纹: 已登记（relay 未返回摘要）"
fi

say "下载安装包…"

curl -fsSLk --retry 2 --connect-timeout 10 \
    "$BASE/install/$TOKEN/pkg?arch=$ARCH" -o "$TMP/pkg.tar.gz" \
    || die "下载失败（令牌可能已过期，回管理台重新生成）"

tar -tzf "$TMP/pkg.tar.gz" >/dev/null 2>&1 || die "安装包不完整"
mkdir -p "$TMP/pkg"
tar -xzf "$TMP/pkg.tar.gz" --strip-components=1 -C "$TMP/pkg" || die "解压失败"

# 身份参数必须在 install.sh --start 之前落盘（agent 启动时会检查 --devid）。
# dtk 单独放 0600 文件，args 里只保存路径，避免明文出现在进程参数里。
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

say "安装…"
sh "$TMP/pkg/install.sh" --pkg-dir "$TMP/pkg" --variant "$VARIANT" \
    --prefix /opt/rtunnel/agent --start || die "install.sh 失败"

if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then
    # 参数变了，已在跑的服务要重启才会用新的 devid
    systemctl restart rtunnel-agent >/dev/null 2>&1 || true
    say "服务状态: $(systemctl is-active rtunnel-agent 2>/dev/null || echo unknown)"
else
    say "非 systemd 环境：请手动启动 /opt/rtunnel/agent/bin/rtunnel-agent"
fi

say ""
say "完成：$DEVID 已安装并绑定设备指纹，回管理台设备列表看是否上线。"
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
void AdminServer::handleInstallScript(const HttpContextPtr& ctx) {
    std::string variant, err;
    long long token_id = 0, device_token_id = 0;
    if (!installAuth(db_, ctx, variant, token_id, device_token_id, err)) {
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
    std::string base = (adminReqIsHttps(ctx) ? "https://" : "http://") + host;

    // dtk 由命令带过来，服务端只存哈希；这里核对该 dtk 确实是这条安装令牌签发的，
    // 避免别人拿自己的安装令牌来借别的设备令牌。
    std::string dtk_plain = ctx->param("dtk");
    if (!rtutil::isDeviceToken(dtk_plain)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("命令缺少设备令牌，请回管理台重新生成\n");
        return;
    }
    if (!db_.adminTokenDeviceMatches(device_token_id, AdminDb::sha256Hex(dtk_plain))) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->response->content_type = TEXT_PLAIN;
        ctx->send("设备令牌与安装令牌不匹配，请回管理台重新生成\n");
        return;
    }

    std::string script = kInstallScript;
    script = replaceAll(script, "@BASE@", shellQuote(base));
    script = replaceAll(script, "@TOKEN@", shellQuote(ctx->param("token")));
    script = replaceAll(script, "@VARIANT@", shellQuote(variant));
    script = replaceAll(script, "@SERVER@", shellQuote(server));
    script = replaceAll(script, "@ALLOW@", shellQuote(allow));
    script = replaceAll(script, "@DTK@", shellQuote(dtk_plain));

    ctx->response->content_type = TEXT_PLAIN;
    ctx->response->headers["Content-Type"] = "text/x-shellscript; charset=utf-8";
    ctx->response->headers["Cache-Control"] = "no-store";
    ctx->send(script);
}

// POST /install/:token/register —— 目标机登记设备指纹
void AdminServer::handleInstallRegister(const HttpContextPtr& ctx) {
    std::string variant, err;
    long long token_id = 0, device_token_id = 0;
    if (!installAuth(db_, ctx, variant, token_id, device_token_id, err)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "安装令牌无效或已过期");
        return;
    }
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) { apiBad(ctx, "bad json"); return; }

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
    std::string source;
    auto part = [&req, &source](const char* key) {
        std::string v = req.value(key, std::string());
        if (!v.empty()) {
            if (!source.empty()) source += "+";
            source += key;
        }
        return v;
    };
    std::string machine_id = part("machine_id");
    std::string product_uuid = part("product_uuid");
    std::string board_serial = part("board_serial");
    std::string product_serial = part("product_serial");
    std::string mac = part("mac");
    if (!installSafeField(machine_id, 128) || !installSafeField(product_uuid, 128) ||
        !installSafeField(board_serial, 128) || !installSafeField(product_serial, 128) ||
        !installSafeField(mac, 64)) {
        apiBad(ctx, "指纹分量不合法");
        return;
    }
    if (!db_.deviceInstallRegister(devid, token_id, req.dump(), arch, hostname, source, fp_out, err)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, err);
        return;
    }
    json out;
    out["ok"] = true;
    out["devid"] = devid;
    out["fingerprint"] = fp_out;
    out["variant"] = variant;
    auditEx("device.register", "install", devid, "ok",
            "variant=" + variant + " fp=" + fp_out.substr(0, 16));
    ctx->send(out.dump());
}

// GET /install/:token/pkg —— 安装包
void AdminServer::handleInstallPkg(const HttpContextPtr& ctx) {
    std::string variant, err;
    long long token_id = 0, device_token_id = 0;
    if (!installAuth(db_, ctx, variant, token_id, device_token_id, err)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "安装令牌无效或已过期");
        return;
    }
    std::string arch = ctx->param("arch");
    if (arch.empty()) arch = "x86_64";
    AgentPkg p;
    if (!findAgentPkg(cfg_.file_dir, arch, variant, p, err)) {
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

// POST /api/v1/deploy/install-token —— 签发临时安装 atk 并返回 curl 命令
void AdminServer::handleDeployInstallToken(const HttpContextPtr& ctx) {
    AdminActor actor = currentActor();
    if (actor.token_id > 0) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "API Token 不能签发安装令牌"); return; }
    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) { apiBad(ctx, "bad json"); return; }

    std::string variant = req.value("variant", std::string("web"));
    if (variant != "lite" && variant != "web") { apiBad(ctx, "variant 只能是 lite/web"); return; }
    std::string server = req.value("server", std::string());
    std::string allow = req.value("allow", std::string());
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

    long long ttl_min = req.value("ttl_minutes", 30LL);
    if (ttl_min <= 0) ttl_min = 30;
    if (ttl_min > 1440) ttl_min = 1440;   // 最长 24 小时
    long long expires = AdminDb::nowMs() + ttl_min * 60000LL;

    db_.adminTokenPurgeExpiredInstall(AdminDb::nowMs());
    std::string plain, dtk, out, err;
    std::string name = std::string("一键安装 ") + variant;
    if (!db_.adminTokenCreateInstall(actor.id, actor.username, name, variant, expires,
                                     actor.username, plain, dtk, out, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    std::string host;
    if (!installHost(ctx, host)) { apiBad(ctx, "bad host"); return; }
    std::string base = (adminReqIsHttps(ctx) ? "https://" : "http://") + host;
    // dtk 放在命令里：目标机取脚本时带回来，服务端核对哈希后写进设备。
    // 命令本身就是安装凭据，和 atk 一样不要贴到公开地方。
    std::string url = base + "/install/" + plain + "?server=" + queryEncode(server) +
                      "&dtk=" + queryEncode(dtk);
    if (!allow.empty()) url += "&allow=" + queryEncode(allow);

    json j = json::parse(out, nullptr, false);
    if (j.is_discarded()) j = json::object();
    j["token"] = plain;
    j["url"] = url;
    j["command"] = "curl -fsSLk " + shellQuote(url) + " | sh";
    j["expires_at_ms"] = expires;
    j["variant"] = variant;
    j["device_token"] = rtutil::tokenPrefix(dtk);
    audit(actor.username, "deploy.install_token",
          "variant=" + variant + " ttl=" + std::to_string(ttl_min) + "m");
    ctx->send(j.dump());
}
