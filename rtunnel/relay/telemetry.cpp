// 事件队列与分钟级指标采样。
//
// 这两个都在 relay 线程里写（hloop 回调、帧处理），管理面 worker 通过 takeEvents /
// takeMetricSamples 取走——和 takeUsageEvents 一样的模式，避免跨线程共享容器。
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
const size_t kMetricMax = 2000;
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

std::string RelayServer::takeMetricSamples() {
    json arr = json::array();
    for (auto& line : metric_pending) {
        json x = json::parse(line, nullptr, false);
        if (!x.is_discarded()) arr.push_back(std::move(x));
    }
    metric_pending.clear();
    metric_dropped = 0;
    return arr.dump();
}

// 从缓存的 sysinfo 里抽一行时序。数据都是 agent 报上来的原始值：
//   cpu 百分比、内存 KB、1 分钟负载、全部网卡的收/发字节合计。
void RelayServer::sampleMetrics(const char* devid) {
    if (devid == NULL || devid[0] == 0) return;
    if (strncmp(devid, "a:", 2) == 0) return;   // 管理台按需拉起的临时 agent 不计
    uint64_t now = hloop_now_ms(loop);
    // 没有订阅就不落点：设备重连时会主动推一份全量 sysinfo，如果这里无条件采样，
    // 一次重连风暴就是「每台设备一行」的写入（10 万台 ≈ 10 万行）。
    // 指标由「有人看」驱动：查 history 会订阅，metrics.sample_all=1 才退回全量。
    if (!metric_sample_all) {
        auto sub = metric_subscribed_until.find(devid);
        if (sub == metric_subscribed_until.end() || sub->second <= now) return;
    }
    auto sit = metric_sampled_ms.find(devid);
    if (sit != metric_sampled_ms.end() && now - sit->second < (uint64_t)metric_interval_ms * 9 / 10) {
        return;   // 60s 内已经采过（留 10% 余量给 timer 抖动）
    }
    auto it = sysinfo_cache.find(devid);
    if (it == sysinfo_cache.end()) return;
    json s = json::parse(it->second.json, nullptr, false);
    if (s.is_discarded() || !s.is_object()) return;

    double cpu = s.value("cpu_usage", -1.0);
    if (cpu < 0) return;   // 还没有有效 CPU 数据，不落半条

    long long mem_total = s.value("mem_total_kb", (long long)0);
    long long mem_avail = s.value("mem_available_kb", (long long)0);
    if (mem_avail <= 0) mem_avail = s.value("mem_free_kb", (long long)0);
    long long mem_used = mem_total > 0 ? mem_total - mem_avail : 0;

    double load1 = 0;
    if (s.contains("loadavg") && s["loadavg"].is_array() && !s["loadavg"].empty() &&
        s["loadavg"][0].is_number()) {
        load1 = s["loadavg"][0].get<double>();
    }

    long long rx = 0, tx = 0;
    if (s.contains("nics") && s["nics"].is_array()) {
        for (auto& n : s["nics"]) {
            if (!n.is_object()) continue;
            rx += n.value("rx_bytes", (long long)0);
            tx += n.value("tx_bytes", (long long)0);
        }
    }

    json row;
    row["ts"] = (long long)time(NULL) * 1000;
    row["devid"] = devid;
    row["cpu"] = cpu;
    row["mem"] = mem_used;
    row["mem_total"] = mem_total;
    row["load1"] = load1;
    row["rx"] = rx;
    row["tx"] = tx;

    if (metric_pending.size() >= kMetricMax) {
        metric_pending.erase(metric_pending.begin());
        ++metric_dropped;
    }
    metric_pending.push_back(row.dump());
    metric_sampled_ms[devid] = now;
}

void RelayServer::subscribeMetrics(const char* devid, long long ttl_ms) {
    if (devid == NULL || devid[0] == 0) return;
    if (strncmp(devid, "a:", 2) == 0) return;
    if (ttl_ms <= 0) ttl_ms = 600000;
    // 管理面每打开一次图表就会调一次，重复订阅是续期
    metric_subscribed_until[devid] = hloop_now_ms(loop) + (uint64_t)ttl_ms;
}

void RelayServer::setMetricsSampleAll(bool on) {
    metric_sample_all = on;
}

void RelayServer::setMetricsSampleIntervalMs(long long ms) {
    if (ms < 5000) ms = 5000;
    if (ms > 3600000) ms = 3600000;
    metric_interval_ms = ms;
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

// 30s 一次：给「已订阅且距上次采样已满 60s」的在线设备要一份增量 sysinfo。
// 用增量模式（mode=1）：只带 CPU/负载/内存/网卡，比全量省一半以上。
// 设备不回也没关系，下一轮会再要一次。
//
// 默认只采被订阅的设备（有人打开了设备详情/图表，或 AI 在查历史）；
// metrics.sample_all 打开时退回旧行为——所有在线设备都采，10 万台不要再开。
void RelayServer::metricsTick() {
    char payload = 1;
    const uint64_t now = hloop_now_ms(loop);

    // 顺手清过期订阅：设备下线后条目不会自己消失
    for (auto it = metric_subscribed_until.begin(); it != metric_subscribed_until.end();) {
        if (it->second <= now) it = metric_subscribed_until.erase(it);
        else ++it;
    }
    // 节流时间戳只需要留最近一小时；不然历史上线过的设备会一直占着内存
    if (metric_sampled_ms.size() > 1024) {
        for (auto it = metric_sampled_ms.begin(); it != metric_sampled_ms.end();) {
            if (now - it->second > 3600000ULL) it = metric_sampled_ms.erase(it);
            else ++it;
        }
    }
    // 离线快照：先按时间淘汰（超过一天没上报的设备，快照已无参考价值），
    // 再按数量封顶（只留最近 4096 台）——这是给「打开设备页看最后一次状态」用的，
    // 不是给全量历史上线设备留档，10 万台规模下必须封顶，否则内存只增不减。
    if (sysinfo_last.size() > 1024) {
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

    for (RelayConn* c = agents; c; c = c->reg_next) {
        if (!c->authed || c->io == NULL || c->devid[0] == 0) continue;
        if (strncmp(c->devid, "a:", 2) == 0) continue;
        if (!metric_sample_all && metric_subscribed_until.find(c->devid) == metric_subscribed_until.end()) {
            continue;   // 没人看这台设备的历史，不花帧也不落库
        }
        auto it = metric_sampled_ms.find(c->devid);
        if (it != metric_sampled_ms.end() &&
            now - it->second < (uint64_t)metric_interval_ms) {
            continue;
        }
        rtnp::send(c->io, rtnp::SYSINFO_REQ, 0, &payload, 1);
    }
}

// 设备下线：实时 sysinfo 只服务于在线连接（增量帧合并、详情页每秒刷新），
// 连接一断就没有读者了；采样节流与订阅同理。留着只会随「历史上线过的设备数」无限增长。
// 离线仍要能查到的信息在 sysinfo_last（有上限）与 res_devices 表里。
void RelayServer::forgetLiveState(const char* devid) {
    if (devid == NULL || devid[0] == 0) return;
    // 断开前把「合并后的全量」留一份给离线页：采样用的是增量帧，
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
    device_meta.erase(devid);
    config_acks.erase(devid);        // 配置 ack 只在一次下发后等几秒，断线即废
    metric_sampled_ms.erase(devid);
    metric_subscribed_until.erase(devid);
    // 能力表同理：文件下发、OTA、端口/本地页查询都要求设备在线，离线时这些值没人读得到
    // （deviceState 对离线设备直接返回 false，版本与命名以 res_devices 为准）。
    // 不清的话 12 张表会按「历史上线过的设备数」累积，10 万台是几十 MB 的常驻内存。
    caps_shell.erase(devid);
    caps_file_dir.erase(devid);
    caps_ota.erase(devid);
    caps_arch.erase(devid);
    caps_ports.erase(devid);
    caps_local_web.erase(devid);
    caps_net.erase(devid);
    caps_proc.erase(devid);
    caps_exec.erase(devid);
    caps_scan.erase(devid);
    caps_storage_snap.erase(devid);
    caps_nmap.erase(devid);
    caps_nmap_ver.erase(devid);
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
    st.metric_subs = metric_subscribed_until.size();
    // 以 arch（每台设备必有）作为能力缓存的覆盖数，不逐个 map 相加
    st.caps_devices = caps_arch.size();
    return st;
}
