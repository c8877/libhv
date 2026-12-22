// 插件 IDE 开发历史：spec 快照的结构化 diff 与自动标题（纯计算，不碰 DB/HTTP）。
#pragma once

#include "cpputil/json.hpp"

#include <cstddef>
#include <string>

namespace pluginide {

// 比较两份 spec 快照，按对象 key / 数组身份键（id/name/key/label）对齐，
// 返回 [{path, op: add|remove|set, before?, after?}]；值预览截断到 maxValue 字符。
nlohmann::json diffJson(const nlohmann::json& before, const nlohmann::json& after,
                        size_t maxValue = 300);

// 根据 diff 生成面向用户的中文摘要标题。
std::string autoTitle(const nlohmann::json& diff);

} // namespace pluginide
