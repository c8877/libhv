// 部署包文件名解析（relay / agent / client 共用）。
//
// 现行规范：
//   rtunnel-<component>[-<variant>]-<arch>-<build>[-dynamic]-<version>.tar.gz
//   component: relay / agent / client；variant: agent 的 lite/web（缺省按 web）
//   build: debug / release；链接类型 static 为默认（不写标记），dynamic 写 -dynamic。
//
// 兼容历史包名：
//   rtunnel-relay-<version>-<arch>.tar.gz
//   rtunnel-client-<version>-<arch>.tar.gz
//   rtunnel-agent-<variant>-<version>-<arch>.tar.gz
// 历史包一律视为 release / static。
#pragma once

#include <cctype>
#include <string>
#include <vector>

namespace rtpkgname {

struct Parsed {
    std::string component;
    std::string variant;
    std::string version;
    std::string arch;
    std::string build_type = "release";
    std::string link_type = "static";
    bool legacy = false;
};

inline bool isBuildType(const std::string& s) {
    return s == "debug" || s == "release";
}

inline bool versionLike(const std::string& s) {
    if (s.empty() || s.size() > 48) return false;
    if (!isdigit((unsigned char)s[0])) return false;  // 版本以数字开头，避免和 arch 混淆
    for (char c : s) {
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '+' || c == '-')) return false;
    }
    return true;
}

inline bool archLike(const std::string& s) {
    if (s.empty() || s.size() > 24) return false;
    if (!isalpha((unsigned char)s[0])) return false;
    for (char c : s) {
        if (!(isalnum((unsigned char)c) || c == '_')) return false;
    }
    return true;
}

inline bool parsePkgName(const std::string& name, Parsed& p) {
    const std::string suffix = ".tar.gz";
    if (name.size() <= suffix.size() ||
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
        return false;
    std::string stem = name.substr(0, name.size() - suffix.size());
    if (stem.compare(0, 8, "rtunnel-") != 0) return false;
    std::vector<std::string> toks;
    size_t pos = 0;
    while (pos <= stem.size()) {
        size_t dash = stem.find('-', pos);
        toks.push_back(stem.substr(pos, (dash == std::string::npos ? stem.size() : dash) - pos));
        if (dash == std::string::npos) break;
        pos = dash + 1;
    }
    if (toks.size() < 4 || toks[0] != "rtunnel") return false;
    Parsed r;
    r.component = toks[1];
    if (r.component != "relay" && r.component != "agent" && r.component != "client") return false;
    std::vector<std::string> rest(toks.begin() + 2, toks.end());

    if (r.component == "agent") {
        if (!rest.empty() && (rest[0] == "lite" || rest[0] == "web")) {
            r.variant = rest[0];
            rest.erase(rest.begin());
        } else {
            r.variant = "web";  // 规范里 agent 未写 variant 时默认 web
        }
        if (rest.size() == 2 && versionLike(rest[0]) && archLike(rest[1])) {  // legacy: <ver>-<arch>
            r.version = rest[0];
            r.arch = rest[1];
            r.legacy = true;
        } else if (rest.size() == 3 && archLike(rest[0]) && isBuildType(rest[1]) && versionLike(rest[2])) {
            r.arch = rest[0];
            r.build_type = rest[1];
            r.version = rest[2];
        } else if (rest.size() == 4 && archLike(rest[0]) && isBuildType(rest[1]) && rest[2] == "dynamic" && versionLike(rest[3])) {
            r.arch = rest[0];
            r.build_type = rest[1];
            r.link_type = "dynamic";
            r.version = rest[3];
        } else {
            return false;
        }
    } else {
        if (rest.size() == 2 && versionLike(rest[0]) && archLike(rest[1])) {  // legacy: <ver>-<arch>
            r.version = rest[0];
            r.arch = rest[1];
            r.legacy = true;
        } else if (rest.size() == 3 && archLike(rest[0]) && isBuildType(rest[1]) && versionLike(rest[2])) {
            r.arch = rest[0];
            r.build_type = rest[1];
            r.version = rest[2];
        } else if (rest.size() == 4 && archLike(rest[0]) && isBuildType(rest[1]) && rest[2] == "dynamic" && versionLike(rest[3])) {
            r.arch = rest[0];
            r.build_type = rest[1];
            r.link_type = "dynamic";
            r.version = rest[3];
        } else {
            return false;
        }
    }
    if (!versionLike(r.version) || !archLike(r.arch)) return false;
    p = r;
    return true;
}

// release 优先于 debug，static 优先于 dynamic（自动选包时用）
inline int pkgPreference(const std::string& build_type, const std::string& link_type) {
    int score = 0;
    if (build_type == "release") score += 2;
    if (link_type == "static") score += 1;
    return score;
}

}  // namespace rtpkgname
