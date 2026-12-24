// 插件 IDE 编译服务：嵌入式 SDK 头 + 项目源码 → lib<id>.so。
#pragma once

#include "cpputil/json.hpp"

#include <string>

namespace pluginidecompile {

struct Result {
    bool ok = false;
    std::string so;          // 编译产物字节
    std::string sha256;
    long long size = 0;
    std::string arch;
    std::string path;        // 落盘路径（state_dir 非空时）
    std::string output;      // 编译器 stdout/stderr 摘要
    std::string error;
    int exit_code = 0;
    bool timed_out = false;
    long long elapsed_ms = 0;
};

// 当前 relay 主机架构名（x86_64 / armv7l / aarch64）
std::string hostArch();

// 解析编译架构：请求 arch 优先，其次 spec.plugin.arch；all/空 → 主机架构。
bool resolveArch(const std::string& requested, const std::string& spec_arch, std::string& out,
                 std::string& err);

// 查找 C++ 编译器（RTUNNEL_IDE_CXX，然后 PATH 里的 g++ / c++）
std::string findCompiler(std::string& err);

// 编译源码；state_dir 非空时把 .so 保存到 <state_dir>/ide_builds/<project_id>/<version>/<arch>/
bool compileAndSave(const nlohmann::json& spec, const std::string& source, const std::string& arch,
                    const std::string& state_dir, long long project_id, Result& out,
                    std::string& err);

// 校验 ELF 架构是否匹配
bool elfMatchesArch(const std::string& data, const std::string& arch);

} // namespace pluginidecompile
