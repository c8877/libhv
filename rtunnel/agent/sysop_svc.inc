// 设备页每几秒拉一次列表；ARM 上两次 systemctl 不便宜，进程内缓存 3 秒。
// 服务动作成功后把缓存打掉，行内状态立刻能刷新出来。
static std::mutex g_svcListMu;
static std::chrono::steady_clock::time_point g_svcListAt;
static json g_svcListCache;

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
    {
        std::lock_guard<std::mutex> lk(g_svcListMu);
        g_svcListAt = std::chrono::steady_clock::time_point();   // 让下一次列表重新读 systemd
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

// 服务列表：给插件界面做「列表 + 行内启停」，不再让用户手填服务名。
// 只有 list-units 是必须的；list-unit-files 用来补「开机自启」状态，
// 老系统上没有这个子命令时降级成 "-"，不影响启停。
json opSvcList(const json&) {
    {
        std::lock_guard<std::mutex> lk(g_svcListMu);
        if (!g_svcListCache.is_null() &&
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - g_svcListAt).count() < 3000) {
            return okData("svc_list", g_svcListCache);
        }
    }
    CmdOut r = runCmd({"systemctl", "--no-pager", "list-units", "--type=service", "--all",
                       "--no-legend", "--plain", "--no-block"},
                      20000, 512 * 1024);
    if (!r.ran) return fail("svc_list", r.error.empty() ? "systemctl 无法启动" : r.error);
    if (r.timed_out) return fail("svc_list", "读取服务列表超时");
    if (r.exit_code != 0) {
        std::string why = firstLine(r.err);
        if (why.empty()) why = firstLine(r.out);
        return fail("svc_list", why.empty() ? "systemctl 读取失败" : why);
    }

    std::map<std::string, std::string> enabled;
    CmdOut f = runCmd({"systemctl", "--no-pager", "list-unit-files", "--type=service",
                       "--no-legend", "--plain"},
                      20000, 512 * 1024);
    if (f.ran && f.exit_code == 0) {
        for (const auto& line : splitLines(f.out)) {
            if (line.empty() || line[0] == ' ') continue;
            std::istringstream ls(line);
            std::string unit, state;
            if (!(ls >> unit >> state)) continue;
            if (unit.size() <= 8 || unit.compare(unit.size() - 8, 8, ".service") != 0) continue;
            enabled[unit] = state;
        }
    }

    json rows = json::array();
    long long total = 0;
    const size_t kMaxRows = 400;   // 桌面发行版动辄两三百个 unit，页面不做服务端分页
    for (const auto& line : splitLines(r.out)) {
        if (line.empty() || line[0] == ' ') continue;
        std::istringstream ls(line);
        std::string unit, load, active, sub;
        if (!(ls >> unit >> load >> active >> sub)) continue;
        if (unit.size() <= 8 || unit.compare(unit.size() - 8, 8, ".service") != 0) continue;
        std::string desc;
        std::getline(ls, desc);
        ++total;
        if (rows.size() >= kMaxRows) continue;
        json x;
        x["unit"] = unit;
        x["load"] = load;
        x["active"] = active;
        x["sub"] = sub;
        x["description"] = trim(desc);
        auto it = enabled.find(unit);
        x["enabled"] = it == enabled.end() ? "-" : it->second;
        rows.push_back(x);
    }

    json d;
    d["rows"] = rows;
    d["count"] = (long long)rows.size();
    d["total"] = total;
    if (total > (long long)rows.size()) d["truncated"] = true;
    {
        std::lock_guard<std::mutex> lk(g_svcListMu);
        g_svcListCache = d;
        g_svcListAt = std::chrono::steady_clock::now();
    }
    return okData("svc_list", d);
}
