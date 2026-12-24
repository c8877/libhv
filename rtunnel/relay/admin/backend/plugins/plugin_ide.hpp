// 插件 IDE：三类宿主框架目录、表单规格校验/规范化、需求分析与功能建模文档、
// 模板源码生成与归档。纯计算模块（不碰 DB/HTTP），接口路由见 api_plugin_ide.cpp。
#pragma once

#include "plugins/plugin_meta.hpp"
#include "cpputil/json.hpp"

#include <string>
#include <vector>

namespace pluginide {

// 三类宿主框架的展示/能力目录（静态单点定义，管理台与生成器共用）。
const nlohmann::json& hostCatalog();

// 返回支持的界面卡片类型与字段说明（目录响应的一部分）。
const nlohmann::json& cardCatalog();

// 校验并规范化表单提交的 spec；analysis 输出分析摘要/权限/数据流/警告/清单。
// 失败时 err 给面向用户的中文错误。
bool normalizeSpec(const nlohmann::json& raw, const pluginplatform::Taxonomy& tax,
                   nlohmann::json& spec, nlohmann::json& analysis, std::string& err);

// 生成项目文件树（含需求/功能模型/设计/验证/AGENTS/源码模板/脚本/spec）。
struct File {
    std::string path;
    std::string content;
    unsigned mode = 0644;
    std::string lang;
    File() = default;
    File(const std::string& p, const std::string& c, unsigned m, const std::string& l)
        : path(p), content(c), mode(m), lang(l) {}
};

bool generateFiles(const nlohmann::json& spec, const nlohmann::json& analysis,
                   std::vector<File>& files, std::string& err);

// 静态验证 spec 与生成文件（导出符号、TODO/未实现、include 白名单、占位返回等）。
// issues 为 [{severity,message}]，ok 表示没有 error 级问题。
bool verifySpec(const nlohmann::json& spec, const nlohmann::json& analysis,
                const std::vector<File>& files, nlohmann::json& issues, bool& ok);

// 打 tar.gz：根目录为 <id>/，返回字节与建议文件名。
bool packageProject(const std::string& plugin_id, const std::vector<File>& files,
                    std::string& tar_gz, std::string& filename, std::string& err);

// spec 归一化后的主机名称 / 文件主名（内部使用也暴露测试）。
std::string uploadCardPreview(const nlohmann::json& spec);

} // namespace pluginide
