// 只读采集插件（进程 / 网络 / 存储）的桥接。
//
// 这两个能力原来直接编在 agent 里，现在各自是一个 .so：核心只做参数透传和
// 错误整形，不再链接 proc_service.cpp / net_service.cpp。插件统一返回
// {ok, data} 信封（和系统运维插件一致），这里拆开并补上原来的字段形状，
// 前端按同样的字段判断 busy/空态。
#include "sysinfo_bridge.hpp"
#include "plugin/plugin_manager.hpp"

#include <string>

using nlohmann::json;

namespace rtinfo {

const char* const kProcPlugin = "sysinfo-proc";
const char* const kNetPlugin = "sysinfo-net";
const char* const kStoragePlugin = "sysinfo-storage";

namespace {

bool callData(const char* id, const char* op, const json& params, json& data, std::string& err) {
    rtplug::CallResult r = rtplug::call(id, op, params.dump());
    json out = json::parse(r.body, nullptr, false);
    if (!out.is_object()) {
        err = "插件返回了非法结果";
        return false;
    }
    if (out.value("ok", false) != true) {
        err = out.value("error", std::string("插件调用失败"));
        if (err.rfind("插件不存在", 0) == 0 || err.rfind("插件未加载", 0) == 0) {
            err = std::string("采集插件（") + id + "）未加载";
        }
        return false;
    }
    data = out.value("data", json::object());
    if (!data.is_object()) data = json::object();
    return true;
}

} // namespace

std::string procsListJson(const json& req) {
    json data;
    std::string err;
    json out;
    if (callData(kProcPlugin, "list", req, data, err)) {
        out = std::move(data);
    }
    else {
        out = json{{"error", err == "插件返回了非法结果" ? std::string("进程快照插件返回异常") : err}};
    }
    out["op"] = "list";
    return out.dump();
}

std::string procDetailJson(int pid) {
    json req{{"pid", pid}};
    json data;
    std::string err;
    json out;
    if (callData(kProcPlugin, "detail", req, data, err)) out = std::move(data);
    else out = json{{"error", err}};
    out["op"] = "detail";
    out["pid"] = pid;
    return out.dump();
}

std::string netSnapshotJson(const json& req) {
    json data;
    std::string err;
    json out;
    if (callData(kNetPlugin, "snapshot", req, data, err)) {
        out = std::move(data);
    }
    else {
        out = json{{"error", err},
                   {"scope", req.value("scope", std::string("all"))},
                   {"summary", json{{"tcp", -1}, {"udp", -1}, {"unix", -1}, {"ipc", -1}}}};
    }
    return out.dump();
}

std::string storageTreeJson(const json& req) {
    json data;
    std::string err;
    if (callData(kStoragePlugin, "tree", req, data, err)) return data.dump();

    json j;
    j["ok"] = false;
    j["error"] = err;
    j["mount"] = req.value("mount", std::string("/"));
    j["path"] = req.value("path", std::string());
    j["nodes"] = json::array();
    return j.dump();
}

bool storageTakePush(std::string& key, uint32_t& gen, bool& done, std::string& body) {
    json data;
    std::string err;
    if (!callData(kStoragePlugin, "push", json::object(), data, err)) return false;
    key = data.value("key", std::string());
    if (key.empty()) return false;
    gen = (uint32_t)data.value("gen", 0u);
    done = data.value("done", false);
    body = data.value("body", std::string());
    return !body.empty();
}

void warmProcs() {
    json data;
    std::string err;
    callData(kProcPlugin, "warm", json::object(), data, err);
}

} // namespace rtinfo
