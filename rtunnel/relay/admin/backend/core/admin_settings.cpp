#include "core/admin_settings.hpp"
#include "core/admin_db.hpp"

#include <cstdlib>

void AdminSettings::load(AdminDb& db, const std::map<std::string, std::string>& defaults) {
    std::map<std::string, std::string> dbv;
    db.getSettings(dbv);
    std::lock_guard<std::mutex> lk(mu_);
    map_.clear();
    for (const auto& kv : defaults) {
        auto it = dbv.find(kv.first);
        map_[kv.first] = (it != dbv.end()) ? it->second : kv.second;
    }
}

bool AdminSettings::set(AdminDb& db, const std::string& key, const std::string& val,
                        const std::string& by) {
    if (!db.setSetting(key, val, by)) return false;
    std::lock_guard<std::mutex> lk(mu_);
    map_[key] = val;
    return true;
}

int AdminSettings::intOf(const std::string& key, int def) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(key);
    if (it == map_.end()) return def;
    return atoi(it->second.c_str());
}

std::string AdminSettings::strOf(const std::string& key, const std::string& def) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(key);
    if (it == map_.end()) return def;
    return it->second;
}

std::map<std::string, std::string> AdminSettings::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return map_;
}
