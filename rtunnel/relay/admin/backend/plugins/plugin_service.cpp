#include "plugins/plugin_service.hpp"
#include "core/api_reply.hpp"
#include "hv/base64.h"

#include "cpputil/json.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <set>

using nlohmann::json;

namespace pluginsvc {

bool imageMeta(const std::string& body, const std::string& mime, int& width, int& height) {
    width = height = 0;
    if (mime == "image/png") {
        if (body.size() < 33 || body.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) != 0) return false;
        auto be32 = [&](size_t p) { return (int)((unsigned int)(unsigned char)body[p] << 24 | (unsigned char)body[p + 1] << 16 |
                                                   (unsigned char)body[p + 2] << 8 | (unsigned char)body[p + 3]); };
        size_t p = 8; bool have_ihdr = false, have_iend = false;
        while (p + 12 <= body.size()) {
            const size_t len = (size_t)(unsigned int)be32(p);
            if (len > body.size() - p - 12) return false;
            const size_t data = p + 8;
            const std::string type = body.substr(p + 4, 4);
            if (!have_ihdr) {
                if (type != "IHDR" || len != 13) return false;
                width = be32(data); height = be32(data + 4);
                have_ihdr = true;
            }
            if (type == "IEND") {
                if (len != 0) return false;
                have_iend = true;
                break;
            }
            p += 12 + len;
        }
        if (!have_ihdr || !have_iend) return false;
    } else if (mime == "image/webp") {
        if (body.size() < 20 || body.compare(0, 4, "RIFF", 4) != 0 || body.compare(8, 4, "WEBP", 4) != 0) return false;
        const unsigned int riff_size = (unsigned int)(unsigned char)body[4] | ((unsigned int)(unsigned char)body[5] << 8) |
                                       ((unsigned int)(unsigned char)body[6] << 16) | ((unsigned int)(unsigned char)body[7] << 24);
        if (riff_size < 8 || (size_t)riff_size + 8 > body.size()) return false;
        const std::string chunk = body.substr(12, 4);
        const unsigned int chunk_size = (unsigned int)(unsigned char)body[16] | ((unsigned int)(unsigned char)body[17] << 8) |
                                       ((unsigned int)(unsigned char)body[18] << 16) | ((unsigned int)(unsigned char)body[19] << 24);
        if ((size_t)chunk_size > body.size() - 20) return false;
        if (chunk == "VP8X") {
            if (chunk_size < 10) return false;
            width = 1 + (unsigned char)body[24] + ((unsigned char)body[25] << 8) + ((unsigned char)body[26] << 16);
            height = 1 + (unsigned char)body[27] + ((unsigned char)body[28] << 8) + ((unsigned char)body[29] << 16);
        } else if (chunk == "VP8 " ) {
            if (chunk_size < 10 || (unsigned char)body[23] != 0x9d || (unsigned char)body[24] != 0x01 || (unsigned char)body[25] != 0x2a) return false;
            width = ((unsigned char)body[26] | ((unsigned char)body[27] << 8)) & 0x3fff;
            height = ((unsigned char)body[28] | ((unsigned char)body[29] << 8)) & 0x3fff;
        } else if (chunk == "VP8L") {
            if (chunk_size < 5 || (unsigned char)body[20] != 0x2f) return false;
            width = 1 + ((unsigned char)body[21] | (((unsigned char)body[22] & 0x3f) << 8));
            height = 1 + ((((unsigned char)body[22] >> 6) | ((unsigned char)body[23] << 2) | (((unsigned char)body[24] & 0x0f) << 10)));
        } else return false;
    } else if (mime == "image/jpeg") {
        if (body.size() < 4 || (unsigned char)body[0] != 0xff || (unsigned char)body[1] != 0xd8) return false;
        size_t p = 2; bool have_sof = false, have_eoi = false;
        while (p + 4 < body.size()) {
            if ((unsigned char)body[p++] != 0xff) continue;
            while (p < body.size() && (unsigned char)body[p] == 0xff) ++p;
            if (p >= body.size()) break;
            unsigned char marker = (unsigned char)body[p++];
            if (marker == 0xd8 || marker == 0xd9 || (marker >= 0xd0 && marker <= 0xd7)) continue;
            if (p + 2 > body.size()) break;
            int len = ((unsigned char)body[p] << 8) | (unsigned char)body[p + 1];
            if (len < 2 || p + len > body.size()) break;
            const bool sof = (marker >= 0xc0 && marker <= 0xc3) || (marker >= 0xc5 && marker <= 0xc7) ||
                             (marker >= 0xc9 && marker <= 0xcb) || (marker >= 0xcd && marker <= 0xcf);
            if (sof && len >= 7) {
                height = ((unsigned char)body[p + 3] << 8) | (unsigned char)body[p + 4];
                width = ((unsigned char)body[p + 5] << 8) | (unsigned char)body[p + 6];
                have_sof = true;
                break;
            }
            p += len;
        }
        if (body.size() < 2 || (unsigned char)body[body.size() - 2] != 0xff || (unsigned char)body[body.size() - 1] != 0xd9) return false;
        have_eoi = true;
        if (!have_sof || !have_eoi) return false;
    } else return false;
    return width > 0 && height > 0 && width <= 12000 && height <= 12000;
}

bool validReviewAnnotations(const json& annotations) {
    if (!annotations.is_array() || annotations.size() > 16) return false;
    for (const auto& box : annotations) {
        if (!box.is_object() || (box.contains("shape_type") && box["shape_type"] != "rect") ||
            (box.contains("color") && box["color"] != "#ff0000") ||
            (box.contains("label") && (!box["label"].is_string() || box["label"].get_ref<const std::string&>().size() > 120))) return false;
        for (const auto* key : {"x", "y", "width", "height"})
            if (!box.contains(key) || !box[key].is_number()) return false;
        const double x = box["x"], y = box["y"], w = box["width"], h = box["height"];
        if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > 1.000001 || y + h > 1.000001) return false;
    }
    return true;
}

void appendVisionImage(json& parts, size_t number, const json& evidence, const AdminDb::ReviewImage& image) {
    parts.push_back(json{{"type", "text"}, {"text", json{{"image_number", number}, {"red_rectangle_evidence", evidence}}.dump()}});
    const std::string data_url = "data:" + image.mime + ";base64," +
        hv::Base64Encode(reinterpret_cast<const unsigned char*>(image.bytes.data()), (unsigned int)image.bytes.size());
    parts.push_back(json{{"type", "image_url"}, {"image_url", json{{"url", data_url}}}});
}

namespace {

std::string dayOffset(int offset_days) {
    time_t t = time(nullptr) + (time_t)offset_days * 86400;
    struct tm tmv {};
    gmtime_r(&t, &tmv);
    char buf[16];
    strftime(buf, sizeof buf, "%Y-%m-%d", &tmv);
    return buf;
}

std::string jstr(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    if (it == j.end() || !it->is_string()) return def;
    return it->get<std::string>();
}

long long jint(const json& j, const char* k, long long def = 0) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    if (it == j.end()) return def;
    if (it->is_number_integer()) return it->get<long long>();
    if (it->is_number()) return (long long)it->get<double>();
    return def;
}

double jnum(const json& j, const char* k, double def = 0.0) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    if (it == j.end()) return def;
    if (it->is_number()) return it->get<double>();
    return def;
}

bool jbool(const json& j, const char* k, bool def = false) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    if (it == j.end()) return def;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number()) return it->get<double>() != 0;
    return def;
}

bool loadRaw(const AdminDeps& d, Catalog& c, std::string& err) {
    std::string snap, tax;
    if (!d.db->pluginPlatformSnapshot(snap)) {
        err = "查询插件档案失败";
        return false;
    }
    if (!d.db->pluginTaxonomyJson(tax)) {
        err = "查询插件字典失败";
        return false;
    }
    json s = json::parse(snap, nullptr, false);
    if (!s.is_object()) s = json::object();
    json t = json::parse(tax, nullptr, false);
    if (!t.is_object()) t = json::object();
    c.taxonomy = t;
    for (auto& dv : s.value("developers", json::array())) {
        if (!dv.is_object()) continue;
        c.dev_by_id[std::to_string(jint(dv, "id"))] = dv;
        c.dev_by_key[jstr(dv, "devkey")] = dv;
    }
    for (auto& p : s.value("profiles", json::array())) {
        if (!p.is_object()) continue;
        c.profiles[pluginKey(jstr(p, "kind"), jstr(p, "plugin_id"))] = p;
    }
    for (auto& v : s.value("versions", json::array())) {
        if (!v.is_object()) continue;
        std::string k = pluginKey(jstr(v, "kind"), jstr(v, "plugin_id"));
        c.versions[k].push_back(v);
        c.version_by_key[versionKey(jstr(v, "kind"), jstr(v, "plugin_id"), jstr(v, "version"),
                                    jstr(v, "arch"))] = v;
    }
    for (auto& st : s.value("stats", json::array())) {
        if (!st.is_object()) continue;
        c.stats[pluginKey(jstr(st, "kind"), jstr(st, "plugin_id"))] = st;
    }
    // 指标时间窗（UTC 自然日，含今天）：7d=[today-6,today]，30d=[today-29,today]，
    // 前 7 日=[today-13,today-7]
    const std::string today = dayOffset(0);
    const std::string d7_start = dayOffset(-6);
    const std::string d30_start = dayOffset(-29);
    const std::string prev_start = dayOffset(-13);
    const std::string prev_end = dayOffset(-7);
    for (auto& m : s.value("metrics", json::array())) {
        if (!m.is_object()) continue;
        std::string day = jstr(m, "day");
        std::string k = pluginKey(jstr(m, "kind"), jstr(m, "plugin_id"));
        Win& w = c.windows[k];
        long long inst = jint(m, "installs"), down = jint(m, "downloads");
        if (day >= d7_start && day <= today) {
            w.installs_7d += inst;
            w.downloads_7d += down;
        }
        if (day >= d30_start && day <= today) {
            w.installs_30d += inst;
            w.downloads_30d += down;
        }
        if (day >= prev_start && day <= prev_end) {
            w.installs_prev7d += inst;
            w.downloads_prev7d += down;
        }
    }
    // 人工推荐位：只收当前时间窗内（过期/未开始忽略）
    long long now = AdminDb::nowMs();
    for (auto& r : s.value("recommendations", json::array())) {
        if (!r.is_object()) continue;
        long long st = jint(r, "start_ms"), en = jint(r, "end_ms");
        if (st > now) continue;
        if (en > 0 && en < now) continue;
        c.recommendations[pluginKey(jstr(r, "kind"), jstr(r, "plugin_id"))].push_back(r);
    }
    return true;
}

std::string lower(const std::string& s) {
    std::string o = s;
    for (auto& ch : o) ch = (char)std::tolower((unsigned char)ch);
    return o;
}

} // namespace

std::string pluginKey(const std::string& kind, const std::string& id) { return kind + "/" + id; }

std::string versionKey(const std::string& kind, const std::string& id, const std::string& version,
                       const std::string& arch) {
    return kind + "/" + id + "/" + version + "/" + arch;
}

std::string utcDayOffset(int offset_days) { return dayOffset(offset_days); }

bool loadCatalog(const AdminDeps& d, Catalog& c, std::string& err) {
    c = Catalog();
    std::vector<pluginrepo::Pkg> pkgs;
    if (!d.cfg->file_dir.empty()) {
        std::string lerr;
        if (!pluginrepo::list(d.cfg->file_dir, pkgs, lerr)) {
            err = lerr.empty() ? "扫描插件仓库失败" : lerr;
            return false;
        }
    }
    if (!loadRaw(d, c, err)) return false;
    bool changed = false;
    for (auto& p : pkgs) {
        std::string vk = versionKey(p.kind, p.id, p.version, p.arch);
        std::string mjs = p.meta.is_object() ? p.meta.dump() : std::string();
        if (d.db->pluginVersionBackfill(p.kind, p.id, p.version, p.arch, p.name, p.description,
                                        p.changelog, p.mtime_ms, p.size, mjs))
            changed = true;
    }
    if (changed) {
        c = Catalog();
        if (!loadRaw(d, c, err)) return false;
    }
    for (auto& p : pkgs) {
        std::string vk = versionKey(p.kind, p.id, p.version, p.arch);
        c.repo_has[vk] = true;
        c.repo_doc[vk] = !p.doc_rel.empty();
        c.repo_pkg[vk] = !p.pkg_rel.empty();
        c.repo_pkgs[vk] = p;
    }
    return true;
}

const json* findProfile(const Catalog& c, const std::string& kind, const std::string& id) {
    auto it = c.profiles.find(pluginKey(kind, id));
    return it == c.profiles.end() ? nullptr : &it->second;
}

const json* findDev(const Catalog& c, long long dev_id) {
    auto it = c.dev_by_id.find(std::to_string(dev_id));
    return it == c.dev_by_id.end() ? nullptr : &it->second;
}

std::string devkeyOfProfile(const Catalog& c, const json& profile) {
    const json* dev = findDev(c, jint(profile, "developer_id"));
    return dev ? jstr(*dev, "devkey") : std::string();
}

std::string profileText(const Catalog& c, const std::string& kind, const std::string& id,
                        const char* key, const std::string& def) {
    auto pit = c.profiles.find(pluginKey(kind, id));
    if (pit == c.profiles.end()) return def;
    std::string latest = jstr(pit->second, "latest_version");
    auto vit = c.versions.find(pluginKey(kind, id));
    if (vit == c.versions.end()) return def;
    const json* fallback = nullptr;
    const json* best = nullptr;
    std::string best_ver;
    for (auto& v : vit->second) {
        if (!v.contains("meta") || !v["meta"].is_object()) continue;
        std::string ver = jstr(v, "version");
        if (ver == latest) {
            if (!v["meta"].contains(key)) continue;
            best = &v;
            break;
        }
        if (!best_ver.empty() && pluginplatform::compareSemver(ver, best_ver) <= 0) continue;
        if (pluginplatform::compareSemver(ver, "") > 0) {
            best_ver = ver;
            fallback = &v;
        }
    }
    const json* pick = best ? best : fallback;
    if (!pick) return def;
    const json& m = (*pick)["meta"];
    if (!m.contains(key)) return def;
    if (m[key].is_string()) return m[key].get<std::string>();
    return def;
}

pluginplatform::RankWeights loadRankWeights(const AdminDeps& d) {
    pluginplatform::RankWeights w;
    std::string s = d.settings ? d.settings->strOf("plugin_rank_weights", "") : std::string();
    if (!s.empty()) {
        json j = json::parse(s, nullptr, false);
        std::string err;
        if (j.is_object()) pluginplatform::parseRankWeights(j, w, err);
    }
    return w;
}

std::map<std::string, std::string> loadFallbackDims(const AdminDeps& d) {
    std::map<std::string, std::string> out = {
        {"featured", "hot"}, {"banner", "hot"}, {"kind_top", "hot"}, {"category_top", "hot"}};
    std::string s = d.settings ? d.settings->strOf("plugin_recommend_fallback", "") : std::string();
    if (!s.empty()) {
        json j = json::parse(s, nullptr, false);
        if (j.is_object()) {
            for (auto& kv : j.items()) {
                if (kv.key() == "limit_max") continue;
                if (kv.value().is_string() && !kv.value().get<std::string>().empty())
                    out[kv.key()] = kv.value().get<std::string>();
            }
        }
    }
    return out;
}

int fallbackLimitMax(const AdminDeps& d) {
    int lim = 20;
    std::string s = d.settings ? d.settings->strOf("plugin_recommend_fallback", "") : std::string();
    if (!s.empty()) {
        json j = json::parse(s, nullptr, false);
        if (j.is_object() && j.contains("limit_max") && j["limit_max"].is_number())
            lim = (int)j["limit_max"].get<double>();
    }
    if (lim < 1 || lim > 50) lim = 20;
    return lim;
}

std::string loadReviewMode(const AdminDeps& d) {
    std::string m = d.settings ? d.settings->strOf("plugin_review_mode", "always") : "always";
    return m == "trusted" ? m : "always";
}

bool saveSetting(const AdminDeps& d, const std::string& key, const std::string& val,
                 const std::string& by) {
    if (!d.settings || !d.db) return false;
    return d.settings->set(*d.db, key, val, by);
}

pluginplatform::PluginFeatures featuresOf(const Catalog& c, const std::string& kind,
                                          const std::string& id) {
    pluginplatform::PluginFeatures f;
    f.kind = kind;
    f.id = id;
    std::string key = pluginKey(kind, id);
    auto pit = c.profiles.find(key);
    if (pit != c.profiles.end()) {
        const json& p = pit->second;
        f.type = jstr(p, "type");
        f.category = jstr(p, "category");
        f.latest_version = jstr(p, "latest_version");
        f.state = jstr(p, "state");
        f.updated_ms = jint(p, "updated_ms");
        f.tags.clear();
        if (p.contains("tags") && p["tags"].is_array())
            for (auto& t : p["tags"])
                if (t.is_string()) f.tags.push_back(t.get<std::string>());
        if (p.contains("keywords") && p["keywords"].is_array())
            for (auto& t : p["keywords"])
                if (t.is_string()) f.tags.push_back(t.get<std::string>());
    }
    auto sit = c.stats.find(key);
    if (sit != c.stats.end()) {
        const json& s = sit->second;
        f.rating_sum = jint(s, "rating_sum");
        f.rating_count = jint(s, "rating_count");
        f.download_count = jint(s, "download_count");
        f.install_count = jint(s, "install_count");
        f.install_success_count = jint(s, "install_success_count");
        f.view_count = jint(s, "view_count");
    }
    auto wit = c.windows.find(key);
    if (wit != c.windows.end()) {
        f.installs_7d = wit->second.installs_7d;
        f.installs_30d = wit->second.installs_30d;
        f.downloads_7d = wit->second.downloads_7d;
        f.installs_prev7d = wit->second.installs_prev7d;
        f.downloads_prev7d = wit->second.downloads_prev7d;
    }
    long long pub = 0;
    auto vit = c.versions.find(key);
    if (vit != c.versions.end()) {
        for (auto& v : vit->second) {
            std::string st = jstr(v, "state", "published");
            if (st == "published" || st == "deprecated") {
                long long pms = jint(v, "published_ms");
                if (pms > pub) pub = pms;
            }
        }
    }
    f.published_ms = pub > 0 ? pub : f.updated_ms;
    return f;
}

std::vector<std::string> buildBadges(const Catalog& c, const std::string& kind, const std::string& id,
                                     const json& profile, long long now_ms) {
    (void)now_ms;
    std::vector<std::string> out;
    const json* dev = findDev(c, jint(profile, "developer_id"));
    if (dev) {
        if (jbool(*dev, "verified")) out.push_back("verified");
        if (jstr(*dev, "devkey") == "official") out.push_back("official");
    }
    auto rit = c.recommendations.find(pluginKey(kind, id));
    if (rit != c.recommendations.end()) {
        for (auto& r : rit->second)
            if (jstr(r, "slot") == "featured") {
                out.push_back("featured");
                break;
            }
    }
    return out;
}

json statsJson(const Catalog& c, const std::string& kind, const std::string& id,
               double hot_score) {
    std::string key = pluginKey(kind, id);
    json s = json::object();
    double rate = 0.0;
    auto it = c.stats.find(key);
    if (it != c.stats.end()) {
        const json& st = it->second;
        long long ic = jint(st, "install_count"), is = jint(st, "install_success_count");
        rate = ic > 0 ? (double)is / (double)ic : 0.0;
        return json{{"rating_avg", jnum(st, "rating_avg")},
                    {"rating_count", jint(st, "rating_count")},
                    {"review_count", jint(st, "review_count")},
                    {"download_count", jint(st, "download_count")},
                    {"install_count", ic},
                    {"install_success_count", is},
                    {"install_success_rate", rate},
                    {"view_count", jint(st, "view_count")},
                    {"hot_score", hot_score}};
    }
    return json{{"rating_avg", 0.0}, {"rating_count", 0}, {"review_count", 0},
                {"download_count", 0}, {"install_count", 0}, {"install_success_count", 0},
                {"install_success_rate", 0.0}, {"view_count", 0}, {"hot_score", hot_score}};
}

json versionsJson(const Catalog& c, const std::string& kind, const std::string& id,
                  bool include_all_versions, const std::string& state_filter) {
    json arr = json::array();
    auto vit = c.versions.find(pluginKey(kind, id));
    if (vit == c.versions.end()) return arr;
    std::vector<json> vs = vit->second;
    std::sort(vs.begin(), vs.end(), [](const json& a, const json& b) {
        int cmp = pluginplatform::compareSemver(jstr(a, "version"), jstr(b, "version"));
        if (cmp != 0) return cmp > 0;
        return jstr(a, "arch") < jstr(b, "arch");
    });
    for (auto& v : vs) {
        std::string st = jstr(v, "state", "published");
        if (!state_filter.empty() && st != state_filter) continue;
        if (!include_all_versions && st != "published" && st != "deprecated") continue;
        std::string vk = versionKey(kind, id, jstr(v, "version"), jstr(v, "arch"));
        json item;
        item["version"] = jstr(v, "version");
        item["arch"] = jstr(v, "arch");
        item["state"] = st;
        item["kind"] = kind;
        long long size = jint(v, "size");
        long long mtime = 0;
        std::string sha = jstr(v, "sha256");
        bool has_doc = c.repo_doc.count(vk) ? c.repo_doc.at(vk) : false;
        auto rit = c.repo_pkgs.find(vk);
        if (rit != c.repo_pkgs.end()) {
            if (size <= 0) size = rit->second.size;
            mtime = rit->second.mtime_ms;
            if (sha.empty()) sha = rit->second.sha256;
        }
        item["size"] = size;
        item["sha256"] = sha;
        item["mtime_ms"] = mtime;
        item["doc"] = has_doc;
        item["download"] = "/api/v1/plugins/" + kind + "/" + id + "/download?version=" +
                           jstr(v, "version") + "&arch=" + jstr(v, "arch");
        if (v.contains("changelog") && v["changelog"].is_string() &&
            !v["changelog"].get<std::string>().empty())
            item["changelog"] = v["changelog"];
        if (v.contains("signature") && v["signature"].is_string() &&
            !v["signature"].get<std::string>().empty())
            item["signature"] = v["signature"];
        arr.push_back(item);
    }
    return arr;
}

json buildItem(const Catalog& c, const std::string& kind, const std::string& id,
               double hot_score, bool include_versions, bool include_all_versions) {
    json item = json::object();
    item["kind"] = kind;
    item["id"] = id;
    auto pit = c.profiles.find(pluginKey(kind, id));
    json profile = pit == c.profiles.end() ? json::object() : pit->second;
    std::string name = profileText(c, kind, id, "name", id);
    std::string desc = profileText(c, kind, id, "description", "");
    item["name"] = name;
    item["description"] = desc;
    json tags = profile.contains("tags") && profile["tags"].is_array() ? profile["tags"] : json::array();
    json keywords = profile.contains("keywords") && profile["keywords"].is_array()
                        ? profile["keywords"]
                        : json::array();
    item["type"] = jstr(profile, "type");
    item["category"] = jstr(profile, "category");
    item["tags"] = tags;
    item["keywords"] = keywords;
    item["license"] = jstr(profile, "license");
    item["homepage"] = jstr(profile, "homepage");
    item["repository"] = jstr(profile, "repository");
    item["state"] = jstr(profile, "state", "published");
    item["latest_version"] = jstr(profile, "latest_version");
    item["updated_ms"] = jint(profile, "updated_ms");
    const json* dev = findDev(c, jint(profile, "developer_id"));
    if (dev) {
        item["publisher"] = json{{"devkey", jstr(*dev, "devkey")},
                                 {"name", jstr(*dev, "name")},
                                 {"verified", jbool(*dev, "verified")}};
    } else {
        item["publisher"] = json{{"devkey", ""}, {"name", ""}, {"verified", false}};
    }
    item["stats"] = statsJson(c, kind, id, hot_score);
    item["badges"] = buildBadges(c, kind, id, profile, AdminDb::nowMs());
    if (include_versions) item["versions"] = versionsJson(c, kind, id, include_all_versions);
    return item;
}

double hotScoreOf(const Catalog& c, const std::string& kind, const std::string& id,
                  const pluginplatform::RankWeights& w,
                  const std::vector<std::pair<std::string, std::string>>& candidates,
                  long long now_ms) {
    double max_i7 = 0, max_i30 = 0, max_d7 = 0;
    for (auto& pr : candidates) {
        auto f = featuresOf(c, pr.first, pr.second);
        if (f.installs_7d > max_i7) max_i7 = (double)f.installs_7d;
        if (f.installs_30d > max_i30) max_i30 = (double)f.installs_30d;
        if (f.downloads_7d > max_d7) max_d7 = (double)f.downloads_7d;
    }
    auto f = featuresOf(c, kind, id);
    return pluginplatform::hotScore(f, max_i7, max_i30, max_d7, w, now_ms);
}

bool ActorScope::inDev(long long dev_id) const {
    for (long long id : dev_ids)
        if (id == dev_id) return true;
    return false;
}

ActorScope actorScope(const AdminDeps& d) {
    ActorScope s;
    AdminActor a = currentActorSnapshot();
    s.user_id = a.id;
    s.username = a.username;
    s.role = a.role;
    s.super = hasPermIn(d, "plugin.write");
    s.reviewer = s.super || hasPermIn(d, "plugin.review");
    s.publisher = hasPermIn(d, "plugin.publish");
    s.developer_admin = hasPermIn(d, "plugin.developer");
    s.moderate = hasPermIn(d, "plugin.moderate");
    if (s.user_id > 0 && !s.super && !s.reviewer) {
        std::string out;
        if (d.db->pluginDevMembershipList(s.user_id, out)) {
            json arr = json::parse(out, nullptr, false);
            if (arr.is_array())
                for (auto& m : arr)
                    if (m.is_object() && m.contains("developer_id"))
                        s.dev_ids.push_back(m["developer_id"].get<long long>());
        }
    } else if (s.user_id > 0 && !s.super) {
        // 审核员也应知道是否属于某开发者（自审判断用）
        std::string out;
        if (d.db->pluginDevMembershipList(s.user_id, out)) {
            json arr = json::parse(out, nullptr, false);
            if (arr.is_array())
                for (auto& m : arr)
                    if (m.is_object() && m.contains("developer_id"))
                        s.dev_ids.push_back(m["developer_id"].get<long long>());
        }
    }
    return s;
}

bool profileVisiblePublic(const json& profile) {
    std::string st = jstr(profile, "state", "published");
    return st == "published" || st == "deprecated";
}

bool profileVisibleTo(const ActorScope& s, const json& profile) {
    if (s.super || s.reviewer) return true;
    if (s.inDev(jint(profile, "developer_id"))) return true;
    return profileVisiblePublic(profile);
}


void computeHotScores(std::vector<RankEntry>& v, const pluginplatform::RankWeights& w,
                      long long now_ms, std::vector<double>& out) {
    out.assign(v.size(), 0.0);
    double max_i7 = 0, max_i30 = 0, max_d7 = 0;
    for (auto& e : v) {
        if (e.f.installs_7d > max_i7) max_i7 = (double)e.f.installs_7d;
        if (e.f.installs_30d > max_i30) max_i30 = (double)e.f.installs_30d;
        if (e.f.downloads_7d > max_d7) max_d7 = (double)e.f.downloads_7d;
    }
    for (size_t i = 0; i < v.size(); ++i)
        out[i] = pluginplatform::hotScore(v[i].f, max_i7, max_i30, max_d7, w, now_ms);
}

void sortRankEntries(std::vector<RankEntry>& v, const std::string& dimension,
                     const pluginplatform::RankWeights& w, long long now_ms) {
    std::vector<double> hot;
    computeHotScores(v, w, now_ms, hot);
    std::vector<size_t> idx(v.size());
    for (size_t i = 0; i < idx.size(); ++i) idx[i] = i;
    auto pen = [&](size_t i) { return v[i].f.state == "deprecated" ? 0.5 : 1.0; };
    auto keyVal = [&](size_t i, const std::string& dim) -> double {
        const auto& e = v[i];
        if (dim == "hot") return hot[i];
        if (dim == "rating")
            return pluginplatform::bayesRating((double)e.f.rating_sum, (double)e.f.rating_count,
                                               w.bayes_c, w.bayes_m) * pen(i);
        if (dim == "downloads") return (double)e.w_downloads * pen(i);
        if (dim == "installs") return (double)e.w_installs * pen(i);
        if (dim == "trending") return pluginplatform::trendingScore(e.f) * pen(i);
        if (dim == "new") return (double)e.f.published_ms;
        if (dim == "updated") return (double)e.f.updated_ms;
        return 0.0;
    };
    std::string dim = dimension.empty() ? "hot" : dimension;
    std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
        double ka = keyVal(a, dim), kb = keyVal(b, dim);
        if (dim == "name") {
            if (v[a].id != v[b].id) return v[a].id < v[b].id;
        } else if (ka != kb) {
            return ka > kb;
        }
        if (dim == "rating" && v[a].f.rating_count != v[b].f.rating_count)
            return v[a].f.rating_count > v[b].f.rating_count;
        if (dim == "downloads" && v[a].f.download_count != v[b].f.download_count)
            return v[a].f.download_count > v[b].f.download_count;
        if (dim == "installs" && v[a].f.install_count != v[b].f.install_count)
            return v[a].f.install_count > v[b].f.install_count;
        if (v[a].kind != v[b].kind) return v[a].kind < v[b].kind;
        return v[a].id < v[b].id;
    });
    std::vector<RankEntry> out;
    out.reserve(v.size());
    for (size_t i : idx) out.push_back(std::move(v[i]));
    v.swap(out);
}

} // namespace pluginsvc
