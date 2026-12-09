// 插件运行时生命周期测试：加载/卸载/重载/安装/删除与错误路径。
// 用构建出来的 libsysop.so 当样本，不启动 agent、不依赖 root helper。
#include "plugin/plugin_manager.hpp"
#include "root_helper.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond, msg)                                                                 \
    do {                                                                                 \
        if (cond) {                                                                      \
            printf("ok   %s\n", msg);                                                    \
        } else {                                                                         \
            printf("FAIL %s\n", msg);                                                    \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

namespace rtsysop {
nlohmann::json callRootHelper(const std::string&, const nlohmann::json&, std::string& err) {
    err = "test 环境没有 root helper";
    return nlohmann::json();
}
} // namespace rtsysop

static void rmrf(const std::string& path) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = opendir(path.c_str());
        if (d) {
            struct dirent* de;
            while ((de = readdir(d)) != nullptr) {
                std::string n = de->d_name;
                if (n == "." || n == "..") continue;
                rmrf(path + "/" + n);
            }
            closedir(d);
        }
        rmdir(path.c_str());
        return;
    }
    unlink(path.c_str());
}

static std::string slurp(const std::string& path) {
    std::string out;
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) out.append(buf, n);
    fclose(fp);
    return out;
}

int main(int argc, char** argv) {
    std::string so = argc > 1 ? argv[1] : "plugins/sysop/libsysop.so";
    std::string dir = "/tmp/rtunnel-plugin-test-" + std::to_string(getpid());
    std::string primary = dir + "/plugins";
    mkdir(dir.c_str(), 0755);
    mkdir(primary.c_str(), 0755);
    std::string state = dir + "/plugins.json";

    rtplug::Config cfg;
    cfg.primary_dir = primary;
    cfg.state_file = state;
    cfg.agent_version = "test";
    cfg.bundled_dirs.push_back(dir + "/bundled");
    mkdir((dir + "/bundled").c_str(), 0755);
    mkdir((dir + "/bundled/sysop").c_str(), 0755);
    std::string bundled = dir + "/bundled/sysop/libsysop.so";
    std::string data = slurp(so);
    CHECK(!data.empty(), "读取样本插件");
    FILE* fp = fopen(bundled.c_str(), "wb");
    if (!fp) {
        printf("FAIL 创建样本插件目录: %s\n", bundled.c_str());
        return 1;
    }
    if (!data.empty()) fwrite(data.data(), 1, data.size(), fp);
    fclose(fp);

    rtplug::init(cfg);
    rtplug::PluginInfo info;
    CHECK(rtplug::get("sysop", info) && info.loaded, "启动时自动加载随包插件");
    CHECK(info.builtin, "标记为随包插件");

    auto r = rtplug::call("sysop", "info", "{}");
    CHECK(r.ok && r.body.find("\"agent_pid\"") != std::string::npos, "调用已加载插件");
    r = rtplug::call("sysop", "not_declared", "{}");
    CHECK(!r.ok, "未声明的 op 被拒绝");

    std::string err;
    CHECK(rtplug::unload("sysop", err), "卸载插件");
    CHECK(rtplug::get("sysop", info) && !info.loaded, "卸载后状态为未加载");
    r = rtplug::call("sysop", "info", "{}");
    CHECK(!r.ok, "卸载后调用失败");

    CHECK(rtplug::load("sysop", err), "重新加载插件");
    CHECK(rtplug::reload("sysop", err), "重载插件");
    r = rtplug::call("sysop", "info", "{}");
    CHECK(r.ok, "重载后可以调用");

    err.clear();
    CHECK(!rtplug::remove("sysop", err), "不能删除随包插件");

    CHECK(rtplug::install("libsysop.so", data, err), "安装到可写目录");
    CHECK(rtplug::get("sysop", info) && !info.builtin && info.loaded, "安装版本覆盖随包版本");
    err.clear();
    CHECK(rtplug::remove("sysop", err), "删除安装版本");
    CHECK(rtplug::get("sysop", info) && info.builtin, "删除后回落到随包版本");

    CHECK(!rtplug::install("notlib.so", data, err), "拒绝非法文件名");
    CHECK(!rtplug::install("libbad.so", "not elf", err), "拒绝非 ELF");

    rtplug::rescan();
    CHECK(rtplug::get("sysop", info) && info.loaded, "rescan 不会卸载已加载插件");

    // 清理
    rmrf(dir);
    printf("%s\n", failures ? "plugin host test FAILED" : "plugin host test passed");
    return failures ? 1 : 0;
}
