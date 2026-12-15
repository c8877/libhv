// URL 百分号编码/解码：HTTP 查询串与仓库路径用。
// header-only（零依赖），client、relay 后端与插件共用。
#pragma once

#include <cctype>
#include <string>

namespace rturl {

// 只保留 unreserved（A-Z a-z 0-9 - _ . ~）与 extra_safe 里的字符，其余 %XX。
inline std::string encode(const std::string& in, const char* extra_safe = "") {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(in.size());
    for (unsigned char c : in) {
        bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (!safe && extra_safe) {
            for (const char* p = extra_safe; *p; ++p) {
                if ((unsigned char)*p == c) { safe = true; break; }
            }
        }
        if (safe) {
            out.push_back((char)c);
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0f]);
        }
    }
    return out;
}

// 只解 %XX；非法或截断的 % 序列按原字符保留（'+' 不当空格）
inline std::string decode(const std::string& in) {
    auto hx = [](char c) {
        return (c <= '9') ? (c - '0') : (tolower((unsigned char)c) - 'a' + 10);
    };
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size() &&
            isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            out.push_back((char)((hx(in[i + 1]) << 4) | hx(in[i + 2])));
            i += 2;
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

}  // namespace rturl
