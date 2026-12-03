#pragma once
// 管理面能看到的数据面接口。
//
// 为什么要这个头：`admin_server.hpp` 原来直接 include `relay_server.hpp`，于是
//   1) 48 个管理面文件都看得见 RelayConn / RelayStream 和 300 行私有容器；
//   2) 管理面能通过 `d.relay->` 调到 87 个方法里的任何一个，没有边界；
//   3) 想给管理面写单测必须造一个真的 RelayServer（它没有基类，替不掉）。
//
// 现在管理面只 include 这个头：成员只有类型别名与虚函数，没有任何数据面内部类型
// （hio_t / htimer_t / RelayConn / RelayStream）。管理面写单测时实现一个假
// RelayFacade 即可；调用到接口之外的东西会直接是编译错误。
//
// 约定：所有方法都必须在 relay 线程调用。管理面统一走 `callRelay(...)`
// （内部就是 postToLoop），不要在其他线程直接调。

#include "relay_types.hpp"

#include "relay_acl.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

class RelayFacade {
public:
    virtual ~RelayFacade() {}

    // ---- 快照：读设备/连接/流的只读副本 ----------------------------------
    // 全量遍历只用简报；要完整状态时按 devid 单独取（列表当前页、详情页）。
    virtual std::vector<DeviceBrief> deviceBriefs() = 0;
    virtual std::vector<DeviceState> deviceStatesFor(const std::vector<std::string>& devids) = 0;
    virtual bool deviceState(const char* devid, DeviceState& out) = 0;
    virtual std::vector<ClientState> clientStates() = 0;
    virtual std::vector<StreamState> streamStates(const char* only_devid = NULL) = 0;
    virtual bool streamOwnerDevid(uint32_t a_sid, std::string& devid) = 0;
    virtual RelayTotals totals() = 0;
    virtual RelayCounters counters() = 0;
    virtual RelayCacheStats cacheStats() const = 0;
    virtual std::string onlineAgentDevids() = 0;   // JSON 数组
    // 目录树快照：大分区扫描期间 agent 每 3s 主动推一份，管理面取走后自己缓存
    virtual void takeStorageSnapshots(std::vector<StorageSnap>& out) = 0;
    // 设备是否支持后台扫描 + 快照推送（-1 未知 0 不支持 1 支持）
    virtual int  agentStorageSnap(const char* devid) = 0;
    // 让设备确保后台任务在跑；不取整棵树，结果靠快照推送
    virtual bool ensureStorageJob(const char* devid, const std::string& json, std::string& err) = 0;

    // ---- 设备身份与能力 --------------------------------------------------
    virtual bool agentOnline(const char* devid) = 0;
    virtual bool hasAgent(const char* devid) = 0;
    virtual std::string agentVersion(const char* devid) = 0;
    virtual std::string agentArch(const char* devid) = 0;
    virtual std::vector<int> agentPorts(const char* devid) = 0;
    virtual int agentOtaCap(const char* devid) = 0;    // -1 未知 0 不支持 1 支持
    virtual int agentNetCap(const char* devid) = 0;
    virtual int agentProcCap(const char* devid) = 0;
    virtual int agentSysopCap(const char* devid) = 0;
    virtual int agentExecCap(const char* devid) = 0;
    virtual int agentScanCap(const char* devid) = 0;
    virtual int agentNmapCap(const char* devid) = 0;
    virtual std::string fileDirOf(const char* devid) = 0;   // 设备文件仓库根目录
    virtual std::string certDir() const = 0;
    virtual void setCertDir(const std::string& dir) = 0;

    // ---- sysinfo（实时值与离线最后一份）---------------------------------
    virtual std::string sysinfoOf(const char* devid, uint64_t* ts) = 0;
    virtual std::string sysinfoLastOf(const char* devid, bool* full, uint64_t* ts) = 0;
    virtual bool sendSysinfoReq(const char* devid, int mode = 0) = 0;
    virtual void warmDevice(const char* devid, uint32_t ttl_ms = 120000) = 0;

    // ---- 强制下线与撤权 --------------------------------------------------
    virtual bool kickAgent(const char* devid) = 0;
    // 批量下线：一次进 relay 线程处理完；out 返回真正踢掉的 devid（离线的不在里面）
    virtual int kickAgents(const std::vector<std::string>& devids,
                           std::vector<std::string>& out) = 0;
    virtual bool kickStream(uint32_t a_sid) = 0;
    virtual int kickClientSessions(const std::vector<std::string>& users, long long token_id,
                                   const char* reason) = 0;
    virtual bool revokeSan(const std::string& san) = 0;
    virtual bool isRevoked(const std::string& san) const = 0;
    virtual void loadRevoked() = 0;

    // ---- 授权与认证策略下发 ----------------------------------------------
    virtual void setGroupAcl(std::vector<GroupAclRule> rules, std::set<std::string> users,
                             std::set<long long> scoped_tokens,
                             std::map<std::string, long long> device_tenants) = 0;
    virtual void setAuthPolicies(const std::string& json) = 0;
    // 设备签到校验：devid + dtk + 指纹分量 JSON，由管理面注入（同进程直接查库）。
    // allow_anonymous=true 对应准入等级 0：不校验令牌与指纹，只做停用等访问控制。
    using AgentAuthHook = std::function<bool(const std::string& devid, const std::string& dtk,
                                             const std::string& fp_json, const std::string& peer_ip,
                                             bool allow_anonymous, std::string& err)>;
    virtual void setAgentAuthHook(AgentAuthHook fn) = 0;
    virtual bool sendConfig(const char* devid, uint32_t sid, const std::string& json) = 0;
    virtual std::string configAck(const char* devid, uint32_t sid, uint64_t* ts) = 0;
    virtual bool pushTtyCfg(const char* devid, const std::string& json) = 0;
    virtual bool pushMetricCfg(const char* devid, const std::string& json) = 0;

    // ---- 中继地址列表下发 ------------------------------------------------
    virtual bool setRelayList(const std::string& servers, bool allow_leave, std::string& err) = 0;
    virtual bool sendRelayListJson(const char* devid, const std::string& json) = 0;
    virtual std::string relayListStatus() = 0;      // 配置 + 在线 agent 采纳情况
    virtual std::string relayListAcksJson() = 0;    // devid -> 最近 ACK
    virtual std::string relayListJson() const = 0;
    virtual uint32_t relayListRev() const = 0;

    // ---- 文件分发 --------------------------------------------------------
    virtual bool startFilePush(const char* devid, const char* path, const char* dir,
                               const char* name, uint64_t size, const std::string& sha,
                               std::string& err, uint32_t& tid) = 0;
    virtual std::string pushProgress(uint32_t tid) = 0;
    virtual bool cancelFilePush(uint32_t tid) = 0;
    virtual bool netCacheGet(const std::string& key, uint64_t max_age_ms, std::string& out,
                            uint64_t& ts) = 0;
    virtual void netCachePut(const std::string& key, const std::string& json) = 0;

    // ---- OTA -------------------------------------------------------------
    virtual bool startOtaApply(const char* devid, const char* path, const std::string& version,
                               uint64_t size, const std::string& sha, std::string& err,
                               uint32_t& tid) = 0;
    virtual std::string otaApplyProgress(uint32_t tid) = 0;
    virtual bool cancelOtaApply(uint32_t tid) = 0;

    // ---- 设备查询：起一次请求，再按 rid 取结果 ---------------------------
    virtual bool startExec(const char* devid, const std::string& json, uint32_t& rid,
                           std::string& err) = 0;
    virtual bool takeExecResult(uint32_t rid, std::string& meta, std::string& body) = 0;
    virtual bool startPowerAction(const char* devid, const std::string& json, uint32_t& rid,
                                  std::string& err) = 0;
    virtual std::string takePowerResult(uint32_t rid) = 0;
    virtual bool startDiag(const char* devid, const std::string& json, uint32_t& rid,
                           std::string& err) = 0;
    virtual bool takeDiag(uint32_t rid, std::string& meta, std::string& body) = 0;
    virtual bool startStorageQuery(const char* devid, const std::string& json, uint32_t& rid,
                                   std::string& err) = 0;
    virtual bool takeStorageResult(uint32_t rid, std::string& meta, std::string& body) = 0;
    virtual bool startFileCheck(const char* devid, const char* dir, const char* name, uint32_t& cid,
                                std::string& err) = 0;
    virtual std::string takeCheckResult(uint32_t cid) = 0;
    virtual bool startTtyList(const char* devid, uint32_t& rid, std::string& err) = 0;
    virtual std::string takeTtyListResult(uint32_t rid) = 0;
    virtual bool startNetQuery(const char* devid, const std::string& json, uint32_t& rid,
                               std::string& err) = 0;
    virtual std::string takeNetResult(uint32_t rid) = 0;
    virtual bool startScanQuery(const char* devid, const std::string& json, uint32_t& rid,
                                std::string& err) = 0;
    virtual std::string takeScanResult(uint32_t rid) = 0;
    virtual bool startNmapQuery(const char* devid, const std::string& json, uint32_t& rid,
                                std::string& err) = 0;
    virtual std::string takeNmapResult(uint32_t rid) = 0;
    virtual bool startProcQuery(const char* devid, const std::string& json, uint32_t& rid,
                                std::string& err) = 0;
    virtual std::string takeProcResult(uint32_t rid) = 0;
    virtual bool startSysopQuery(const char* devid, const std::string& json, uint32_t& rid,
                                 std::string& err) = 0;
    virtual std::string takeSysopResult(uint32_t rid) = 0;
    virtual bool startMetricQuery(const char* devid, const std::string& json, uint32_t& rid,
                                  std::string& err) = 0;
    virtual std::string takeMetricData(uint32_t rid) = 0;
    virtual std::string takeMetricStatus(const std::string& devid) = 0;

    // ---- 事件、指标采样与用量 --------------------------------------------
    virtual std::string takeEvents() = 0;
    virtual std::string takeMetricSamples() = 0;
    virtual void subscribeMetrics(const char* devid, long long ttl_ms) = 0;
    virtual void setMetricsSampleAll(bool on) = 0;
    virtual void setMetricsSampleIntervalMs(long long ms) = 0;
    // agent 准入等级 0..3 与数据面 TLS 能力（给设置页做保存前校验）
    virtual void setSecurityProfile(int profile) = 0;
    virtual int  securityProfile() const = 0;
    virtual bool dataPlaneTls() const = 0;
    virtual bool dataPlaneMtls() const = 0;
    virtual std::string tokenUsageSnapshot() = 0;
    virtual std::string takeUsageEvents() = 0;

    // ---- 线程与生命周期 --------------------------------------------------
    // 在 relay 线程投递一次回调；返回 false 表示事件循环还没起/已停。
    virtual bool postToLoop(std::function<void()> fn) = 0;
    virtual uint64_t nowMs() = 0;
    virtual void onShutdown(int signo) = 0;   // 停机请求，可在管理台线程调用
};
