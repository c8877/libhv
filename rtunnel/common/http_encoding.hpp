#pragma once
#include <cstdlib>
#include <cstring>
#include <string>

// Accept-Encoding 协商（RFC 9110 §12.5.3）：relay / agent / client 三处静态页共用。
//
// 只回答「能不能用 want 这种编码」，不做 q 值排序：候选只有 gzip/br，且总是优先
// 更小的那个，按 q 排序没有收益。但必须尊重 q=0（显式拒绝），并且显式项优先于 `*`：
//
//   "gzip"          -> true
//   "gzip;q=0"      -> false
//   "br, gzip;q=0"  -> false（gzip 被显式拒绝，不能因为 br 也在就当成能压）
//   "*"             -> true
//   "*, gzip;q=0"   -> false（显式项赢了通配符）
//   "identity"      -> false
inline bool hvAcceptsEncoding(const std::string& ae, const char* want) {
    int explicit_q = -1;  // -1 未出现；0 拒绝；1 接受
    int star_q = -1;
    size_t pos = 0;
    while (pos <= ae.size()) {
        size_t comma = ae.find(',', pos);
        std::string item =
            ae.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        size_t b = item.find_first_not_of(" \t");
        size_t e = item.find_last_not_of(" \t");
        if (b != std::string::npos) {
            item = item.substr(b, e - b + 1);
            size_t semi = item.find(';');
            std::string token = item.substr(0, semi);
            for (auto& ch : token) ch = (char)tolower((unsigned char)ch);
            int q = 1;
            if (semi != std::string::npos) {
                size_t qp = item.find("q=", semi);
                if (qp != std::string::npos) q = atof(item.c_str() + qp + 2) > 0 ? 1 : 0;
            }
            if (token == want) explicit_q = q;
            else if (token == "*") star_q = q;
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    if (explicit_q >= 0) return explicit_q > 0;
    if (star_q >= 0) return star_q > 0;
    return false;
}
