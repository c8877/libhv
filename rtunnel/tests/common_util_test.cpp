// 公共小工具单测：shell 引号、URL 编解码、递归建目录/删除（纯 POSIX，无 libhv）
#include "common/fs_util.hpp"
#include "common/shell_quote.hpp"
#include "common/url_encoding.hpp"

#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <string>

static int g_fail = 0;

static void check(const char* what, bool ok, const std::string& detail = "") {
    if (!ok) {
        printf("FAIL: %s %s\n", what, detail.c_str());
        g_fail++;
    }
}

static bool exists(const std::string& p) {
    struct stat st {};
    return lstat(p.c_str(), &st) == 0;
}

int main() {
    // ---- rtshell
    check("quote plain", rtshell::quote("abc") == "'abc'", rtshell::quote("abc"));
    check("quote empty", rtshell::quote("") == "''", rtshell::quote(""));
    check("quote single", rtshell::quote("a'b") == "'a'\\''b'", rtshell::quote("a'b"));
    check("quote spaces", rtshell::quote("a b;$(x)") == "'a b;$(x)'", rtshell::quote("a b;$(x)"));
    check("quoteIfNeeded safe", rtshell::quoteIfNeeded("--top-ports=100") == "--top-ports=100");
    check("quoteIfNeeded unsafe", rtshell::quoteIfNeeded("a b") == "'a b'", rtshell::quoteIfNeeded("a b"));
    check("quoteIfNeeded empty", rtshell::quoteIfNeeded("") == "''");

    // ---- rturl
    check("encode unreserved", rturl::encode("aZ0-_.~") == "aZ0-_.~");
    check("encode space", rturl::encode("a b") == "a%20b", rturl::encode("a b"));
    check("encode utf8", rturl::encode("\xe4\xb8\xad") == "%E4%B8%AD", rturl::encode("\xe4\xb8\xad"));
    check("encode extra safe", rturl::encode("0.0.0.0:9443,x", ":,") == "0.0.0.0:9443,x",
          rturl::encode("0.0.0.0:9443,x", ":,"));
    check("decode basic", rturl::decode("a%20b") == "a b", rturl::decode("a%20b"));
    check("decode lowercase hex", rturl::decode("%e4%b8%ad") == "\xe4\xb8\xad");
    check("decode plus kept", rturl::decode("a+b") == "a+b", rturl::decode("a+b"));
    check("decode bad percent", rturl::decode("a%zz%2") == "a%zz%2", rturl::decode("a%zz%2"));
    check("encode/decode roundtrip", rturl::decode(rturl::encode("a b/c?d=\xe4\xb8\xad")) == "a b/c?d=\xe4\xb8\xad");

    // ---- rtfs
    const std::string base = "/tmp/rtunnel-common-util-" + std::to_string((long long)getpid());
    rtfs::removeTree(base);
    std::string err;
    check("mkdirs nested", rtfs::mkdirs(base + "/a/b/c", 0755, &err), err);
    check("mkdirs dir exists", exists(base + "/a/b/c"));
    check("mkdirs existing ok", rtfs::mkdirs(base + "/a/b/c", 0755, &err), err);
    // 路径里有一段是普通文件：必须失败并给出原因
    {
        std::ofstream f(base + "/plain");
        f << "x";
    }
    err.clear();
    check("mkdirs under file fails", !rtfs::mkdirs(base + "/plain/sub", 0755, &err));
    check("mkdirs error text", err.find("mkdir") == 0, err);
    // 符号链接不跟随：删除链接本身，外部目标仍在
    const std::string outside = base + "-outside";
    rtfs::removeTree(outside);
    check("mkdir outside", rtfs::mkdirs(outside));
    {
        std::ofstream f(outside + "/keep");
        f << "keep";
    }
    check("symlink create", symlink(outside.c_str(), (base + "/a/link").c_str()) == 0);
    check("removeTree", rtfs::removeTree(base));
    check("removeTree base gone", !exists(base));
    check("removeTree symlink target kept", exists(outside + "/keep"));
    rtfs::removeTree(outside);
    check("removeTree missing false", !rtfs::removeTree(base));

    if (g_fail) {
        printf("\n%d FAILED\n", g_fail);
        return 1;
    }
    printf("\nall passed\n");
    return 0;
}
