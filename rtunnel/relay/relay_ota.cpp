#include "relay_ota.hpp"

#include "cpputil/json.hpp"
#include "common/logging.hpp"

#include <ctime>

bool OtaTracker::begin(const char* devid, const std::string& version, uint32_t& tid, std::string& err) {
    if (devid == nullptr || !devid[0]) {
        err = "device offline";
        return false;
    }
    uint64_t nowms = (uint64_t)time(NULL) * 1000;
    for (auto& kv : applies_) {
        if (kv.second.devid != devid || kv.second.done) continue;
        // 5 分钟没有任何进展说明这次 apply 已无对应连接（重连/丢帧），
        // 不能让一次残留把后续重试永久卡在「ota already running」。
        if (nowms - kv.second.ts < 300000) {
            err = "ota already running";
            logf_("[ota] begin rejected devid=%s: pending tid version=%s age=%llums",
                  devid, kv.second.version.c_str(), (unsigned long long)(nowms - kv.second.ts));
            return false;
        }
        kv.second.done = 1;
        kv.second.error = "superseded";
    }
    if (applies_.size() > 512) {
        for (auto i = applies_.begin(); i != applies_.end(); ) {
            if (i->second.done) i = applies_.erase(i);
            else ++i;
        }
    }
    tid = ++seq_;
    logf_("[ota] begin devid=%s version=%s tid=%u", devid, version.c_str(), tid);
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
    logf_("[ota] ack tid=%u devid=%s json=%s", tid, s.devid.c_str(), json.c_str());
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
            logf_("[ota] failDevice devid=%s tid-open version=%s err=%s", devid, s.version.c_str(), err.c_str());
            s.done = 1;
            s.ok = 0;
            s.error = err;
        }
    }
}

bool OtaTracker::resolveInstalled(const char* devid, const std::string& version) {
    if (devid == nullptr || version.empty()) return false;
    bool hit = false;
    for (auto& kv : applies_) {
        OtaApply& s = kv.second;
        if (s.devid != devid || s.done || s.version != version) continue;
        s.done = 1;
        s.ok = 1;
        s.phase = "installed";
        s.error.clear();
        hit = true;
    }
    return hit;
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
