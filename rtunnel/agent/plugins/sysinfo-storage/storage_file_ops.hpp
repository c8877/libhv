#pragma once
// 存储插件的文件管理 op：浏览、stat、按 txt/hex/tail 读取、创建、递归删除、移动。
// 只依赖 POSIX 与 nlohmann json，不链接 libhv；插件以 rtunnel 账号运行，
// 权限不足由系统返回 EACCES，页面把它翻译成可读错误。

#include "cpputil/json.hpp"

#include <string>

namespace rtstorage {


nlohmann::json fileList(const nlohmann::json& p);
nlohmann::json fileStat(const nlohmann::json& p);
nlohmann::json fileRead(const nlohmann::json& p);
nlohmann::json fileMkdir(const nlohmann::json& p);
nlohmann::json fileCreate(const nlohmann::json& p);
nlohmann::json fileDelete(const nlohmann::json& p);
nlohmann::json fileMove(const nlohmann::json& p);
nlohmann::json fileUsage(const nlohmann::json& p);

} // namespace rtstorage
