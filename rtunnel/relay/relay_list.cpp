#include "relay_list.hpp"

#include "common/endpoint.hpp"
#include "common/logging.hpp"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

using nlohmann::json;

namespace {

// 内容哈希当版本号：relay 重启后同一份列表的 rev 不变，agent 侧无需比较大小。
uint32_t relayListHash(const std::string& servers, bool allow_leave) {
    uint32_t h = 2166136261u;
    for (unsigned char c : servers) {
        h ^= c;
        h *= 16777619u;
    }
    h ^= allow_leave ? 1u : 0u;
    h *= 16777619u;
    return h;
}

} // namespace

bool RelayList::set(const std::string& spec, bool allow_leave, std::string& err) {
    err.clear();
    std::vector<TunnelEndpoint> eps;
    std::string trimmed = hv::trim(spec);

    if (!trimmed.empty() && !tunnel_parse_endpoints(trimmed, 8443, eps, err)) return false;
    std::string canon = tunnel_format_endpoints(eps);

    bool changed = (canon != servers_) || (allow_leave != allow_leave_);
    if (!changed) return true;

    servers_ = canon;
    allow_leave_ = allow_leave;
    acks_.clear();
    if (canon.empty()) {
        json_.clear();
        rev_ = 0;
        logf_("[relay] relay list disabled");
        return true;
    }
    rev_ = relayListHash(canon, allow_leave);
    json j;
    j["servers"] = canon;
    j["rev"] = rev_;
    j["allow_leave"] = allow_leave;
    json_ = j.dump();
    logf_("[relay] relay list set: %s (rev=%u leave=%d)", canon.c_str(), rev_, allow_leave ? 1 : 0);
    return true;
}

void RelayList::ack(const std::string& devid, const std::string& json_str, uint64_t ts) {
    Ack a;
    a.json = json_str;
    a.ts = ts;
    acks_[devid] = a;
}

void RelayList::forget(const std::string& devid) {
    acks_.erase(devid);
}

const RelayList::Ack* RelayList::ackOf(const std::string& devid) const {
    auto it = acks_.find(devid);
    return it == acks_.end() ? nullptr : &it->second;
}

std::string RelayList::acksJson() const {
    json out = json::object();
    for (auto& kv : acks_) {
        auto j = json::parse(kv.second.json, nullptr, false);
        if (j.is_discarded() || !j.is_object()) continue;
        j["ts"] = kv.second.ts;
        out[kv.first] = j;
    }
    return out.dump();
}

std::string RelayList::status(const std::vector<std::string>& online_devids) const {
    json j;
    j["servers"] = servers_;
    j["allow_leave"] = allow_leave_;
    j["rev"] = rev_;
    j["configured"] = enabled();
    json arr = json::array();
    for (const auto& devid : online_devids) {
        json a = json::object();
        a["devid"] = devid;
        const Ack* ack = ackOf(devid);
        if (ack == nullptr) {
            a["pending"] = true;
        } else {
            auto aj = json::parse(ack->json, nullptr, false);
            if (!aj.is_discarded() && aj.is_object()) {
                a = aj;
                a["devid"] = devid;
            } else {
                a["raw"] = ack->json;
            }
            a["ts"] = ack->ts;
        }
        arr.push_back(a);
    }
    j["agents"] = arr;
    return j.dump();
}
