#include "plugins/plugin_repo.hpp"

#include "core/hash_util.hpp"

#include "common/gzip_util.hpp"
#include "common/fs_util.hpp"
#include "common/logging.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using nlohmann::json;

namespace pluginrepo {
namespace {

std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (!a.empty() && a.back() == '/') return a + b;
    return a + "/" + b;
}

std::string dirName(const std::string& p) {
    size_t i = p.find_last_of('/');
    return i == std::string::npos ? std::string() : p.substr(0, i);
}

bool isDir(const std::string& p) {
    struct stat st {};
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool isFile(const std::string& p) {
    struct stat st {};
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::vector<std::string> subdirs(const std::string& p) {
    std::vector<std::string> out;
    DIR* d = opendir(p.c_str());
    if (!d) return out;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        std::string n = de->d_name;
        if (n == "." || n == "..") continue;
        if (!isDir(join(p, n))) continue;
        out.push_back(n);
    }
    closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

json readManifest(const std::string& path) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return json::object();
    std::string s;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        s.append(buf, n);
        if (s.size() > 256 * 1024) break;
    }
    fclose(fp);
    json j = json::parse(s, nullptr, false);
    return j.is_object() ? j : json::object();
}

bool writeText(const std::string& path, const std::string& data) {
    FILE* fp = fopen(path.c_str(), "wb");
    if (!fp) return false;
    size_t n = data.empty() ? 0 : fwrite(data.data(), 1, data.size(), fp);
    fclose(fp);
    return n == data.size();
}

bool copyFile(const std::string& from, const std::string& to, std::string& err) {
    FILE* in = fopen(from.c_str(), "rb");
    if (!in) {
        err = "打不开上传文件";
        return false;
    }
    FILE* out = fopen(to.c_str(), "wb");
    if (!out) {
        fclose(in);
        err = "无法写入仓库";
        return false;
    }
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            err = "写入仓库失败（磁盘满？）";
            return false;
        }
    }
    bool bad = ferror(in) != 0;
    fclose(in);
    fclose(out);
    if (bad) {
        err = "读取上传文件失败";
        return false;
    }
    return true;
}



// 版本号比较：按 . _ - + 分段，数字段按数值，其它按字符串。
int cmpPart(const std::string& a, const std::string& b) {
    bool na = !a.empty() && std::all_of(a.begin(), a.end(), ::isdigit);
    bool nb = !b.empty() && std::all_of(b.begin(), b.end(), ::isdigit);
    if (na && nb) {
        long long x = atoll(a.c_str());
        long long y = atoll(b.c_str());
        return x < y ? -1 : (x > y ? 1 : 0);
    }
    return a < b ? -1 : (a > b ? 1 : 0);
}

int cmpVersion(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        size_t ia = i, jb = j;
        while (i < a.size() && !strchr("._-+", a[i])) ++i;
        while (j < b.size() && !strchr("._-+", b[j])) ++j;
        int c = cmpPart(a.substr(ia, i - ia), b.substr(jb, j - jb));
        if (c != 0) return c;
        if (i < a.size()) ++i;
        if (j < b.size()) ++j;
    }
    return 0;
}

bool elfMagic(const std::string& path) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    unsigned char h[4] = {0, 0, 0, 0};
    size_t n = fread(h, 1, sizeof h, fp);
    fclose(fp);
    return n == 4 && h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F';
}

// 校验 ELF 架构与声明一致（arch=all/any 跳过）。只支持小端。
bool elfArchMatches(const std::string& path, const std::string& arch) {
    if (arch == "all" || arch == "any") return true;
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    unsigned char h[20] = {0};
    size_t n = fread(h, 1, sizeof h, fp);
    fclose(fp);
    if (n < 20 || h[5] != 1) return false;
    unsigned m = (unsigned)h[18] | ((unsigned)h[19] << 8);
    if (arch == "x86_64") return m == 62;
    if (arch == "armv7l") return m == 40;
    if (arch == "aarch64") return m == 183;
    if (arch == "i386") return m == 3;
    return false;
}


// ---- 插件包（tar.gz）--------------------------------------------------------
// 设备端 plugin_install 接受 tar.gz：包里的 plugin.json 决定版本/架构，
// 这样仓库里的版本号和设备上安装出来的版本号不会因为复用同一个 .so 而对不上。
void tarOct(char* p, size_t len, unsigned long long v) {
    snprintf(p, len, "%0*llo", (int)len - 1, v);
    p[len - 1] = '\0';
}

bool tarAppend(std::string& out, const std::string& name, const std::string& data, mode_t mode) {
    // ustar 单字段 name 100 字节；更长的路径拆到 prefix(155) + name(100)，
    // 否则长插件 id 生成的 IDE 项目路径会被拒。
    std::string base = name, prefix;
    if (base.size() > 99) {
        size_t pos = base.rfind('/');
        while (pos != std::string::npos) {
            size_t blen = base.size() - pos - 1;
            if (blen > 0 && blen <= 100 && pos <= 155) {
                prefix = base.substr(0, pos);
                base = base.substr(pos + 1);
                break;
            }
            if (pos == 0) break;
            pos = base.rfind('/', pos - 1);
        }
        if (prefix.empty() || base.size() > 100) return false;
    }
    char h[512];
    memset(h, 0, sizeof h);
    memcpy(h, base.c_str(), base.size());
    if (!prefix.empty()) memcpy(h + 345, prefix.c_str(), prefix.size());
    tarOct(h + 100, 8, mode);
    tarOct(h + 108, 8, 0);
    tarOct(h + 116, 8, 0);
    tarOct(h + 124, 12, data.size());
    tarOct(h + 136, 12, (unsigned long long)time(nullptr));
    memset(h + 148, ' ', 8);
    h[156] = '0';
    memcpy(h + 257, "ustar", 5);
    memcpy(h + 263, "00", 2);
    unsigned long sum = 0;
    for (int i = 0; i < 512; ++i) sum += (unsigned char)h[i];
    snprintf(h + 148, 7, "%06lo", sum);
    h[155] = ' ';
    out.append(h, 512);
    out.append(data);
    size_t pad = (512 - data.size() % 512) % 512;
    out.append(pad, '\0');
    return true;
}

// 读插件文件：文本给 1MB 上限，.so 必须整份读入（截断的 ELF 会让设备 dlopen 崩溃）。
bool readSmall(const std::string& path, std::string& out, size_t max = 1024 * 1024) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    char buf[65536];
    size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        out.append(buf, n);
        if (out.size() > max) {
            fclose(fp);
            out.clear();
            return false;
        }
    }
    bool bad = ferror(fp) != 0;
    fclose(fp);
    return !bad;
}

bool buildPackage(const std::string& dir, const std::string& id, const std::string& version,
                  const std::string& arch, std::string& err) {
    std::string mf, so, doc;
    if (!readSmall(dir + "/plugin.json", mf)) {
        err = "缺少 plugin.json";
        return false;
    }
    if (!readSmall(dir + "/lib" + id + ".so", so, 32 * 1024 * 1024)) {
        err = "缺少 lib" + id + ".so";
        return false;
    }
    readSmall(dir + "/README.md", doc);

    std::string tar;
    if (!tarAppend(tar, "plugin.json", mf, 0644) || !tarAppend(tar, "lib" + id + ".so", so, 0755)) {
        err = "打包失败";
        return false;
    }
    if (!doc.empty() && !tarAppend(tar, "README.md", doc, 0644)) {
        err = "打包失败";
        return false;
    }
    tar.append(1024, '\0');
    std::string gz;
    if (!gzipCompress(tar, gz, 6)) {
        err = "gzip 压缩失败";
        return false;
    }
    std::string path = dir + "/" + id + "-" + version + "-" + arch + ".tar.gz";
    FILE* fp = fopen(path.c_str(), "wb");
    if (!fp) {
        err = "写插件包失败";
        return false;
    }
    size_t n = fwrite(gz.data(), 1, gz.size(), fp);
    fclose(fp);
    if (n != gz.size()) {
        err = "写插件包失败";
        return false;
    }
    return true;
}

} // namespace

bool validKind(const std::string& k) {
    return k == "agent" || k == "relay" || k == "client";
}

bool validId(const std::string& id) {
    if (id.size() < 2 || id.size() > 40) return false;
    if (!(id[0] >= 'a' && id[0] <= 'z')) return false;
    for (char c : id)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    return true;
}

bool validVersion(const std::string& v) {
    if (v.empty() || v.size() > 40) return false;
    for (char c : v)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' ||
              c == '_' || c == '-' || c == '+'))
            return false;
    return true;
}

bool validArch(const std::string& a) {
    static const char* k[] = {"x86_64", "armv7l", "aarch64", "i386", "all", "any"};
    for (auto* x : k)
        if (a == x) return true;
    return false;
}

bool list(const std::string& file_dir, std::vector<Pkg>& out, std::string& err,
          const std::string& kind_filter) {
    out.clear();
    if (file_dir.empty()) {
        err = "文件仓库没配置";
        return false;
    }
    if (!kind_filter.empty() && !validKind(kind_filter)) {
        err = "kind 只能是 agent/relay/client";
        return false;
    }
    std::string root = join(file_dir, "plugins");
    for (auto& kind : subdirs(root)) {
        if (!validKind(kind)) continue;
        if (!kind_filter.empty() && kind != kind_filter) continue;
        std::string kdir = join(root, kind);
        for (auto& id : subdirs(kdir)) {
            if (!validId(id)) continue;
            std::string idir = join(kdir, id);
            for (auto& ver : subdirs(idir)) {
                if (!validVersion(ver)) continue;
                std::string vdir = join(idir, ver);
                for (auto& arch : subdirs(vdir)) {
                    if (!validArch(arch)) continue;
                    Pkg p;
                    p.kind = kind;
                    p.id = id;
                    p.version = ver;
                    p.arch = arch;
                    std::string base = "plugins/" + kind + "/" + id + "/" + ver + "/" + arch;
                    p.so_rel = base + "/lib" + id + ".so";
                    p.doc_rel = base + "/README.md";
                    std::string abs = join(file_dir, p.so_rel);
                    if (!isFile(abs)) continue;
                    struct stat st {};
                    if (stat(abs.c_str(), &st) != 0) continue;
                    p.size = (long long)st.st_size;
                    p.mtime_ms = (long long)st.st_mtime * 1000;
                    p.sha256 = adminSha256File(abs);
                    p.pkg_rel = base + "/" + id + "-" + ver + "-" + arch + ".tar.gz";
                    std::string pkg = join(file_dir, p.pkg_rel);
                    struct stat ps {};
                    if (stat(pkg.c_str(), &ps) == 0 && S_ISREG(ps.st_mode)) {
                        p.pkg_size = (long long)ps.st_size;
                        p.pkg_sha256 = adminSha256File(pkg);
                    } else {
                        p.pkg_rel.clear();
                    }
                    json mf = readManifest(dirName(abs) + "/plugin.json");
                    p.meta = mf;
                    p.name = mf.value("name", id);
                    p.description = mf.value("description", std::string());
                    p.changelog = mf.value("changelog", std::string());
                    if (p.name.empty()) p.name = id;
                    out.push_back(p);
                }
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const Pkg& a, const Pkg& b) {
        if (a.kind != b.kind) return a.kind < b.kind;
        if (a.id != b.id) return a.id < b.id;
        if (a.version != b.version) return cmpVersion(a.version, b.version) > 0;
        return a.arch < b.arch;
    });
    return true;
}

bool get(const std::string& file_dir, const std::string& kind, const std::string& id, json& out,
         std::string& err) {
    if (!validKind(kind)) {
        err = "kind 只能是 agent/relay/client";
        return false;
    }
    std::vector<Pkg> all;
    if (!list(file_dir, all, err, kind)) return false;
    json versions = json::array();
    json doc;
    std::string name;
    std::string description;
    for (auto& p : all) {
        if (p.id != id) continue;
        if (name.empty()) name = p.name;
        if (description.empty()) description = p.description;
        json v;
        v["version"] = p.version;
        v["arch"] = p.arch;
        v["size"] = p.size;
        v["sha256"] = p.sha256;
        v["mtime_ms"] = p.mtime_ms;
        v["path"] = p.so_rel;
        v["doc"] = p.doc_rel;
        if (!p.changelog.empty()) v["changelog"] = p.changelog;
        versions.push_back(v);
    }
    if (versions.empty()) {
        err = "插件不存在";
        return false;
    }
    out = json{{"kind", kind}, {"id", id}, {"name", name}, {"description", description},
               {"versions", versions}};
    return true;
}

bool find(const std::string& file_dir, const std::string& kind, const std::string& id,
          const std::string& version, const std::string& arch, Pkg& out, std::string& err) {
    if (!validKind(kind)) {
        err = "kind 只能是 agent/relay/client";
        return false;
    }
    std::vector<Pkg> all;
    if (!list(file_dir, all, err, kind)) return false;
    const Pkg* best = nullptr;
    for (auto& p : all) {
        if (p.id != id) continue;
        if (!arch.empty() && arch != "all" && p.arch != arch) continue;
        if (!version.empty() && p.version != version) continue;
        if (!best) {
            best = &p;
            continue;
        }
        if (p.version != best->version) {
            if (cmpVersion(p.version, best->version) > 0) best = &p;
        }
    }
    if (!best) {
        err = "仓库里没有匹配的插件包";
        return false;
    }
    out = *best;
    return true;
}

bool exists(const std::string& file_dir, const std::string& kind, const std::string& id,
            const std::string& version, const std::string& arch) {
    if (!validKind(kind) || !validId(id) || !validVersion(version) || !validArch(arch)) return false;
    std::string dir = join(file_dir, "plugins/" + kind + "/" + id + "/" + version + "/" + arch);
    return isDir(dir) && isFile(dir + "/lib" + id + ".so");
}

bool commit(const std::string& file_dir, const std::string& kind, const std::string& id,
            const std::string& version, const std::string& arch, const std::string& incoming_dir,
            const std::string& name, const std::string& pkg_name, const std::string& description,
            const std::string& changelog, const std::string& doc, const nlohmann::json& meta,
            Pkg& out, std::string& err) {
    if (file_dir.empty()) {
        err = "文件仓库没配置";
        return false;
    }
    if (!validKind(kind)) {
        err = "kind 只能是 agent/relay/client";
        return false;
    }
    if (!validId(id) || !validVersion(version) || !validArch(arch)) {
        err = "id / 版本 / 架构不合法";
        return false;
    }
    if (name.empty() || name.find('/') != std::string::npos || name.find("..") != std::string::npos) {
        err = "文件名不合法";
        return false;
    }
    std::string src = join(join(file_dir, incoming_dir), name);
    struct stat st {};
    if (stat(src.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        err = "上传目录里没有该文件";
        return false;
    }
    if (st.st_size > 32 * 1024 * 1024) {
        err = "插件超过 32MB";
        return false;
    }
    if (!elfMagic(src)) {
        err = "不是 ELF 文件";
        return false;
    }
    if (!elfArchMatches(src, arch)) {
        err = "ELF 架构与声明 arch=" + arch + " 不一致";
        return false;
    }

    std::string base = "plugins/" + kind + "/" + id + "/" + version + "/" + arch;
    std::string dir = join(file_dir, base);
    if (!rtfs::mkdirs(dir, 0700)) {
        err = "创建仓库目录失败";
        return false;
    }
    std::string so = dir + "/lib" + id + ".so";
    if (!copyFile(src, so, err)) return false;

    json mf = meta.is_object() && !meta.empty() ? meta : json::object();
    if (!mf.contains("id")) mf["id"] = id;
    if (!mf.contains("kind")) mf["kind"] = kind;
    if (!mf.contains("name") || !mf["name"].is_string() || mf["name"].get<std::string>().empty())
        mf["name"] = pkg_name.empty() ? id : pkg_name;
    if (!mf.contains("version")) mf["version"] = version;
    if (!mf.contains("arch")) mf["arch"] = arch;
    if (!mf.contains("description")) mf["description"] = description;
    if (!mf.contains("changelog")) mf["changelog"] = changelog;
    if (!mf.contains("host_min")) mf["host_min"] = "1.5.0";
    if (!writeText(dir + "/plugin.json", mf.dump(2) + "\n")) {
        err = "写 plugin.json 失败";
        return false;
    }
    if (!doc.empty() && !writeText(dir + "/README.md", doc)) {
        err = "写 README.md 失败";
        return false;
    }

    out.kind = kind;
    out.id = id;
    out.version = version;
    out.arch = arch;
    out.so_rel = base + "/lib" + id + ".so";
    out.doc_rel = base + "/README.md";
    out.name = mf["name"].get<std::string>();
    out.description = description;
    out.changelog = changelog;
    out.size = (long long)st.st_size;
    struct stat so_st {};
    if (stat(so.c_str(), &so_st) == 0) {
        out.mtime_ms = (long long)so_st.st_mtime * 1000;
    }
    out.sha256 = adminSha256File(so);
    if (!buildPackage(dir, id, version, arch, err)) return false;
    out.pkg_rel = base + "/" + id + "-" + version + "-" + arch + ".tar.gz";
    std::string pkg = join(file_dir, out.pkg_rel);
    struct stat ps {};
    if (stat(pkg.c_str(), &ps) != 0) {
        err = "插件包没写出来";
        return false;
    }
    out.pkg_size = (long long)ps.st_size;
    out.pkg_sha256 = adminSha256File(pkg);
    // 上传暂存目录用完就删，仓库里只留版本目录
    rtfs::removeTree(join(file_dir, incoming_dir));
    return true;
}

bool remove(const std::string& file_dir, const std::string& kind, const std::string& id,
            const std::string& version, const std::string& arch, std::string& err) {
    if (!validKind(kind)) {
        err = "kind 只能是 agent/relay/client";
        return false;
    }
    if (!validId(id) || !validVersion(version) || !validArch(arch)) {
        err = "id / 版本 / 架构不合法";
        return false;
    }
    std::string dir = join(file_dir, "plugins/" + kind + "/" + id + "/" + version + "/" + arch);
    if (!isDir(dir)) {
        err = "没有这个版本";
        return false;
    }
    rtfs::removeTree(dir);
    // 版本/插件目录空了就一起清掉，仓库列表不会留下空壳
    std::string vdir = dirName(dir);
    std::string idir = dirName(vdir);
    if (subdirs(vdir).empty()) rmdir(vdir.c_str());
    if (subdirs(idir).empty()) rmdir(idir.c_str());
    return true;
}

std::string readDoc(const std::string& file_dir, const std::string& kind, const std::string& id,
                    const std::string& version, const std::string& arch, std::string& err) {
    Pkg p;
    if (!find(file_dir, kind, id, version, arch, p, err)) return std::string();
    std::string path = join(file_dir, p.doc_rel);
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) {
        err = "该版本没有说明文档";
        return std::string();
    }
    std::string s;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        s.append(buf, n);
        if (s.size() > 256 * 1024) break;
    }
    fclose(fp);
    return s;
}

bool tarGz(const std::vector<TarFile>& files, std::string& out, std::string& err) {
    std::string tar;
    for (const auto& f : files) {
        if (f.name.empty() || f.name[0] == '/' || f.name.find("..") != std::string::npos) {
            err = "归档路径不合法: " + f.name;
            return false;
        }
        if (!tarAppend(tar, f.name, f.data, (mode_t)f.mode)) {
            err = "归档路径过长或非法: " + f.name;
            return false;
        }
    }
    tar.append(1024, '\0');
    if (!gzipCompress(tar, out, 6)) {
        err = "gzip 压缩失败";
        return false;
    }
    return true;
}

} // namespace pluginrepo
