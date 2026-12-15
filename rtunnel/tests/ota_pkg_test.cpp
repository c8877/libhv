// OTA 部署包解包的安全单测：路径越界/符号链接/异常类型/大小与截断/正常回环。
// 只依赖 ota_pkg.cpp（+ header-only json），不启进程不连网。
#include "agent/ota_pkg.hpp"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <string>

static int g_fail = 0;

static void expect(bool ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        g_fail++;
    }
}

static void putOctal(char* p, size_t len, unsigned long long v) {
    // 6 位八进制 + NUL + 空格，与 GNU tar 一致
    char buf[32];
    snprintf(buf, sizeof(buf), "%0*llo", (int)(len - 2), v);
    memcpy(p, buf, len - 2);
    p[len - 2] = '\0';
    p[len - 1] = ' ';
}

static std::string header(const std::string& name, unsigned long long size, char type,
                          unsigned mode, const std::string& prefix, bool corrupt_sum) {
    char h[512];
    memset(h, 0, sizeof(h));
    snprintf(h, 100, "%s", name.c_str());
    // size 字段由调用方可能传超出 11 位八进制的值：走自定义路径
    char sz[16];
    snprintf(sz, sizeof(sz), "%0*llo", 11, (unsigned long long)(size & 077777777777ULL));
    memcpy(h + 124, sz, 11);
    h[135] = ' ';
    putOctal(h + 100, 8, mode);
    putOctal(h + 108, 8, 0);
    putOctal(h + 116, 8, 0);
    putOctal(h + 136, 12, 0);
    h[156] = type;
    memcpy(h + 257, "ustar", 5);
    if (!prefix.empty()) snprintf(h + 345, 155, "%s", prefix.c_str());
    // 校验和
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; ++i) sum += (unsigned char)h[i];
    if (corrupt_sum) sum += 1;
    snprintf(h + 148, 8, "%06o", sum & 0777777U);
    h[154] = '\0';
    h[155] = ' ';
    return std::string(h, 512);
}

static std::string entry(const std::string& name, const std::string& content, char type = '0',
                         unsigned mode = 0644, const std::string& prefix = "",
                         bool corrupt_sum = false, long long declared = -1) {
    unsigned long long sz = declared >= 0 ? (unsigned long long)declared : content.size();
    std::string out = header(name, sz, type, mode, prefix, corrupt_sum);
    if (type == '0' || type == '\0') {
        out += content;
        size_t pad = (512 - (content.size() % 512)) % 512;
        out.append(pad, '\0');
    }
    return out;
}

static std::string endBlocks() {
    return std::string(1024, '\0');
}

static std::string readAll(const std::string& path, bool& ok) {
    ok = false;
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return std::string();
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) out.append(buf, n);
    fclose(fp);
    ok = true;
    return out;
}

static bool extractOk(const std::string& tar, const std::string& dir, std::string& err) {
    return rtopkg::extract(tar, dir, err);
}

int main() {
    const std::string base = "/tmp/rtunnel-ota-pkg-test";
    rtopkg::removeTree(base);

    std::string err;
    const std::string goodManifest =
        "{\"name\":\"rtunnel-agent\",\"variant\":\"web\",\"version\":\"1.6.145\","
        "\"arch\":\"x86_64\",\"binary\":\"bin/rtunnel-agent\"}";

    // 1) 正常包：目录 + 文件 + 可执行位 + manifest，解包后可定位根并读 manifest
    {
        std::string tar;
        tar += entry("rtunnel-agent-1.6.145-x86_64/", "", '5', 0755);
        tar += entry("rtunnel-agent-1.6.145-x86_64/bin/", "", '5', 0755);
        tar += entry("rtunnel-agent-1.6.145-x86_64/bin/rtunnel-agent", "BIN!", '0', 0755);
        tar += entry("rtunnel-agent-1.6.145-x86_64/manifest.json", goodManifest, '0', 0644);
        tar += endBlocks();
        std::string dir = base + "/ok";
        expect(rtopkg::isTar(tar), "isTar accepts ustar");
        expect(extractOk(tar, dir, err), "normal package extracts");
        bool ok = false;
        std::string content =
            readAll(dir + "/rtunnel-agent-1.6.145-x86_64/bin/rtunnel-agent", ok);
        expect(ok && content == "BIN!", "extracted file content intact");
        struct stat st {};
        expect(stat((dir + "/rtunnel-agent-1.6.145-x86_64/bin/rtunnel-agent").c_str(), &st) == 0 &&
                   (st.st_mode & 0777) == 0755,
               "executable bit kept");
        std::string root;
        expect(rtopkg::resolveRoot(dir, root, err), "resolveRoot finds top dir");
        expect(root == dir + "/rtunnel-agent-1.6.145-x86_64", "resolveRoot path correct");
        rtopkg::Manifest m;
        expect(rtopkg::readManifest(root, m, err), "readManifest ok");
        expect(m.name == "rtunnel-agent" && m.variant == "web" && m.arch == "x86_64" &&
                   m.binary == "bin/rtunnel-agent" && m.version == "1.6.145",
               "manifest fields parsed");
    }

    // 2) 越界路径一律拒绝：..、绝对路径、内嵌 ..、prefix 带 ..
    {
        const char* bads[] = {"../evil", "a/../../evil", "/etc/passwd", "a/../b", "./a", "a//b"};
        for (const char* name : bads) {
            std::string tar = entry(name, "x") + endBlocks();
            std::string dir = base + "/bad";
            rtopkg::removeTree(dir);
            err.clear();
            expect(!extractOk(tar, dir, err), (std::string("reject path: ") + name).c_str());
            expect(err == "unsafe entry path", "unsafe path error message");
        }
        std::string tar = entry("evil", "x", '0', 0644, "..") + endBlocks();
        expect(!extractOk(tar, base + "/bad", err), "reject prefix traversal");
    }

    // 3) 链接/设备/fifo/pax 一律拒绝
    {
        const char* types[] = {"2", "1", "3", "4", "6", "x"};
        for (const char* t : types) {
            std::string tar = entry("link", "", t[0]) + endBlocks();
            std::string dir = base + "/type";
            rtopkg::removeTree(dir);
            err.clear();
            expect(!extractOk(tar, dir, err), (std::string("reject type ") + t).c_str());
            expect(err == "unsupported tar entry type", "unsupported type error message");
        }
    }

    // 4) 头部校验：magic / 校验和 / 八进制字段
    {
        std::string tar = entry("a", "x");
        tar[257] = 'X';
        expect(!extractOk(tar, base + "/hdr", err), "reject bad magic");
        expect(err == "bad tar magic", "bad magic message");

        std::string tar2 = entry("a", "x", '0', 0644, "", true) + endBlocks();
        expect(!extractOk(tar2, base + "/hdr", err), "reject bad checksum");
        expect(err == "bad tar checksum", "bad checksum message");
    }

    // 5) 截断与声明超大：data 不够、size 超出 MAX_FILE 都要拒绝且不落半截文件
    {
        std::string tar = entry("a", "0123456789", '0', 0644, "", false, 100000);
        expect(!extractOk(tar, base + "/trunc", err), "reject truncated file body");
        expect(err == "truncated tar", "truncated message");

        std::string big = entry("big", "", '0', 0644, "", false, 200LL * 1024 * 1024);
        expect(!extractOk(big, base + "/big", err), "reject oversized entry");
        expect(err == "package too large", "oversized message");
        struct stat st {};
        expect(stat((base + "/big/big").c_str(), &st) != 0, "oversized file not created");
    }

    // 5b) 条目数上限：超过 MAX_ENTRIES 直接拒绝
    {
        std::string many;
        for (int i = 0; i < 4097; ++i) many += entry("f" + std::to_string(i), "");
        many += endBlocks();
        std::string dir = base + "/many";
        rtopkg::removeTree(dir);
        err.clear();
        expect(!extractOk(many, dir, err), "reject too many entries");
        expect(err == "too many entries", "too many entries message");
    }

    // 6) 缺少结束块：不能让半截包算成功
    {
        std::string tar = entry("a", "x");
        expect(!extractOk(tar, base + "/noend", err), "reject tar without end blocks");
        expect(err == "truncated tar", "no-end message");
    }

    // 7) 多个包根目录要报错（避免选错版本）
    {
        std::string tar;
        tar += entry("a/manifest.json", goodManifest);
        tar += entry("b/manifest.json", goodManifest);
        tar += endBlocks();
        std::string dir = base + "/multi";
        expect(extractOk(tar, dir, err), "multi-root package extracts");
        std::string root;
        expect(!rtopkg::resolveRoot(dir, root, err), "resolveRoot rejects multiple roots");
        expect(err == "multiple package roots", "multi-root message");
    }

    // 8) manifest 校验：name/variant/arch/binary 形态与 version 字符集
    {
        struct Bad {
            const char* json;
            const char* what;
        } bads[] = {
            {"{\"name\":\"other\",\"variant\":\"web\",\"version\":\"1.0.0\",\"arch\":\"x86_64\",\"binary\":\"bin/rtunnel-agent\"}", "manifest name mismatch"},
            {"{\"name\":\"rtunnel-agent\",\"variant\":\"full\",\"version\":\"1.0.0\",\"arch\":\"x86_64\",\"binary\":\"bin/rtunnel-agent\"}", "manifest variant invalid"},
            {"{\"name\":\"rtunnel-agent\",\"variant\":\"web\",\"version\":\"1.0/../x\",\"arch\":\"x86_64\",\"binary\":\"bin/rtunnel-agent\"}", "manifest version invalid"},
            {"{\"name\":\"rtunnel-agent\",\"variant\":\"web\",\"version\":\"1.0.0\",\"arch\":\"x86_64\",\"binary\":\"../agent\"}", "manifest binary mismatch"},
            {"not json", "bad manifest json"},
        };
        for (const auto& b : bads) {
            std::string dir = base + "/man";
            rtopkg::removeTree(dir);
            std::string tar = entry("manifest.json", b.json) + endBlocks();
            expect(extractOk(tar, dir, err), "manifest package extracts");
            rtopkg::Manifest m;
            err.clear();
            expect(!rtopkg::readManifest(dir, m, err), (std::string("reject ") + b.what).c_str());
        }
    }

    rtopkg::removeTree(base);
    if (g_fail) {
        printf("\n%d FAILED\n", g_fail);
        return 1;
    }
    printf("\nall passed\n");
    return 0;
}
