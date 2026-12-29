// 插件 IDE 编译服务：嵌入式 SDK 头 + 项目源码 → lib<id>.so。
#include "plugins/plugin_ide_compile.hpp"

#include "plugins/plugin_ide.hpp"
#include "plugins/plugin_repo.hpp"

#include "common/child_capture.hpp"
#include "common/fs_util.hpp"
#include "common/gzip_util.hpp"
#include "common/sha256.hpp"

#include "ide_sdk_nlohmann_json.hpp"
#include "ide_sdk_rt_plugin.hpp"
#include "ide_sdk_rt_plugin_json.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

using nlohmann::json;

namespace pluginidecompile {

namespace {

std::string blobText(const unsigned char* data, unsigned int len, bool gz, const char* what) {
    if (len == 0) return std::string();
    if (gz) {
        std::string out;
        if (gzipDecompress((const char*)data, len, out, 8 * 1024 * 1024)) return out;
        return std::string();
    }
    (void)what;
    return std::string((const char*)data, len);
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if ((unsigned char)c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", (unsigned char)c);
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

std::string jstr(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : def;
}

bool jbool(const json& j, const char* k, bool def = false) {
    if (!j.is_object() || !j.contains(k) || !j[k].is_boolean()) return def;
    return j[k].get<bool>();
}

bool writeAll(const std::string& path, const std::string& data, std::string& err) {
    FILE* fp = fopen(path.c_str(), "wb");
    if (!fp) {
        err = "无法写入文件 " + path + ": " + strerror(errno);
        return false;
    }
    size_t n = data.empty() ? 0 : fwrite(data.data(), 1, data.size(), fp);
    bool ok = fclose(fp) == 0 && n == data.size();
    if (!ok) err = "写入文件失败: " + path;
    return ok;
}

bool readAll(const std::string& path, std::string& out, std::string& err) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) {
        err = "读取编译产物失败";
        return false;
    }
    out.clear();
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        out.append(buf, n);
        if (out.size() > 64 * 1024 * 1024) {
            fclose(fp);
            err = "编译产物过大";
            return false;
        }
    }
    bool bad = ferror(fp) != 0;
    fclose(fp);
    if (bad) {
        err = "读取编译产物失败";
        return false;
    }
    return true;
}

std::string exeInPath(const std::string& name) {
    if (name.empty() || name.find('/') != std::string::npos) return name;
    const char* path = getenv("PATH");
    if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    std::string p(path);
    size_t start = 0;
    while (start <= p.size()) {
        size_t colon = p.find(':', start);
        std::string dir = p.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
        if (!dir.empty()) {
            std::string cand = dir + "/" + name;
            if (access(cand.c_str(), X_OK) == 0) return cand;
        }
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return std::string();
}

std::string genMetaHeader(const json& spec) {
    const json& p = spec.contains("plugin") && spec["plugin"].is_object() ? spec["plugin"]
                                                                         : json::object();
    std::string id = jstr(p, "id");
    std::string ns = id;
    for (char& c : ns) {
        if (c == '-') c = '_';
    }
    std::string kind = jstr(spec, "kind", "agent");
    std::string out = "// 由插件 IDE 编译服务按项目 spec 生成，勿手改。\n#pragma once\n\n";
    out += "namespace rt_plugin_meta_" + ns + " {\n";
    out += "static constexpr const char* id = \"" + jsonEscape(id) + "\";\n";
    out += "static constexpr const char* kind = \"" + jsonEscape(kind) + "\";\n";
    out += "static constexpr const char* name = \"" + jsonEscape(jstr(p, "name", id)) + "\";\n";
    out += "static constexpr const char* version = \"" +
           jsonEscape(jstr(p, "version", "0.1.0")) + "\";\n";
    out += "static constexpr const char* description = \"" +
           jsonEscape(jstr(p, "description")) + "\";\n";
    out += "static constexpr const char* arch = \"" + jsonEscape(jstr(p, "arch", "all")) + "\";\n";
    out += "static constexpr const char* host_min = \"" +
           jsonEscape(jstr(p, "host_min")) + "\";\n";
    out += "static constexpr int default_enabled = " +
           std::string(jbool(p, "default_enabled", false) ? "1" : "0") + ";\n";
    out += "}  // namespace rt_plugin_meta_" + ns + "\n";
    return out;
}

void collectIssuesNoop() {}

} // namespace

std::string hostArch() {
    struct utsname u;
    if (uname(&u) != 0) return std::string();
    std::string m = u.machine;
    if (m == "x86_64" || m == "amd64") return "x86_64";
    if (m == "aarch64" || m == "arm64") return "aarch64";
    if (m.rfind("arm", 0) == 0 || m.rfind("armv7", 0) == 0) return "armv7l";
    return m;
}

bool resolveArch(const std::string& requested, const std::string& spec_arch, std::string& out,
                 std::string& err) {
    std::string arch = requested.empty() ? spec_arch : requested;
    if (arch.empty() || arch == "all") arch = hostArch();
    if (arch != "x86_64" && arch != "armv7l" && arch != "aarch64") {
        err = "不支持的编译架构: " + arch;
        return false;
    }
    out = arch;
    return true;
}

static std::string findCompiler(const std::string& arch, std::string& err) {
    const bool native = arch == hostArch();
    const char* env_key = native ? "RTUNNEL_IDE_CXX" :
                          arch == "armv7l" ? "RTUNNEL_IDE_CXX_ARMV7L" :
                          arch == "aarch64" ? "RTUNNEL_IDE_CXX_AARCH64" : "RTUNNEL_IDE_CXX_X86_64";
    const char* env = getenv(env_key);
    if (env && *env) {
        std::string c = strchr(env, '/') ? env : exeInPath(env);
        if (!c.empty() && access(c.c_str(), X_OK) == 0) return c;
        err = std::string("环境变量 ") + env_key + " 指定的编译器不可执行";
        return std::string();
    }
    if (native) {
        for (const char* name : {"g++", "c++"}) {
            const std::string p = exeInPath(name);
            if (!p.empty()) return p;
        }
    } else {
        const char* name = arch == "armv7l" ? "arm-linux-gnueabi-g++" :
                           arch == "aarch64" ? "aarch64-linux-gnu-g++" : "x86_64-linux-gnu-g++";
        if (arch == "armv7l" && access("/opt/mp135/local/arm-linux-gnueabi-g++", X_OK) == 0)
            return "/opt/mp135/local/arm-linux-gnueabi-g++";
        const std::string p = exeInPath(name);
        if (!p.empty()) return p;
    }
    err = "Relay 没有 " + arch + " 的 C++ 编译器，请安装工具链或设置 " + env_key;
    return std::string();
}

bool elfMatchesArch(const std::string& data, const std::string& arch) {
    if (data.size() < 64) return false;
    if ((unsigned char)data[0] != 0x7f || data[1] != 'E' || data[2] != 'L' || data[3] != 'F')
        return false;
    unsigned char cls = (unsigned char)data[4];
    unsigned char machine = (unsigned char)data[18];
    if (arch == "x86_64") return cls == 2 && machine == 62;
    if (arch == "armv7l") return cls == 1 && machine == 40;
    if (arch == "aarch64") return cls == 2 && machine == 183;
    return false;
}

bool compileAndSave(const json& spec, const std::string& source, const std::string& arch,
                    const std::string& state_dir, long long project_id, Result& out,
                    std::string& err) {
    out = Result();
    err.clear();
    if (!spec.is_object() || !spec.contains("plugin") || !spec["plugin"].is_object()) {
        err = "spec 缺少 plugin";
        return false;
    }
    const json& p = spec["plugin"];
    std::string id = jstr(p, "id");
    std::string kind = jstr(spec, "kind", "agent");
    if (!pluginrepo::validId(id) || !pluginrepo::validKind(kind)) {
        err = "插件 id 或 kind 不合法";
        return false;
    }
    if (source.empty()) {
        err = "源码为空，无法编译";
        return false;
    }
    if (source.size() > 256 * 1024) {
        err = "源码超过 256KB，无法编译";
        return false;
    }
    std::string a;
    if (!resolveArch(arch, jstr(p, "arch", "all"), a, err)) return false;
    out.arch = a;

    std::string compiler = findCompiler(a, err);
    if (compiler.empty()) {
        out.toolchain_error = true;
        return false;
    }
    if (a != hostArch()) {
        for (const char* lib : {"libstdc++.a", "libgcc.a"}) {
            const auto check = rtchild::runArgv({compiler, std::string("-print-file-name=") + lib}, 5, 4096);
            const auto end = check.out.find_last_not_of(" \t\r\n");
            const auto path = end == std::string::npos ? std::string() : check.out.substr(0, end + 1);
            if (check.exit_code != 0 || check.timed_out || check.spawn_failed || path == lib || access(path.c_str(), R_OK) != 0) {
                err = "Relay 的 " + a + " 交叉工具链缺少可用的 " + lib + "；请配置含目标静态运行库的工具链";
                out.toolchain_error = true;
                return false;
            }
        }
    }

    char tmpl[] = "/tmp/rtunnel-ide-XXXXXX";
    char* tmp = mkdtemp(tmpl);
    if (!tmp) {
        err = std::string("创建临时目录失败: ") + strerror(errno);
        return false;
    }
    std::string tmpdir(tmp);
    struct Cleanup {
        std::string dir;
        ~Cleanup() { rtfs::removeTree(dir); }
    } cleanup{tmpdir};

    std::string sdk = tmpdir + "/sdk";
    if (!rtfs::mkdirs(sdk + "/cpputil")) {
        err = "无法创建编译临时目录";
        return false;
    }
    std::string e2;
    json build_spec = spec;
    build_spec["plugin"]["arch"] = a;
    if (!writeAll(sdk + "/rt_plugin.h",
                  blobText(kIdeSdkRtPluginBlob, kIdeSdkRtPluginBlobLen, kIdeSdkRtPluginBlobGzip,
                           "rt_plugin.h"),
                  e2) ||
        !writeAll(sdk + "/rt_plugin_json.hpp",
                  blobText(kIdeSdkRtPluginJsonBlob, kIdeSdkRtPluginJsonBlobLen,
                           kIdeSdkRtPluginJsonBlobGzip, "rt_plugin_json.hpp"),
                  e2) ||
        !writeAll(sdk + "/cpputil/json.hpp",
                  blobText(kIdeSdkNlohmannJsonBlob, kIdeSdkNlohmannJsonBlobLen,
                           kIdeSdkNlohmannJsonBlobGzip, "json.hpp"),
                  e2) ||
        !writeAll(sdk + "/plugin_meta_generated.h", genMetaHeader(build_spec), e2)) {
        err = "写入编译 SDK 失败: " + e2;
        return false;
    }
    std::string src_path = tmpdir + "/src.cpp";
    if (!writeAll(src_path, source, e2)) {
        err = "写入源码失败: " + e2;
        return false;
    }
    std::string so_path = tmpdir + "/lib" + id + ".so";
    std::vector<std::string> argv = {compiler,
                                     "-std=c++11",
                                     "-shared",
                                     "-fPIC",
                                     "-O2",
                                     "-fvisibility=hidden",
                                     "-Wl,--gc-sections",
                                     "-static-libstdc++",
                                     "-static-libgcc",
                                     "-I",
                                     sdk,
                                     "-o",
                                     so_path,
                                     src_path};
    auto t0 = std::chrono::steady_clock::now();
    rtchild::Result rr = rtchild::runArgv(argv, 30, 128 * 1024);
    auto t1 = std::chrono::steady_clock::now();
    out.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    out.output = rr.out.size() > 8000 ? rr.out.substr(0, 8000) + "\n…(已截断)" : rr.out;
    out.exit_code = rr.exit_code;
    out.timed_out = rr.timed_out;
    if (rr.spawn_failed) {
        err = "无法启动编译器: " + compiler;
        out.error = err;
        return false;
    }
    if (rr.timed_out) {
        err = "编译超时（30 秒）";
        out.error = err;
        return false;
    }
    if (rr.exit_code != 0) {
        err = "编译失败（exit " + std::to_string(rr.exit_code) + "）" +
              (out.output.empty() ? std::string() : ": " + out.output);
        out.error = err;
        return false;
    }
    std::string so;
    if (!readAll(so_path, so, e2) || so.empty()) {
        err = e2.empty() ? "编译器没有生成 .so" : e2;
        out.error = err;
        return false;
    }
    if (!elfMatchesArch(so, a)) {
        err = "编译产物不是目标架构 " + a + " 的 ELF 动态库";
        out.error = err;
        return false;
    }
    out.so = so;
    out.size = (long long)so.size();
    out.sha256 = rtutil::sha256Hex(so);
    if (!state_dir.empty() && project_id > 0) {
        std::string version = jstr(p, "version", "0.1.0");
        std::string dir = state_dir + "/ide_builds/" + std::to_string(project_id) + "/" +
                          version + "/" + a;
        if (!rtfs::mkdirs(dir, 0755)) {
            err = "无法创建构建产物目录";
            out.error = err;
            return false;
        }
        std::string dest = dir + "/lib" + id + ".so";
        if (!writeAll(dest, so, e2)) {
            err = "保存编译产物失败: " + e2;
            out.error = err;
            return false;
        }
        out.path = dest;
    }
    out.ok = true;
    return true;
}

} // namespace pluginidecompile
