// agent 插件宿主薄封装：注入 root helper 调用与 helper 指纹，其余走统一运行时。
#include "agent/plugin/plugin_manager.hpp"
#include "../root_helper.hpp"

#include <string>

#include "cpputil/json.hpp"

using nlohmann::json;

namespace rtplug {
namespace {

const char* agentRootCall(const char* op, const char* params, int timeout_ms) {
    static thread_local std::string out;
    if (!op) return "{\"ok\":false,\"error\":\"bad op\"}";
    json p = params ? json::parse(params, nullptr, false) : json::object();
    if (p.is_discarded() || !p.is_object()) p = json::object();
    (void)timeout_ms;
    std::string err;
    json r = rtsysop::callRootHelper(op, p, err);
    if (r.is_null()) r = json{{"ok", false}, {"error", err}};
    out = r.dump();
    return out.c_str();
}

const char* agentHelperId() { return rtsysop::rootHelperId(); }

} // namespace

void initAgent(Config& cfg) {
    cfg.kind = "agent";
    cfg.allow_stream = true;
    cfg.root_call = agentRootCall;
    cfg.helper_id = agentHelperId;
    rtsysop::setHostHelperId(rtsysop::rootHelperId());
    init(cfg);
}

} // namespace rtplug
