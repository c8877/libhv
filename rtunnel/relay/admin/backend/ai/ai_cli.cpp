// CLI provider：用子进程调用本地 CLI（codebuddy-code / kimi / deepseek-harness / 自定义），
// 把 messages 拼成单条提示词，解析 stdout 后组装成与 OpenAI 兼容响应相同的形状，
// 让 IDE AI、表单辅助、连通性测试等上层调用无需分支。
#include "ai/ai_internal.hpp"
#include "common/logging.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

using nlohmann::json;

namespace {

const size_t kMaxCliOutput = 8 * 1024 * 1024;
const size_t kMaxCliPrompt = 512 * 1024;

long long nowMs() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string baseName(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

// 去掉终端 ANSI 转义，防止 CLI 把颜色码写进内容
std::string stripAnsi(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] != '\x1b') {
            out.push_back(s[i++]);
            continue;
        }
        if (i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) ++i;
            if (i < s.size()) ++i;
            continue;
        }
        if (i + 1 < s.size() && s[i + 1] == ']') {
            i += 2;
            while (i < s.size() && s[i] != '\a' &&
                   !(s[i] == '\x1b' && i + 1 < s.size() && s[i + 1] == '\\'))
                ++i;
            if (i < s.size()) {
                if (s[i] == '\x1b' && i + 1 < s.size()) i += 2;
                else ++i;
            }
            continue;
        }
        ++i;
    }
    return out;
}

std::string cliTrim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string clampUtf8(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t n = max_bytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "…";
}

std::string contentFromOpenAi(const json& doc) {
    if (!doc.is_object() || !doc.contains("choices") || !doc["choices"].is_array() ||
        doc["choices"].empty())
        return std::string();
    const json& ch = doc["choices"][0];
    if (!ch.is_object() || !ch.contains("message") || !ch["message"].is_object()) return std::string();
    const json& m = ch["message"];
    if (m.contains("content") && m["content"].is_string()) return m["content"].get<std::string>();
    return std::string();
}

// 解析 CLI 输出：支持纯文本、单个 JSON、NDJSON（stream-json）与 OpenAI choices 形状
std::string extractCliText(const std::string& raw) {
    std::string s = cliTrim(stripAnsi(raw));
    if (s.empty()) return std::string();
    json doc = json::parse(s, nullptr, false);
    if (!doc.is_discarded()) {
        if (doc.is_object()) {
            std::string c = contentFromOpenAi(doc);
            if (!c.empty()) return c;
            if (doc.contains("result") && doc["result"].is_string())
                return doc["result"].get<std::string>();
            if (doc.contains("content") && doc["content"].is_string())
                return doc["content"].get<std::string>();
            if (doc.contains("text") && doc["text"].is_string()) return doc["text"].get<std::string>();
            if (doc.contains("message") && doc["message"].is_string())
                return doc["message"].get<std::string>();
        } else if (doc.is_string()) {
            return doc.get<std::string>();
        }
    }
    if (s.find('\n') != std::string::npos) {
        std::string result, acc;
        bool parsed_any = false;
        size_t pos = 0;
        while (pos <= s.size()) {
            size_t nl = s.find('\n', pos);
            std::string line = s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            if (nl == std::string::npos) pos = s.size() + 1;
            else pos = nl + 1;
            line = cliTrim(line);
            if (line.empty() || line[0] != '{') continue;
            json j = json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) continue;
            parsed_any = true;
            std::string type = j.value("type", std::string());
            if (j.contains("result") && j["result"].is_string())
                result = j["result"].get<std::string>();
            if (type == "assistant" && j.contains("message") && j["message"].is_object()) {
                const json& m = j["message"];
                if (m.contains("content") && m["content"].is_array()) {
                    for (const auto& part : m["content"]) {
                        if (part.is_object() &&
                            part.value("type", std::string()) == "text" &&
                            part.contains("text") && part["text"].is_string())
                            acc += part["text"].get<std::string>();
                    }
                } else if (m.contains("content") && m["content"].is_string()) {
                    acc += m["content"].get<std::string>();
                }
            }
            if (j.contains("delta") && j["delta"].is_string())
                acc += j["delta"].get<std::string>();
            if (type == "result" && result.empty() && j.contains("content") &&
                j["content"].is_string())
                result = j["content"].get<std::string>();
        }
        if (!result.empty()) return result;
        if (!acc.empty()) return acc;
        if (parsed_any) return s;
    }
    return s;
}

// messages → 单条提示词。CLI 没有独立的 system 通道，统一拼在一起并标注角色。
std::string buildCliPrompt(const json& messages) {
    std::string out;
    for (const auto& m : messages) {
        if (!m.is_object()) continue;
        std::string role = m.value("role", std::string());
        if (!m.contains("content") || !m["content"].is_string()) continue;
        std::string content = m["content"].get<std::string>();
        if (role == "system") out += "【系统指令】\n";
        else if (role == "assistant") out += "【助手】\n";
        else out += "【用户】\n";
        out += content;
        out += "\n\n";
    }
    if (out.size() > kMaxCliPrompt)
        out = out.substr(0, kMaxCliPrompt) + "\n…（提示词过长已截断）\n";
    return out;
}

// 不同 CLI 的非交互调用参数
std::vector<std::string> buildCliArgv(const AiProfile& prof, const std::string& prompt) {
    std::string cmd = prof.cli_command;
    std::string bn = baseName(cmd);
    bool is_codebuddy = bn == "cbc" || bn.find("codebuddy") != std::string::npos;
    bool is_kimi = bn == "kimi" || bn.find("kimi") != std::string::npos;
    std::vector<std::string> a;
    a.push_back(cmd);
    if (is_codebuddy) {
        // 纯文本一次性输出，禁用工具与会话落盘
        a.insert(a.end(), {"--print", "--output-format", "text", "--tools", "",
                           "--no-session-persistence", "--max-turns", "1"});
        if (!prof.model.empty()) {
            a.push_back("--model");
            a.push_back(prof.model);
        }
        a.push_back(prompt);
    } else if (is_kimi) {
        a.insert(a.end(), {"--prompt", prompt, "--output-format", "text"});
        if (!prof.model.empty()) {
            a.push_back("--model");
            a.push_back(prof.model);
        }
    } else {
        // deepseek-harness 与自定义 CLI：按 -p <prompt> 调用
        a.push_back("-p");
        a.push_back(prompt);
        if (!prof.model.empty()) {
            a.push_back("--model");
            a.push_back(prof.model);
        }
    }
    return a;
}

char* const* buildArgvPtrs(const std::vector<std::string>& args, std::vector<char*>& ptrs) {
    ptrs.reserve(args.size() + 1);
    for (const auto& s : args) ptrs.push_back(const_cast<char*>(s.c_str()));
    ptrs.push_back(nullptr);
    return ptrs.data();
}

// 子进程执行：并发读 stdout/stderr 防管道写满死锁，超时 / 输出过大直接 kill
bool runCliProcess(const std::vector<std::string>& args, int timeout_s, std::string& stdout_out,
                   std::string& stderr_out, std::string& err) {
    if (args.empty() || args[0].empty()) {
        err = "CLI 命令为空";
        return false;
    }
    if (timeout_s <= 0) timeout_s = 120;
    if (timeout_s > 900) timeout_s = 900;

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        if (out_pipe[0] >= 0) {
            close(out_pipe[0]);
            close(out_pipe[1]);
        }
        if (err_pipe[0] >= 0) {
            close(err_pipe[0]);
            close(err_pipe[1]);
        }
        err = "创建管道失败";
        return false;
    }
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        err = "打开 /dev/null 失败";
        return false;
    }

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, devnull, STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&fa, out_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, err_pipe[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&fa, devnull);
    posix_spawn_file_actions_addclose(&fa, out_pipe[0]);
    posix_spawn_file_actions_addclose(&fa, out_pipe[1]);
    posix_spawn_file_actions_addclose(&fa, err_pipe[0]);
    posix_spawn_file_actions_addclose(&fa, err_pipe[1]);

    std::vector<char*> ptrs;
    buildArgvPtrs(args, ptrs);
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, args[0].c_str(), &fa, nullptr, ptrs.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(devnull);
    close(out_pipe[1]);
    close(err_pipe[1]);
    if (rc != 0) {
        close(out_pipe[0]);
        close(err_pipe[0]);
        err = "无法启动 CLI 命令 " + args[0] + "（" + std::string(strerror(rc)) + "），请检查命令是否存在或填写完整路径";
        return false;
    }

    fcntl(out_pipe[0], F_SETFL, fcntl(out_pipe[0], F_GETFL) | O_NONBLOCK);
    fcntl(err_pipe[0], F_SETFL, fcntl(err_pipe[0], F_GETFL) | O_NONBLOCK);

    bool out_open = true, err_open = true, exited = false;
    int status = 0;
    long long deadline = nowMs() + (long long)timeout_s * 1000;
    const size_t kMaxOut = kMaxCliOutput / 2;
    const size_t kMaxErr = kMaxCliOutput / 2;

    while (!exited || out_open || err_open) {
        if (!exited) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) exited = true;
            else if (w < 0 && errno == ECHILD) exited = true;
        }
        if (exited && !out_open && !err_open) break;
        if (nowMs() > deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            close(out_pipe[0]);
            close(err_pipe[0]);
            err = "CLI 执行超时（" + std::to_string(timeout_s) + "s）";
            return false;
        }
        struct pollfd pfds[2];
        int nfds = 0;
        if (out_open) {
            pfds[nfds].fd = out_pipe[0];
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            ++nfds;
        }
        if (err_open) {
            pfds[nfds].fd = err_pipe[0];
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            ++nfds;
        }
        int pr = poll(pfds, nfds, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        char buf[8192];
        for (int i = 0; i < nfds; ++i) {
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                int fd = pfds[i].fd;
                bool is_out = fd == out_pipe[0];
                if (!is_out && !err_open) continue;
                while (true) {
                    ssize_t n = read(fd, buf, sizeof(buf));
                    if (n > 0) {
                        std::string& target = is_out ? stdout_out : stderr_out;
                        size_t lim = is_out ? kMaxOut : kMaxErr;
                        if (target.size() < lim) target.append(buf, std::min((size_t)n, lim - target.size()));
                        if (stdout_out.size() + stderr_out.size() >= kMaxCliOutput) {
                            kill(pid, SIGKILL);
                            waitpid(pid, &status, 0);
                            close(out_pipe[0]);
                            close(err_pipe[0]);
                            err = "CLI 输出过大";
                            return false;
                        }
                    } else if (n == 0) {
                        if (is_out) out_open = false;
                        else err_open = false;
                        break;
                    } else if (errno == EINTR) {
                        continue;
                    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    } else {
                        if (is_out) out_open = false;
                        else err_open = false;
                        break;
                    }
                }
            }
        }
    }
    close(out_pipe[0]);
    close(err_pipe[0]);
    if (!exited) {
        pid_t w = waitpid(pid, &status, 0);
        if (w < 0) exited = true;
        else exited = true;
    }
    if (!exited) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        err = "CLI 进程状态未知";
        return false;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
    std::string why;
    if (WIFSIGNALED(status))
        why = "CLI 被信号终止（signal " + std::to_string(WTERMSIG(status)) + "）";
    else
        why = "CLI 返回非零退出码 " + std::to_string(WEXITSTATUS(status));
    std::string tail = clampUtf8(cliTrim(stderr_out), 500);
    if (!tail.empty()) why += "：" + tail;
    else {
        std::string otail = clampUtf8(cliTrim(stdout_out), 300);
        if (!otail.empty()) why += "：" + otail;
    }
    err = why;
    return false;
}

}  // namespace

std::string aiCliPrompt(const nlohmann::json& messages) {
    return buildCliPrompt(messages);
}

bool aiCliComplete(const AiProfile& prof, const nlohmann::json& messages, int timeout_s,
                   nlohmann::json& out, std::string& err) {
    if (!prof.is_cli || prof.cli_command.empty()) {
        err = "CLI provider 未配置可执行命令";
        return false;
    }
    std::string prompt = buildCliPrompt(messages);
    std::vector<std::string> args = buildCliArgv(prof, prompt);
    std::string stdout_text, stderr_text;
    if (!runCliProcess(args, timeout_s, stdout_text, stderr_text, err)) return false;
    std::string content = extractCliText(stdout_text);
    if (cliTrim(content).empty()) {
        std::string tail = clampUtf8(cliTrim(stderr_text), 300);
        err = tail.empty() ? "CLI 没有返回内容" : ("CLI 没有返回内容：" + tail);
        return false;
    }
    json msg = json::object();
    msg["role"] = "assistant";
    msg["content"] = content;
    json ch = json::object();
    ch["message"] = msg;
    ch["finish_reason"] = "stop";
    out = json::object();
    out["choices"] = json::array({ch});
    out["model"] = prof.model.empty() ? prof.provider : prof.model;
    return true;
}
