// 权限组求值单测：设备列表可见性、显式拒绝、rtk 令牌级规则、租户隔离、多规则并集。
// 只依赖 relay_acl.cpp，不需要 relay/DB。
#include "relay/relay_acl.hpp"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_fail;                                                     \
        }                                                                 \
    } while (0)

static GroupAclRule rule(const char* user, const char* devid) {
    GroupAclRule r;
    r.user = user;
    r.devid = devid;
    return r;
}

// 空规则表：谁都不许（未分组等于无权限）
static void testEmpty() {
    GroupAcl acl;
    acl.set({}, {}, {}, {});
    CHECK(!acl.device("u", 0, "dev1"));
    CHECK(!acl.grantOf("u", 0, "dev1").device);
    CHECK(acl.rulesFor("u", 0).empty());
    CHECK(acl.ruleCount() == 0);
}

// 显式绑定空权限组：permClientRules 会下发 devid="*" 的全空规则用于拒绝。
// 它不能被当成「可见」，否则一个零权限的 rtk 能看到全部设备。
static void testExplicitDeny() {
    GroupAcl acl;
    acl.set({rule("u", "*")}, {"u"}, {7}, {});
    CHECK(!acl.device("u", 7, "dev1"));
    CHECK(!acl.grantOf("u", 7, "dev1").device);
    CHECK(acl.rulesFor("u", 7).empty());

    // 账号级（token_id=0）令牌不认这条令牌级规则，仍是零权限
    CHECK(!acl.device("u", 0, "dev1"));
}

// 只有 device.view：列表里能看到，但不能开端口、不能用 shell。
static void testViewOnly() {
    GroupAclRule r = rule("u", "*");
    r.view = true;
    r.token_id = 7;
    GroupAcl acl;
    acl.set({r}, {"u"}, {7}, {});

    GroupAclGrant g = acl.grantOf("u", 7, "dev1");
    CHECK(g.device);
    CHECK(g.view);
    CHECK(g.ports.empty());
    CHECK(!g.shell);
    CHECK(acl.device("u", 7, "dev1"));
    CHECK(!acl.check("u", 7, "dev1", 22, 0, nullptr, 0, 0, 0, 0));
    CHECK(!acl.check("u", 7, "dev1", 0, 1, nullptr, 0, 0, 0, 0));
}

// 令牌级规则只作用于该令牌；账号下其它令牌不受影响。
static void testTokenScope() {
    GroupAclRule r = rule("u", "dev1");
    r.ports = "22";
    r.token_id = 7;
    GroupAcl acl;
    acl.set({r}, {"u"}, {7, 8}, {});

    CHECK(acl.check("u", 7, "dev1", 22, 0, nullptr, 0, 0, 0, 0));
    CHECK(!acl.check("u", 8, "dev1", 22, 0, nullptr, 0, 0, 0, 0));   // 令牌 8 也是 scoped，但没有规则
    CHECK(!acl.check("u", 0, "dev1", 22, 0, nullptr, 0, 0, 0, 0));   // 未带令牌不等于令牌 7
}

// 设备模式与端口段：dev* 后缀通配、9000-9100 区间、* 全放行。
static void testPatterns() {
    GroupAclRule r = rule("u", "edge*");
    r.ports = "22,9000-9100";
    GroupAcl acl;
    acl.set({r}, {"u"}, {}, {});

    CHECK(acl.check("u", 0, "edge01", 22, 0, nullptr, 0, 0, 0, 0));
    CHECK(acl.check("u", 0, "edge01", 9050, 0, nullptr, 0, 0, 0, 0));
    CHECK(!acl.check("u", 0, "edge01", 9101, 0, nullptr, 0, 0, 0, 0));
    CHECK(!acl.check("u", 0, "core01", 22, 0, nullptr, 0, 0, 0, 0));  // devid 不匹配

    GroupAclRule all = rule("u", "dev1");
    all.ports = "*";
    GroupAcl acl2;
    acl2.set({all}, {"u"}, {}, {});
    CHECK(acl2.check("u", 0, "dev1", 65535, 0, nullptr, 0, 0, 0, 0));
}

// 多规则并集：端口拼接、布尔位或、文件权限取最大。
static void testUnion() {
    GroupAclRule a = rule("u", "dev1");
    a.ports = "22";
    a.file = 1;
    GroupAclRule b = rule("u", "dev1");
    b.ports = "8080";
    b.file = 2;
    b.shell = true;
    GroupAcl acl;
    acl.set({a, b}, {"u"}, {}, {});

    GroupAclGrant g = acl.grantOf("u", 0, "dev1");
    CHECK(g.device);
    CHECK(g.ports == "22,8080");
    CHECK(g.file == 2);
    CHECK(g.shell);
    CHECK(acl.check("u", 0, "dev1", 8080, 0, nullptr, 0, 0, 0, 0));
    CHECK(acl.check("u", 0, "dev1", 0, 1, nullptr, 0, 0, 0, 0));
    CHECK(acl.check("u", 0, "dev1", 0, 0, nullptr, 0, 1, 1, 0));   // 读写文件
}

// 租户隔离：规则 tenant_id 与设备所属租户不一致时，可见性和能力都不生效。
static void testTenant() {
    GroupAclRule r = rule("u", "dev1");
    r.ports = "22";
    r.tenant_id = 2;
    GroupAcl acl;
    acl.set({r}, {"u"}, {}, {{"dev1", 1}});

    CHECK(!acl.device("u", 0, "dev1"));
    CHECK(!acl.check("u", 0, "dev1", 22, 0, nullptr, 0, 0, 0, 0));

    GroupAclRule ok = r;
    ok.tenant_id = 1;
    GroupAcl acl2;
    acl2.set({ok}, {"u"}, {}, {{"dev1", 1}});
    CHECK(acl2.check("u", 0, "dev1", 22, 0, nullptr, 0, 0, 0, 0));
}

// 串口：只读监听不要求 tty_write，打开/强制接管要求写权限。
static void testTty() {
    GroupAclRule r = rule("u", "dev1");
    r.tty = "/dev/ttyS*,/dev/ttyUSB0";
    GroupAcl acl;
    acl.set({r}, {"u"}, {}, {});

    CHECK(acl.check("u", 0, "dev1", 0, 0, "/dev/ttyS0", 0, 0, 0, 0));
    CHECK(!acl.check("u", 0, "dev1", 0, 0, "/dev/ttyS0", 1, 0, 0, 0));
    CHECK(acl.check("u", 0, "dev1", 0, 0, "/dev/ttyUSB0", 0, 0, 0, 0));
    CHECK(!acl.check("u", 0, "dev1", 0, 0, "/dev/ttyUSB1", 0, 0, 0, 0));

    r.tty_write = true;
    GroupAcl acl2;
    acl2.set({r}, {"u"}, {}, {});
    CHECK(acl2.check("u", 0, "dev1", 0, 0, "/dev/ttyS0", 1, 0, 0, 0));
}

int main() {
    testEmpty();
    testExplicitDeny();
    testViewOnly();
    testTokenScope();
    testPatterns();
    testUnion();
    testTenant();
    testTty();
    if (g_fail == 0) printf("acl_test: all passed\n");
    return g_fail == 0 ? 0 : 1;
}
