// 原始 Cookie 请求头的按名取值：只依赖标准字符串，便于单测与复用。
#pragma once

#include <string>

// 多个 Cookie 用 ';' 分隔，取第一个名字匹配项的值；名字两侧空白忽略，值的首尾空白去掉。
// 与 libhv HttpMessage::GetCookie 同语义，用于请求对象里 cookies 列表为空时兜底。
inline std::string adminCookieFromHeader(const std::string& header, const std::string& key) {
    if (header.empty() || key.empty()) return std::string();
    auto trim = [](const std::string& s) {
        size_t a = 0;
        while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
        size_t b = s.size();
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
        return s.substr(a, b - a);
    };
    size_t pos = 0;
    while (pos < header.size()) {
        size_t semi = header.find(';', pos);
        std::string item = header.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
        size_t eq = item.find('=');
        if (eq != std::string::npos) {
            std::string k = trim(item.substr(0, eq));
            if (k == key) return trim(item.substr(eq + 1));
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    return std::string();
}
