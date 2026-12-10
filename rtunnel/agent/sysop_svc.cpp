#include "sysop_common.hpp"

namespace {

static bool validSvcUnit(const std::string& unit) {
    if (unit.size() < 9 || unit.size() > 255) return false;
    if (unit.compare(unit.size() - 8, 8, ".service") != 0) return false;
    if (unit[0] == '-' || unit[0] == '.') return false;
    for (char c : unit) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) continue;
        if (c == '_' || c == '.' || c == '-' || c == ':' || c == '@' || c == '\\') continue;
        return false;
    }
    return true;
}

static bool validSvcVerbName(const std::string& v) {
    static const std::set<std::string> ok = {
        "start", "stop", "restart", "enable", "disable", "mask", "unmask",
    };
    return ok.count(v) > 0;
}

static std::string firstLine(const std::string& s) {
    std::string t = trim(s);
    size_t nl = t.find('\n');
    if (nl != std::string::npos) t = trim(t.substr(0, nl));
    return t;
}

json opSvcAction(const json& p) {
    std::string unit = getStr(p, "unit", 255);
    std::string verb = getStr(p, "verb", 16);
    if (!validSvcUnit(unit)) return fail("svc_action", "服务名不合法");
    if (!validSvcVerbName(verb)) return fail("svc_action", "动作不合法");

    // 与 agent 侧一致：所有动作都只排队，不等 systemd 跑完。
    // enable/disable/mask/unmask 的耗时主要在 daemon-reload，用 --no-reload
    // 先返回 ACK，reload 交给一个 detached 子进程补，避免把 helper 的单线程堵住。
    bool file_verb = verb == "enable" || verb == "disable" || verb == "mask" || verb == "unmask";
    std::vector<std::string> argv = {"systemctl", "--no-pager", "--no-ask-password", "--no-block"};
    if (file_verb) argv.push_back("--no-reload");
    argv.push_back(verb);
    argv.push_back(unit);
    CmdOut r = runCmd(argv, 15000, 16 * 1024);
    if (!r.ran) return fail("svc_action", r.error.empty() ? "systemctl 无法启动" : r.error);
    if (r.timed_out) return fail("svc_action", "systemctl 执行超时");
    if (r.exit_code != 0) {
        std::string why = firstLine(r.err);
        if (why.empty()) why = firstLine(r.out);
        return fail("svc_action", why.empty() ? ("systemctl " + verb + " 失败") : why);
    }
    if (file_verb) {
        pid_t child = fork();
        if (child == 0) {
            setsid();
            for (int fd = 3; fd < 256; ++fd) close(fd);
            execlp("systemctl", "systemctl", "daemon-reload", (char*)NULL);
            _exit(127);
        }
    }
    json d;
    d["unit"] = unit;
    d["verb"] = verb;
    return okData("svc_action", d);
}

json opSvcLogs(const json& p) {
    std::string unit = getStr(p, "unit", 255);
    if (!validSvcUnit(unit)) return fail("svc_logs", "服务名不合法");
    long long lines = 200;
    if (p.is_object() && p.contains("lines") && !getInt(p, "lines", lines))
        return fail("svc_logs", "行数需要是数字");
    if (lines < 20) lines = 20;
    if (lines > 500) lines = 500;

    CmdOut r = runCmd({"journalctl", "-u", unit, "-n", std::to_string(lines), "--no-pager",
                       "--no-hostname", "-o", "short-iso"},
                      15000, 256 * 1024);
    if (!r.ran) return fail("svc_logs", r.error.empty() ? "journalctl 无法启动" : r.error);
    if (r.timed_out) return fail("svc_logs", "读取日志超时");
    if (r.exit_code != 0) {
        std::string why = firstLine(r.err);
        if (why.empty()) why = firstLine(r.out);
        return fail("svc_logs", why.empty() ? "读取日志失败" : why);
    }
    json d;
    d["unit"] = unit;
    if (r.out.find("No journal files were found.") != std::string::npos ||
        r.out.find("-- No entries --") != std::string::npos) {
        d["text"] = "";
        d["note"] = "该设备未保留 journal 日志";
    }
    else {
        d["text"] = r.out;
    }
    return okData("svc_logs", d);
}

} // namespace

namespace rtsysop {

json runGroupSvc(const std::string& op, const json& params) {
    return runGuarded(op, params, [&]() -> json {
        if (op == "svc_action") return opSvcAction(params);
        if (op == "svc_logs") return opSvcLogs(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    });
}

} // namespace rtsysop
