// 事件队列：relay 线程里写（hloop 回调、帧处理），管理面 worker 通过 takeEvents
// 取走——和 takeUsageEvents 一样的模式，避免跨线程共享容器。
#include "relay_server.hpp"

#include "common/logging.hpp"
#include "cpputil/json.hpp"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <utility>
#include <vector>

using nlohmann::json;

namespace {
const size_t kEventMax = 1000;    // 管理面长期不在时兜底，丢最旧
}  // namespace

void RelayServer::pushEvent(const char* type, const std::string& extra_json) {
    json e;
    e["type"] = type;
    e["ts"] = (long long)time(NULL) * 1000;
    if (!extra_json.empty()) {
        json x = json::parse(extra_json, nullptr, false);
        if (!x.is_discarded() && x.is_object()) {
            for (auto it = x.begin(); it != x.end(); ++it) e[it.key()] = it.value();
        }
    }
    if (event_pending.size() >= kEventMax) {
        event_pending.erase(event_pending.begin());
        ++event_dropped;
    }
    event_pending.push_back(e.dump());
}

std::string RelayServer::takeEvents() {
    json arr = json::array();
    for (auto& line : event_pending) {
        json x = json::parse(line, nullptr, false);
        if (!x.is_discarded()) arr.push_back(std::move(x));
    }
    event_pending.clear();
    if (event_dropped > 0) {
        json d;
        d["dropped"] = (long long)event_dropped;
        event_dropped = 0;
        // 丢弃量单独一条，管理面据此记录告警计数器
        json e;
        e["type"] = "bus.dropped";
        e["ts"] = (long long)time(NULL) * 1000;
        e["count"] = d["dropped"];
        arr.push_back(e);
    }
    return arr.dump();
}

void RelayServer::setSecurityProfile(int profile) {
    if (profile < 0) profile = 0;
    if (profile > 3) profile = 3;
    int old = security_profile_.exchange(profile);
    if (old == profile) return;
    logf_("[relay] security profile %d -> %d", old, profile);
    if (profile >= 2 && !data_plane_tls) {
        logf_e_("[relay] security profile %d needs data-plane TLS (--tls-cert/--tls-key)", profile);
    }
    if (profile == 3 && !require_mtls) {
        logf_e_("[relay] security profile 3 needs --tls-ca for client certificates");
    }
}

// 离线快照保留策略：先按时间淘汰（超过一天没上报的设备，快照已无参考价值），
// 再按数量封顶（只留最近 4096 台）——这是给「打开设备页看最后一次状态」用的，
// 不是给全量历史上线设备留档，10 万台规模下必须封顶，否则内存只增不减。
void RelayServer::pruneSysinfoLast() {
    if (sysinfo_last.size() <= 1024) return;
    const uint64_t now = hloop_now_ms(loop);
    const uint64_t keep_ms = 24ULL * 3600 * 1000;
    for (auto it = sysinfo_last.begin(); it != sysinfo_last.end();) {
        if (now > it->second.ts && now - it->second.ts > keep_ms) it = sysinfo_last.erase(it);
        else ++it;
    }
    const size_t kLastMax = 4096;
    if (sysinfo_last.size() > kLastMax) {
        std::vector<std::pair<uint64_t, std::string>> order;
        order.reserve(sysinfo_last.size());
        for (const auto& kv : sysinfo_last) order.emplace_back(kv.second.ts, kv.first);
        std::sort(order.begin(), order.end(), [](const std::pair<uint64_t, std::string>& a,
                                                 const std::pair<uint64_t, std::string>& b) {
            return a.first > b.first;   // 新的在前
        });
        for (size_t i = kLastMax; i < order.size(); ++i) sysinfo_last.erase(order[i].second);
    }
}

// 设备下线：实时 sysinfo 只服务于在线连接（增量帧合并、详情页每秒刷新），
// 连接一断就没有读者了。留着只会随「历史上线过的设备数」无限增长。
// 离线仍要能查到的信息在 sysinfo_last（有上限）与 res_devices 表里。
void RelayServer::forgetLiveState(const char* devid) {
    if (devid == NULL || devid[0] == 0) return;
    // 断开前把「合并后的全量」留一份给离线页：在线时可能收到的是增量帧，
    // 若最后一条正好是增量，直接拿 sysinfo_last 会是残缺对象，离线页就看不到数据了。
    auto it = sysinfo_cache.find(devid);
    if (it != sysinfo_cache.end()) {
        SysinfoLast& sl = sysinfo_last[devid];
        if (sl.json.empty() || !sl.full || sl.ts <= it->second.ts) {
            sl.json = it->second.json;
            sl.full = true;
            sl.ts = it->second.ts;
        }
    }
    sysinfo_cache.erase(devid);
    device_metrics.erase(devid);
    device_meta.erase(devid);
    config_acks.erase(devid);        // 配置 ack 只在一次下发后等几秒，断线即废
    // 能力表同理：文件下发、OTA、端口/本地页查询都要求设备在线，离线时这些值没人读得到
    // （deviceState 对离线设备直接返回 false，版本与命名以 res_devices 为准）。
    // 不清的话 12 张表会按「历史上线过的设备数」累积，10 万台是几十 MB 的常驻内存。
    caps_shell.erase(devid);
    caps_file_dir.erase(devid);
    caps_ota.erase(devid);
    caps_arch.erase(devid);
    caps_variant.erase(devid);
    caps_ports.erase(devid);
    caps_local_web.erase(devid);
    caps_net.erase(devid);
    caps_proc.erase(devid);
    caps_exec.erase(devid);
    caps_storage_snap.erase(devid);
    // 断在分块中间的快照：半截 body 最多 4MB，留着也拼不完，下次上线 gen 会重来
    if (!storage_snap_acc.empty()) {
        std::string prefix = std::string(devid) + '\n';
        for (auto it2 = storage_snap_acc.begin(); it2 != storage_snap_acc.end();) {
            if (it2->first.compare(0, prefix.size(), prefix) == 0) it2 = storage_snap_acc.erase(it2);
            else ++it2;
        }
    }
}

RelayCacheStats RelayServer::cacheStats() const {
    RelayCacheStats st;
    st.sysinfo_live = sysinfo_cache.size();
    st.sysinfo_last = sysinfo_last.size();
    // 以 arch（每台设备必有）作为能力缓存的覆盖数，不逐个 map 相加
    st.caps_devices = caps_arch.size();
    return st;
}
