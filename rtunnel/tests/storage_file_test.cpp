// 存储插件文件 op 测试：创建/列目录/属性/三种读取/移动/递归删除与安全边界。
#include "storage_file_ops.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using nlohmann::json;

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

static bool writeFile(const std::string& path, const std::string& content) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < content.size()) {
        ssize_t n = write(fd, content.data() + off, content.size() - off);
        if (n <= 0) {
            close(fd);
            return false;
        }
        off += (size_t)n;
    }
    close(fd);
    return true;
}

static void cleanup(const std::string& path) {
    struct stat st {};
    if (lstat(path.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = opendir(path.c_str());
        if (d) {
            struct dirent* de;
            while ((de = readdir(d)) != nullptr) {
                std::string n = de->d_name;
                if (n == "." || n == "..") continue;
                cleanup(path + "/" + n);
            }
            closedir(d);
        }
        rmdir(path.c_str());
        return;
    }
    unlink(path.c_str());
}

int main() {
    std::string root = "/tmp/rtunnel-storage-file-test-" + std::to_string(getpid());
    mkdir(root.c_str(), 0755);

    // 新建目录 / 文件
    auto r = rtstorage::fileMkdir({{"path", root + "/a"}});
    CHECK(r.value("ok", false), "创建目录");
    r = rtstorage::fileMkdir({{"path", root + "/a"}});
    CHECK(!r.value("ok", true), "重复创建目录报错");
    r = rtstorage::fileCreate({{"path", root + "/a/hello.txt"}, {"content", "hello world\nline2\n"}});
    CHECK(r.value("ok", false) && r["data"].value("size", 0) == 18, "创建文件并写入内容");
    r = rtstorage::fileCreate({{"path", root + "/a/hello.txt"}});
    CHECK(!r.value("ok", true), "同名文件不覆盖");

    // 列目录：目录在前、按名称排序，带 stat 字段
    r = rtstorage::fileMkdir({{"path", root + "/a/sub"}});
    CHECK(r.value("ok", false), "创建子目录");
    r = rtstorage::fileList({{"path", root + "/a"}});
    CHECK(r.value("ok", false), "列目录成功");
    auto entries = r["data"]["entries"];
    CHECK(entries.size() == 2 && entries[0]["name"] == "sub" && entries[1]["name"] == "hello.txt",
          "目录在前且按名称排序");
    CHECK(entries[1].contains("mtime_ms") && entries[1].contains("mode_str") && entries[1].contains("uid"),
          "条目包含 stat 字段");
    CHECK(r["data"].value("truncated", true) == false, "列表未截断");

    // 属性
    r = rtstorage::fileStat({{"path", root + "/a/hello.txt"}});
    CHECK(r.value("ok", false) && r["data"].value("size", 0) == 18, "属性返回大小");
    CHECK(r["data"].value("path", std::string()) == root + "/a/hello.txt", "属性包含路径");
    CHECK(r["data"].value("mode_str", std::string()).rfind("-rw", 0) == 0, "属性权限字符串");
    CHECK(r["data"].value("mtime_ms", 0LL) > 0 && r["data"].value("atime_ms", 0LL) > 0 &&
          r["data"].value("ctime_ms", 0LL) > 0, "属性包含三种时间");

    // 读取：txt / hex / tail（tail 按行对齐并标记截断）
    r = rtstorage::fileRead({{"path", root + "/a/hello.txt"}, {"mode", "txt"}});
    CHECK(r.value("ok", false) && r["data"].value("text", std::string()) == "hello world\nline2\n",
          "文本读取");
    r = rtstorage::fileRead({{"path", root + "/a/hello.txt"}, {"mode", "hex"}});
    CHECK(r.value("ok", false) && r["data"].value("hex", std::string()).rfind("68656c6c6f", 0) == 0,
          "HEX 读取");
    std::string big = std::string(3000, 'A') + "\nTAIL-LINE\n";
    writeFile(root + "/a/big.log", big);
    r = rtstorage::fileRead({{"path", root + "/a/big.log"}, {"mode", "tail"}, {"max_bytes", 1024}});
    CHECK(r.value("ok", false) && r["data"].value("text", std::string()) == "TAIL-LINE\n" &&
          r["data"].value("offset", 0LL) == 3001 && r["data"].value("truncated", false),
          "尾部读取按行对齐并标记截断");
    r = rtstorage::fileRead({{"path", root + "/a"}, {"mode", "txt"}});
    CHECK(!r.value("ok", true), "目录不能按文件读取");
    r = rtstorage::fileRead({{"path", root + "/a/hello.txt"}, {"mode", "xml"}});
    CHECK(!r.value("ok", true), "未知打开方式被拒绝");

    // 移动
    r = rtstorage::fileMkdir({{"path", root + "/dest"}});
    CHECK(r.value("ok", false), "创建目标目录");
    r = rtstorage::fileMove({{"dest", root + "/dest"}, {"paths", json::array({root + "/a/hello.txt"})}});
    CHECK(r.value("ok", false) && r["data"]["moved"].size() == 1, "移动文件");
    struct stat st {};
    CHECK(stat((root + "/dest/hello.txt").c_str(), &st) == 0, "文件已到目标目录");
    r = rtstorage::fileMove({{"dest", root + "/dest"}, {"paths", json::array({root + "/a/hello.txt"})}});
    CHECK(!r.value("ok", false) || r["data"]["failed"].size() == 1, "源已不存在时移动失败");
    r = rtstorage::fileCreate({{"path", root + "/dest/sub2"}});
    CHECK(r.value("ok", false), "在目标目录创建文件");
    r = rtstorage::fileMove({{"dest", root + "/a"}, {"paths", json::array({root + "/a"})}});
    CHECK(!r.value("ok", false) || r["data"]["failed"].size() == 1, "不能移动到自身");

    // 递归删除目录
    writeFile(root + "/a/sub/deep.txt", "deep");
    r = rtstorage::fileDelete({{"paths", json::array({root + "/a"})}});
    CHECK(r.value("ok", false) && r["data"]["deleted"].size() == 1 && r["data"]["failed"].size() == 0,
          "递归删除目录");
    CHECK(stat((root + "/a").c_str(), &st) != 0, "目录及其子孙已删除");
    r = rtstorage::fileDelete({{"paths", json::array({"/"})}});
    CHECK(r.value("ok", false) && r["data"]["failed"].size() == 1, "拒绝删除根目录");

    // 目录空间占用：按块递归统计，包含子孙与文件数
    r = rtstorage::fileMkdir({{"path", root + "/usage"}});
    CHECK(r.value("ok", false), "创建统计测试目录");
    writeFile(root + "/usage/a.txt", std::string(4096, 'a'));
    writeFile(root + "/usage/b.txt", std::string(2048, 'b'));
    r = rtstorage::fileMkdir({{"path", root + "/usage/nested"}});
    CHECK(r.value("ok", false), "创建统计子目录");
    writeFile(root + "/usage/nested/c.txt", "hello");
    r = rtstorage::fileUsage({{"paths", json::array({root + "/usage"})}});
    CHECK(r.value("ok", false) && r["data"]["items"].size() == 1, "目录空间占用返回一项");
    {
        const auto& u = r["data"]["items"][0];
        CHECK(u.value("ok", false) && u.value("is_dir", false) &&
              u.value("files", 0LL) == 3 && u.value("dirs", 0LL) == 1 &&
              u.value("disk_bytes", 0LL) >= 8192 &&
              u.value("apparent_bytes", 0LL) >= 6149 &&
              u.value("truncated", true) == false,
              "目录空间占用递归统计子孙");
    }
    r = rtstorage::fileUsage({{"paths", json::array({root + "/usage/a.txt"})}});
    CHECK(r.value("ok", false) && r["data"]["items"][0].value("files", 0LL) == 1 &&
          r["data"]["items"][0].value("disk_bytes", 0LL) >= 4096, "文件空间占用");
    r = rtstorage::fileUsage({{"paths", json::array({"/no/such/path"})}});
    CHECK(r.value("ok", false) && !r["data"]["items"][0].value("ok", true), "不存在路径标记失败");

    // 路径与系统目录保护
    r = rtstorage::fileList({{"path", "relative/path"}});
    CHECK(!r.value("ok", true), "拒绝相对路径");
    r = rtstorage::fileList({{"path", "/a/../b"}});
    CHECK(!r.value("ok", true), "拒绝 .. 路径");
    r = rtstorage::fileCreate({{"path", "/proc/rtunnel-test"}});
    CHECK(!r.value("ok", true), "拒绝在 /proc 下创建文件");
    r = rtstorage::fileMkdir({{"path", "/sys/rtunnel-test"}});
    CHECK(!r.value("ok", true), "拒绝在 /sys 下创建目录");

    cleanup(root);
    printf("%s\n", failures ? "storage file test FAILED" : "storage file test passed");
    return failures ? 1 : 0;
}
