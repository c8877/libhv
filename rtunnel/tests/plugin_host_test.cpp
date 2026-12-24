// 插件运行时生命周期测试：加载/卸载/重载/安装/删除与错误路径。
// 用构建出来的 libsysop-host.so 当样本，不启动 agent、不依赖 root helper。
#include "common/plugin_sign.hpp"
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
            printf("ok   %s\n", std::string(msg).c_str());                               \
        } else {                                                                         \
            printf("FAIL %s\n", std::string(msg).c_str());                               \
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
    std::string so = argc > 1 ? argv[1] : "plugins/agent/sysop-host/libsysop-host.so";
    std::string dir = "/tmp/rtunnel-plugin-test-" + std::to_string(getpid());
    std::string primary = dir + "/plugins";
    mkdir(dir.c_str(), 0755);
    mkdir(primary.c_str(), 0755);
    std::string state = dir + "/plugins.json";

    rtplug::Config cfg;
    cfg.primary_dir = primary;
    cfg.state_file = state;
    cfg.kind = "agent";
    cfg.host_version = "1.6.222";
    // 按需加载：启动只扫描元数据，空闲 1ms 就回收（测试里只有显式 reapIdle 会触发）
    cfg.idle_ttl_ms = 1;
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
#ifdef RTUNNEL_TEST_PLUGIN_DIR
    // ABI 3 校验：kind 不匹配、host_min 过高、ABI 不符都必须在安装阶段被拒绝
    {
        const std::string pdir = RTUNNEL_TEST_PLUGIN_DIR;
        std::string e;
        std::string relay_so = slurp(pdir + "/fixture-relay.so");
        std::string hostmin_so = slurp(pdir + "/fixture-hostmin.so");
        std::string abi2_so = slurp(pdir + "/fixture-abi2.so");
        std::string ok_so = slurp(pdir + "/fixture-agent.so");
        CHECK(!relay_so.empty() && !hostmin_so.empty() && !abi2_so.empty() && !ok_so.empty(),
              "读取 ABI3 夹具插件");
        CHECK(!rtplug::install("fixture-relay.so", relay_so, e, nullptr, nullptr) &&
                  e.find("与当前宿主 agent 不符") != std::string::npos,
              "kind 与宿主不符被拒绝");
        CHECK(!rtplug::install("fixture-hostmin.so", hostmin_so, e, nullptr, nullptr) &&
                  e.find("要求宿主版本") != std::string::npos,
              "host_min 高于宿主版本被拒绝");
        CHECK(!rtplug::install("fixture-abi2.so", abi2_so, e, nullptr, nullptr) &&
                  e.find("ABI 不兼容") != std::string::npos,
              "ABI 2 插件被 ABI 3 宿主拒绝");
        CHECK(rtplug::install("fixture-agent.so", ok_so, e, nullptr, nullptr),
              "ABI 3 kind=agent 插件安装成功");
        rtplug::PluginInfo fi;
        CHECK(rtplug::get("test-fixture", fi) && fi.kind == "agent" && fi.enabled,
              "安装后记录 kind=agent");
        auto fr = rtplug::call("test-fixture", "ping", "{}");
        CHECK(fr.ok && fr.body.find("\"host_kind\":\"agent\"") != std::string::npos &&
                  fr.body.find("\"host_version\":\"1.6.222\"") != std::string::npos,
              "插件读到宿主 kind/version");
        rtplug::OpInfo oi;
        CHECK(rtplug::opInfo("test-fixture", "ping", oi) && !oi.write &&
                  rtplug::opInfo("test-fixture", "write", oi) && oi.write,
              "op 读写标记来自插件声明");
        std::string rm;
        CHECK(rtplug::remove("test-fixture", rm), "清理测试夹具插件");
    }
#endif

    rtplug::PluginInfo info;
    // 按需加载：启动不 dlopen，但元数据（ops/schema/版本）必须齐，界面才能渲染
    CHECK(rtplug::get("sysop-host", info) && !info.loaded && info.enabled,
          "启动只扫描元数据，不加载插件");
    CHECK(!info.ops.empty() && !info.ui_json.empty(), "未加载时元数据（ops/界面 schema）可用");
    CHECK(info.builtin, "标记为随包插件");
    const std::string bundled_ver = info.version;   // 随包版本号来自插件描述符，随 plugin.json 升级变化

    auto r = rtplug::call("sysop-host", "info", "{}");
    CHECK(r.ok && r.body.find("\"agent_pid\"") != std::string::npos, "首次调用按需加载并成功");
    CHECK(rtplug::isLoaded("sysop-host"), "调用后插件已加载");
    r = rtplug::call("sysop-host", "not_declared", "{}");
    CHECK(!r.ok, "未声明的 op 被拒绝");

    // 空闲回收：有租约/被 pin 时不卸载，都放开且空闲超时才卸载；卸载后仍 enabled，可再按需加载
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        rtplug::pin("sysop-host");
        CHECK(rtplug::reapIdle() == 0 && rtplug::isLoaded("sysop-host"), "插件流打开期间不回收");
        rtplug::unpin("sysop-host");
        rtplug::lease({"sysop-host"}, 60000);
        CHECK(rtplug::reapIdle() == 0 && rtplug::isLoaded("sysop-host"), "租约期内不回收");
        rtplug::lease({}, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(rtplug::reapIdle() == 1 && !rtplug::isLoaded("sysop-host"), "空闲超时自动卸载");
        rtplug::get("sysop-host", info);
        CHECK(info.enabled && !info.loaded, "空闲卸载不改 enabled");
        auto rr = rtplug::call("sysop-host", "info", "{}");
        CHECK(rr.ok && rtplug::isLoaded("sysop-host"), "卸载后再次调用自动加载");
    }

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
            CHECK(rtplug::activate("sysop-host", bundled_ver, aerr), "切换到随包版本: " + aerr);
            rtplug::get("sysop-host", info);
            CHECK(info.loaded && info.active_version == bundled_ver && info.builtin, "随包版本已加载");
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

    // 按需加载下 rescan 不主动加载，但也不能把已经加载的插件卸掉
    {
        std::string lerr;
        CHECK(rtplug::load("sysop-host", lerr), "rescan 前先加载插件");
        rtplug::rescan();
        CHECK(rtplug::get("sysop-host", info) && info.loaded, "rescan 不会卸载已加载插件");
    }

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

    // 并发安装同一批包：批量部署会把多个安装丢进同一进程，暂存目录必须各自唯一、
    // 安装必须串行，否则后一个安装会删掉前一个的 probe.so（表现为 dlopen 失败或 id 不一致）
    {
        std::atomic<int> failed{0};
        std::vector<std::thread> th;
        for (int i = 0; i < 4; ++i) {
            th.emplace_back([&]() {
                for (int k = 0; k < 5; ++k) {
                    std::string ierr;
                    if (!rtplug::install("libsysop-host.so", data, ierr)) {
                        ++failed;
                        printf("并发安装失败: %s\n", ierr.c_str());
                    }
                }
            });
        }
        for (auto& t : th) t.join();
        CHECK(failed.load() == 0, "多线程并发安装全部成功");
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
        CHECK(rtplug::parseUiSchema("{\"schema_version\":5}", sv, serr) && sv == 5, "schema_version 5 合法");
        serr.clear();
        CHECK(!rtplug::parseUiSchema("{\"schema_version\":6}", sv, serr), "schema_version 高于宿主被拒绝");
        serr.clear();
        CHECK(!rtplug::parseUiSchema("{\"schema_version\":\"1\"}", sv, serr), "schema_version 非整数被拒绝");
        serr.clear();
        CHECK(!rtplug::parseUiSchema("[]", sv, serr), "ui_json 不是对象被拒绝");
        serr.clear();
        CHECK(!rtplug::parseUiSchema("{bad json", sv, serr), "ui_json 语法错误被拒绝");
        rtplug::get("sysop-host", info);
        CHECK(info.ui_schema == 3, "样本插件报告的 schema 版本是 3");
    }

    // 版本保留：现场安装只保留最新 3 个版本（当前/上一个始终保留），旧目录要删掉
    {
        rtplug::unload("sysop-host", err);
        std::string pdir = primary + "/sysop-host";
        rmrf(pdir);
        std::string vroot = pdir + "/versions";
        for (int i = 1; i <= 5; ++i) {
            std::string ver = "1.0." + std::to_string(i);
            std::string vd = vroot + "/" + ver;
            std::string cmd = "mkdir -p '" + vd + "'";
            if (system(cmd.c_str()) != 0) continue;
            FILE* f = fopen((vd + "/libsysop-host.so").c_str(), "wb");
            if (f) {
                fwrite(data.data(), 1, data.size(), f);
                fclose(f);
                chmod((vd + "/libsysop-host.so").c_str(), 0755);
            }
            std::string mf = "{\"id\":\"sysop-host\",\"name\":\"Sysop Host\",\"version\":\"" + ver +
                             "\",\"arch\":\"all\"}";
            FILE* m = fopen((vd + "/plugin.json").c_str(), "wb");
            if (m) {
                fwrite(mf.data(), 1, mf.size(), m);
                fclose(m);
            }
        }
        unlink((pdir + "/current").c_str());
        symlink("versions/1.0.5", (pdir + "/current").c_str());
        rtplug::rescan();
        rtplug::PluginInfo pinfo;
        rtplug::get("sysop-host", pinfo);
        bool has3 = false, has4 = false, has5 = false, old1 = false, old2 = false;
        for (auto& v : pinfo.versions) {
            if (v.builtin) continue;
            if (v.version == "1.0.3") has3 = true;
            if (v.version == "1.0.4") has4 = true;
            if (v.version == "1.0.5") has5 = true;
            if (v.version == "1.0.1") old1 = true;
            if (v.version == "1.0.2") old2 = true;
        }
        struct stat sst {};
        bool dir1 = stat((vroot + "/1.0.1").c_str(), &sst) == 0;
        bool dir2 = stat((vroot + "/1.0.2").c_str(), &sst) == 0;
        CHECK(has3 && has4 && has5 && !old1 && !old2 && !dir1 && !dir2,
              "只保留最新 3 个插件版本并删除旧版本目录");
    }

    // 插件文件完整性：manifest 的 sha256 与 .so 不一致时拒绝加载该版本
    if (argc > 2) {
        std::string pkg = slurp(argv[2]);
        if (!pkg.empty()) {
            rtplug::unload("sysop-host", err);
            std::string oid, over;
            err.clear();
            CHECK(rtplug::install("renamed-pkg.tar.gz", pkg, err, &oid, &over) && !over.empty(),
                  "安装用于校验测试的版本");
            std::string vdir = primary + "/sysop-host/versions/" + over;
            std::string sofile = vdir + "/libsysop-host.so";
            FILE* f = fopen(sofile.c_str(), "ab");
            if (f) {
                fputc(0, f);
                fclose(f);
            }
            rtplug::rescan();
            rtplug::PluginInfo pinfo;
            rtplug::get("sysop-host", pinfo);
            bool still = false;
            for (auto& v : pinfo.versions)
                if (!v.builtin && v.version == over) still = true;
            CHECK(!still && pinfo.error.find("sha256") != std::string::npos,
                  "篡改 .so 后 sha256 校验失败并拒绝该版本");
            rmrf(vdir);
            rtplug::rescan();
        }
    }

    // Ed25519 签名链：生成密钥、签名、验签、篡改拒绝
    {
        std::string priv, pub, sgnerr, sig, verr;
        CHECK(rtutil::ed25519Generate(priv, pub, sgnerr), "生成 Ed25519 插件签名密钥");
        const std::string pkg = "pretend-plugin-tar-gz-payload";
        CHECK(rtutil::ed25519SignHex(priv, pkg, sig, sgnerr) && sig.size() == 128, "插件包签名");
        CHECK(rtutil::ed25519VerifyHex(pub, sig, pkg, verr), "插件包验签通过");
        std::string tampered = pkg;
        tampered[3] ^= 1;
        CHECK(!rtutil::ed25519VerifyHex(pub, sig, tampered, verr), "篡改内容验签失败");
        std::string badsig = sig;
        badsig[0] = badsig[0] == 'a' ? 'b' : 'a';
        CHECK(!rtutil::ed25519VerifyHex(pub, badsig, pkg, verr), "篡改签名验签失败");
    }

    // 清理
    rmrf(dir);
    printf("%s\n", failures ? "plugin host test FAILED" : "plugin host test passed");
    return failures ? 1 : 0;
}