// rtunnel-client plugin：管理台插件仓库的发布、查询与批量部署。
//
// 只走管理面 HTTP(S)，不依赖设备在线；atk- 授权，权限是令牌所属账号的
// plugin.read / plugin.write（发布只要求 plugin.write，不再绕道文件仓库的 repo.write）。
//
// 复用的服务端接口：
//   GET    /api/v1/plugins?kind=
//   GET    /api/v1/plugins/:kind/:id
//   GET    /api/v1/plugins/:kind/:id/doc?version=&arch=
//   GET    /api/v1/plugins/:kind/:id/download?version=&arch=
//   DELETE /api/v1/plugins/:kind/:id?version=&arch=
//   POST   /api/v1/plugins/upload/:name?dir=plugins/_incoming/<dir>[&append=1&offset=N|&finalize=1]
//   GET    /api/v1/plugins/upload-status/:name?dir=...&upload=UID
//   POST   /api/v1/plugins/commit
//   POST   /api/v1/plugins/deploy
//   GET    /api/v1/plugins/jobs?batch=...
//   POST   /api/v1/plugins/jobs/:id/cancel
#include "client_plugin.hpp"

#include "client_http.hpp"
#include "common/sha256.hpp"
#include "common/url_encoding.hpp"
#include "cpputil/json.hpp"
#include "plugins/plugin_meta.hpp"

#include <dirent.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

struct PluginOpts : ClientHttpOpts {
    std::string sub;
    std::string kind;
    std::string id;
    std::string ids;
    std::string version;
    std::string arch;
    std::string out;
    std::string build_dir;
    std::string dir;
    std::string developer;
    std::string label;
    std::string description;
    std::string changelog;
    std::string doc_file;
    std::string action = "install";
    std::string batch;
    std::string job;
    std::vector<std::string> devids;
    size_t chunk = 8 * 1024 * 1024;
    bool json_out = false;
    bool quiet = false;
    bool force = false;
    bool dry = false;
    bool allow_unstripped = false;
};

void usage() {
    fprintf(stderr,
        "用法: rtunnel-client plugin <子命令> --rt URL [--atk-file F | --atk T] [选项]\n"
        "\n"
        "子命令:\n"
        "  list [--kind K]              列出插件仓库（kind 缺省=全部；--json 输出原始 JSON）\n"
        "  get --id ID [--kind K]       查看插件信息与全部版本（--json，kind 缺省 agent）\n"
        "  doc --id ID [--kind K] [--version V --arch A] [--out F]\n"
        "                               查看/保存插件说明（Markdown）\n"
        "  download --id ID [--kind K] [--version V --arch A] [--out F]\n"
        "                               下载插件 .so（同架构缺省取最新版本）\n"
        "  delete --id ID --version V --arch A [--kind K]\n"
        "                               删除仓库里的某个版本\n"
        "  lint [--build-dir DIR | --dir rtunnel/plugins/<kind>/<id>] [--kind K] [--arch A]\n"
        "       [--ids a,b] [--version V] [--developer devkey]\n"
        "                               本地自检 v2 元数据/SemVer/分类/标签/README/产物（不需要令牌）\n"
        "  publish --build-dir DIR [--kind K] [--arch A] [--ids a,b] [--version V]\n"
        "          [--developer devkey] [--deploy dev1,dev2] [--dry] [--force] [--allow-unstripped]\n"
        "                               自检并上传入库 build_plugins.sh 产物（返回 state=pending|published）\n"
        "  deploy --id ID [--version V] [--arch A] --devices dev1,dev2 [--action install]\n"
        "                               批量部署（install/load/enable/unload/uninstall/\n"
        "                               reload/delete/delete_version/rollback/activate）\n"
        "  jobs [--batch B]             查看批量部署任务（--json）\n"
        "  cancel --job ID              取消一个部署任务\n"
        "\n"
        "通用选项:\n"
        "  --rt URL       管理面地址，例如 https://192.168.1.133:9443（也可用环境变量 RT）\n"
        "  --atk T        atk- 管理令牌（也可用 --atk-file 或环境变量 ATK）\n"
        "  --atk-file F   读取令牌的文件（取第一行非空内容，权限应为 0600）\n"
        "  --tls-ca F     HTTPS 自签证书的 CA\n"
        "  --insecure     HTTPS 跳过证书校验（仅调试）\n"
        "  --chunk BYTES  publish 分片大小，默认 8MiB，上限 8MiB\n"
        "  --timeout S    单次请求超时，默认 60s\n"
        "  --quiet        不打印上传进度\n"
        "  --json         输出原始 JSON（list/get/jobs/deploy）\n"
        "\n"
        "退出码: 0 成功, 2 参数错误, 3 缺少令牌, 4 请求/服务端失败, 5 校验失败\n");
}

struct Ctx {
    PluginOpts opt;
    bool https = false;

    bool init(std::string& err) {
        if (!clientHttpInit(opt, err)) return false;
        https = clientHttpIsHttps(opt.rt);
        return true;
    }

    int call(const char* method, const std::string& path_and_query, const std::string& body,
             std::string& resp_body, std::string& err,
             const char* content_type = "application/octet-stream") {
        return clientHttpCall(opt, https, method, path_and_query, body, resp_body, err,
                              content_type);
    }
};

std::vector<std::string> splitComma(const std::string& s) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t comma = s.find(',', pos);
        std::string part = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        if (!part.empty()) out.push_back(part);
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return out;
}

bool readFileText(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}


bool clientIsDir(const std::string& path) {
    DIR* d = opendir(path.c_str());
    if (!d) return false;
    closedir(d);
    return true;
}

std::string hostArch() {
    struct utsname u {};
    if (uname(&u) != 0) return "x86_64";
    std::string a = u.machine;
    if (a == "amd64") return "x86_64";
    return a;
}

// 返回失败时已向 stderr 打印原因
bool apiErr(const std::string& what, int code, const std::string& body) {
    fprintf(stderr, "%s: HTTP %d %s\n", what.c_str(), code, clientErrText(body).c_str());
    return false;
}

// 检查 ELF 是否包含 .symtab（发布包必须 strip）。只处理小端 32/64 位目标。
bool elfHasSymtab(const std::string& path) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    unsigned char eh[64];
    size_t n = fread(eh, 1, sizeof eh, fp);
    auto u16 = [](const unsigned char* p) -> unsigned long long {
        return (unsigned long long)p[0] | ((unsigned long long)p[1] << 8);
    };
    auto u32 = [](const unsigned char* p) -> unsigned long long {
        return (unsigned long long)p[0] | ((unsigned long long)p[1] << 8) |
               ((unsigned long long)p[2] << 16) | ((unsigned long long)p[3] << 24);
    };
    auto u64 = [&](const unsigned char* p) -> unsigned long long {
        return u32(p) | (u32(p + 4) << 32);
    };
    if (n < 52 || eh[0] != 0x7f || eh[1] != 'E' || eh[2] != 'L' || eh[3] != 'F' || eh[5] != 1) {
        fclose(fp);
        return false;
    }
    int cls = eh[4];
    unsigned long long shoff = 0;
    unsigned long long shentsize = 0, shnum = 0, shstrndx = 0;
    if (cls == 1) {
        shoff = u32(eh + 32);
        shentsize = u16(eh + 46);
        shnum = u16(eh + 48);
        shstrndx = u16(eh + 50);
    } else if (cls == 2 && n >= 64) {
        shoff = u64(eh + 40);
        shentsize = u16(eh + 58);
        shnum = u16(eh + 60);
        shstrndx = u16(eh + 62);
    } else {
        fclose(fp);
        return false;
    }
    if (!shoff || !shentsize || !shnum || shstrndx >= shnum) { fclose(fp); return false; }
    std::vector<unsigned char> buf((size_t)shentsize);
    auto readSec = [&](unsigned long long idx, std::vector<unsigned char>& out) -> bool {
        if (fseek(fp, (long)(shoff + idx * shentsize), SEEK_SET) != 0) return false;
        return fread(out.data(), 1, out.size(), fp) == out.size();
    };
    if (!readSec(shstrndx, buf)) { fclose(fp); return false; }
    unsigned long long str_off = cls == 1 ? u32(buf.data() + 16) : u64(buf.data() + 24);
    unsigned long long str_sz = cls == 1 ? u32(buf.data() + 20) : u64(buf.data() + 32);
    if (!str_off || !str_sz || str_sz > (1u << 24)) { fclose(fp); return false; }
    std::string strtab((size_t)str_sz, '\0');
    if (fseek(fp, (long)str_off, SEEK_SET) != 0 ||
        fread(&strtab[0], 1, strtab.size(), fp) != strtab.size()) {
        fclose(fp);
        return false;
    }
    bool has = false;
    for (unsigned long long i = 0; i < shnum; ++i) {
        if (!readSec(i, buf)) break;
        unsigned long long name_off = u32(buf.data());
        if (name_off >= strtab.size()) continue;
        const char* nm = strtab.c_str() + name_off;
        if (strncmp(nm, ".symtab", 8) == 0 && nm[7] == '\0') { has = true; break; }
    }
    fclose(fp);
    return has;
}

bool splitBuildDir(const PluginOpts& o, std::string& kind, std::vector<std::string>& ids,
                   std::string& arch, std::string& err) {
    arch = o.arch;
    kind = o.kind == "all" ? std::string() : o.kind;
    std::string mf_kind;
    if (!o.build_dir.empty()) {
        std::string manifest, txt;
        manifest = o.build_dir + "/manifest.json";
        if (readFileText(manifest, txt)) {
            json mf = json::parse(txt, nullptr, false);
            if (!mf.is_discarded() && mf.is_object()) {
                if (arch.empty()) arch = mf.value("arch", std::string());
                mf_kind = mf.value("kind", std::string());
            }
        }
    }
    if (arch.empty()) arch = hostArch();
    if (!kind.empty() && !mf_kind.empty() && kind != mf_kind) {
        err = "--kind=" + kind + " 与 manifest.json 的 kind=" + mf_kind + " 不一致";
        return false;
    }
    if (kind.empty()) kind = mf_kind;
    if (!kind.empty() && kind != "agent" && kind != "relay" && kind != "client") {
        err = "kind 只能是 agent/relay/client";
        return false;
    }
    // 新布局：build/deploy/plugins-<kind>-<arch>/plugins/<kind>/<id>/；未给 kind 且没有 manifest 时扫描三类目录
    std::vector<std::string> kinds;
    if (!kind.empty()) {
        kinds.push_back(kind);
    } else {
        for (auto* k : {"agent", "relay", "client"}) {
            if (clientIsDir(o.build_dir + "/plugins/" + k)) kinds.push_back(k);
        }
    }
    if (kinds.empty()) { err = "找不到插件构建产物（build_plugins.sh 按 kind 输出）"; return false; }
    kind = kinds.size() == 1 ? kinds[0] : "all";
    if (o.ids.empty() && o.id.empty()) {
        for (auto& k : kinds) {
            std::string pdir = o.build_dir + "/plugins/" + k;
            DIR* d = opendir(pdir.c_str());
            if (!d) continue;
            struct dirent* de;
            while ((de = readdir(d)) != nullptr) {
                std::string id = de->d_name;
                if (id == "." || id == "..") continue;
                if (!clientIsFile(pdir + "/" + id + "/plugin.json")) continue;
                ids.push_back(id);
            }
            closedir(d);
        }
        std::sort(ids.begin(), ids.end());
    } else {
        ids = splitComma(o.ids);
        if (ids.empty() && !o.id.empty()) ids.push_back(o.id);
    }
    if (ids.empty()) { err = "没有要发布的插件（--ids 或 --build-dir 下没有 plugin.json）"; return false; }
    return true;
}

void applyMetaOverrides(json& mf, const PluginOpts& o) {
    if (!o.version.empty()) mf["version"] = o.version;
    if (!o.label.empty()) mf["name"] = o.label;
    if (!o.description.empty()) mf["description"] = o.description;
    if (!o.changelog.empty()) mf["changelog"] = o.changelog;
    if (!o.developer.empty()) mf["publisher"] = o.developer;
}

bool parsePluginJson(const std::string& path, const std::string& want_id, const std::string& want_kind,
                     const PluginOpts& o, json& out, std::string& err) {
    std::string txt;
    if (!readFileText(path, txt)) { err = "读不到 " + path; return false; }
    out = json::parse(txt, nullptr, false);
    if (out.is_discarded() || !out.is_object()) { err = path + " 不是合法 JSON"; return false; }
    std::string id = out.value("id", std::string());
    if (id != want_id) {
        err = path + " 的 id=" + (id.empty() ? "<空>" : id) + " 与目录名 " + want_id + " 不符";
        return false;
    }
    applyMetaOverrides(out, o);
    if (out.value("version", std::string()).empty()) { err = path + " 缺少 version"; return false; }
    if (out.value("name", std::string()).empty()) { err = path + " 缺少 name"; return false; }
    std::string pk = out.value("kind", std::string());
    if (pk.empty()) { err = path + " 缺少 kind"; return false; }
    if (pk != want_kind) { err = path + " 的 kind=" + pk + " 与目录 " + want_kind + " 不符"; return false; }
    return true;
}

void defaultTaxonomy(pluginplatform::Taxonomy& tax) {
    for (const auto& t : pluginplatform::defaultTypes()) tax.types.push_back(t.key);
    for (const auto& c : pluginplatform::defaultCategories()) tax.cat_type[c.key] = c.type;
}

// 可选：从 relay 拉取当前启用字典（没有令牌/网络时用内置种子兜底）。
bool fetchTaxonomy(Ctx& ctx, pluginplatform::Taxonomy& tax) {
    std::string init_err;
    if (!ctx.init(init_err)) return false;
    std::string err, body;
    int code = ctx.call("GET", "/api/v1/plugin-taxonomy", std::string(), body, err);
    if (code != 200) return false;
    json tj = json::parse(body, nullptr, false);
    if (tj.is_discarded() || !tj.is_object()) return false;
    pluginplatform::Taxonomy got;
    for (auto& t : tj.value("types", json::array())) {
        if (t.is_object() && t.value("enabled", true)) got.types.push_back(t.value("key", std::string()));
    }
    for (auto& c : tj.value("categories", json::array())) {
        if (c.is_object() && c.value("enabled", true))
            got.cat_type[c.value("key", std::string())] = c.value("type_key", std::string());
    }
    if (got.types.empty()) return false;
    tax = got;
    return true;
}

// 读 ELF e_machine 判断架构：62=x86_64, 40=armv7l；非 ELF 返回 false。
bool elfArch(const std::string& path, std::string& arch) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    unsigned char hdr[20];
    f.read((char*)hdr, sizeof hdr);
    if (f.gcount() != (std::streamsize)sizeof hdr) return false;
    if (hdr[0] != 0x7f || hdr[1] != 'E' || hdr[2] != 'L' || hdr[3] != 'F') return false;
    if (hdr[5] != 1) return false;  // 只支持小端
    unsigned machine = (unsigned)hdr[18] | ((unsigned)hdr[19] << 8);
    if (machine == 62) arch = "x86_64";
    else if (machine == 40) arch = "armv7l";
    else { arch = "machine-" + std::to_string(machine); return true; }
    return true;
}

// 本地自检单个插件：与 relay commit 共用 plugins/plugin_meta.cpp 的同一套校验。
bool lintOne(const std::string& kind, const std::string& id, const std::string& dir,
             const std::string& arch, const PluginOpts& o, const pluginplatform::Taxonomy& tax,
             bool require_binary, std::string& version_out, std::string& err) {
    std::string meta_path = dir + "/plugin.json";
    std::string txt;
    if (!readFileText(meta_path, txt)) { err = "读不到 " + meta_path; return false; }
    json mf = json::parse(txt, nullptr, false);
    if (mf.is_discarded() || !mf.is_object()) { err = meta_path + " 不是合法 JSON"; return false; }
    if (mf.value("id", std::string()) != id) {
        err = meta_path + " 的 id=" + mf.value("id", std::string("<空>")) + " 与目录名 " + id + " 不符";
        return false;
    }
    if (mf.value("kind", std::string()) != kind) {
        err = meta_path + " 的 kind=" + mf.value("kind", std::string("<空>")) + " 与目录 " + kind + " 不符";
        return false;
    }
    applyMetaOverrides(mf, o);
    if (!pluginplatform::prepareMeta(mf, tax, true, err)) return false;
    std::string doc;
    if (!readFileText(dir + "/README.md", doc)) { err = "缺少 " + dir + "/README.md"; return false; }
    bool has_ops = (mf.contains("ops") && mf["ops"].is_array() && !mf["ops"].empty()) ||
                   (mf.contains("ops_json") && mf["ops_json"].is_string() &&
                    !mf["ops_json"].get<std::string>().empty());
    if (!pluginplatform::validateReadme(doc, has_ops, err)) return false;
    std::string a = mf.value("arch", std::string());
    if (a != "all" && !arch.empty() && a != arch) {
        err = "plugin.json arch=" + a + " 与目标架构 " + arch + " 不符";
        return false;
    }
    std::string so = dir + "/lib" + id + ".so";
    if (require_binary && !clientIsFile(so)) { err = "缺少产物 " + so; return false; }
    if (clientIsFile(so)) {
        long long sz = clientFileSize(so);
        if (sz <= 0) { err = "产物为空: " + so; return false; }
        std::string ea;
        if (!elfArch(so, ea)) { err = so + " 不是 ELF 文件"; return false; }
        if (!arch.empty() && ea != arch) {
            err = so + " 架构是 " + ea + "，与目标架构 " + arch + " 不符";
            return false;
        }
    }
    version_out = mf.value("version", std::string());
    return true;
}

int pluginUpload(Ctx& ctx, const std::string& file, const std::string& dir,
                 const std::string& name, const std::string& sha, long long size) {
    std::string err;
    const std::string uid = sha.substr(0, 16);
    const std::string base_q = "?dir=" + rturl::encode(dir) + "&upload=" + uid;

    long long off = 0;
    {
        std::string body;
        int code = ctx.call("GET", "/api/v1/plugins/upload-status/" + rturl::encode(name) + base_q,
                            std::string(), body, err);
        if (code == 200) {
            json j = json::parse(body, nullptr, false);
            if (!j.is_discarded()) off = j.value("received", (long long)0);
        }
    }
    if (off > size) off = 0;
    size_t chunk = ctx.opt.chunk;
    if (chunk == 0 || chunk > 8 * 1024 * 1024) chunk = 8 * 1024 * 1024;
    while (off < size) {
        size_t n = (size_t)((size - off < (long long)chunk) ? (size - off) : (long long)chunk);
        std::string part;
        if (!clientReadAt(file, (size_t)off, n, part, err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return 4;
        }
        std::string body;
        int code = ctx.call("POST", "/api/v1/plugins/upload/" + rturl::encode(name) + base_q +
                                        "&append=1&offset=" + std::to_string(off),
                            part, body, err);
        if (code != 200) {
            fprintf(stderr, "\n上传分片失败 (offset=%lld): HTTP %d %s\n", off, code,
                    clientErrText(body).c_str());
            return 4;
        }
        json j = json::parse(body, nullptr, false);
        long long got = j.is_discarded() ? off + (long long)n : j.value("received", off + (long long)n);
        if (got != off + (long long)n) {
            fprintf(stderr, "\n服务端收到的字节数不符: 期望 %lld 实际 %lld\n",
                    off + (long long)n, got);
            return 4;
        }
        off = got;
        clientProgress("上传", off, size, ctx.opt.quiet);
    }
    std::string body;
    int code = ctx.call("POST", "/api/v1/plugins/upload/" + rturl::encode(name) + base_q + "&finalize=1",
                        std::string(), body, err);
    if (code != 200) {
        fprintf(stderr, "落盘失败: HTTP %d %s\n", code, clientErrText(body).c_str());
        return 4;
    }
    json j = json::parse(body, nullptr, false);
    std::string rsha = j.is_discarded() ? std::string() : j.value("sha256", std::string());
    long long rsize = j.is_discarded() ? -1 : j.value("size", (long long)-1);
    if (rsha != sha || rsize != size) {
        fprintf(stderr, "校验失败：本地 %lld/%s，远端 %lld/%s\n", size, sha.c_str(), rsize, rsha.c_str());
        return 5;
    }
    return 0;
}

bool remoteSameSha(Ctx& ctx, const std::string& kind, const std::string& id,
                   const std::string& version, const std::string& arch, const std::string& sha) {
    std::string err, body;
    int code = ctx.call("GET", "/api/v1/plugins/" + rturl::encode(kind) + "/" + rturl::encode(id),
                        std::string(), body, err);
    if (code != 200) return false;
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("versions") || !j["versions"].is_array())
        return false;
    for (auto& v : j["versions"]) {
        if (v.value("version", std::string()) == version &&
            v.value("arch", std::string()) == arch &&
            v.value("sha256", std::string()) == sha) {
            return true;
        }
    }
    return false;
}

int cmdPublish(Ctx& ctx, PluginOpts& o) {
    if (o.build_dir.empty()) {
        fprintf(stderr, "publish 需要 --build-dir（build_plugins.sh 的输出目录）\n");
        return 2;
    }
    while (!o.build_dir.empty() && o.build_dir.back() == '/') o.build_dir.pop_back();
    std::string err, arch, kind_sel;
    std::vector<std::string> ids;
    if (!splitBuildDir(o, kind_sel, ids, arch, err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    pluginplatform::Taxonomy tax;
    defaultTaxonomy(tax);
    if (!o.rt.empty() || !o.atk.empty() || !o.atk_file.empty()) fetchTaxonomy(ctx, tax);
    struct Staged { std::string kind, id, version, arch; };
    std::vector<Staged> staged;
    int n_ok = 0, n_fail = 0, n_dry = 0;
    std::vector<std::string> kinds;
    if (kind_sel == "all") kinds = {"agent", "relay", "client"};
    else kinds.push_back(kind_sel);
    for (const auto& kind : kinds) {
      std::vector<std::string> kind_ids;
      if (kind_sel == "all") {
        std::string pdir = o.build_dir + "/plugins/" + kind;
        DIR* d = opendir(pdir.c_str());
        if (!d) continue;
        struct dirent* de;
        while ((de = readdir(d)) != nullptr) {
            std::string id = de->d_name;
            if (id == "." || id == "..") continue;
            if (!clientIsFile(pdir + "/" + id + "/plugin.json")) continue;
            kind_ids.push_back(id);
        }
        closedir(d);
        std::sort(kind_ids.begin(), kind_ids.end());
        if (kind_ids.empty()) continue;
      } else {
        kind_ids = ids;
      }
      for (const auto& id : kind_ids) {
        std::string dir = o.build_dir + "/plugins/" + kind + "/" + id;
        std::string so = dir + "/lib" + id + ".so";
        std::string meta = dir + "/plugin.json";
        if (!clientIsFile(so) || !clientIsFile(meta)) {
            fprintf(stderr, "skip %s/%s: 缺少 %s 或 plugin.json\n", kind.c_str(), id.c_str(), so.c_str());
            n_fail++;
            continue;
        }
        json j;
        if (!parsePluginJson(meta, id, kind, o, j, err)) {
            fprintf(stderr, "skip %s: %s\n", id.c_str(), err.c_str());
            n_fail++;
            continue;
        }
        std::string version;
        if (!lintOne(kind, id, dir, arch, o, tax, true, version, err)) {
            fprintf(stderr, "lint 失败 %s/%s: %s\n", kind.c_str(), id.c_str(), err.c_str());
            n_fail++;
            continue;
        }
        std::string label = j.value("name", std::string());
        std::string desc = j.value("description", std::string());
        std::string chg = j.value("changelog", std::string());
        std::string doc, doc_txt;
        if (readFileText(dir + "/README.md", doc_txt)) doc = doc_txt;

        long long size = clientFileSize(so);
        if (size <= 0) {
            fprintf(stderr, "skip %s: 空文件 %s\n", id.c_str(), so.c_str());
            n_fail++;
            continue;
        }
        if (!o.allow_unstripped && elfHasSymtab(so)) {
            fprintf(stderr, "skip %s: 未 strip，先跑 deploy/build_plugins.sh --arch %s\n",
                    id.c_str(), arch.c_str());
            n_fail++;
            continue;
        }
        if (o.dry) {
            printf("dry %s/%s %s (%s) %lld B\n", kind.c_str(), id.c_str(), version.c_str(), arch.c_str(), size);
            staged.push_back({kind, id, version, arch});
            n_dry++;
            continue;
        }

        std::string sha = rtutil::sha256File(so);
        if (sha.empty()) {
            fprintf(stderr, "skip %s: 计算 sha256 失败\n", id.c_str());
            n_fail++;
            continue;
        }
        if (!o.force && remoteSameSha(ctx, kind, id, version, arch, sha)) {
            printf("skip %s/%s %s (%s) (sha256 已一致)\n", kind.c_str(), id.c_str(), version.c_str(), arch.c_str());
            staged.push_back({kind, id, version, arch});
            continue;
        }

        std::string inc;
        {
            char buf[96];
            snprintf(buf, sizeof buf, "plugins/_incoming/%s/u%lx%x",
                     kind.c_str(), (unsigned long)time(nullptr), (unsigned)getpid());
            inc = buf;
        }
        const std::string name = "lib" + id + ".so";
        printf("上传 %s/%s %s (%s) ... ", kind.c_str(), id.c_str(), version.c_str(), arch.c_str());
        fflush(stdout);
        int rc = pluginUpload(ctx, so, inc, name, sha, size);
        if (rc != 0) { n_fail++; continue; }

        json body;
        body["kind"] = kind;
        body["id"] = id;
        body["version"] = version;
        body["arch"] = arch;
        body["dir"] = inc;
        body["name"] = name;
        body["label"] = label;
        body["description"] = desc;
        body["changelog"] = chg;
        body["doc"] = doc;
        body["meta"] = j;
        std::string resp;
        int code = ctx.call("POST", "/api/v1/plugins/commit", body.dump(), resp, err,
                            "application/json");
        json rj = json::parse(resp, nullptr, false);
        if (code != 200 || rj.is_discarded() || !rj.value("ok", false)) {
            fprintf(stderr, "入库失败 HTTP %d %s\n", code,
                    rj.is_discarded() ? clientErrText(resp).c_str()
                                      : rj.value("error", std::string("commit failed")).c_str());
            n_fail++;
            continue;
        }
        std::string state = rj.value("state", std::string());
        if (state.empty() && rj.contains("data") && rj["data"].is_object())
            state = rj["data"].value("state", std::string());
        if (state.empty()) state = "unknown";
        printf("ok %s/%s %s (%s) size=%lld sha256=%s state=%s\n", kind.c_str(), id.c_str(),
               version.c_str(), arch.c_str(), size, sha.c_str(), state.c_str());
        if (state == "pending")
            printf("  待审核：需审核员在管理台「插件中心 → 待审核」通过后才会公开\n");
        n_ok++;
        staged.push_back({kind, id, version, arch});
      }
    }

    if (!o.devids.empty() && !o.dry) {
        for (const auto& st : staged) {
            if (st.kind != "agent") {
                fprintf(stderr, "部署 %s/%s：只有 agent 插件支持设备批量部署\n",
                        st.kind.c_str(), st.id.c_str());
                n_fail++;
                continue;
            }
            json req;
            req["kind"] = "agent";
            req["action"] = "install";
            req["id"] = st.id;
            req["version"] = st.version;
            req["arch"] = st.arch;
            req["devids"] = o.devids;
            std::string resp;
            std::string derr;
            int code = ctx.call("POST", "/api/v1/plugins/deploy", req.dump(), resp, derr,
                                "application/json");
            json rj = json::parse(resp, nullptr, false);
            if (code == 200 && !rj.is_discarded() && rj.value("ok", false)) {
                const auto& dj = rj.contains("data") && rj["data"].is_object() ? rj["data"] : rj;
                printf("部署 agent/%s %s -> %s: batch=%s created=%lld\n", st.id.c_str(),
                       st.version.c_str(), o.devids.empty() ? "?" : "devices",
                       dj.value("batch_id", std::string()).c_str(),
                       dj.value("created", (long long)0));
            } else {
                fprintf(stderr, "部署 %s %s 失败 HTTP %d %s\n", st.id.c_str(),
                        st.version.c_str(), code,
                        rj.is_discarded() ? clientErrText(resp).c_str()
                                          : rj.value("error", std::string("deploy failed")).c_str());
                n_fail++;
            }
        }
    }
    if (o.dry) {
        printf("预演 %d 个（未上传）\n", n_dry);
        return 0;
    }
    printf("入库 %d 个，失败 %d 个\n", n_ok, n_fail);
    return n_fail == 0 ? 0 : 4;
}

int cmdLint(Ctx& ctx, const PluginOpts& o) {
    pluginplatform::Taxonomy tax;
    defaultTaxonomy(tax);
    if (!o.rt.empty() || !o.atk.empty() || !o.atk_file.empty()) fetchTaxonomy(ctx, tax);
    std::string err;
    if (!o.dir.empty()) {
        std::string dir = o.dir;
        while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
        size_t slash = dir.rfind('/');
        std::string id = slash == std::string::npos ? dir : dir.substr(slash + 1);
        std::string parent = slash == std::string::npos ? std::string() : dir.substr(0, slash);
        size_t p2 = parent.rfind('/');
        std::string kind = p2 == std::string::npos ? parent : parent.substr(p2 + 1);
        if (kind != "agent" && kind != "relay" && kind != "client") {
            fprintf(stderr, "无法从目录推断 kind（需要 .../plugins/<kind>/<id>）: %s\n", o.dir.c_str());
            return 2;
        }
        if (!o.kind.empty() && o.kind != kind) {
            fprintf(stderr, "--kind=%s 与目录 kind=%s 不符\n", o.kind.c_str(), kind.c_str());
            return 2;
        }
        std::string version;
        if (!lintOne(kind, id, dir, o.arch, o, tax, false, version, err)) {
            fprintf(stderr, "lint 失败 %s/%s: %s\n", kind.c_str(), id.c_str(), err.c_str());
            return 5;
        }
        printf("ok %s/%s %s\n", kind.c_str(), id.c_str(), version.c_str());
        return 0;
    }
    if (o.build_dir.empty()) {
        fprintf(stderr, "lint 需要 --build-dir DIR 或 --dir rtunnel/plugins/<kind>/<id>\n");
        return 2;
    }
    std::string bd = o.build_dir;
    while (!bd.empty() && bd.back() == '/') bd.pop_back();
    PluginOpts oo = o;
    oo.build_dir = bd;
    std::string kind_sel, arch;
    std::vector<std::string> ids;
    if (!splitBuildDir(oo, kind_sel, ids, arch, err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    std::vector<std::string> kinds;
    if (kind_sel == "all") kinds = {"agent", "relay", "client"};
    else kinds.push_back(kind_sel);
    int n_ok = 0, n_fail = 0;
    for (const auto& kind : kinds) {
        std::vector<std::string> kind_ids;
        if (kind_sel == "all") {
            std::string pdir = bd + "/plugins/" + kind;
            DIR* d = opendir(pdir.c_str());
            if (!d) continue;
            struct dirent* de;
            while ((de = readdir(d)) != nullptr) {
                std::string id = de->d_name;
                if (id == "." || id == "..") continue;
                if (!clientIsFile(pdir + "/" + id + "/plugin.json")) continue;
                kind_ids.push_back(id);
            }
            closedir(d);
            std::sort(kind_ids.begin(), kind_ids.end());
        } else {
            kind_ids = ids;
        }
        for (const auto& id : kind_ids) {
            std::string dir = bd + "/plugins/" + kind + "/" + id;
            std::string version;
            if (!lintOne(kind, id, dir, arch, o, tax, true, version, err)) {
                fprintf(stderr, "lint 失败 %s/%s: %s\n", kind.c_str(), id.c_str(), err.c_str());
                n_fail++;
                continue;
            }
            printf("ok %s/%s %s (%s)\n", kind.c_str(), id.c_str(), version.c_str(), arch.c_str());
            n_ok++;
        }
    }
    printf("lint 通过 %d 个，失败 %d 个\n", n_ok, n_fail);
    return n_fail == 0 ? 0 : 5;
}

int cmdList(Ctx& ctx, const PluginOpts& o) {
    std::string err, body;
    std::string path = "/api/v1/plugins";
    if (!o.kind.empty()) path += "?kind=" + rturl::encode(o.kind);
    int code = ctx.call("GET", path, std::string(), body, err);
    if (code != 200) { apiErr("查询插件仓库", code, body); return 4; }
    if (o.json_out) { printf("%s\n", body.c_str()); return 0; }
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.contains("items") || !j["items"].is_array()) {
        fprintf(stderr, "服务端返回不是插件列表\n");
        return 4;
    }
    for (auto& it : j["items"]) {
        std::string kind = it.value("kind", std::string("agent"));
        std::string id = it.value("id", std::string());
        std::string name = it.value("name", std::string());
        printf("%s/%s  %s\n", kind.c_str(), id.c_str(), name.c_str());
        if (it.contains("versions") && it["versions"].is_array()) {
            for (auto& v : it["versions"]) {
                printf("  %-12s %-7s %8lld  %s\n",
                       v.value("version", std::string()).c_str(),
                       v.value("arch", std::string()).c_str(),
                       v.value("size", (long long)0),
                       v.value("changelog", std::string()).c_str());
            }
        }
    }
    return 0;
}

std::string repoKind(const PluginOpts& o) { return o.kind.empty() ? "agent" : o.kind; }

int cmdGet(Ctx& ctx, const PluginOpts& o) {
    if (o.id.empty()) { fprintf(stderr, "需要 --id\n"); return 2; }
    std::string err, body;
    std::string kind = repoKind(o);
    int code = ctx.call("GET", "/api/v1/plugins/" + rturl::encode(kind) + "/" + rturl::encode(o.id),
                        std::string(), body, err);
    if (code != 200) { apiErr("查询插件", code, body); return 4; }
    if (o.json_out) { printf("%s\n", body.c_str()); return 0; }
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) { fprintf(stderr, "返回格式无效\n"); return 4; }
    printf("kind:        %s\n", j.value("kind", kind).c_str());
    printf("id:          %s\n", j.value("id", std::string()).c_str());
    printf("name:        %s\n", j.value("name", std::string()).c_str());
    printf("description: %s\n", j.value("description", std::string()).c_str());
    if (j.contains("versions") && j["versions"].is_array()) {
        for (auto& v : j["versions"]) {
            printf("  %-12s %-7s %8lld  sha256=%s\n",
                   v.value("version", std::string()).c_str(),
                   v.value("arch", std::string()).c_str(),
                   v.value("size", (long long)0),
                   v.value("sha256", std::string()).c_str());
        }
    }
    return 0;
}

int cmdDoc(Ctx& ctx, const PluginOpts& o) {
    if (o.id.empty()) { fprintf(stderr, "需要 --id\n"); return 2; }
    std::string q;
    if (!o.version.empty() || !o.arch.empty()) {
        q = "?version=" + rturl::encode(o.version) + "&arch=" + rturl::encode(o.arch);
    }
    std::string err, body;
    std::string kind = repoKind(o);
    int code = ctx.call("GET", "/api/v1/plugins/" + rturl::encode(kind) + "/" + rturl::encode(o.id) +
                            "/doc" + q,
                        std::string(), body, err);
    if (code != 200) { apiErr("读取插件说明", code, body); return 4; }
    if (!o.out.empty()) {
        std::ofstream f(o.out, std::ios::binary);
        if (!f) { fprintf(stderr, "写不了 %s\n", o.out.c_str()); return 4; }
        f.write(body.data(), (std::streamsize)body.size());
        if (!f) { fprintf(stderr, "写入 %s 失败\n", o.out.c_str()); return 4; }
        printf("ok %s (%zu B)\n", o.out.c_str(), body.size());
    } else {
        fwrite(body.data(), 1, body.size(), stdout);
        if (!body.empty() && body.back() != '\n') fputc('\n', stdout);
    }
    return 0;
}

int cmdDownload(Ctx& ctx, PluginOpts& o) {
    if (o.id.empty()) { fprintf(stderr, "需要 --id\n"); return 2; }
    if (o.out.empty()) o.out = "lib" + o.id + ".so";
    std::string q;
    if (!o.version.empty() || !o.arch.empty()) {
        q = "?version=" + rturl::encode(o.version) + "&arch=" + rturl::encode(o.arch);
    }
    std::string err, body;
    std::string kind = repoKind(o);
    int code = ctx.call("GET", "/api/v1/plugins/" + rturl::encode(kind) + "/" + rturl::encode(o.id) +
                            "/download" + q,
                        std::string(), body, err);
    if (code != 200) { apiErr("下载插件", code, body); return 4; }
    std::ofstream f(o.out, std::ios::binary);
    if (!f) { fprintf(stderr, "写不了 %s\n", o.out.c_str()); return 4; }
    f.write(body.data(), (std::streamsize)body.size());
    f.close();
    if (!f) { fprintf(stderr, "写入 %s 失败\n", o.out.c_str()); return 4; }
    printf("ok %s size=%zu\n", o.out.c_str(), body.size());
    return 0;
}

int cmdDelete(Ctx& ctx, const PluginOpts& o) {
    if (o.id.empty() || o.version.empty() || o.arch.empty()) {
        fprintf(stderr, "需要 --id --version --arch\n");
        return 2;
    }
    std::string err, body;
    std::string kind = repoKind(o);
    int code = ctx.call("DELETE", "/api/v1/plugins/" + rturl::encode(kind) + "/" + rturl::encode(o.id) +
                            "?version=" + rturl::encode(o.version) +
                            "&arch=" + rturl::encode(o.arch),
                        std::string(), body, err);
    json j = json::parse(body, nullptr, false);
    if (code != 200 || j.is_discarded() || !j.value("ok", false)) {
        apiErr("删除插件版本", code, body);
        return 4;
    }
    printf("ok %s %s (%s)\n", o.id.c_str(), o.version.c_str(), o.arch.c_str());
    return 0;
}

int cmdDeploy(Ctx& ctx, PluginOpts& o) {
    if (o.id.empty()) { fprintf(stderr, "需要 --id\n"); return 2; }
    if (o.devids.empty()) { fprintf(stderr, "需要 --devices dev1,dev2 或 --deploy\n"); return 2; }
    if (o.action.empty()) o.action = "install";
    if (o.action == "install" && o.arch.empty()) {
        fprintf(stderr, "install 需要 --arch（或省略 action 使用 install）\n");
        return 2;
    }
    std::string kind = repoKind(o);
    if (kind != "agent") {
        fprintf(stderr, "只有 agent 插件支持设备批量部署（当前 --kind %s）\n", kind.c_str());
        return 2;
    }
    json req;
    req["kind"] = "agent";
    req["action"] = o.action;
    req["id"] = o.id;
    req["version"] = o.version;
    req["arch"] = o.arch;
    req["devids"] = o.devids;
    std::string err, body;
    int code = ctx.call("POST", "/api/v1/plugins/deploy", req.dump(), body, err,
                        "application/json");
    if (code != 200) { apiErr("批量部署插件", code, body); return 4; }
    if (o.json_out) { printf("%s\n", body.c_str()); return 0; }
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.value("ok", false)) {
        apiErr("批量部署插件", code, body);
        return 4;
    }
    const auto& dj = j.contains("data") && j["data"].is_object() ? j["data"] : j;
    printf("ok batch=%s created=%lld\n", dj.value("batch_id", std::string()).c_str(),
           dj.value("created", (long long)0));
    if (dj.contains("skipped") && dj["skipped"].is_array()) {
        for (auto& s : dj["skipped"]) {
            printf("  skipped %s: %s\n", s.value("devid", std::string()).c_str(),
                   s.value("error", std::string()).c_str());
        }
    }
    return 0;
}

int cmdJobs(Ctx& ctx, const PluginOpts& o) {
    std::string err, body;
    std::string path = "/api/v1/plugins/jobs";
    if (!o.batch.empty()) path += "?batch=" + rturl::encode(o.batch);
    int code = ctx.call("GET", path, std::string(), body, err);
    if (code != 200) { apiErr("查询部署任务", code, body); return 4; }
    if (o.json_out) { printf("%s\n", body.c_str()); return 0; }
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) { fprintf(stderr, "返回格式无效\n"); return 4; }
    if (j.contains("summary") && j["summary"].is_object()) {
        printf("汇总: %s\n", j["summary"].dump().c_str());
    }
    if (j.contains("items") && j["items"].is_array()) {
        for (auto& it : j["items"]) {
            printf("%-7lld %-8s %-12s %-8s %-7s %-8s %s\n",
                   it.value("id", (long long)0),
                   it.value("devid", std::string()).c_str(),
                   it.value("plugin", std::string()).c_str(),
                   it.value("version", std::string()).c_str(),
                   it.value("action", std::string()).c_str(),
                   it.value("status", std::string()).c_str(),
                   it.value("error", std::string()).c_str());
        }
    }
    return 0;
}

int cmdCancel(Ctx& ctx, PluginOpts& o) {
    if (o.job.empty()) { fprintf(stderr, "需要 --job ID\n"); return 2; }
    std::string err, body;
    int code = ctx.call("POST", "/api/v1/plugins/jobs/" + rturl::encode(o.job) + "/cancel",
                        std::string(), body, err);
    json j = json::parse(body, nullptr, false);
    if (code != 200 || j.is_discarded() || !j.value("ok", false)) {
        apiErr("取消部署任务", code, body);
        return 4;
    }
    printf("ok canceled %s\n", o.job.c_str());
    return 0;
}

}  // namespace

int clientPluginMain(int argc, char** argv) {
    // argv[0] == "plugin"
    if (argc < 2) { usage(); return 2; }
    PluginOpts o;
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
        if (a == "--kind") o.kind = need("--kind");
        else if (a == "--rt") o.rt = need("--rt");
        else if (a == "--atk") o.atk = need("--atk");
        else if (a == "--atk-file") o.atk_file = need("--atk-file");
        else if (a == "--tls-ca") o.tls_ca = need("--tls-ca");
        else if (a == "--id") o.id = need("--id");
        else if (a == "--ids") o.ids = need("--ids");
        else if (a == "--version") o.version = need("--version");
        else if (a == "--arch") o.arch = need("--arch");
        else if (a == "--out") o.out = need("--out");
        else if (a == "--build-dir") o.build_dir = need("--build-dir");
        else if (a == "--dir") o.dir = need("--dir");
        else if (a == "--developer") o.developer = need("--developer");
        else if (a == "--label") o.label = need("--label");
        else if (a == "--description") o.description = need("--description");
        else if (a == "--changelog") o.changelog = need("--changelog");
        else if (a == "--doc") o.doc_file = need("--doc");
        else if (a == "--action") o.action = need("--action");
        else if (a == "--batch") o.batch = need("--batch");
        else if (a == "--job") o.job = need("--job");
        else if (a == "--deploy" || a == "--devices") {
            auto v = splitComma(need(a == "--deploy" ? "--deploy" : "--devices"));
            o.devids.insert(o.devids.end(), v.begin(), v.end());
        }
        else if (a == "--chunk") o.chunk = (size_t)strtoull(need("--chunk"), NULL, 10);
        else if (a == "--timeout") o.timeout = atoi(need("--timeout"));
        else if (a == "--insecure") o.insecure = true;
        else if (a == "--quiet") o.quiet = true;
        else if (a == "--json") o.json_out = true;
        else if (a == "--force") o.force = true;
        else if (a == "--dry") o.dry = true;
        else if (a == "--allow-unstripped") o.allow_unstripped = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else {
            fprintf(stderr, "未知参数: %s\n", a.c_str());
            usage();
            return 2;
        }
    }

    Ctx ctx;
    ctx.opt = o;
    std::string err;
    // publish --dry / lint 只检查本地构建产物，不需要 RT/ATK
    if (o.sub == "lint") return cmdLint(ctx, o);
    if (!(o.sub == "publish" && o.dry)) {
        if (!ctx.init(err)) { fprintf(stderr, "%s\n", err.c_str()); return 3; }
    }

    if (o.sub == "list") return cmdList(ctx, o);
    if (o.sub == "get") return cmdGet(ctx, o);
    if (o.sub == "doc") return cmdDoc(ctx, o);
    if (o.sub == "download") return cmdDownload(ctx, o);
    if (o.sub == "delete") return cmdDelete(ctx, o);
    if (o.sub == "publish") return cmdPublish(ctx, o);
    if (o.sub == "deploy") return cmdDeploy(ctx, o);
    if (o.sub == "jobs") return cmdJobs(ctx, o);
    if (o.sub == "cancel") return cmdCancel(ctx, o);

    fprintf(stderr, "未知子命令: %s\n", o.sub.c_str());
    usage();
    return 2;
}
