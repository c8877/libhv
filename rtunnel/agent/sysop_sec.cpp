#include "sysop_common.hpp"

namespace {

struct FwChain {
    std::string id;
    std::string table;
    std::string chain;
    std::string hint;
};
struct FwRule {
    std::string id;
    std::string chain;
    std::string spec;
};

std::string fwJoin(const std::vector<std::string>& parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += '|';
        out += parts[i];
    }
    return out;
}

std::vector<std::string> fwSplit(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find('|', i);
        if (j == std::string::npos) j = s.size();
        out.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}

bool validFwTokens(const std::string& spec, std::vector<std::string>& toks) {
    if (spec.empty() || spec.size() > 240) return false;
    if (spec.find('"') != std::string::npos || spec.find('\'') != std::string::npos) return false;
    toks = splitWs(spec);
    if (toks.empty() || toks.size() > 24) return false;
    for (size_t i = 0; i < toks.size(); ++i) {
        for (size_t k = 0; k < toks[i].size(); ++k) {
            char c = toks[i][k];
            if (isalnum((unsigned char)c)) continue;
            if (strchr("_.:/%!<>=+,-@", c) != NULL) continue;
            return false;
        }
    }
    return true;
}

bool collectIptables(std::vector<FwChain>& chains, std::vector<FwRule>& rules,
                     json& sections, std::string& err) {
    const char* tables[] = {"filter", "nat"};
    std::string text;
    for (size_t t = 0; t < sizeof(tables) / sizeof(tables[0]); ++t) {
        CmdOut r = runCmd(std::vector<std::string>{"iptables", "-t", tables[t], "-S"}, 4000, 32768);
        if (!r.ran || r.exit_code != 0) {
            if (err.empty()) err = trim(r.err.empty() ? r.out : r.err);
            continue;
        }
        text += "# " + std::string(tables[t]) + "\n" + r.out;
        std::vector<std::string> lines = splitLines(r.out);
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string ln = trim(lines[i]);
            if (ln.compare(0, 3, "-P ") == 0) {
                std::vector<std::string> w = splitWs(ln);
                if (w.size() < 3) continue;
                FwChain c;
                c.id = fwJoin(std::vector<std::string>{"ipt", tables[t], w[1]});
                c.table = tables[t];
                c.chain = w[1];
                c.hint = "policy " + w[2];
                chains.push_back(c);
            } else if (ln.compare(0, 3, "-N ") == 0) {
                std::string name = trim(ln.substr(3));
                if (name.empty()) continue;
                FwChain c;
                c.id = fwJoin(std::vector<std::string>{"ipt", tables[t], name});
                c.table = tables[t];
                c.chain = name;
                c.hint = "自定义链";
                chains.push_back(c);
            } else if (ln.compare(0, 3, "-A ") == 0) {
                std::vector<std::string> w = splitWs(ln.substr(3));
                if (w.size() < 2) continue;
                std::string spec = trim(ln.substr(3 + w[0].size()));
                FwRule rule;
                rule.id = fwJoin(std::vector<std::string>{"ipt", tables[t], w[0], spec});
                rule.chain = w[0];
                rule.spec = spec;
                rules.push_back(rule);
            }
        }
    }
    if (!text.empty()) {
        json s;
        s["title"] = "iptables -S";
        s["text"] = clip(text, 12000);
        sections.push_back(s);
    }
    return !text.empty();
}

bool collectNft(std::vector<FwChain>& chains, std::vector<FwRule>& rules,
                json& sections, std::string& err) {
    CmdOut r = runCmd(std::vector<std::string>{"nft", "-a", "list", "ruleset"}, 5000, 65536);
    if (!r.ran || r.exit_code != 0) {
        err = trim(r.err.empty() ? r.out : r.err);
        return false;
    }
    std::string family, table, chain;
    int depth = 0;   // table=1, chain=2，set/map 等嵌套块再加深
    std::vector<std::string> lines = splitLines(r.out);
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string ln = trim(lines[i]);
        if (ln.empty()) continue;
        if (ln.compare(0, 6, "table ") == 0) {
            std::vector<std::string> w = splitWs(ln);
            if (w.size() >= 3) {
                family = w[1];
                table = w[2];
                if (!table.empty() && table[table.size() - 1] == '{')
                    table.resize(table.size() - 1);
                chain.clear();
            }
        } else if (ln.compare(0, 6, "chain ") == 0 && !table.empty()) {
            std::string name = trim(ln.substr(6));
            if (!name.empty() && name[name.size() - 1] == '{')
                name = trim(name.substr(0, name.size() - 1));
            if (!name.empty()) {
                chain = name;
                FwChain c;
                c.id = fwJoin(std::vector<std::string>{"nft", family, table, chain});
                c.table = table;
                c.chain = chain;
                c.hint = family;
                chains.push_back(c);
            }
        } else if (!chain.empty()) {
            size_t h = ln.find("# handle ");
            if (h != std::string::npos) {
                std::string spec = trim(ln.substr(0, h));
                std::string handle = trim(ln.substr(h + 9));
                if (!spec.empty() && !handle.empty() &&
                    handle.find_first_not_of("0123456789") == std::string::npos) {
                    FwRule rule;
                    rule.id = fwJoin(std::vector<std::string>{"nft", family, table, chain, handle});
                    rule.chain = chain;
                    rule.spec = spec;
                    rules.push_back(rule);
                }
            }
        }
        for (size_t k = 0; k < ln.size(); ++k) {
            if (ln[k] == '{') ++depth;
            else if (ln[k] == '}') --depth;
        }
        if (depth < 2) chain.clear();
        if (depth < 1) {
            family.clear();
            table.clear();
            depth = 0;
        }
    }
    json s;
    s["title"] = "nft -a list ruleset";
    s["text"] = clip(r.out, 12000);
    sections.push_back(s);
    return true;
}

// backend 为空表示没有可用后端；err 里是失败原因
std::string collectFirewall(std::vector<FwChain>& chains, std::vector<FwRule>& rules,
                            json& sections, std::string& err) {
    if (toolExists("nft") && collectNft(chains, rules, sections, err)) return "nftables";
    chains.clear();
    rules.clear();
    sections = json::array();
    if (toolExists("iptables") && collectIptables(chains, rules, sections, err)) return "iptables";
    chains.clear();
    rules.clear();
    sections = json::array();
    return std::string();
}

json opFirewall(const json&) {
    json sections = json::array();
    std::string err;
    std::vector<FwChain> chains;
    std::vector<FwRule> rules;
    std::string backend = collectFirewall(chains, rules, sections, err);

    if (backend.empty()) {
        const char* probes[] = {"ufw", "firewall-cmd"};
        for (size_t i = 0; i < 2 && backend.empty(); ++i) {
            if (!toolExists(probes[i])) continue;
            std::vector<std::string> argv;
            argv.push_back(probes[i]);
            if (i == 0) {
                argv.push_back("status");
                argv.push_back("verbose");
            } else {
                argv.push_back("--list-all");
            }
            CmdOut r = runCmd(argv, 4000, 32768);
            if (!r.ran || r.exit_code != 0) continue;
            backend = (i == 0) ? "ufw" : "firewalld";
            json s;
            s["title"] = (i == 0) ? "ufw status verbose" : "firewall-cmd --list-all";
            s["text"] = clip(r.out.empty() ? r.err : r.out, 12000);
            sections.push_back(s);
        }
    }
    if (backend.empty())
        return fail("firewall", "没有可用的防火墙工具，或读取规则需要 root（nft/iptables/ufw/firewalld 均失败）");

    json chainArr = json::array();
    for (size_t i = 0; i < chains.size(); ++i) {
        json c;
        c["id"] = chains[i].id;
        c["table"] = chains[i].table;
        c["chain"] = chains[i].chain;
        c["hint"] = chains[i].hint;
        chainArr.push_back(c);
    }
    json ruleArr = json::array();
    for (size_t i = 0; i < rules.size(); ++i) {
        json r;
        r["id"] = rules[i].id;
        r["chain"] = rules[i].chain;
        r["spec"] = rules[i].spec;
        ruleArr.push_back(r);
    }

    json d;
    d["backend"] = backend;
    d["root"] = geteuid() == 0;
    d["editable"] = (backend == "nftables" || backend == "iptables");
    d["chains"] = chainArr;
    d["rules"] = ruleArr;
    d["sections"] = sections;
    return okData("firewall", d);
}

// 写操作：链必须来自刚刚读到的列表，表达式只允许字母数字和少量符号

json opFwAdd(const json& p) {
    json out;
    if (!rootOnly("fw_add", out)) return out;
    std::string chainId = getStr(p, "chain", 96);
    std::string spec = getStr(p, "spec", 260);
    std::vector<std::string> toks;
    if (!validFwTokens(spec, toks)) return fail("fw_add", "规则表达式为空、过长或含非法字符");
    std::vector<std::string> parts = fwSplit(chainId);
    if (parts.size() != 3 && parts.size() != 4) return fail("fw_add", "链标识不合法");

    std::vector<FwChain> chains;
    std::vector<FwRule> rules;
    json sections = json::array();
    std::string err;
    std::string backend = collectFirewall(chains, rules, sections, err);
    if (backend.empty()) return fail("fw_add", "读取现有规则失败，未做修改");

    bool okChain = false;
    for (size_t i = 0; i < chains.size(); ++i)
        if (chains[i].id == chainId) okChain = true;
    if (!okChain) return fail("fw_add", "链不存在或已变化，请刷新后重试");

    std::vector<std::string> argv;
    if (parts[0] == "nft" && parts.size() == 4) {
        argv.push_back("nft");
        argv.push_back("add");
        argv.push_back("rule");
        argv.push_back(parts[1]);
        argv.push_back(parts[2]);
        argv.push_back(parts[3]);
    } else if (parts[0] == "ipt" && parts.size() == 3) {
        argv.push_back("iptables");
        argv.push_back("-t");
        argv.push_back(parts[1]);
        argv.push_back("-A");
        argv.push_back(parts[2]);
    } else {
        return fail("fw_add", "链标识不合法");
    }
    for (size_t i = 0; i < toks.size(); ++i) argv.push_back(toks[i]);

    CmdOut r = runCmd(argv, 6000, 16384);
    if (!r.ran) return fail("fw_add", r.error.empty() ? "命令启动失败" : r.error);
    if (r.exit_code != 0) return cmdFail("fw_add", r);
    json d;
    d["chain"] = chainId;
    d["spec"] = spec;
    return okData("fw_add", d);
}

json opFwDel(const json& p) {
    json out;
    if (!rootOnly("fw_del", out)) return out;
    std::string id = getStr(p, "id", 512);
    std::vector<std::string> parts = fwSplit(id);
    if (parts.size() < 4) return fail("fw_del", "规则标识不合法");

    std::vector<FwChain> chains;
    std::vector<FwRule> rules;
    json sections = json::array();
    std::string err;
    std::string backend = collectFirewall(chains, rules, sections, err);
    if (backend.empty()) return fail("fw_del", "读取现有规则失败，未做修改");

    bool found = false;
    std::string spec;
    for (size_t i = 0; i < rules.size(); ++i) {
        if (rules[i].id == id) {
            found = true;
            spec = rules[i].spec;
        }
    }
    if (!found) return fail("fw_del", "规则已不存在，请刷新");

    std::vector<std::string> argv;
    if (parts[0] == "nft" && parts.size() == 5) {
        if (parts[4].find_first_not_of("0123456789") != std::string::npos)
            return fail("fw_del", "规则标识不合法");
        argv.push_back("nft");
        argv.push_back("delete");
        argv.push_back("rule");
        argv.push_back(parts[1]);
        argv.push_back(parts[2]);
        argv.push_back(parts[3]);
        argv.push_back("handle");
        argv.push_back(parts[4]);
    } else if (parts[0] == "ipt" && parts.size() >= 4) {
        std::vector<std::string> toks;
        if (!validFwTokens(spec, toks)) return fail("fw_del", "该规则含引号或特殊字符，请在设备上手工删除");
        argv.push_back("iptables");
        argv.push_back("-t");
        argv.push_back(parts[1]);
        argv.push_back("-D");
        argv.push_back(parts[2]);
        for (size_t i = 0; i < toks.size(); ++i) argv.push_back(toks[i]);
    } else {
        return fail("fw_del", "规则标识不合法");
    }

    CmdOut r = runCmd(argv, 6000, 16384);
    if (!r.ran) return fail("fw_del", r.error.empty() ? "命令启动失败" : r.error);
    if (r.exit_code != 0) return cmdFail("fw_del", r);
    json d;
    d["id"] = id;
    return okData("fw_del", d);
}

// ------------------------------------------------------------------ ip

void readShadowLock(std::map<std::string, bool>& locked, std::map<std::string, bool>& hasPass,
                    bool& known) {
    std::string shadow = readFile("/etc/shadow", 262144);
    known = !shadow.empty();
    std::vector<std::string> lines = splitLines(shadow);
    for (size_t i = 0; i < lines.size(); ++i) {
        size_t a = lines[i].find(':');
        if (a == std::string::npos) continue;
        size_t b = lines[i].find(':', a + 1);
        if (b == std::string::npos) continue;
        std::string name = lines[i].substr(0, a);
        std::string hash = lines[i].substr(a + 1, b - a - 1);
        size_t k = 0;
        while (k < hash.size() && hash[k] == '!') ++k;
        std::string body = hash.substr(k);
        locked[name] = !hash.empty() && (hash[0] == '!' || hash[0] == '*');
        hasPass[name] = !body.empty() && body[0] != '*' && body[0] != 'x';
    }
}

json opUsers(const json&) {
    std::string passwd = readFile("/etc/passwd", 262144);
    std::map<std::string, bool> locked;
    std::map<std::string, bool> hasPass;
    bool shadowKnown = false;
    readShadowLock(locked, hasPass, shadowKnown);
    json users = json::array();
    std::vector<std::string> lines = splitLines(passwd);
    for (size_t i = 0; i < lines.size() && i < 400; ++i) {
        std::vector<std::string> f;
        std::string cur;
        std::istringstream is(lines[i]);
        while (std::getline(is, cur, ':')) f.push_back(cur);
        if (f.size() < 7) continue;
        long long uid = atoll(f[2].c_str());
        json u;
        u["name"] = f[0];
        u["uid"] = uid;
        u["gid"] = atoll(f[3].c_str());
        u["home"] = f[5];
        u["shell"] = f[6];
        u["system"] = uid < 1000 || f[6].find("nologin") != std::string::npos ||
                      f[6].find("/false") != std::string::npos;
        auto it = locked.find(f[0]);
        if (shadowKnown && it != locked.end()) u["locked"] = it->second;
        else u["locked"] = nullptr;
        auto it2 = hasPass.find(f[0]);
        if (shadowKnown && it2 != hasPass.end()) u["has_password"] = it2->second;
        else u["has_password"] = nullptr;
        users.push_back(u);
    }

    json d;
    d["users"] = users;
    d["count"] = (long long)users.size();
    if (toolExists("w")) {
        CmdOut r = runCmd(std::vector<std::string>{"w", "-h"}, 3000, 16384);
        d["sessions_text"] = clip(r.out.empty() ? r.err : r.out, 6000);
    } else {
        d["sessions_text"] = std::string();
    }
    return okData("users", d);
}

bool validUserName(const std::string& s) {
    if (s.empty() || s.size() > 32) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
    }
    return s[0] != '-' && s[0] != '.';
}

json opUserLock(const json& p) {
    json out;
    if (!rootOnly("user_lock", out)) return out;
    std::string name = getStr(p, "name", 48);
    std::string action = getStr(p, "action", 8);
    if (!validUserName(name)) return fail("user_lock", "用户名不合法");
    if (action != "lock" && action != "unlock") return fail("user_lock", "action 只能是 lock/unlock");

    std::vector<std::string> lines = splitLines(readFile("/etc/passwd", 262144));
    bool found = false;
    long long uid = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].compare(0, name.size() + 1, name + ":") != 0) continue;
        std::vector<std::string> f;
        std::string cur;
        std::istringstream is(lines[i]);
        while (std::getline(is, cur, ':')) f.push_back(cur);
        if (f.size() >= 3) {
            found = true;
            uid = atoll(f[2].c_str());
        }
        break;
    }
    if (!found) return fail("user_lock", "用户不存在");
    if (uid == 0) return fail("user_lock", "不允许锁定或解锁 root 账号");

    std::map<std::string, bool> locked;
    std::map<std::string, bool> hasPass;
    bool known = false;
    readShadowLock(locked, hasPass, known);
    if (!known) return fail("user_lock", "读取 /etc/shadow 失败（需要 root）");
    bool cur = locked[name];
    bool want = (action == "lock");
    if (!want && !hasPass[name])
        return fail("user_lock", "该账号没有可用密码（或已禁用登录），解锁会变成空密码账号");
    if (cur == want) {
        json d;
        d["name"] = name;
        d["locked"] = cur;
        d["changed"] = false;
        return okData("user_lock", d);
    }

    std::vector<std::string> argv;
    if (toolExists("passwd")) {
        argv.push_back("passwd");
        argv.push_back(want ? "-l" : "-u");
        argv.push_back(name);
    } else if (toolExists("usermod")) {
        argv.push_back("usermod");
        argv.push_back(want ? "-L" : "-U");
        argv.push_back(name);
    } else {
        return fail("user_lock", "设备上没有 passwd / usermod，无法修改账号状态");
    }
    CmdOut r = runCmd(argv, 5000, 8192);
    if (!r.ran) return fail("user_lock", r.error.empty() ? "命令启动失败" : r.error);
    if (r.exit_code != 0) {
        std::string msg = trim(r.err.empty() ? r.out : r.err);
        if (msg.empty()) msg = "exit " + std::to_string(r.exit_code);
        return fail("user_lock", std::string(want ? "锁定" : "解锁") + "失败：" + msg);
    }
    json d;
    d["name"] = name;
    d["locked"] = want;
    d["changed"] = true;
    return okData("user_lock", d);
}

// ------------------------------------------------------------------ usb

json opCheckPassword(const json& p) {
    std::string pw;
    if (p.is_object() && p.contains("password") && p["password"].is_string())
        pw = p["password"].get<std::string>();
    if (pw.empty()) return fail("check_password", "需要 root 口令");
    if (pw.size() > 256) return fail("check_password", "口令过长");

    struct spwd spbuf;
    struct spwd* sp = nullptr;
    char buf[4096];
    if (getspnam_r("root", &spbuf, buf, sizeof buf, &sp) != 0 || !sp)
        return fail("check_password", "无法读取 root 账户");
    std::string hash = sp->sp_pwdp ? sp->sp_pwdp : "";
    if (hash.empty()) return fail("check_password", "设备未设置 root 密码，无法远程重启/关机");
    if (hash[0] == '!' || hash[0] == '*') return fail("check_password", "root 账户已锁定");

    struct crypt_data data;
    memset(&data, 0, sizeof data);
    char* enc = crypt_r(pw.c_str(), hash.c_str(), &data);
    if (!enc) return fail("check_password", "密码校验失败");
    if (hash != std::string(enc)) return fail("check_password", "root 密码错误");
    return okData("check_password", json::object());
}

} // namespace

namespace rtsysop {

json runGroupSec(const std::string& op, const json& params) {
    return runGuarded(op, params, [&]() -> json {
        if (op == "firewall") return opFirewall(params);
        if (op == "fw") return opFirewall(params);
        if (op == "fw_add") return opFwAdd(params);
        if (op == "fw_del") return opFwDel(params);
        if (op == "users") return opUsers(params);
        if (op == "user_lock") return opUserLock(params);
        if (op == "check_password") return opCheckPassword(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    });
}

} // namespace rtsysop
