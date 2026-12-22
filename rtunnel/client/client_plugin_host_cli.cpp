// rtunnel-client client-plugin：本机客户端插件管理。
//
// 与 plugin 子命令（操作管理面仓库、批量部署设备）区分：这里作用于当前机器上的
// 客户端插件目录（--plugin-dir，默认 ~/.rtunnel/plugins），仅 install 需要访问仓库。
#include "client_plugin_host_cli.hpp"

#include "client_plugin_host.hpp"
#include "client_http.hpp"
#include "plugin/plugin_host.hpp"
#include "plugin/plugin_json.hpp"
#include "common/logging.hpp"
#include "common/url_encoding.hpp"
#include "cpputil/json.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

#include <sys/utsname.h>

using nlohmann::json;

namespace {

struct HostOpts : ClientHttpOpts {
    std::string sub;
    std::string id;
    std::string version;
    std::string arch;
    std::string op;
    std::string params;
    std::string plugin_dir;
    bool json_out = false;
};

void usage() {
    fprintf(stderr,
        "用法: rtunnel-client client-plugin <子命令> [--plugin-dir DIR] [选项]\n"
        "\n"
        "子命令:\n"
        "  list [--json]                  列出本机客户端插件与状态\n"
        "  install --id ID [--version V] [--arch A] --rt URL (--atk-file F | --atk T)\n"
        "                                 从管理面仓库下载 tar.gz 安装包并安装\n"
        "  enable|disable|load|unload --id ID\n"
        "  reload --id ID                 重新加载插件\n"
        "  rollback --id ID [--version V] 切换到指定版本（缺省切回上一个版本）\n"
        "  remove --id ID                 删除插件的全部版本\n"
        "  delete-version --id ID --version V\n"
        "  call --id ID --op OP [--params JSON]\n"
        "                                 调用插件 op，输出 JSON 结果\n"
        "  doc --id ID                    输出插件说明（Markdown）\n"
        "  rescan                         重新扫描插件目录与状态文件\n"
        "\n"
        "通用选项:\n"
        "  --plugin-dir DIR  插件目录（缺省 $RTUNNEL_CLIENT_PLUGIN_DIR 或 ~/.rtunnel/plugins）\n"
        "  --rt URL          管理面地址（install 需要；或用环境变量 RT）\n"
        "  --atk T           管理令牌（或用 --atk-file / 环境变量 ATK）\n"
        "  --atk-file F      读取令牌的文件\n"
        "  --tls-ca F        HTTPS 自签证书的 CA\n"
        "  --insecure        HTTPS 跳过证书校验（仅调试）\n"
        "  --timeout S       单次请求超时，默认 60s\n"
        "  --json            list 输出原始 JSON\n"
        "\n"
        "退出码: 0 成功, 2 参数错误, 3 缺少令牌, 4 请求/操作失败, 5 校验失败\n");
}

bool validLocalId(const std::string& id) { return rtplug::validId(id); }

std::string hostArchName() {
    struct utsname u {};
    if (uname(&u) != 0) return "x86_64";
    std::string m = u.machine;
    if (m == "x86_64" || m == "amd64") return "x86_64";
    if (m == "aarch64" || m == "arm64") return "aarch64";
    if (m.rfind("armv7", 0) == 0) return "armv7l";
    if (m == "i686" || m == "i386") return "i386";
    return m;
}

int cmdList(const HostOpts& o) {
    if (o.json_out) {
        json items = json::array();
        for (auto& i : rtplug::list()) items.push_back(rtplug::infoJson(i, "client", true));
        printf("%s\n", json{{"items", items}}.dump().c_str());
        return 0;
    }
    for (auto& i : rtplug::list()) {
        printf("%s  %s\n", i.id.c_str(), i.name.c_str());
        printf("  version=%s active=%s arch=%s enabled=%d loaded=%d idle_ms=%lld\n",
               i.version.c_str(), i.active_version.c_str(), i.arch.c_str(),
               i.enabled ? 1 : 0, i.loaded ? 1 : 0, i.idle_ms);
        if (!i.error.empty()) printf("  error=%s\n", i.error.c_str());
        if (!i.versions.empty()) {
            for (auto& v : i.versions) {
                printf("  %-12s active=%d installed_at=%lld\n", v.version.c_str(),
                       v.version == i.active_version ? 1 : 0, v.installed_at);
            }
        }
    }
    return 0;
}

int cmdInstall(HostOpts& o) {
    if (o.id.empty()) { fprintf(stderr, "需要 --id\n"); return 2; }
    std::string err;
    if (!clientHttpInit(o, err)) { fprintf(stderr, "%s\n", err.c_str()); return 3; }
    bool https = clientHttpIsHttps(o.rt);
    std::string arch = o.arch.empty() ? hostArchName() : o.arch;
    std::string path = "/api/v1/plugins/client/" + rturl::encode(o.id) +
                       "/download?pkg=1&version=" + rturl::encode(o.version) +
                       "&arch=" + rturl::encode(arch);
    std::string body;
    int code = clientHttpCall(o, https, "GET", path, std::string(), body, err);
    if (code != 200) {
        fprintf(stderr, "下载插件失败: HTTP %d %s\n", code,
                clientErrText(body).c_str());
        return 4;
    }
    std::string out_id, out_ver;
    bool ok = rtplug::install("rt-plugin-package.tar.gz", body, err, &out_id, &out_ver);
    {
        // 安装结果回调（尽力而为，失败不影响本地结果）
        json ev;
        ev["kind"] = "client";
        ev["id"] = out_id.empty() ? o.id : out_id;
        ev["event"] = ok ? "install" : "install_fail";
        std::string rb, re;
        clientHttpCall(o, https, "POST", "/api/v1/plugins/metric", ev.dump(), rb, re,
                       "application/json");
    }
    if (!ok) {
        fprintf(stderr, "安装失败: %s\n", err.empty() ? "未知错误" : err.c_str());
        return out_id.empty() ? 5 : 4;
    }
    if (o.json_out) {
        json out;
        out["ok"] = true;
        out["data"] = json{{"id", out_id}, {"version", out_ver}, {"active_version", out_ver}};
        printf("%s\n", out.dump().c_str());
        return 0;
    }
    printf("ok %s %s\n", out_id.c_str(), out_ver.c_str());
    return 0;
}

int cmdAction(const HostOpts& o) {
    if (!validLocalId(o.id)) { fprintf(stderr, "插件 id 不合法\n"); return 2; }
    std::string err;
    bool ok = false;
    if (o.sub == "enable" || o.sub == "load") {
        ok = rtplug::enable(o.id, err);
    } else if (o.sub == "disable" || o.sub == "unload") {
        ok = rtplug::unload(o.id, err);
    } else if (o.sub == "reload") {
        ok = rtplug::reload(o.id, err);
    } else if (o.sub == "remove") {
        ok = rtplug::remove(o.id, err);
    } else if (o.sub == "rollback" || o.sub == "activate") {
        ok = rtplug::activate(o.id, o.version, err);
    } else if (o.sub == "delete-version") {
        if (o.version.empty()) { fprintf(stderr, "delete-version 需要 --version\n"); return 2; }
        ok = rtplug::removeVersion(o.id, o.version, err);
    } else {
        fprintf(stderr, "未知子命令: %s\n", o.sub.c_str());
        return 2;
    }
    if (!ok) {
        fprintf(stderr, "操作失败: %s\n", err.empty() ? "未知错误" : err.c_str());
        return 4;
    }
    if (o.json_out) {
        json out;
        out["ok"] = true;
        rtplug::PluginInfo info;
        if (rtplug::get(o.id, info)) {
            out["data"] = rtplug::infoJson(info, "client", true);
        } else {
            out["data"] = json{{"id", o.id}, {"removed", true}};
        }
        printf("%s\n", out.dump().c_str());
        return 0;
    }
    if (o.sub == "remove") {
        printf("ok removed %s\n", o.id.c_str());
    } else if (o.sub == "rollback" || o.sub == "activate") {
        rtplug::PluginInfo info;
        if (rtplug::get(o.id, info)) {
            printf("ok %s active=%s\n", o.id.c_str(), info.active_version.c_str());
        } else {
            printf("ok %s\n", o.id.c_str());
        }
    } else {
        printf("ok %s %s\n", o.id.c_str(), o.sub.c_str());
    }
    return 0;
}

int cmdCall(const HostOpts& o) {
    if (o.id.empty()) { fprintf(stderr, "需要 --id\n"); return 2; }
    if (o.op.empty()) { fprintf(stderr, "需要 --op\n"); return 2; }
    json p = json::object();
    if (!o.params.empty()) {
        p = json::parse(o.params, nullptr, false);
        if (p.is_discarded() || !p.is_object()) {
            fprintf(stderr, "--params 需要 JSON 对象\n");
            return 2;
        }
    }
    rtplug::OpInfo oi;
    if (!rtplug::opInfo(o.id, o.op, oi)) {
        fprintf(stderr, "插件未声明该操作: %s\n", o.op.c_str());
        return 4;
    }
    bool timed_out = false;
    rtplug::CallResult r = rtplug::call(o.id, o.op, p.dump(), oi.timeout_ms, &timed_out);
    if (timed_out) {
        fprintf(stderr, "插件调用超时（%s）\n", o.op.c_str());
        return 4;
    }
    json out = json::parse(r.body, nullptr, false);
    if (!out.is_object()) {
        fprintf(stderr, "插件返回了非法 JSON\n");
        return 5;
    }
    printf("%s\n", out.dump().c_str());
    return 0;
}

int cmdDoc(const HostOpts& o) {
    if (!validLocalId(o.id)) { fprintf(stderr, "插件 id 不合法\n"); return 2; }
    std::string doc = rtplug::doc(o.id);
    if (doc.empty()) {
        fprintf(stderr, "插件不存在或没有说明文档\n");
        return 4;
    }
    fwrite(doc.data(), 1, doc.size(), stdout);
    if (doc.back() != '\n') fputc('\n', stdout);
    return 0;
}

} // namespace

int clientPluginHostMain(int argc, char** argv) {
    // argv[0] == "client-plugin"
    if (argc < 2) { usage(); return 2; }
    HostOpts o;
    o.sub = argv[1];
    if (o.sub == "-h" || o.sub == "--help" || o.sub == "help") { usage(); return 0; }

    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s 缺少参数\n", name);
                exit(2);
            }
            return argv[++i];
        };
        if (a == "--id") o.id = need("--id");
        else if (a == "--version") o.version = need("--version");
        else if (a == "--arch") o.arch = need("--arch");
        else if (a == "--op") o.op = need("--op");
        else if (a == "--params") o.params = need("--params");
        else if (a == "--plugin-dir") o.plugin_dir = need("--plugin-dir");
        else if (a == "--rt") o.rt = need("--rt");
        else if (a == "--atk") o.atk = need("--atk");
        else if (a == "--atk-file") o.atk_file = need("--atk-file");
        else if (a == "--tls-ca") o.tls_ca = need("--tls-ca");
        else if (a == "--timeout") o.timeout = atoi(need("--timeout"));
        else if (a == "--insecure") o.insecure = true;
        else if (a == "--json") o.json_out = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else {
            fprintf(stderr, "未知参数: %s\n", a.c_str());
            usage();
            return 2;
        }
    }

    logSetLevel(RTLOG_WARN);
    clientplug::init(o.plugin_dir);

    if (o.sub == "list") return cmdList(o);
    if (o.sub == "install") return cmdInstall(o);
    if (o.sub == "call") return cmdCall(o);
    if (o.sub == "doc") return cmdDoc(o);
    if (o.sub == "rescan") {
        rtplug::rescan();
        if (o.json_out) {
            json items = json::array();
            for (auto& i : rtplug::list()) items.push_back(rtplug::infoJson(i, "client", true));
            printf("%s\n", json{{"ok", true}, {"items", items}}.dump().c_str());
        } else {
            printf("ok rescan\n");
        }
        return 0;
    }
    if (o.sub == "enable" || o.sub == "disable" || o.sub == "load" || o.sub == "unload" ||
        o.sub == "reload" || o.sub == "remove" || o.sub == "rollback" || o.sub == "activate" ||
        o.sub == "delete-version") {
        return cmdAction(o);
    }

    fprintf(stderr, "未知子命令: %s\n", o.sub.c_str());
    usage();
    return 2;
}
