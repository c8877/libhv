// 单引号 shell 转义：拼远端/本地命令行时防止参数注入。
// header-only（零依赖），relay 后端与局域网插件都能用。
#pragma once

#include <cctype>
#include <string>

namespace rtshell {

// 总是加单引号：'a'"'"'b' 形式转义内部单引号
inline std::string quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

// nmap argv 这类已知安全参数：只含字母数字与 -_. / : , @ = * 时原样返回，否则加引号
inline std::string quoteIfNeeded(const std::string& s) {
    if (s.empty()) return "''";
    bool plain = true;
    for (unsigned char c : s) {
        if (!isalnum(c) && c != '-' && c != '_' && c != '.' && c != '/' &&
            c != ':' && c != ',' && c != '@' && c != '=' && c != '*') {
            plain = false;
            break;
        }
    }
    return plain ? s : quote(s);
}

}  // namespace rtshell
