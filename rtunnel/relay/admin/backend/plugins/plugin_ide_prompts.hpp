// 插件 IDE 提示词库：内置种子、active 选择、模板变量渲染。
#pragma once

#include "cpputil/json.hpp"

#include <map>
#include <string>
#include <vector>

class AdminDb;

namespace pluginideprompt {

struct ActivePrompt {
    long long id = 0;
    int version = 0;
    std::string stage;
    std::string name;
    std::string content;
};

// 各阶段内置提示词；generate 复用 api_plugin_ide.cpp 的完整 spec 规则。
std::string builtinPrompt(const std::string& stage);
std::vector<std::string> stages();
const char* stageDescription(const std::string& stage);
const char* revisionRules();

// 首次访问时把内置提示词写入 DB（每个 stage 至少一个 active）。
void seedIfEmpty(AdminDb& db, const std::string& actor);

// 取当前 active 提示词（DB 为空则懒加载种子）；失败返回 false 并给 err。
bool activePrompt(AdminDb& db, const std::string& stage, const std::string& actor,
                  ActivePrompt& out, std::string& err);

// 把 {{key}} 替换成 vars[key]（缺省保留空串）。
std::string render(const std::string& tpl, const std::map<std::string, std::string>& vars);

} // namespace pluginideprompt
