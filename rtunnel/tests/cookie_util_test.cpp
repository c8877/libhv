// Cookie 请求头按名取值的单测（纯字符串逻辑，无网络/无 libhv）
#include "core/cookie_util.hpp"

#include <stdio.h>

static int g_fail = 0;

static void one(const char* header, const char* key, const char* want, const char* what) {
    std::string got = adminCookieFromHeader(header, key);
    if (got != want) {
        printf("FAIL: %s: header=[%s] key=[%s] got=[%s] want=[%s]\n", what, header, key,
               got.c_str(), want);
        g_fail++;
    }
}

int main() {
    one("rt_sid=abc", "rt_sid", "abc", "only cookie");
    one("other=1; rt_sid=abc", "rt_sid", "abc", "target second");
    one("rt_sid=abc; other=1", "rt_sid", "abc", "target first");
    one("rt_sid=abc; rt_sid=def", "rt_sid", "abc", "duplicate takes first");
    one("  rt_sid = abc  ", "rt_sid", "abc", "spaces around name/value");
    one("rt_sid=abc=def", "rt_sid", "abc=def", "value with equals");
    one("foo; rt_sid=abc", "rt_sid", "abc", "leading item without equals");
    one("", "rt_sid", "", "empty header");
    one("other=1", "rt_sid", "", "missing key");
    one("rt_sid=abc", "", "", "empty key");
    one("rt_sid=", "rt_sid", "", "empty value");
    one("rt_sid=a;b", "rt_sid", "a", "semicolon splits value (same as HttpCookie)");

    if (g_fail) {
        printf("\n%d FAILED\n", g_fail);
        return 1;
    }
    printf("\nall passed\n");
    return 0;
}
