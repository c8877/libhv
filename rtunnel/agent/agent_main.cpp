// agent 入口：构造、命令行解析、信号处理与启动顺序。
#include "agent_app.hpp"
#include "plugin/plugin_manager.hpp"
#include "agent_util.hpp"
#include "ota_internal.hpp"
#include "sysop_service.hpp"

#include "common/device_fp.hpp"
#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "common/token_util.hpp"
#include "hversion.h"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

#include <signal.h>
#include <unistd.h>

#ifdef RTUNNEL_AGENT_WEB
#include "agent_web.hpp"
#endif

// ---------------------------------------------------------------- 入口

AgentApp::AgentApp() = default;

// 指纹文件：安装期以 root 采集（能读 0400 的 DMI），运行时只读它。
// agent 降权到普通用户后读不到 DMI，若运行时重新采集，摘要会和安装时算的不一致。
static std::string fpFilePath() {
    const char* p = getenv("RTUNNEL_FP_FILE");
    if (p != nullptr && p[0] != 0) return std::string(p);
    return std::string("/opt/data/etc/rtunnel-agent.fp");
}

int AgentApp::run(int argc, char** argv) {
    // 安装器与 OTA 使用同一份编译期兼容指纹；不会把版本号相同误当成协议兼容。
    if (argc == 2 && strcmp(argv[1], "--helper-id") == 0) {
        puts(rtsysop::rootHelperId());
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--check-helper") == 0) {
        std::string err;
        if (!rtsysop::rootHelperProbe(err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        // 只验证 helper 本身，不依赖 sysop 插件（插件此时还没加载）
        return 0;
    }
    started_ms_ = agentMonotonicMs();
    for (int i = 0; i < argc; ++i) {
        if (i) args_line += " ";
        args_line += argv[i];
    }
    saved_argv.assign(argv, argv + argc);
    // root 辅助模式只存在于独立且 root 拥有的 rtunnel-agent-root，不能从
    // rtunnel 用户可写的主程序路径启动特权 socket 服务。
    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--sysop-root") == 0) return 2;
    std::string log_file;
    unsigned    log_max_mb = 32;
    bool        log_json = false;
#ifdef RTUNNEL_AGENT_WEB
    // 合并 lite/web 为同一个 unit 后，带 Web 的构建默认开启本地页；
    // 配置文件里的 local_web 可以改地址或设为 false 关闭。
    web_listen = "127.0.0.1:8080";
    web_enabled = 1;
#endif
    {
        char buf[4096];
        ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            self_path = buf;
        }
    }
    {
        const char* pfx = getenv("RTUNNEL_AGENT_PREFIX");
        app_prefix_ = (pfx && pfx[0]) ? pfx : "/opt/rtunnel/agent";
    }
    std::vector<std::string> servers;
    int print_fp = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--server") == 0 && i + 1 < argc) {
            servers.push_back(argv[++i]);
        }
        else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        }
        else if (strcmp(argv[i], "--devid") == 0 && i + 1 < argc) {
            snprintf(devid, sizeof(devid), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--allow") == 0 && i + 1 < argc) {
            char buf[256];
            snprintf(buf, sizeof(buf), "%s", argv[++i]);
            char* save = NULL;
            for (char* p = strtok_r(buf, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
                if (nallow < (int)(sizeof(allow_ports) / sizeof(int))) {
                    allow_ports[nallow++] = atoi(p);
                }
            }
        }
        else if (strcmp(argv[i], "--allow-all") == 0) {
            allow_all = 1;
        }
        else if (strcmp(argv[i], "--config-file") == 0 && i + 1 < argc) {
            config_file = argv[++i];
        }
        else if (strcmp(argv[i], "--file-dir") == 0 && i + 1 < argc) {
            file_dir = argv[++i];
        }
        else if (strcmp(argv[i], "--allow-tty") == 0 && i + 1 < argc) {
            snprintf(allow_tty, sizeof(allow_tty), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--allow-shell") == 0) {
            allow_shell = 1;
        }
        else if (strcmp(argv[i], "--allow-exec") == 0 && i + 1 < argc) {
            allow_exec = argv[++i];
        }
        else if (strcmp(argv[i], "--exec-timeout") == 0 && i + 1 < argc) {
            exec_timeout_ms = atoi(argv[++i]);
            if (exec_timeout_ms < 1000) exec_timeout_ms = 1000;
            if (exec_timeout_ms > 300000) exec_timeout_ms = 300000;
        }
        else if (strcmp(argv[i], "--exec-max-bytes") == 0 && i + 1 < argc) {
            exec_max_bytes = atoi(argv[++i]);
            if (exec_max_bytes < 1024) exec_max_bytes = 1024;
            if (exec_max_bytes > 4 * 1024 * 1024) exec_max_bytes = 4 * 1024 * 1024;
        }
        else if (strcmp(argv[i], "--allow-ota") == 0) {
            allow_ota = 1;
        }
        else if (strcmp(argv[i], "--local-web") == 0) {
#ifdef RTUNNEL_AGENT_WEB
            if (i + 1 < argc && argv[i + 1][0] != '-')
                web_listen = argv[++i];
            else
                web_listen = "127.0.0.1:8080";
            web_enabled = 1;
#else
            // 老 web unit 会传 --local-web；lite 包升级到 web 设备时忽略而不是退出，
            // 否则服务会 crash loop，设备再也无法通过 relay 完成下一次 OTA。
            if (i + 1 < argc && argv[i + 1][0] != '-') ++i;
            fprintf(stderr, "[agent] --local-web ignored: binary built without local web\n");
#endif
        }
        else if (strcmp(argv[i], "--file-root") == 0 && i + 1 < argc) {
            file_root = argv[++i];
        }
        else if (strcmp(argv[i], "--file-rw") == 0) {
            file_rw = 1;
        }
        else if (strcmp(argv[i], "--file-ro") == 0) {
            file_rw = 0;
        }
        else if (strcmp(argv[i], "--file-max-mb") == 0 && i + 1 < argc) {
            file_max_mb = atoi(argv[++i]);
        }
        else if (strcmp(argv[i], "--file-token") == 0 && i + 1 < argc) {
            file_token = argv[++i];
        }
        else if (strcmp(argv[i], "--web-token") == 0 && i + 1 < argc) {
            web_token = argv[++i];
        }
        else if (strcmp(argv[i], "--print-fingerprint") == 0) {
            print_fp = 1;
        }
        else if (strcmp(argv[i], "--version") == 0) {
            printf("%s\n", hv_version());
            return 0;
        }
        else if (strcmp(argv[i], "--dtk") == 0 && i + 1 < argc) {
            dtk = argv[++i];
        }
        else if (strcmp(argv[i], "--dtk-file") == 0 && i + 1 < argc) {
            dtk_file = argv[++i];
        }
        else if (strcmp(argv[i], "--max-idle") == 0 && i + 1 < argc) {
            max_idle = atoi(argv[++i]);
        }
        else if (strcmp(argv[i], "--tls-ca") == 0 && i + 1 < argc) {
            snprintf(tls_ca, sizeof(tls_ca), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--tls-cert") == 0 && i + 1 < argc) {
            snprintf(tls_cert, sizeof(tls_cert), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--tls-key") == 0 && i + 1 < argc) {
            snprintf(tls_key, sizeof(tls_key), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--tls-sni") == 0 && i + 1 < argc) {
            snprintf(tls_sni, sizeof(tls_sni), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--log-level") == 0) {
            const char* v = i + 1 < argc ? argv[++i] : nullptr;
            int level = v ? logParseLevel(v) : -1;
            if (level < 0) {
                fprintf(stderr, "--log-level 需要 debug|info|warn|error|off\n");
                return 1;
            }
            logSetLevel(level);
        }
        else if (strcmp(argv[i], "--verbose") == 0) {
            logSetLevel(RTLOG_DEBUG);
        }
        else if (strcmp(argv[i], "--log-json") == 0) {
            log_json = true;
        }
        else if (strcmp(argv[i], "--log-file") == 0 && i + 1 < argc) {
            log_file = argv[++i];
        }
        else if (strcmp(argv[i], "--log-max-mb") == 0 && i + 1 < argc) {
            int n = atoi(argv[++i]);
            log_max_mb = n < 0 ? 0u : (unsigned)n;
        }
        else {
            fprintf(stderr,
                    "Usage: %s [--devid ID] [--server H[:P] ...] [--port P] [--allow 22,80] [--allow-all]\n"
                    "          [--config-file FILE] [--allow-shell [--max-idle SEC]] [--allow-ota]\n"
                    "          [--devid ID] 设备 ID；省略时用本机网卡 MAC（去掉冒号）\n"
                    "          [--dtk TOKEN | --dtk-file FILE] 设备连接令牌（一键安装写入，配合设备指纹）\n"
                    "          [--print-fingerprint] 打印本机设备指纹与分量后退出\n"
                    "          [--allow-tty /dev/ttyS0,/dev/ttyS1] [--log-level LEVEL] [--verbose]\n"
                    "          [--log-file PREFIX [--log-max-mb N]] [--log-json]\n"
#ifdef RTUNNEL_AGENT_WEB
                    "          [--local-web [ADDR:]PORT]\n"
#endif
                    "          [--file-dir DIR] [--file-root DIR] [--file-rw|--file-ro] [--file-max-mb N] [--file-token T]\n"
                    "          [--web-token T]\n"
                    ""
                    "       --server 可重复或逗号分隔，故障时按顺序自动切换（最多 8 个）\n",
                    argv[0]);
            return 1;
        }
    }
    logSetJson(log_json);
    if (!log_file.empty()) logSetFile(log_file.c_str(), log_max_mb);
    if (print_fp) {
        rtfp::DeviceFp fp = rtfp::collect();
        printf("fingerprint %s\n", fp.hash.c_str());
        printf("source %s\n", fp.source.c_str());
        printf("components %s\n", fp.json().c_str());
        return 0;
    }
    if (devid[0] == '\0') {
        // 不显式给设备 ID 时用第一块物理网卡的 MAC（去掉分隔符）：
        // 同一块板子重装、OTA 之后还是同一个 ID，部署作业也按这个规则算。
        std::string mac = rtfp::firstMac();
        std::string got;
        for (unsigned char c : mac) {
            if (isxdigit(c)) got += (char)tolower(c);
        }
        if (got.empty() || got.size() > 63) {
            fprintf(stderr, "--devid 未指定，且读不到可用的网卡 MAC\n");
            return 1;
        }
        snprintf(devid, sizeof(devid), "%s", got.c_str());
        logf_("[agent] --devid 未指定，使用网卡 MAC %s", devid);
    }

    // dtk 可以放文件（一键安装用 0600），也可以直接 --dtk；进程参数里不留明文
    if (dtk.empty() && !dtk_file.empty()) {
        std::ifstream tf(dtk_file);
        if (!tf) {
            fprintf(stderr, "--dtk-file: 读不到 %s\n", dtk_file.c_str());
            return 1;
        }
        std::getline(tf, dtk);
        size_t b = dtk.find_first_not_of(" \t\r\n");
        size_t e = dtk.find_last_not_of(" \t\r\n");
        dtk = (b == std::string::npos) ? std::string() : dtk.substr(b, e - b + 1);
    }
    if (!dtk.empty() && !rtutil::isDeviceToken(dtk)) {
        fprintf(stderr, "--dtk: 格式不对，期望 dtk- 开头\n");
        return 1;
    }

    // 指纹在启动时定一次：优先用安装期落盘的分量（普通用户读不到 DMI）
    {
        rtfp::DeviceFp fp = rtfp::collectPersistent(fpFilePath());
        fingerprint_hash = fp.hash;
        fingerprint_source = fp.source;
        fingerprint_json = fp.json();
        if (!fingerprint_hash.empty()) {
            logf_("[agent] fingerprint %s (%s)", fingerprint_hash.substr(0, 16).c_str(),
                  fingerprint_source.c_str());
        }
        else {
            logf_("[agent] fingerprint unavailable: no stable machine id or MAC");
        }
    }
    // 普通设备默认必须带 dtk；只有 relay 准入等级 0（不认证）允许裸连。
    // 这里不退出：等级由 relay 侧配置，agent 无法预知；连接失败会带
    // 「device token required」，比启动时直接失败更容易排查。
    // 例外还有 devid = a:<user> 的按需 agent（由 relay 自己拉起，复用客户端证书）。
    const bool ondemand_agent = strncmp(devid, "a:", 2) == 0;
    if (dtk.empty() && !ondemand_agent) {
        logf_w_("[agent] 未配置 --dtk/--dtk-file：只能连接准入等级 0 的 relay；"
                "若被拒绝请检查管理台「接入安全等级」");
    }
    if (!dtk.empty()) {
        if (fingerprint_hash.empty()) {
            fprintf(stderr, "设备指纹采集失败，无法用 dtk 认证；请检查 /etc/machine-id 或网卡\n");
            return 1;
        }
        // TunnelLink 的 AUTH 载荷：agent 用 auth_type=2 + dtk
        snprintf(auth_token, sizeof(auth_token), "%s", dtk.c_str());
        logf_("[agent] device token %.12s… (fingerprint %s)", dtk.c_str(),
              fingerprint_hash.substr(0, 16).c_str());
    }

    {
        std::string spec, err;
        for (auto& s : servers) {
            if (!spec.empty()) spec += ",";
            spec += s;
        }
        if (spec.empty()) spec = "127.0.0.1";
        if (!tunnel_parse_endpoints(spec, port, endpoints, err)) {
            fprintf(stderr, "--server: %s\n", err.c_str());
            return 1;
        }
        host = endpoints[0].host.c_str();
        bootstrap_endpoints = endpoints;   // 配置文件损坏/列表被推错时的兜底
    }

    hloop_t* lp = hloop_new(0);
    last_active_ms = hloop_now_ms(lp);
    // CPU 采样给 sysinfo/设备列表的资源列用，常驻 agent 也需要，不能只在按需模式里起
    agentSampleCpu(this);
    htimer_t* cpu_timer = htimer_add(
        lp, [](htimer_t* t) { agentSampleCpu((AgentApp*)hevent_userdata(t)); }, 1000, INFINITE);
    hevent_set_userdata(cpu_timer, this);
    if (max_idle > 0) {
        htimer_t* idle_timer = htimer_add(
            lp,
            [](htimer_t* t) {
                auto* app = (AgentApp*)hevent_userdata(t);
                uint64_t now = hloop_now_ms(app->loop);
                if (app->streams != NULL) {
                    app->last_active_ms = now;
                    app->had_stream = 1;
                    app->idle_since_ms = 0;
                    return;
                }
                if (app->had_stream) {
                    // 按需 agent：最后一个会话结束后 2s 退出
                    if (!app->idle_since_ms) app->idle_since_ms = now;
                    if (now - app->idle_since_ms >= 2000) {
                        logf_("[agent] no sessions, exiting (on-demand agent)");
                        hloop_stop(app->loop);
                    }
                    return;
                }
                if (now - app->last_active_ms >= (uint64_t)app->max_idle * 1000) {
                    logf_("[agent] idle %ds, exiting (on-demand agent)", app->max_idle);
                    hloop_stop(app->loop);
                }
            },
            1000, INFINITE);
        hevent_set_userdata(idle_timer, this);
    }
    htimer_t* part_timer = htimer_add(
        lp,
        [](htimer_t* t) {
            auto* app = (AgentApp*)hevent_userdata(t);
            app->cleanupParts(app->file_dir, time(NULL) - 24 * 3600);
        },
        3600 * 1000, INFINITE);
    hevent_set_userdata(part_timer, this);
    loadConfig();
    {
        // 插件目录放在设备数据区；测试/临时前缀用环境变量覆盖。
        // 随包插件跟 agent 二进制走（bin/../plugins），现场安装的放 primary。
        std::string etc = config_file;
        size_t sl = etc.find_last_of('/');
        if (sl == std::string::npos) etc = ".";
        else if (sl > 0) etc.resize(sl);
        std::string data_root = etc;
        size_t sl2 = data_root.find_last_of('/');
        if (sl2 != std::string::npos && sl2 > 0) data_root.resize(sl2);
        rtplug::Config pc;
        const char* pd = getenv("RTUNNEL_PLUGIN_DIR");
        const char* ps = getenv("RTUNNEL_PLUGIN_STATE");
        pc.primary_dir = (pd && pd[0]) ? pd : data_root + "/plugins";
        // 状态文件放在可写的插件目录里：/opt/data/etc 通常是 root:rtunnel 0750，
        // agent 以 rtunnel 运行时无法原子替换（rename 需要目录写权限）。
        pc.state_file = (ps && ps[0]) ? ps : pc.primary_dir + "/plugins.json";
        std::string bin = self_path.substr(0, self_path.find_last_of('/'));
        // 统一布局：随包插件在 plugins/agent/<id>；保留 plugins/<id> 兼容旧包
        pc.bundled_dirs.push_back(bin + "/../plugins/agent");
        pc.bundled_dirs.push_back(bin + "/plugins/agent");
        pc.bundled_dirs.push_back(bin + "/../plugins");
        pc.bundled_dirs.push_back(bin + "/plugins");
        pc.host_version = hv_version();
        pc.arch = otaHostArch();
        // 插件按需加载 + 空闲卸载：没有页面在用就不占内存、不起采样线程。
        // RTUNNEL_PLUGIN_EAGER=1 退回「启动全部加载」，RTUNNEL_PLUGIN_IDLE_TTL_MS 调空闲时长。
        const char* eager = getenv("RTUNNEL_PLUGIN_EAGER");
        pc.on_demand = !(eager && eager[0] == '1');
        const char* ttl = getenv("RTUNNEL_PLUGIN_IDLE_TTL_MS");
        if (ttl && ttl[0]) {
            long long v = atoll(ttl);
            if (v >= 0) pc.idle_ttl_ms = v;
        }
        rtplug::initAgent(pc);
    }
    // 空闲回收定时器：每 30s 摘掉没人用的插件（不动 enabled，下次调用自动加载）。
    htimer_t* reap_timer = htimer_add(
        lp, [](htimer_t*) { rtplug::reapIdle(); }, 30000, INFINITE);
    hevent_set_userdata(reap_timer, this);
    // 一次性迁移：旧版本的采样配置保存在 rtunnel-agent.json 的 metrics.series；
    // 插件已有 series.json 时不覆盖，只有插件还是默认配置时把旧列表灌进去。
    // 先看旧配置里有没有东西要迁：没有就不调用插件，避免启动就把采样插件拉起来。
    {
        bool has_legacy = false;
        std::string legacy_js;
        {
            std::ifstream cf(config_file);
            if (cf) legacy_js.assign((std::istreambuf_iterator<char>(cf)), std::istreambuf_iterator<char>());
        }
        auto cj = nlohmann::json::parse(legacy_js, nullptr, false);
        has_legacy = !cj.is_discarded() && cj.is_object() && cj.contains("metrics") &&
                     cj["metrics"].is_object() && cj["metrics"].contains("series") &&
                     cj["metrics"]["series"].is_array() && !cj["metrics"]["series"].empty();
        if (has_legacy) {
            rtplug::CallResult cr = rtplug::call("sysinfo-metrics", "series_config", "{}");
            auto res = nlohmann::json::parse(cr.body, nullptr, false);
            if (!res.is_discarded() && res.value("ok", false) &&
                res["data"].value("source", std::string()) == "default") {
                {
                    nlohmann::json sp;
                    sp["series"] = cj["metrics"]["series"];
                    // revision 0 仅用于标记这是一次整体替换
                    rtplug::CallResult mr = rtplug::call("sysinfo-metrics", "series_set", sp.dump());
                    auto mj = nlohmann::json::parse(mr.body, nullptr, false);
                    if (!mj.is_discarded() && mj.value("ok", false)) {
                        logf_("[agent] migrated legacy metrics.series -> sysinfo-metrics");
                    }
                    else {
                        logf_w_("[agent] legacy metrics.series migration failed: %s",
                                mj.is_discarded() ? mr.body.c_str() : "plugin error");
                    }
                }
            }
        }
    }
    if (otaUnderSystemd() && hasOtaPending()) {
        logf_("[agent] ota pending: waiting for relay before commit");
        htimer_t* ota_wd = htimer_add(
            lp,
            [](htimer_t* t) {
                auto* app = (AgentApp*)hevent_userdata(t);
                if (!app->ota_connected_) {
                    logf_("[agent] ota: relay not reached in 45s, exiting for boot-check rollback");
                    _exit(1);
                }
            },
            45000, 1);
        hevent_set_userdata(ota_wd, this);
    }
    {
        std::string ferr;
        int frc = applyFileConfig(file_root, file_rw, file_max_mb, file_enabled, ferr);
        if (!file_enabled)
            logf_("[agent] file service disabled by config");
        else if (frc != 0)
            logf_("[agent] file service disabled: %s", ferr.c_str());
        else
            logf_("[agent] file root %s (%s)", fs_.root().c_str(), fs_.writable() ? "rw" : "ro");
    }
    init(lp);
#ifdef RTUNNEL_AGENT_WEB
    if (web_enabled) {
        web_token = ensureWebToken();
        // 只有启用本地页才预热：没有本地页时进程/服务缓存没人用，
        // 常驻这几 MB 不值得。relay 打开设备详情页会自己发 WARM_REQ。
        requestWarm(60000);
        // 先产出一份快照再起 HTTP，避免首屏拿到 "not ready"
        refreshWebSnapshot();
        std::string werr;
        if (agentWebStart(this, web_listen, werr) != 0) {
            // 本地页是辅助能力，端口被占用时不拖垮隧道/OTA
            fprintf(stderr, "[agent] local web disabled: %s\n", werr.c_str());
            web_enabled = 0;
            web_listen.clear();
        }
        else {
            logf_("[agent] local web on %s", web_listen.c_str());
            htimer_t* web_timer = htimer_add(
                lp, [](htimer_t* t) { ((AgentApp*)hevent_userdata(t))->refreshWebSnapshot(); }, 2000, INFINITE);
            hevent_set_userdata(web_timer, this);
        }
    }
#endif
    hloop_run(lp);
    pluginStop();
    queryStop();
    execStop();
#ifdef RTUNNEL_AGENT_WEB
    if (web_enabled) agentWebStop();
#endif
    fs_.close();
    hloop_free(&lp);
    return 0;
}
