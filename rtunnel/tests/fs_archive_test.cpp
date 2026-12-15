// 目录归档流（fs_archive）往返单测：目录树 → gzip+ustar 流 → 解压解包 → 内容/权限一致。
#include "agent/fs_archive.hpp"
#include "agent/ota_pkg.hpp"
#include "common/gzip_util.hpp"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

static int g_fail = 0;

static void expect(bool ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        g_fail++;
    }
}

static void writeFile(const std::string& path, const std::string& data, int mode) {
    FILE* fp = fopen(path.c_str(), "wb");
    if (!fp) return;
    if (!data.empty()) fwrite(data.data(), 1, data.size(), fp);
    fclose(fp);
    chmod(path.c_str(), mode);
}

static bool readFile(const std::string& path, std::string& out) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    out.clear();
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) out.append(buf, n);
    fclose(fp);
    return true;
}

static bool archiveAll(const std::string& dir, const std::string& base, std::string& gz,
                       size_t cap, std::string& err) {
    int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd < 0) {
        err = "open dir failed";
        return false;
    }
    rtfs::ArchiveStream as(fd, base);
    gz.clear();
    for (;;) {
        char buf[16384];
        size_t n = 0;
        size_t want = cap < sizeof(buf) ? cap : sizeof(buf);
        int rc = as.read(buf, want, n, err);
        if (rc != 0) return false;
        if (n == 0) break;
        gz.append(buf, n);
    }
    return true;
}

int main() {
    const std::string base = "/tmp/rtunnel-fs-archive-test";
    rtopkg::removeTree(base);
    mkdir(base.c_str(), 0755);
    mkdir((base + "/src").c_str(), 0755);
    mkdir((base + "/src/sub").c_str(), 0755);
    mkdir((base + "/out").c_str(), 0755);
    writeFile(base + "/src/hello.txt", "hello archive", 0644);
    writeFile(base + "/src/run.sh", "#!/bin/sh\necho hi\n", 0755);
    writeFile(base + "/src/empty.txt", "", 0644);
    std::string bin;
    for (int i = 0; i < 70000; ++i) bin.push_back((char)('a' + i % 26));
    writeFile(base + "/src/sub/big.bin", bin, 0644);

    std::string err, gz;
    expect(archiveAll(base + "/src", "pkg", gz, 16384, err), "archive stream completes");

    // 同一目录树用很小分块读一遍：结果必须逐字节一致（流式分块与 tar 对齐无关）
    std::string gz7;
    expect(archiveAll(base + "/src", "pkg", gz7, 7, err), "archive stream completes with tiny chunks");
    expect(gz == gz7, "chunk size does not change compressed stream");

    std::string tar;
    expect(gzipDecompress(gz.data(), gz.size(), tar, 0), "gzip decompress ok");
    expect(rtopkg::isTar(tar), "archive payload is ustar");

    expect(rtopkg::extract(tar, base + "/out", err), "extract archive ok");
    std::string got;
    expect(readFile(base + "/out/pkg/hello.txt", got) && got == "hello archive", "hello.txt content");
    expect(readFile(base + "/out/pkg/empty.txt", got) && got.empty(), "empty.txt content");
    expect(readFile(base + "/out/pkg/sub/big.bin", got) && got == bin, "big.bin content");
    struct stat st {};
    expect(stat((base + "/out/pkg/run.sh").c_str(), &st) == 0 && (st.st_mode & 0777) == 0755,
           "executable bit kept");

    // 空目录也要产出可解包的最小归档（只有目录条目 + 结束块）
    std::string empty_dir = base + "/emptydir";
    mkdir(empty_dir.c_str(), 0755);
    std::string gz_empty;
    expect(archiveAll(empty_dir, "e", gz_empty, 4096, err), "empty dir archive ok");
    std::string tar_empty;
    expect(gzipDecompress(gz_empty.data(), gz_empty.size(), tar_empty, 0) &&
               rtopkg::isTar(tar_empty),
           "empty dir archive is valid tar");
    expect(rtopkg::extract(tar_empty, base + "/out_empty", err), "empty dir archive extracts");

    // 不存在的目录按错误返回，不能假装成功
    std::string dummy;
    expect(!archiveAll(base + "/no-such-dir", "x", dummy, 4096, err), "missing dir fails");

    rtopkg::removeTree(base);
    if (g_fail) {
        printf("\n%d FAILED\n", g_fail);
        return 1;
    }
    printf("\nall passed\n");
    return 0;
}
