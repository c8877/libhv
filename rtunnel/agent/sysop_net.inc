// /sys 里的计数器是小整数，读不到按 0 处理
static unsigned long long sysUll(const std::string& path) {
    std::string v = readFile(path, 64);
    if (v.empty()) return 0;
    return strtoull(v.c_str(), nullptr, 10);
}

json opIp(const json& p) {
    std::string scope = getStr(p, "scope", 16);
    if (scope.empty()) scope = "addr";
    if (scope != "addr" && scope != "route" && scope != "link" && scope != "neigh")
        return fail("ip", "不支持的 scope");
    if (!toolExists("ip")) return fail("ip", toolError("ip"));

    std::vector<std::string> argv;
    argv.push_back("ip");
    argv.push_back("-j");
    argv.push_back(scope);
    argv.push_back("show");
    CmdOut r = runCmd(argv, 4000, 65536);

    json rows = json::array();
    bool parsed = false;
    if (r.ran && r.exit_code == 0 && !r.out.empty()) {
        json doc = json::parse(r.out, nullptr, false);
        if (!doc.is_discarded() && doc.is_array()) {
            parsed = true;
            for (size_t i = 0; i < doc.size(); ++i) {
                const json& e = doc[i];
                if (scope == "addr") {
                    std::string ifname = e.value("ifname", std::string());
                    const json& ai = e.contains("addr_info") ? e["addr_info"] : json::array();
                    for (size_t k = 0; k < ai.size(); ++k) {
                        json row;
                        row["ifname"] = ifname;
                        row["family"] = ai[k].value("family", std::string());
                        row["address"] = ai[k].value("local", std::string());
                        int plen = ai[k].value("prefixlen", 0);
                        row["prefixlen"] = plen;
                        // 删除地址时直接用这一份，不必让前端再拼一次
                        row["cidr"] = row["address"].get<std::string>() + "/" + std::to_string(plen);
                        row["scope"] = ai[k].value("scope", std::string());
                        rows.push_back(row);
                    }
                } else if (scope == "link") {
                    json row;
                    row["ifname"] = e.value("ifname", std::string());
                    row["state"] = e.value("operstate", std::string());
                    row["mtu"] = e.value("mtu", 0);
                    row["mac"] = e.value("address", std::string());
                    // 计数器与速率只在 /sys 里，ip -j 不带。现场排查掉包/限速时要用到。
                    const std::string base = "/sys/class/net/" + row["ifname"].get<std::string>();
                    row["rx_bytes"] = sysUll(base + "/statistics/rx_bytes");
                    row["tx_bytes"] = sysUll(base + "/statistics/tx_bytes");
                    row["rx_errors"] = sysUll(base + "/statistics/rx_errors");
                    row["tx_errors"] = sysUll(base + "/statistics/tx_errors");
                    long speed = (long)sysUll(base + "/speed");
                    row["speed_mbps"] = speed > 0 ? speed : 0;
                    // 表格只放一列「错误」：收/发错误之和，点开详情才知道是哪边
                    row["errors"] = row["rx_errors"].get<unsigned long long>() +
                                    row["tx_errors"].get<unsigned long long>();
                    rows.push_back(row);
                } else if (scope == "route") {
                    json row;
                    row["dst"] = e.value("dst", std::string("default"));
                    row["gateway"] = e.value("gateway", std::string());
                    row["dev"] = e.value("dev", std::string());
                    row["protocol"] = e.value("protocol", std::string());
                    row["metric"] = e.value("metric", 0);
                    rows.push_back(row);
                } else {
                    json row;
                    row["ip"] = e.value("dst", std::string());
                    row["dev"] = e.value("dev", std::string());
                    row["lladdr"] = e.value("lladdr", std::string());
                    // ip -j neigh 的 state 是数组（如 ["STALE"]），旧内核可能是字符串
                    if (e.contains("state")) {
                        if (e["state"].is_array() && !e["state"].empty())
                            row["state"] = e["state"][0].is_string() ? e["state"][0].get<std::string>() : std::string();
                        else if (e["state"].is_string())
                            row["state"] = e["state"].get<std::string>();
                        else
                            row["state"] = std::string();
                    } else {
                        row["state"] = std::string();
                    }
                    rows.push_back(row);
                }
            }
        }
    }

    json d;
    d["scope"] = scope;
    d["rows"] = rows;
    d["parsed"] = parsed;
    if (!parsed) {
        CmdOut t = runCmd(std::vector<std::string>{"ip", scope, "show"}, 4000, 32768);
        d["text"] = clip(t.out.empty() ? t.err : t.out, 12000);
    }
    return okData("ip", d);
}

// 按只读诊断与写配置拆成两个片段，顺序 include 展开；都在同一个匿名命名空间里。
#include "sysop_net_diag.inc"
#include "sysop_net_config.inc"
