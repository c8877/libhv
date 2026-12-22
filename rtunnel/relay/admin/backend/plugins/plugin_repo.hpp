// 插件包仓库：relay 本地文件仓库里的 plugins/<kind>/<id>/<version>/<arch>/（kind=agent/relay/client）。
//
// 一个版本目录固定三个文件：lib<id>.so、plugin.json、README.md。relay 只做
// 存储/校验/分发，不 dlopen（本机架构通常和目标设备不同）；真正加载发生在设备上。
#pragma once

#include "cpputil/json.hpp"

#include <string>
#include <vector>

namespace pluginrepo {

struct Pkg {
    std::string kind;
    std::string id;
    std::string version;
    std::string arch;
    std::string so_rel;    // 相对 file_dir，例如 plugins/agent/sysop-host/1.0.0/x86_64/libsysop-host.so
    std::string pkg_rel;   // 设备安装用的 tar.gz（plugin.json + .so + README.md）
    std::string doc_rel;   // 相对 file_dir 的 README.md
    std::string name;
    std::string description;
    std::string changelog;
    nlohmann::json meta;  // 仓库内 plugin.json 原文（v2 开放平台元数据）
    long long size = 0;
    long long pkg_size = 0;
    long long mtime_ms = 0;
    std::string sha256;
    std::string pkg_sha256;
};

// 扫描全部插件包。id/version/arch 都按目录名校验，非法目录直接跳过。
bool list(const std::string& file_dir, std::vector<Pkg>& out, std::string& err,
          const std::string& kind_filter = std::string());

// 按 id 汇总：每个 id 一份，versions 里列出全部版本（含 arch）。
bool get(const std::string& file_dir, const std::string& kind, const std::string& id,
         nlohmann::json& out, std::string& err);

// 找具体版本；version 为空时取该 arch 下版本号最大的一个。
bool find(const std::string& file_dir, const std::string& kind, const std::string& id,
          const std::string& version, const std::string& arch, Pkg& out, std::string& err);

// 该版本/架构目录是否已存在（用于判断已发布版本不可覆盖）。
bool exists(const std::string& file_dir, const std::string& kind, const std::string& id,
            const std::string& version, const std::string& arch);

// 把一个上传到 plugins/.incoming/<dir> 的文件收进仓库布局，并补写 plugin.json/README.md。
// meta 非空时整份写入 plugin.json（开放平台元数据 v2），否则按兼容字段生成。
bool commit(const std::string& file_dir, const std::string& kind, const std::string& id,
            const std::string& version, const std::string& arch, const std::string& incoming_dir,
            const std::string& name, const std::string& pkg_name, const std::string& description,
            const std::string& changelog, const std::string& doc, const nlohmann::json& meta,
            Pkg& out, std::string& err);

bool remove(const std::string& file_dir, const std::string& kind, const std::string& id,
            const std::string& version, const std::string& arch, std::string& err);

// 读取 Markdown 说明（最多 256KB）。
std::string readDoc(const std::string& file_dir, const std::string& kind, const std::string& id,
                    const std::string& version, const std::string& arch, std::string& err);

bool validKind(const std::string& k);
bool validId(const std::string& id);
bool validVersion(const std::string& v);
bool validArch(const std::string& a);

// 打包任意文本文件（相对路径 + 内容 + 权限位）为 tar.gz，供插件包与插件 IDE 项目下载复用。
struct TarFile {
    std::string name;
    std::string data;
    unsigned mode = 0644;
    TarFile() = default;
    TarFile(const std::string& n, const std::string& d, unsigned m) : name(n), data(d), mode(m) {}
};
bool tarGz(const std::vector<TarFile>& files, std::string& out, std::string& err);

} // namespace pluginrepo
