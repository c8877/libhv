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

// 开机自启状态：文件系统比 systemctl 快两个数量级。
// 这块板子上 `systemctl list-unit-files` 要 3–4 秒（要逐个 stat 所有 unit 文件），
// 而读 /etc/systemd/system/*.wants 是毫秒级。语义对齐 systemctl is-enabled：
//   masked  = /etc/systemd/system/<unit> 软链到 /dev/null
//   enabled = 某个 *.wants / *.requires 目录里有该 unit 的链接
//   static  = 单元文件没有 [Install] 段（只能被依赖拉起，不能 enable）
//   disabled= 有 [Install] 但没有链接
static std::mutex g_wantsMu;
static std::set<std::string> g_wantsUnits;
static std::chrono::steady_clock::time_point g_wantsAt;

static void loadWantsLocked() {
    g_wantsUnits.clear();
    // /run/systemd/system 下的是「本次开机临时 enable」（systemctl enable --runtime），
    // 界面统一显示成已启用，不为此多造一个状态。
    static const char* kRoots[] = {"/etc/systemd/system", "/run/systemd/system"};
    for (size_t r = 0; r < sizeof(kRoots) / sizeof(kRoots[0]); ++r) {
        std::string root = kRoots[r];
        std::vector<std::string> dirs = listDir(root);
        for (const auto& d : dirs) {
            bool wants = d.size() > 6 && d.compare(d.size() - 6, 6, ".wants") == 0;
            bool req = d.size() > 9 && d.compare(d.size() - 9, 9, ".requires") == 0;
            if (!wants && !req) continue;
            std::vector<std::string> names = listDir(root + "/" + d);
            for (const auto& n : names) g_wantsUnits.insert(n);
        }
    }
    g_wantsAt = std::chrono::steady_clock::now();
}

static void invalidateSvcCaches() {
    {
        std::lock_guard<std::mutex> lk(g_svcListMu);
        g_svcListAt = std::chrono::steady_clock::time_point();
    }
    {
        std::lock_guard<std::mutex> lk(g_wantsMu);
        g_wantsAt = std::chrono::steady_clock::time_point();
    }
}

static std::string unitEnabledState(const std::string& unit) {
    char buf[512] = {0};
    std::string etc = "/etc/systemd/system/" + unit;
    ssize_t n = readlink(etc.c_str(), buf, sizeof(buf) - 1);
    if (n > 0) {
        std::string target(buf, (size_t)n);
        if (target == "/dev/null") return "masked";
    }
    {
        std::lock_guard<std::mutex> lk(g_wantsMu);
        bool stale = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::steady_clock::now() - g_wantsAt).count() > 30;
        if (g_wantsAt == std::chrono::steady_clock::time_point() || stale) loadWantsLocked();
        if (g_wantsUnits.count(unit)) return "enabled";
    }
    static const char* kDirs[] = {"/etc/systemd/system/", "/lib/systemd/system/", "/usr/lib/systemd/system/"};
    for (size_t i = 0; i < sizeof(kDirs) / sizeof(kDirs[0]); ++i) {
        std::string p = std::string(kDirs[i]) + unit;
        if (access(p.c_str(), F_OK) != 0) continue;
        std::string body = readFile(p, 32768);
        return body.find("[Install]") == std::string::npos ? "static" : "disabled";
    }
    return "-";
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
    // 动作改了 enable/disable/mask，列表和 wants 缓存都要失效
    invalidateSvcCaches();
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


    json rows = json::array();
    long long total = 0;
    const size_t kMaxRows = 400;   // 桌面发行版动辄两三百个 unit，页面不做服务端分页
    for (const auto& line : splitLines(r.out)) {
        if (line.empty() || line[0] == ' ') continue;
        std::istringstream ls(line);
        std::string unit, load, active, sub;
        if (!(ls >> unit >> load >> active >> sub)) continue;
        if (unit.size() <= 8 || unit.compare(unit.size() - 8, 8, ".service") != 0) continue;
        // not-found 是别的单元引用到但本机没装的服务，点了只会失败，不列出来
        if (load == "not-found") continue;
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
        // 开机状态直接从文件系统算，不再为它多跑一次 3–4 秒的 systemctl
        x["enabled"] = unitEnabledState(unit);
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
