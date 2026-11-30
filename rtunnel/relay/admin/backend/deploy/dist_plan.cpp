// 分发任务的行级规划（见 dist_plan.hpp）。
#include "deploy/dist_plan.hpp"

namespace distplan {

std::string targetPath(const std::string& file_dir, const std::string& sub) {
    if (file_dir.empty()) return "/" + sub;
    return file_dir + (sub.empty() ? std::string() : "/" + sub);
}

Row plan(const Params& p, const Facts& f) {
    Row row;

    // 普通分发保持原语义：离线设备直接跳过（等它上线再推是另一件事，
    // 由 batch 级的 pending 逻辑负责，不是这里）。
    // OTA 允许先入队等上线，所以离线不跳过。
    if (!f.online && p.kind != "ota") {
        row.skip = true;
        return row;
    }

    row.target = targetPath(f.file_dir, p.sub);

    if (p.kind == "ota") {
        if (f.ota_cap == 0) {
            row.status = "unsupported";
            row.note = "agent does not support ota";
        } else if (!p.force && !f.agent_version.empty() && f.agent_version == p.version) {
            row.status = "conflict";
            row.note = "already at version " + p.version;
        } else if (!p.force && f.ota_succeeded) {
            row.status = "conflict";
            row.note = "already upgraded to " + p.version;
        } else if (f.ota_active) {
            row.status = "conflict";
            row.note = "another ota task is active";
        } else {
            row.status = (p.start <= p.now) ? "queued" : "scheduled";
        }
        return row;
    }

    if (f.file_pushed) {
        row.status = "conflict";
        row.note = "file already pushed";
    } else {
        row.status = (p.start <= p.now) ? "queued" : "scheduled";
    }
    return row;
}

}  // namespace distplan
