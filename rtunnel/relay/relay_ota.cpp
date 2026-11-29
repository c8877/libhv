#include "relay_ota.hpp"

#include "cpputil/json.hpp"

#include <ctime>

bool OtaTracker::begin(const char* devid, const std::string& version, uint32_t& tid, std::string& err) {
    if (devid == nullptr || !devid[0]) {
        err = "device offline";
        return false;
    }
    for (auto& kv : applies_) {
        if (kv.second.devid == devid && !kv.second.done) {
            err = "ota already running";
            return false;
        }
    }
    if (applies_.size() > 512) {
        for (auto i = applies_.begin(); i != applies_.end(); ) {
            if (i->second.done) i = applies_.erase(i);
            else ++i;
        }
    }
    tid = ++seq_;
    OtaApply st;
    st.devid = devid;
    st.version = version;
    st.ts = (uint64_t)time(NULL) * 1000;
    applies_[tid] = st;
    return true;
}

void OtaTracker::ack(uint32_t tid, const std::string& json) {
    auto it = applies_.find(tid);
    if (it == applies_.end()) return;
    OtaApply& s = it->second;
    auto j = nlohmann::json::parse(json, nullptr, false);
    if (j.is_discarded()) {
        s.done = 1;
        s.ok = 0;
        s.error = "bad ack";
        return;
    }
    s.phase = j.value("phase", s.phase);
    if (!j.value("ok", false)) {
        s.done = 1;
        s.ok = 0;
        s.error = j.value("error", std::string("install failed"));
        return;
    }
    if (s.phase == "installed") {
        s.done = 1;
        s.ok = 1;
    }
    s.ts = (uint64_t)time(NULL) * 1000;
}

void OtaTracker::failDevice(const char* devid, const std::string& err) {
    if (devid == nullptr) return;
    for (auto& kv : applies_) {
        OtaApply& s = kv.second;
        if (s.devid == devid && !s.done) {
            s.done = 1;
            s.ok = 0;
            s.error = err;
        }
    }
}

std::string OtaTracker::cancel(uint32_t tid) {
    auto it = applies_.find(tid);
    if (it == applies_.end() || it->second.done) return std::string();
    it->second.done = 1;
    it->second.ok = 0;
    it->second.error = "canceled";
    return it->second.devid;
}

std::string OtaTracker::progress(uint32_t tid) const {
    nlohmann::json j;
    auto it = applies_.find(tid);
    if (it == applies_.end()) {
        j["found"] = false;
        return j.dump();
    }
    auto& s = it->second;
    j["found"] = true;
    j["done"] = s.done != 0;
    j["ok"] = s.ok != 0;
    j["phase"] = s.phase;
    if (!s.error.empty()) j["error"] = s.error;
    return j.dump();
}
