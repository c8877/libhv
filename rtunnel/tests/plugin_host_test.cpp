// 插件运行时生命周期测试：加载/卸载/重载/安装/删除与错误路径。
// 用构建出来的 libsysop-host.so 当样本，不启动 agent、不依赖 root helper。
#include "plugin/plugin_manager.hpp"
#include "root_helper.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <thread>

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
const char* rootHelperId() { return "test-helper"; }
void setHostHelperId(const char*) {}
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
    std::string so = argc > 1 ? argv[1] : "plugins/sysop-host/libsysop-host.so";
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
    mkdir((dir + "/bundled/sysop-host").c_str(), 0755);
    std::string bundled = dir + "/bundled/sysop-host/libsysop-host.so";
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
    CHECK(rtplug::get("sysop-host", info) && info.loaded, "启动时自动加载随包插件");
    CHECK(info.builtin, "标记为随包插件");

    auto r = rtplug::call("sysop-host", "info", "{}");
    CHECK(r.ok && r.body.find("\"agent_pid\"") != std::string::npos, "调用已加载插件");
    r = rtplug::call("sysop-host", "not_declared", "{}");
    CHECK(!r.ok, "未声明的 op 被拒绝");

    std::string err;
    CHECK(rtplug::unload("sysop-host", err), "卸载插件");
    CHECK(rtplug::get("sysop-host", info) && !info.loaded, "卸载后状态为未加载");
    r = rtplug::call("sysop-host", "info", "{}");
    CHECK(!r.ok, "卸载后调用失败");

    CHECK(rtplug::load("sysop-host", err), "重新加载插件");
    CHECK(rtplug::reload("sysop-host", err), "重载插件");
    r = rtplug::call("sysop-host", "info", "{}");
    CHECK(r.ok, "重载后可以调用");

    err.clear();
    CHECK(!rtplug::remove("sysop-host", err), "不能删除随包插件");

    CHECK(rtplug::install("libsysop-host.so", data, err), "安装到可写目录");
    CHECK(rtplug::get("sysop-host", info) && !info.builtin && info.loaded, "安装版本覆盖随包版本");
    err.clear();
    CHECK(rtplug::remove("sysop-host", err), "删除安装版本");
    CHECK(rtplug::get("sysop-host", info) && info.builtin, "删除后回落到随包版本");

    // 现场版本与随包版本之间切换：切回随包版本不能停在未加载
    if (argc > 2) {
        std::string pkg = slurp(argv[2]);
        if (!pkg.empty()) {
            CHECK(rtplug::install("libsysop-host.so", pkg, err), "安装 tar.gz 版本");
            // 包名不一定是 lib<id>.so，安装结果要能带出真实 id/版本
            std::string oid, over;
            CHECK(rtplug::install("renamed-pkg.tar.gz", pkg, err, &oid, &over) && oid == "sysop-host" && !over.empty(),
                  "安装返回 id 与版本");
            rtplug::get("sysop-host", info);
            std::string installed = info.active_version;
            std::string aerr;
            CHECK(rtplug::activate("sysop-host", "1.0.0", aerr), "切换到随包版本: " + aerr);
            rtplug::get("sysop-host", info);
            CHECK(info.loaded && info.active_version == "1.0.0" && info.builtin, "随包版本已加载");
            // 卸载后切到同一版本：必须重新加载，不能因为 active 相同就跳过
            aerr.clear();
            CHECK(rtplug::unload("sysop-host", aerr), "再次卸载");
            aerr.clear();
            CHECK(rtplug::activate("sysop-host", installed, aerr), "卸载后切回安装版本: " + aerr);
            rtplug::get("sysop-host", info);
            CHECK(info.loaded, "卸载后切换会重新加载");
            CHECK(rtplug::removeVersion("sysop-host", installed, err), "删除安装版本");
            rtplug::get("sysop-host", info);
            CHECK(info.loaded && info.builtin, "删除后回落到随包版本并保持加载");
        }
    }

    CHECK(!rtplug::install("notlib.txt", data, err), "拒绝非 .so 文件名");
    CHECK(!rtplug::install("libbad.so", "not elf", err), "拒绝非 ELF");

    rtplug::rescan();
    CHECK(rtplug::get("sysop-host", info) && info.loaded, "rescan 不会卸载已加载插件");

    // 并发安装：调用线程还在插件里时卸载/替换，不能崩
    if (argc > 2) {
        std::string pkg = slurp(argv[2]);
        if (!pkg.empty()) {
            std::atomic<bool> stop{false};
            std::atomic<int> bad{0};
            std::vector<std::thread> th;
            for (int i = 0; i < 4; ++i) {
                th.emplace_back([&]() {
                    while (!stop.load()) {
                        auto rr = rtplug::call("sysop-host", "info", "{}");
                        if (!rr.ok) ++bad;
                    }
                });
            }
            for (int i = 0; i < 25; ++i) {
                rtplug::install("libsysop-host.so", pkg, err);
            }
            stop = true;
            for (auto& t : th) t.join();
            printf("并发安装完成，失败的调用 %d 次\n", bad.load());
        }
    }

    // 并发重载：调用线程不停打，主线程重载/卸载，模拟插件页一边刷卡片一边换版本
    if (argc > 3 && std::string(argv[3]) == "stress") {
        std::atomic<bool> stop{false};
        std::atomic<long> calls{0}, bad{0};
        std::vector<std::thread> th;
        for (int i = 0; i < 4; ++i) {
            th.emplace_back([&]() {
                while (!stop.load()) {
                    auto rr = rtplug::call("sysop-host", i % 2 ? "host" : "info", "{}");
                    ++calls;
                    if (!rr.ok) ++bad;
                }
            });
        }
        std::string lerr;
        for (int i = 0; i < 60; ++i) {
            if (!rtplug::reload("sysop-host", lerr)) printf("reload %d: %s\n", i, lerr.c_str());
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (!rtplug::unload("sysop-host", lerr)) printf("unload %d: %s\n", i, lerr.c_str());
            rtplug::load("sysop-host", lerr);
        }
        stop = true;
        for (auto& t : th) t.join();
        printf("并发重载完成，调用 %ld 次，失败 %ld 次\n", calls.load(), bad.load());
    }

    // 界面 schema 版本：合法声明被接受，缺省按 1，超版本/写错在加载前就报错
    {
        int sv = 0;
        std::string serr;
        CHECK(rtplug::parseUiSchema("{\"title\":\"x\"}", sv, serr) && sv == 1, "schema_version 缺省按 1");
        serr.clear();
        CHECK(rtplug::parseUiSchema("{\"schema_version\":1}", sv, serr) && sv == 1, "schema_version 1 合法");
        serr.clear();
        CHECK(!rtplug::parseUiSchema("{\"schema_version\":2}", sv, serr), "schema_version 高于宿主被拒绝");
        serr.clear();
        CHECK(!rtplug::parseUiSchema("{\"schema_version\":\"1\"}", sv, serr), "schema_version 非整数被拒绝");
        serr.clear();
        CHECK(!rtplug::parseUiSchema("[]", sv, serr), "ui_json 不是对象被拒绝");
        serr.clear();
        CHECK(!rtplug::parseUiSchema("{bad json", sv, serr), "ui_json 语法错误被拒绝");
        rtplug::get("sysop-host", info);
        CHECK(info.ui_schema == 1, "样本插件报告的 schema 版本是 1");
    }

    // 清理
    rmrf(dir);
    printf("%s\n", failures ? "plugin host test FAILED" : "plugin host test passed");
    return failures ? 1 : 0;
}
