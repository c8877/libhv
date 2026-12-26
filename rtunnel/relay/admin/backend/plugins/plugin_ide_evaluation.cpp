// Relay 内部固定 benchmark 评测执行器。
#include "plugins/plugin_ide_evaluation.hpp"

#include "plugins/plugin_ide_pipeline.hpp"
#include "core/admin_db.hpp"
#include "common/fs_util.hpp"
#include "common/sha256.hpp"
#include "agent/ota_pkg.hpp"
#include "common/gzip_util.hpp"

#include "cpputil/json.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <limits.h>
#include <string>
#include <vector>

extern char** environ;
using nlohmann::json;

namespace pluginideeval {
namespace {

long long nowMs() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string dirOf(const std::string& p) {
    const size_t n = p.find_last_of('/');
    return n == std::string::npos ? "." : (n == 0 ? "/" : p.substr(0, n));
}

std::string envOr(const char* key, const std::string& fallback) {
    const char* p = std::getenv(key);
    return p && *p ? std::string(p) : fallback;
}

bool readFile(const std::string& path, std::string& out) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    out.clear();
    char buf[65536];
    size_t n = 0;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) out.append(buf, n);
    const bool ok = ferror(fp) == 0;
    fclose(fp);
    return ok;
}

bool execProgram(const std::vector<std::string>& args, int timeout_s, std::string& out, std::string& err,
                 int& exit_code) {
    out.clear(); err.clear(); exit_code = -1;
    if (args.empty() || args[0].empty()) { err = "评测命令为空"; return false; }
    int pipefd[2] = {-1, -1};
    if (pipe(pipefd) != 0) { err = "创建评测输出管道失败"; return false; }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    posix_spawn_file_actions_addclose(&fa, pipefd[1]);
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int spawn_rc = posix_spawnp(&pid, args[0].c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    if (spawn_rc != 0) {
        close(pipefd[0]);
        err = "启动评测命令失败: " + std::string(strerror(spawn_rc));
        return false;
    }
    fcntl(pipefd[0], F_SETFL, fcntl(pipefd[0], F_GETFL) | O_NONBLOCK);
    const long long deadline = nowMs() + (long long)timeout_s * 1000;
    bool exited = false;
    int status = 0;
    const size_t max_output = 16 * 1024 * 1024;
    while (!exited) {
        const pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) exited = true;
        if (nowMs() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            close(pipefd[0]);
            err = "评测命令超时";
            return false;
        }
        struct pollfd pfd{pipefd[0], POLLIN, 0};
        const int pr = poll(&pfd, 1, 200);
        if (pr > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
            char buf[8192];
            while (true) {
                const ssize_t n = read(pipefd[0], buf, sizeof(buf));
                if (n > 0) {
                    if (out.size() + (size_t)n > max_output) {
                        kill(pid, SIGKILL);
                        waitpid(pid, &status, 0);
                        close(pipefd[0]);
                        err = "评测命令输出过大";
                        return false;
                    }
                    out.append(buf, (size_t)n);
                } else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
                    break;
                } else {
                    break;
                }
            }
        }
    }
    while (true) {
        char buf[8192];
        const ssize_t n = read(pipefd[0], buf, sizeof(buf));
        if (n <= 0) break;
        if (out.size() + (size_t)n > max_output) { close(pipefd[0]); err = "评测命令输出过大"; return false; }
        out.append(buf, (size_t)n);
    }
    close(pipefd[0]);
    if (WIFEXITED(status)) exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) exit_code = 128 + WTERMSIG(status);
    return true;
}

bool parseReport(const std::string& text, json& report) {
    report = json::parse(text, nullptr, false);
    if (report.is_object()) return true;
    const size_t first = text.find('{');
    const size_t last = text.rfind('}');
    if (first == std::string::npos || last <= first) return false;
    report = json::parse(text.substr(first, last - first + 1), nullptr, false);
    return report.is_object();
}

} // namespace

bool run(const AdminDeps& d, const json& job, Result& out) {
    out = Result();
    if (!job.is_object()) { out.error = "评测作业状态损坏"; return false; }
    std::string filename, package_sha, package_bytes;
    if (!pluginidepipeline::readArtifact(d, job, filename, package_sha, package_bytes, out.error, true)) {
        if (out.error.empty()) out.error = "评测作业没有可用制品";
        return false;
    }
    out.report["candidate_package_sha256"] = package_sha;
    out.report["candidate_package_bytes"] = (long long)package_bytes.size();
    out.report["candidate_artifact"] = json{{"path", filename}, {"sha256", package_sha},
                                            {"bytes", (long long)package_bytes.size()}};
    const std::string state_dir = dirOf(d.cfg ? d.cfg->db_path : std::string("rtunnel-admin.db"));
    const std::string root = state_dir + "/ide_evaluations/" + std::to_string(job.value("id", 0LL)) + "-" + AdminDb::randomHex(8);
    if (!rtfs::mkdirs(root, 0700)) { out.environment_error = true; out.error = "无法创建评测隔离目录"; return false; }
    struct Cleanup { std::string path; ~Cleanup() { rtfs::removeTree(path); } } cleanup{root};
    std::string tar, cmd_err;
    if (!gzipDecompress(package_bytes.data(), package_bytes.size(), tar, 40 * 1024 * 1024) ||
        !rtopkg::isTar(tar) || !rtopkg::extract(tar, root, cmd_err)) {
        out.error = "候选制品解包失败: " + cmd_err;
        return false;
    }
    std::string manifest_text;
    if (!readFile(root + "/plugin.json", manifest_text)) { out.error = "候选制品缺少 plugin.json"; return false; }
    const json manifest = json::parse(manifest_text, nullptr, false);
    if (!manifest.is_object() || !manifest.contains("id") || !manifest["id"].is_string() ||
        !manifest.contains("version") || !manifest["version"].is_string() ||
        manifest["version"].get_ref<const std::string&>().empty()) {
        out.error = "候选 plugin.json 无效"; return false;
    }
    const std::string plugin_id = manifest["id"].get<std::string>();
    if (plugin_id.empty() || plugin_id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") != std::string::npos) {
        out.error = "候选插件 ID 无效"; return false;
    }
    const std::string so_name = "lib" + plugin_id + ".so";
    const std::string candidate = root + "/" + so_name;
    std::string so_bytes;
    if (!readFile(candidate, so_bytes) || so_bytes.empty()) { out.error = "候选制品缺少插件动态库"; return false; }
    const std::string candidate_so_sha = rtutil::sha256Hex(so_bytes);
    const auto& stages = job.at("stages");
    const auto compiled = std::find_if(stages.begin(), stages.end(), [](const json& stage) {
        return stage.value("name", std::string()) == "compile" && stage.value("status", std::string()) == "succeeded";
    });
    if (compiled == stages.end() || compiled->at("detail").value("sha256", std::string()) != candidate_so_sha) {
        out.error = "候选动态库与作业编译记录不一致"; return false;
    }
    out.report["candidate_so_sha256"] = candidate_so_sha;
    out.report["candidate_artifact"]["id"] = plugin_id;
    out.report["candidate_artifact"]["version"] = manifest["version"];
    out.report["candidate_artifact"]["so_path"] = so_name;
    out.report["candidate_artifact"]["so_sha256"] = candidate_so_sha;

    char exe[PATH_MAX];
    const ssize_t exe_len = readlink("/proc/self/exe", exe, sizeof(exe));
    const std::string build_root = exe_len > 0 && exe_len < (ssize_t)sizeof(exe)
                                       ? dirOf(dirOf(std::string(exe, exe_len))) : std::string();
    const std::string installed = envOr("RTUNNEL_PLUGIN_EVAL_ROOT", build_root + "/benchmarks/sysinfo-storage");
    const std::string repo = dirOf(build_root);
    const std::string fixtures = repo + "/rtunnel/tests/";
    auto resource = [&](const char* name, const std::string& dev_path) {
        const std::string path = installed + "/" + name;
        if (access(path.c_str(), R_OK) == 0) return path;
        if (!std::getenv("RTUNNEL_PLUGIN_EVAL_ROOT") && access(dev_path.c_str(), R_OK) == 0) return dev_path;
        return std::string();
    };
    const auto baseline = resource("libsysinfo-storage.so", build_root + "/plugins/agent/sysinfo-storage/libsysinfo-storage.so");
    const auto runner = resource("rtunnel-sysinfo-storage-abi-runner", build_root + "/bin/rtunnel-sysinfo-storage-abi-runner");
    const auto preload = resource("sysinfo-storage-fixture-preload.so", build_root + "/tests/sysinfo-storage-fixture-preload.so");
    const auto negative = resource("sysinfo-storage-bad-fixture.so", build_root + "/tests/sysinfo-storage-bad-fixture.so");
    const auto manifest_path = resource("sysinfo_storage_benchmark.json", fixtures + "sysinfo_storage_benchmark.json");
    const auto mounts = resource("sysinfo_storage_mounts.fixture", fixtures + "sysinfo_storage_mounts.fixture");
    const auto statvfs = resource("sysinfo_storage_statvfs.fixture", fixtures + "sysinfo_storage_statvfs.fixture");
    const auto script = resource("sysinfo_storage_equivalence.py", fixtures + "sysinfo_storage_equivalence.py");
    if (baseline.empty() || runner.empty() || preload.empty() || negative.empty() || manifest_path.empty() ||
        mounts.empty() || statvfs.empty() || script.empty()) {
        out.environment_error = true;
        out.error = "评测基准资源不完整";
        return false;
    }
    const std::string image = envOr("RT_STORAGE_IMAGE", "everest-ocpp-dev:latest");
    std::vector<std::string> args{"python3", script, "--candidate", candidate, "--baseline", baseline,
        "--runner", runner, "--preload", preload, "--manifest", manifest_path,
        "--candidate-manifest", root + "/plugin.json", "--negative-fixture", negative,
        "--image", image, "--self-test", "--negative"};
    std::string output;
    int rc = -1;
    json verdict;
    out.report["runner"] = json{{"version", "sysinfo-storage-equivalence-v1"}, {"image", image}};
    if (!execProgram(args, 180, output, cmd_err, rc) || !parseReport(output, verdict)) {
        out.environment_error = true;
        out.error = cmd_err.empty() ? "评测器未返回结构化 JSON" : cmd_err;
        return false;
    }
    for (const char* key : {"baseline", "candidate", "comparisons", "negative", "self_test", "hard_items",
                            "equivalence", "regression_free", "environment_errors"}) {
        if (verdict.contains(key)) out.report[key] = verdict[key];
    }
    out.report["runner"]["runtime"] = verdict.value("runtime", std::string());
    if (out.report.contains("candidate")) out.report["candidate"]["path"] = so_name;
    out.environment_error = rc == 2 || verdict.value("environment_errors", 0) != 0;
    out.passed = rc == 0 && verdict.value("passed", false) && verdict.value("equivalence", false) &&
                 verdict.value("regression_free", false) && verdict.value("environment_errors", 1) == 0 &&
                 verdict.value("benchmark", std::string()) == "sysinfo-storage-1.3.18-v1" &&
                 verdict.value("candidate", json::object()).value("sha256", std::string()) == candidate_so_sha;
    if (!out.passed) out.error = out.environment_error ? "评测环境异常" : "候选插件未通过等效评测";
    return !out.environment_error;
}

} // namespace pluginideeval