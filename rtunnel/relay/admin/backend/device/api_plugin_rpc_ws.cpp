// 插件数据通道（WebSocket RPC）
//
// 背景：插件页过去是每张卡片各自用 HTTP 定时拉取。一个设备页有十几张卡片、
// 间隔 3–15 秒，浏览器同时挂十几个请求，relay 每张卡片都要走一次设备往返；
// 请求返回时表格整块重建，滚动和输入都会被挤掉。
//
// 这里的做法：
//   * 每个设备页只开一条 WS（/ws/plugin-rpc/<devid>），所有卡片共用；
//   * 卡片用 sub 订阅，服务端按唯一 (devid, plugin, op, params) 合并成一份采集，
//     多个标签页/多个用户看到同一份数据，只打设备一次；
//   * 推送带 digest，内容没变只发 same:true，前端不重建表格；
//   * 写操作与一次性查询走 call，仍是同一条 WS，不再走 HTTP；
//   * 设备返回慢/失败时该订阅退避，不拖累其它订阅（两个 worker 线程）。
//
// 协议（JSON 文本帧）：
//   客户端 -> 服务端
//     {"t":"sub","id":"svc-list","plugin":"sysop-svc","op":"svc_list","params":{},"every":5000}
//     {"t":"unsub","id":"svc-list"}
//     {"t":"trigger","id":"svc-list","plugin":...,"op":...,"params":{}}   // 立即重取一次
//     {"t":"call","rid":"7","plugin":...,"op":...,"params":{},"write":true}
//     {"t":"ping"}
//   服务端 -> 客户端
//     {"t":"hello","devid":"...","write":true}
//     {"t":"data","id":"svc-list","seq":12,"ts":1700000000000,"ok":true,"data":{...}}
//     {"t":"data","id":"svc-list","seq":13,"ts":...,"ok":true,"same":true}
//     {"t":"data","id":"svc-list","seq":14,"ts":...,"ok":false,"error":"..."}
//     {"t":"result","rid":"7","ok":true,"data":{...}}
//     {"t":"pong"}
//
// 鉴权在握手时完成（Cookie/令牌），权限快照存进会话：WS 回调线程与握手线程
// 不同，不能依赖 thread_local 身份再判一次。
#include "core/admin_server.hpp"
#include "core/ws_hub.hpp"
#include "device/proxy_util.hpp"
#include "device/plugin_perm.hpp"
#include "cpputil/json.hpp"
#include "common/logging.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using nlohmann::json;

namespace {

constexpr int kMinEveryMs = 1000;
constexpr int kMaxEveryMs = 60000;
constexpr int kMaxBackoffMs = 30000;
// 插件租约：agent 侧默认空闲 5 分钟卸载，页面开着就得一直续着。
constexpr uint32_t kLeaseTtlMs = 120000;    // 下发给 agent 的租约时长
constexpr long long kLeaseRenewMs = 30000;  // 到期前这么久就开始续期
constexpr long long kLeaseCheckMs = 2000;   // 订阅没变化时的巡检间隔

struct RpcSession {
    WebSocketChannelPtr ws;
    std::string devid;
    std::string role;
    AdminActor actor;               // 握手时的身份/权限快照（WS 回调线程不能读 thread_local）
    bool can_write = false;
    std::mutex mu;
    std::map<std::string, std::string> keys;   // cardId -> 订阅键
    std::atomic<bool> closed{false};
};
using SessionPtr = std::shared_ptr<RpcSession>;

struct Subscriber {
    std::string card;
    std::weak_ptr<RpcSession> session;
};

struct Subscription {
    std::string key;
    std::string devid;
    std::string plugin;
    std::string op;
    std::string params;
    int every_ms = 0;
    long long next_ms = 0;
    long long seq = 0;
    uint64_t digest = 0;
    bool has_body = false;
    std::string last_body;   // 最近一次成功的数据，新订阅者并入时立即补发
    bool fetching = false;
    int fails = 0;   // 连续失败次数：一次性订阅不无限重试
    std::string last_err;
    std::vector<Subscriber> subs;
};

struct Job {
    enum Kind { Call, Trigger } kind = Call;
    SessionPtr session;
    std::string card;    // Trigger
    std::string rid;     // Call
    std::string plugin;
    std::string op;
    std::string params;
    bool write = false;
};
using SubPtr = std::shared_ptr<Subscription>;

inline bool objBool(const json& j, const char* k, bool def = false) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return (it != j.end() && it->is_boolean()) ? it->get<bool>() : def;
}
inline long long objInt(const json& j, const char* k, long long def = 0) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    if (it == j.end()) return def;
    if (it->is_number_integer()) return it->get<long long>();
    if (it->is_number_unsigned()) return (long long)it->get<unsigned long long>();
    return def;
}
inline std::string objStr(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : def;
}
inline std::string objErr(const json& j, const std::string& def) {
    if (!j.is_object()) return def;
    auto it = j.find("error");
    if (it == j.end()) return def;
    if (it->is_string()) return it->get<std::string>();
    return def;
}

long long nowMs() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint64_t digestOf(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

// 设备侧 op 等待时长：与 HTTP 入口保持同一张表，避免两套超时。
int waitMsFor(const std::string& op) {
    if (op == "strace") return 24000;
    if (op == "ping") return 33000;
    if (op == "firewall") return 12000;
    if (op == "diag") return 20000;
    if (op == "net_config" || op == "route_add" || op == "route_del") return 12000;
    if (op == "net_rollback") return 30000;
    if (op == "net_static" || op == "net_dhcp") return 55000;
    return 33000;
}

class PluginRpcHub {
public:
    static PluginRpcHub& get() {
        static PluginRpcHub h;
        return h;
    }

    // 后台线程需要一份 AdminDeps（只含指针与 shared_ptr，core 因此被保活）
    void ensure(const AdminDeps& d) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!deps_) deps_.reset(new AdminDeps(d));
    }

    void startWorkers() {
        std::lock_guard<std::mutex> lk(mu_);
        if (workers_started_) return;
        workers_started_ = true;
        for (int i = 0; i < 2; ++i) {
            std::thread([this]() { run(); }).detach();
        }
        logf_("[plugin] rpc workers started");
    }

    void subscribe(const SessionPtr& sess, const std::string& card, const std::string& plugin,
                   const std::string& op, const std::string& params, int every_ms) {
        if (!sess || sess->closed.load()) return;
        // 一个页面几十张卡片是正常的；超过这个数是客户端写错了（比如每行一个订阅），
        // 挡住它，避免把设备采集压垮。
        {
            std::lock_guard<std::mutex> lk(sess->mu);
            if (sess->keys.size() >= 64 && !sess->keys.count(card)) {
                json e;
                e["t"] = "data";
                e["id"] = card;
                e["ok"] = false;
                e["error"] = "订阅数超过上限（64）";
                sendMsg(sess, e.dump());
                return;
            }
        }
        std::string key = sess->devid + "|" + plugin + "|" + op + "|" + params;
        if (every_ms > 0) every_ms = std::max(kMinEveryMs, std::min(kMaxEveryMs, every_ms));

        SubPtr sub;
        bool replay = false;
        std::string replay_body;
        long long replay_seq = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = subs_.find(key);
            if (it == subs_.end()) {
                auto ns = std::make_shared<Subscription>();
                ns->key = key;
                ns->devid = sess->devid;
                ns->plugin = plugin;
                ns->op = op;
                ns->params = params;
                ns->every_ms = every_ms;
                ns->next_ms = 0;   // 立刻取一次
                subs_[key] = ns;
                it = subs_.find(key);
                logf_("[plugin] rpc sub add card=%s %s/%s every=%d", card.c_str(), plugin.c_str(),
                      op.c_str(), every_ms);
            }
            else if (every_ms > 0 || it->second->every_ms <= 0) {
                // 同一份数据已经有订阅：并入即可。间隔取较小值，多个页面看到同一份
                // 数据时按最快的那个刷新；0 表示只取一次，不能把已有的周期订阅关掉。
                if (it->second->every_ms <= 0 || (every_ms > 0 && every_ms < it->second->every_ms))
                    it->second->every_ms = every_ms;
            }
            sub = it->second;
            bool dup = false;
            for (auto& s : sub->subs) {
                if (s.card == card && s.session.lock() == sess) dup = true;
            }
            if (!dup) {
                sub->subs.push_back(Subscriber{card, sess});
                // 同一个卡片在两个标签页打开时，第二个页面的订阅会并到已有订阅上；
                // 已经取过的一次性数据要立刻补发，否则它要等下一次刷新才看到内容。
                if (sub->has_body) {
                    replay = true;
                    replay_body = sub->last_body;
                    replay_seq = sub->seq;
                }
            }
        }
        if (replay) {
            json m;
            m["t"] = "data";
            m["id"] = card;
            m["seq"] = replay_seq;
            m["ts"] = (long long)time(nullptr) * 1000;
            m["ok"] = true;
            m["data"] = json::parse(replay_body, nullptr, false);
            sendMsg(sess, m.dump());
        }
        {
            std::lock_guard<std::mutex> lk(sess->mu);
            auto old = sess->keys.find(card);
            if (old != sess->keys.end() && old->second != key) {
                sess->keys[card] = key;
                dropSubscriber(old->second, card, sess);
            }
            else {
                sess->keys[card] = key;
            }
        }
        markLeaseDirty();
        startWorkers();
        cv_.notify_all();
    }

    void unsubscribe(const SessionPtr& sess, const std::string& card) {
        std::string key;
        {
            std::lock_guard<std::mutex> lk(sess->mu);
            auto it = sess->keys.find(card);
            if (it == sess->keys.end()) return;
            key = it->second;
            sess->keys.erase(it);
        }
        dropSubscriber(key, card, sess);
    }

    void detach(const SessionPtr& sess) {
        std::vector<std::pair<std::string, std::string>> all;
        {
            std::lock_guard<std::mutex> lk(sess->mu);
            for (auto& kv : sess->keys) all.push_back(kv);
            sess->keys.clear();
        }
        for (auto& kv : all) dropSubscriber(kv.second, kv.first, sess);
    }

    void call(const SessionPtr& sess, Job j) {
        j.kind = Job::Call;
        j.session = sess;
        {
            std::lock_guard<std::mutex> lk(mu_);
            jobs_.push_back(std::move(j));
        }
        startWorkers();
        cv_.notify_one();
    }

    // 立即重取：订阅存在就并入并马上跑一次；没有订阅就建一个一次性订阅。
    // 注意不能复用 subscribe(..., 0) —— 那会把已有的周期订阅降成只取一次。
    void trigger(const SessionPtr& sess, const std::string& card, const std::string& plugin,
                 const std::string& op, const std::string& params) {
        if (!sess || sess->closed.load()) return;
        std::string key = sess->devid + "|" + plugin + "|" + op + "|" + params;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = subs_.find(key);
            if (it == subs_.end()) {
                auto ns = std::make_shared<Subscription>();
                ns->key = key;
                ns->devid = sess->devid;
                ns->plugin = plugin;
                ns->op = op;
                ns->params = params;
                ns->every_ms = 0;
                ns->next_ms = 0;
                ns->subs.push_back(Subscriber{card, sess});
                subs_[key] = ns;
            }
            else {
                auto& v = it->second->subs;
                bool dup = false;
                for (auto& s : v) {
                    if (s.card == card && s.session.lock() == sess) dup = true;
                }
                if (!dup) v.push_back(Subscriber{card, sess});
                it->second->next_ms = 0;
            }
        }
        {
            std::lock_guard<std::mutex> lk(sess->mu);
            auto old = sess->keys.find(card);
            if (old != sess->keys.end() && old->second != key) {
                std::string stale = old->second;
                sess->keys[card] = key;
                dropSubscriber(stale, card, sess);
            }
            else {
                sess->keys[card] = key;
            }
        }
        markLeaseDirty();
        startWorkers();
        cv_.notify_all();
    }

private:
    PluginRpcHub() {}

    void dropSubscriber(const std::string& key, const std::string& card, const SessionPtr& sess) {
        if (key.empty()) return;
        std::lock_guard<std::mutex> lk(mu_);
        auto it = subs_.find(key);
        if (it == subs_.end()) return;
        auto& v = it->second->subs;
        for (size_t i = 0; i < v.size();) {
            auto s = v[i].session.lock();
            if (v[i].card == card && (!s || s == sess)) v.erase(v.begin() + i);
            else ++i;
        }
        if (v.empty()) {
            subs_.erase(it);
            logf_("[plugin] rpc sub remove %s", key.c_str());
        }
        lease_dirty_ = true;
    }

    void markLeaseDirty() {
        std::lock_guard<std::mutex> lk(mu_);
        lease_dirty_ = true;
    }

    // 插件租约：按设备汇总「当前有订阅的插件」，集合变了立刻下发，否则到期前续期；
    // 订阅归零发一次释放（空 ids + ttl 0），agent 随即按空闲回收把插件卸载掉。
    // 设备离线时下发是空操作，续期周期（30s）保证重连后能自愈。
    void reconcileLeases() {
        long long now = nowMs();
        std::map<std::string, std::set<std::string>> want;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!lease_dirty_ && now < lease_next_ms_) return;
            lease_dirty_ = false;
            lease_next_ms_ = now + kLeaseCheckMs;
            for (auto& kv : subs_) {
                if (kv.second->subs.empty()) continue;
                want[kv.second->devid].insert(kv.second->plugin);
            }
        }
        struct Send {
            std::string devid;
            std::vector<std::string> ids;
            uint32_t ttl = 0;
        };
        std::vector<Send> sends;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto& kv : want) {
                auto it = leases_.find(kv.first);
                bool changed = (it == leases_.end()) || it->second.ids != kv.second;
                bool expiring = (it != leases_.end()) && now + kLeaseRenewMs >= it->second.until_ms;
                if (!changed && !expiring) continue;
                LeaseState& st = leases_[kv.first];
                st.ids = kv.second;
                st.until_ms = now + kLeaseTtlMs;
                Send s;
                s.devid = kv.first;
                s.ids.assign(kv.second.begin(), kv.second.end());
                s.ttl = kLeaseTtlMs;
                sends.push_back(std::move(s));
            }
            for (auto it = leases_.begin(); it != leases_.end();) {
                if (want.count(it->first)) {
                    ++it;
                    continue;
                }
                Send s;
                s.devid = it->first;
                s.ttl = 0;
                sends.push_back(std::move(s));
                it = leases_.erase(it);
            }
        }
        if (sends.empty()) return;
        AdminDeps d = depsCopy();
        if (d.relay == nullptr) return;
        for (auto& s : sends) {
            // 按值捕获：callRelayVia 超时后调用方会返回，回调可能稍后才在 relay 线程执行
            std::string devid = s.devid;
            std::vector<std::string> ids = s.ids;
            uint32_t ttl = s.ttl;
            callRelayVia(d, [d, devid, ids, ttl]() {
                d.relay->leasePlugins(devid.c_str(), ids, ttl);
                return std::string("1");
            });
        }
    }

    AdminDeps depsCopy() {
        std::lock_guard<std::mutex> lk(mu_);
        return deps_ ? *deps_ : AdminDeps(nullptr, nullptr, nullptr);
    }

    bool stopping() {
        std::lock_guard<std::mutex> lk(mu_);
        return stop_ || (deps_ && deps_->stop && deps_->stop->stopped());
    }

    void run() {
        while (!stopping()) {
            Job job;
            bool has_job = false;
            std::vector<SubPtr> due;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait_for(lk, std::chrono::milliseconds(400), [this]() {
                    if (stop_) return true;
                    if (!jobs_.empty()) return true;
                    long long now = nowMs();
                    for (auto& kv : subs_) {
                        if (!kv.second->fetching && kv.second->next_ms <= now) return true;
                    }
                    return false;
                });
                if (stop_) break;
                if (!jobs_.empty()) {
                    job = std::move(jobs_.front());
                    jobs_.pop_front();
                    has_job = true;
                }
                long long now = nowMs();
                for (auto& kv : subs_) {
                    auto& s = kv.second;
                    if (s->fetching || s->next_ms > now) continue;
                    s->fetching = true;
                    due.push_back(s);
                }
            }
            if (has_job) runJob(job);
            for (auto& s : due) fetchSub(s);
            reconcileLeases();
        }
    }

    void runJob(const Job& j) {
        auto sess = j.session;
        if (!sess || sess->closed.load()) return;
        AdminDeps d = depsCopy();
        std::string body, err;
        int wait_ms = waitMsFor(j.op);
        bool ok = fetch(d, sess->devid, j.plugin, j.op, j.params, j.write, wait_ms, body, err);
        json out;
        out["t"] = "result";
        out["rid"] = j.rid;
        if (!ok) {
            out["ok"] = false;
            out["error"] = err.empty() ? "调用失败" : err;
            sendMsg(sess, out.dump());
            return;
        }
        json r = json::parse(body, nullptr, false);
        if (r.is_discarded()) {
            out["ok"] = false;
            out["error"] = "设备返回了无法解析的结果";
            sendMsg(sess, out.dump());
            return;
        }
        out["ok"] = objBool(r, "ok");
        if (r.contains("data")) out["data"] = r["data"];
        if (r.contains("error")) out["error"] = objErr(r, "调用失败");
        sendMsg(sess, out.dump());
        if (j.write && d.audit) {
            writeAuditAs(d, sess->role, "plugin.call", sess->devid + " " + j.plugin + "/" + j.op);
        }
    }

    void fetchSub(const SubPtr& s) {
        AdminDeps d = depsCopy();
        std::string body, err;
        // 订阅是后台刷新：设备卡住时不能像用户手动查询那样等 33 秒，
        // 否则一个坏设备会把两个 worker 都占住，其它订阅跟着排队。
        int wait_ms = std::min(waitMsFor(s->op), 15000);
        bool ok = fetch(d, s->devid, s->plugin, s->op, s->params, false, wait_ms, body, err);

        json r = ok ? json::parse(body, nullptr, false) : json();
        bool good = ok && !r.is_discarded() && objBool(r, "ok");

        std::vector<Subscriber> targets;
        std::string payload;
        bool same = false;
        uint64_t digest = 0;
        long long seq = 0;
        std::string pErr;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = subs_.find(s->key);
            if (it == subs_.end() || it->second != s) {
                s->fetching = false;
                return;   // 已经没人订阅
            }
            if (good) s->fails = 0;
            else s->fails += 1;
            if (s->every_ms > 0) {
                s->next_ms = nowMs() + (good ? s->every_ms
                                             : std::min(kMaxBackoffMs, s->every_ms * 2));
            }
            else if (good) {
                s->next_ms = std::numeric_limits<long long>::max();   // 一次性订阅：取到就停
            }
            else {
                // 一次性订阅（静态信息）：失败重试 3 次就停，别对着离线设备空转
                s->next_ms = (s->fails >= 3) ? std::numeric_limits<long long>::max() : nowMs() + 2000;
            }
            s->fetching = false;
            targets = s->subs;
            seq = ++s->seq;
            if (!good) {
                pErr = ok ? (r.is_discarded() ? std::string("设备返回格式错误")
                                              : objErr(r, std::string("调用失败")))
                          : (err.empty() ? std::string("设备未响应") : err);
                if (pErr.empty()) pErr = "调用失败";
                s->last_err = pErr;
                same = false;
            }
            else {
                std::string data = r.contains("data") ? r["data"].dump() : std::string("null");
                digest = digestOf(data);
                same = s->has_body && digest == s->digest;
                if (!same) {
                    s->digest = digest;
                    s->has_body = true;
                    payload = data;
                }
                s->last_body = data;
                s->last_err.clear();
            }
        }
        for (auto& t : targets) {
            auto sess = t.session.lock();
            if (!sess || sess->closed.load()) continue;
            json m;
            m["t"] = "data";
            m["id"] = t.card;
            m["seq"] = seq;
            m["ts"] = (long long)time(nullptr) * 1000;
            if (good) {
                m["ok"] = true;
                if (same) m["same"] = true;
                else m["data"] = json::parse(payload, nullptr, false);
            }
            else {
                m["ok"] = false;
                m["error"] = pErr;
            }
            sendMsg(sess, m.dump());
        }
        if (!good) logf_("[plugin] rpc %s/%s 拉取失败: %s", s->plugin.c_str(), s->op.c_str(), pErr.c_str());
    }

    // 一件设备查询：在线 → 能力 → 发 SYSOP → 轮询结果。与 HTTP 入口同一套语义。
    bool fetch(const AdminDeps& d, const std::string& devid, const std::string& plugin,
               const std::string& op, const std::string& params, bool write, int wait_ms,
               std::string& body, std::string& err) {
        if (d.relay == nullptr) {
            err = "relay 未连接";
            return false;
        }
        std::string online = callRelayVia(d, [d, &devid]() {
            return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
        });
        if (online != "1") {
            err = "设备离线";
            return false;
        }
        int cap = -1;
        callRelayVia(d, [d, &devid, &cap]() {
            cap = d.relay->agentSysopCap(devid.c_str());
            return std::string("1");
        });
        if (cap != 1) {
            err = "agent 不支持插件通道（版本过旧）";
            return false;
        }
        json msg;
        msg["id"] = plugin;
        msg["op"] = op;
        msg["params"] = json::parse(params, nullptr, false);
        if (msg["params"].is_discarded()) msg["params"] = json::object();
        json payload;
        payload["op"] = write ? "plugin_call_write" : "plugin_call";
        payload["params"] = msg;
        std::string js = payload.dump();

        uint32_t rid = 0;
        std::string serr;
        bool sent = callRelayVia(d, [d, &devid, &js, &rid, &serr]() {
                        return d.relay->startSysopQuery(devid.c_str(), js, rid, serr) ? std::string("1")
                                                                                     : std::string("0");
                    }) == "1";
        if (!sent) {
            err = serr.empty() ? "无法下发到设备" : serr;
            return false;
        }
        long long deadline = nowMs() + wait_ms;
        while (nowMs() < deadline) {
            std::string out = callRelayVia(d, [d, rid]() { return d.relay->takeSysopResult(rid); });
            if (!out.empty()) {
                body = std::move(out);
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        err = "设备响应超时";
        return false;
    }

    void sendMsg(const SessionPtr& s, const std::string& msg) {
        if (!s || s->closed.load()) return;
        if (s->ws && s->ws->isConnected()) s->ws->send(msg);
    }

    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    bool workers_started_ = false;
    std::unique_ptr<AdminDeps> deps_;
    std::map<std::string, SubPtr> subs_;
    std::deque<Job> jobs_;
    // 插件租约：devid -> 已下发的插件集合与到期时间
    struct LeaseState {
        std::set<std::string> ids;
        long long until_ms = 0;
    };
    std::map<std::string, LeaseState> leases_;
    bool lease_dirty_ = false;
    long long lease_next_ms_ = 0;
};

WsHub<RpcSession> g_rpc_sessions;

} // namespace

bool handlePluginRpcWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel,
                             const HttpRequestPtr& req) {
    // /ws/plugin-rpc/<devid>
    std::string rest = req->path.substr(15);
    size_t q = rest.find('?');
    if (q != std::string::npos) rest = rest.substr(0, q);
    std::string devid = urlDecode(rest);
    // 先鉴权：ownsDevidIn/hasPermIn 读的是握手线程的身份快照（thread_local），
    // 顺序反了会拿到上一个请求的身份，表现是连接直接被关掉。
    AdminActor actor;
    std::string role;
    if (devid.empty() || !wsAuthorizeIn(d, req, actor, role) ||
        !ownsDevidIn(d, devid) || !hasPermIn(d, "device.plugin.read")) {
        channel->close();
        return true;
    }
    // 权限只在握手线程可判（thread_local 身份）；WS 回调线程用 actor 快照逐次判断，
    // 支持插件在 ops[].perm 声明任意专用权限（不仅 metrics）。
    bool can_write = actorPermAllowed(actor, "device.plugin.write");

    auto s = std::make_shared<RpcSession>();
    s->ws = channel;
    s->devid = devid;
    s->role = role;
    s->actor = actor;
    s->can_write = can_write;
    g_rpc_sessions.add(channel.get(), s);
    PluginRpcHub::get().ensure(d);
    registerConsoleWsOf(d, channel, actor, "plugin-rpc");

    json hello;
    hello["t"] = "hello";
    hello["devid"] = devid;
    hello["write"] = can_write;
    channel->send(hello.dump());
    return true;
}

bool handlePluginRpcWsMessageIn(const AdminDeps& d, const WebSocketChannelPtr& channel,
                                const std::string& msg) {
    SessionPtr s = g_rpc_sessions.get(channel.get());
    if (!s) return false;
    json j = json::parse(msg, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return true;

    std::string t = objStr(j, "t");
    if (t == "ping") {
        channel->send("{\"t\":\"pong\"}");
        return true;
    }
    std::string card = objStr(j, "id");
    std::string plugin = objStr(j, "plugin");
    std::string op = objStr(j, "op");
    std::string params = "{}";
    if (j.contains("params") && j["params"].is_object()) params = j["params"].dump();

    if (t == "sub") {
        if (card.empty() || plugin.empty() || op.empty()) return true;
        int every = (int)objInt(j, "every", 0);
        PluginRpcHub::get().subscribe(s, card, plugin, op, params, every);
        return true;
    }
    if (t == "unsub") {
        if (!card.empty()) PluginRpcHub::get().unsubscribe(s, card);
        return true;
    }
    if (t == "trigger") {
        if (card.empty() || plugin.empty() || op.empty()) return true;
        PluginRpcHub::get().subscribe(s, card, plugin, op, params, 0);
        PluginRpcHub::get().trigger(s, card, plugin, op, params);
        return true;
    }
    if (t == "call") {
        if (plugin.empty() || op.empty()) return true;
        bool write = objBool(j, "write");
        if (write) {
            std::string need = pluginWritePerm(s->devid, plugin, op);
            if (!actorPermAllowed(s->actor, need)) {
                json e;
                e["t"] = "result";
                e["rid"] = objStr(j, "rid");
                e["ok"] = false;
                e["error"] = need == "device.metrics.write"
                                 ? "没有指标写权限"
                                 : ("没有插件写权限（需要 " + need + "）");
                channel->send(e.dump());
                return true;
            }
        }
        Job job;
        job.rid = objStr(j, "rid");
        job.plugin = plugin;
        job.op = op;
        job.params = params;
        job.write = write;
        PluginRpcHub::get().call(s, std::move(job));
        return true;
    }
    return true;
}

bool handlePluginRpcWsCloseIn(const AdminDeps& d, const WebSocketChannelPtr& channel) {
    (void)d;
    SessionPtr s = g_rpc_sessions.take(channel.get());
    if (!s) return false;
    s->closed = true;
    PluginRpcHub::get().detach(s);
    return true;
}
