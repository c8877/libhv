// 分发任务行级规划单测：离线跳过、OTA 冲突三种、force、目标路径拼接。
//
// 这些规则以前埋在 handleDistCreate 的循环里，只能靠 dist_scope_e2e 起进程验证；
// 抽成 distplan::plan 之后可以直接断言每一条分支。
#include <stdio.h>
#include <string.h>

#include <string>

#include "deploy/dist_plan.hpp"

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL %s\n", msg); ++failures; } \
    else { printf("PASS %s\n", msg); } \
} while (0)

#define CHECK_EQ(actual, expected, msg) do { \
    std::string _a = (actual), _e = (expected); \
    if (_a != _e) { printf("FAIL %s (got \"%s\" want \"%s\")\n", msg, _a.c_str(), _e.c_str()); ++failures; } \
    else { printf("PASS %s\n", msg); } \
} while (0)

static distplan::Params params(const char* kind, const char* sub, long long start, long long now) {
    distplan::Params p;
    p.kind = kind;
    p.sub = sub;
    p.start = start;
    p.now = now;
    return p;
}

int main(void) {
    // ---- 目标路径拼接
    CHECK_EQ(distplan::targetPath("/opt/data", "agent"), "/opt/data/agent", "target: 目录 + 子目录");
    CHECK_EQ(distplan::targetPath("/opt/data", ""), "/opt/data", "target: 只有目录");
    CHECK_EQ(distplan::targetPath("", "agent"), "/agent", "target: 只有子目录");
    CHECK_EQ(distplan::targetPath("", ""), "/", "target: 都空 = 根");

    // ---- 普通分发：在线
    distplan::Facts f;
    f.online = true;
    f.file_dir = "/opt/data";
    distplan::Row r = distplan::plan(params("file", "agent", 100, 100), f);
    CHECK(!r.skip, "file 在线: 不跳过");
    CHECK_EQ(r.status, "queued", "file 在线: start<=now -> queued");
    CHECK_EQ(r.target, "/opt/data/agent", "file 在线: 落盘路径");
    CHECK(r.note.empty(), "file 在线: 无备注");

    // start 在未来 -> scheduled
    r = distplan::plan(params("file", "", 200, 100), f);
    CHECK_EQ(r.status, "scheduled", "file 在线: start>now -> scheduled");

    // 同一 sha 已推过 -> conflict
    f.file_pushed = true;
    r = distplan::plan(params("file", "", 100, 100), f);
    CHECK_EQ(r.status, "conflict", "file 已推过: conflict");
    CHECK_EQ(r.note, "file already pushed", "file 已推过: 备注");
    f.file_pushed = false;

    // ---- 普通分发：离线直接跳过
    f.online = false;
    f.file_dir.clear();
    r = distplan::plan(params("file", "agent", 100, 100), f);
    CHECK(r.skip, "file 离线: 跳过");

    // ---- OTA：离线不跳过（入队等上线）
    distplan::Facts o;
    o.online = false;
    o.ota_cap = -1;
    r = distplan::plan(params("ota", "", 100, 100), o);
    CHECK(!r.skip, "ota 离线: 不跳过");
    CHECK_EQ(r.status, "queued", "ota 离线: queued 等上线");

    // agent 不支持 OTA
    o.online = true;
    o.ota_cap = 0;
    r = distplan::plan(params("ota", "", 100, 100), o);
    CHECK_EQ(r.status, "unsupported", "ota 不支持: unsupported");
    CHECK_EQ(r.note, "agent does not support ota", "ota 不支持: 备注");

    // 已是要升的版本
    o.ota_cap = 1;
    o.agent_version = "1.4.300";
    distplan::Params op = params("ota", "", 100, 100);
    op.version = "1.4.300";
    r = distplan::plan(op, o);
    CHECK_EQ(r.status, "conflict", "ota 同版本: conflict");
    CHECK_EQ(r.note, "already at version 1.4.300", "ota 同版本: 备注");

    // force 时同版本也照发
    distplan::Params opf = op;
    opf.force = true;
    r = distplan::plan(opf, o);
    CHECK_EQ(r.status, "queued", "ota 同版本 + force: 照常入队");

    // 这个版本以前升过
    o.agent_version = "1.4.290";
    o.ota_succeeded = true;
    r = distplan::plan(op, o);
    CHECK_EQ(r.status, "conflict", "ota 已升级过: conflict");
    CHECK_EQ(r.note, "already upgraded to 1.4.300", "ota 已升级过: 备注");
    // force 时不查「已升级过」：handler 不会填这个事实
    o.ota_succeeded = false;

    // 另一个 OTA 在跑（force 也拦，和原实现一致）
    o.ota_active = true;
    r = distplan::plan(op, o);
    CHECK_EQ(r.status, "conflict", "ota 有并发任务: conflict");
    CHECK_EQ(r.note, "another ota task is active", "ota 有并发任务: 备注");
    r = distplan::plan(opf, o);
    CHECK_EQ(r.status, "conflict", "ota 有并发任务 + force: 仍然 conflict");

    // 优先级：不支持 > 同版本 > 已升级过 > 并发 > 排队
    distplan::Facts multi;
    multi.online = true;
    multi.ota_cap = 0;
    multi.agent_version = "1.4.300";
    multi.ota_succeeded = true;
    multi.ota_active = true;
    r = distplan::plan(op, multi);
    CHECK_EQ(r.status, "unsupported", "优先级: 不支持排最前");
    multi.ota_cap = 1;
    r = distplan::plan(op, multi);
    CHECK_EQ(r.note, "already at version 1.4.300", "优先级: 同版本先于已升级过");
    multi.agent_version.clear();
    r = distplan::plan(op, multi);
    CHECK_EQ(r.note, "already upgraded to 1.4.300", "优先级: 已升级过先于并发");
    multi.ota_succeeded = false;
    r = distplan::plan(op, multi);
    CHECK_EQ(r.note, "another ota task is active", "优先级: 并发最后");

    if (failures) {
        printf("\n%d 项失败\n", failures);
        return 1;
    }
    printf("\n全部通过\n");
    return 0;
}
