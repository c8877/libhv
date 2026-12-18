// 分区目录统计插件（sysinfo-storage）。
//
// 原来 storage_jobs 的扫描线程、快照缓存、落盘都在 agent 里，现在整体搬进插件：
// 插件自己起后台线程，核心通过两个 op 驱动——
//   tree  取当前快照（没扫完立即回 state=running，扫描继续）
//   push  取一份「有新内容」的快照，核心压缩后经 STORAGE_SNAP 推给 relay
//
// op 只传文本：快照是明文 JSON，gzip 与分片由核心做，避免二进制进 ABI。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"
#include "storage_file_ops.hpp"
#include "storage_jobs.hpp"

#include "cpputil/json.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include <sys/statvfs.h>

using nlohmann::json;

namespace {

const rt_host_api* g_host = nullptr;
rtstorage::Jobs* g_jobs = nullptr;

// 插件自己的日志出口：storage_jobs 不链接 libhv，只能通过这个 sink 打日志。
void hostLog(int level, const char* msg) {
    if (g_host && g_host->log) g_host->log(level, msg);
}

std::string capacityOnly(const std::string& mount, const std::string& path, const std::string& state) {
    json j;
    j["ok"] = true;
    j["state"] = state;
    j["mount"] = mount;
    j["path"] = path;
    struct statvfs vfs;
    if (::statvfs(mount.c_str(), &vfs) == 0) {
        uint64_t frsize = vfs.f_frsize ? vfs.f_frsize : vfs.f_bsize;
        j["total_kb"] = (uint64_t)vfs.f_blocks * frsize / 1024;
        j["used_kb"] = (uint64_t)(vfs.f_blocks - vfs.f_bfree) * frsize / 1024;
        j["free_kb"] = (uint64_t)vfs.f_bavail * frsize / 1024;
        uint64_t reserved = vfs.f_bfree > vfs.f_bavail ? vfs.f_bfree - vfs.f_bavail : 0;
        j["reserved_kb"] = reserved * frsize / 1024;
    }
    j["bytes"] = 0;
    j["files"] = 0;
    j["dirs"] = 0;
    j["entries"] = 0;
    j["scan_ms"] = 0;
    j["ts_ms"] = 0;
    j["truncated"] = false;
    j["nodes"] = json::array();
    return j.dump();
}

json mountsJson();

// 界面需要挂载点下拉：快照本身不带全部分区，在这里补一份（statvfs 很快）。
json withMounts(json body) {
    if (!body.is_object()) body = json::object();
    json m = mountsJson();
    if (m.contains("rows")) body["mounts"] = m["rows"];
    return body;
}

// 取当前快照。参数与 relay/本地页原来的请求完全一致，语义不变：
// ensure=true 只让后台任务跑起来（老 relay 等结果，新 relay 靠推送）。
json tree(const json& p) {
    std::string mount = p.value("mount", std::string("/"));
    std::string path = p.value("path", std::string());
    int depth = p.value("depth", 1);
    if (depth < 0) depth = 0;
    if (depth > 64) depth = 64;
    bool force = p.value("force", false);
    bool push_now = p.value("ensure", false);

    rtstorage::Jobs::Snapshot snap;
    std::string err;
    if (!g_jobs->acquire(mount, path, depth, force, push_now, snap, err)) {
        json j;
        j["ok"] = false;
        j["error"] = err;
        j["mount"] = mount;
        j["path"] = path;
        j["nodes"] = json::array();
        return withMounts(j);
    }
    if (snap.has) {
        json body = json::parse(snap.body, nullptr, false);
        if (body.is_object()) return withMounts(body);
        return withMounts(json::parse(capacityOnly(mount, path, "error"), nullptr, false));
    }
    // 还没扫出第一份快照：先给分区容量，前端据此显示「扫描中」而不是空白
    return withMounts(json::parse(capacityOnly(mount, path, snap.state), nullptr, false));
}

// 挂载点容量：只读 /proc/mounts + statvfs，不触发任何扫描。
// 插件页用它替代「只有一段说明」的空白；目录扫描由用户显式触发（避免单核设备被占满）。
static std::string unescapeMount(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 3 >= s.size()) {
            out.push_back(s[i]);
            continue;
        }
        std::string code = s.substr(i + 1, 3);
        if (code == "040") out.push_back(' ');
        else if (code == "011") out.push_back('\t');
        else if (code == "012") out.push_back('\n');
        else if (code == "134") out.push_back('\\');
        else {
            out.append(s, i, 4);
        }
        i += 3;
    }
    return out;
}

static bool realFsType(const std::string& t) {
    static const char* kOk[] = {"ext2", "ext3", "ext4", "xfs", "btrfs", "f2fs", "vfat",
                                "exfat", "ntfs", "ntfs3", "squashfs", "overlay", "ubifs",
                                "jffs2", "nfs", "nfs4", "cifs", "iso9660"};
    for (size_t i = 0; i < sizeof(kOk) / sizeof(kOk[0]); ++i)
        if (t == kOk[i]) return true;
    return false;
}

json mountsJson() {
    FILE* f = fopen("/proc/mounts", "r");
    if (f == nullptr) return json{{"ok", false}, {"error", "读不到 /proc/mounts"}};
    json rows = json::array();
    std::set<std::string> seen;
    char line[1024];
    while (fgets(line, sizeof(line), f) != nullptr) {
        std::string l(line);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        size_t a = l.find(' ');
        if (a == std::string::npos) continue;
        size_t b = l.find(' ', a + 1);
        if (b == std::string::npos) continue;
        std::string dev = unescapeMount(l.substr(0, a));
        std::string mnt = unescapeMount(l.substr(a + 1, b - a - 1));
        std::string fstype = l.substr(b + 1, l.find(' ', b + 1) - b - 1);
        if (mnt.empty() || seen.count(mnt)) continue;
        bool byDev = dev.rfind("/dev/", 0) == 0;
        if (!byDev && !realFsType(fstype)) continue;
        if (fstype == "tmpfs" || fstype == "devtmpfs" || fstype == "proc" || fstype == "sysfs") continue;
        // snap 的 squashfs 只读环回镜像按 du 口径永远是 100%，混在容量表里是纯噪声
        if (fstype == "squashfs" || dev.rfind("/dev/loop", 0) == 0) continue;
        seen.insert(mnt);
        struct statvfs vfs;
        if (::statvfs(mnt.c_str(), &vfs) != 0) continue;
        uint64_t frsize = vfs.f_frsize ? vfs.f_frsize : vfs.f_bsize;
        uint64_t total = (uint64_t)vfs.f_blocks * frsize / 1024;
        uint64_t freek = (uint64_t)vfs.f_bavail * frsize / 1024;
        uint64_t used = total > freek ? total - freek : 0;
        json r;
        r["mount"] = mnt;
        r["fstype"] = fstype;
        r["dev"] = dev;
        r["total_kb"] = total;
        r["used_kb"] = used;
        r["free_kb"] = freek;
        r["use_pct"] = total ? (long long)(used * 100 / total) : 0;
        r["readonly"] = (vfs.f_flag & ST_RDONLY) != 0;
        rows.push_back(r);
    }
    fclose(f);
    std::sort(rows.begin(), rows.end(), [](const json& x, const json& y) {
        return x.value("mount", std::string()) < y.value("mount", std::string());
    });
    json d;
    d["rows"] = rows;
    d["count"] = (long long)rows.size();
    return d;
}

const char* kOps = R"JSON([
 {"name":"about","title":"插件说明","write":false},
 {"name":"mounts","title":"挂载点容量","write":false,"timeout_ms":8000},
 {"name":"tree","title":"目录统计","write":false,"timeout_ms":33000},
 {"name":"cancel","title":"取消目录扫描","write":false},
 {"name":"push","title":"取待推送快照","write":false},
 {"name":"file_list","title":"浏览目录","write":false,"timeout_ms":10000},
 {"name":"file_stat","title":"文件属性","write":false,"timeout_ms":8000},
 {"name":"file_read","title":"读取文件","write":false,"timeout_ms":12000},
 {"name":"file_create","title":"创建文件","write":true,"timeout_ms":8000},
 {"name":"file_mkdir","title":"创建目录","write":true,"timeout_ms":8000},
 {"name":"file_delete","title":"删除文件/目录","write":true,"timeout_ms":30000},
 {"name":"file_move","title":"移动文件/目录","write":true,"timeout_ms":30000},
 {"name":"file_usage","title":"目录空间占用","write":false,"timeout_ms":15000}
])JSON";

// 文件页以交互式层级树为主；容量统计仍在「统计」分组，不自动扫整盘。
const char* kUi = R"JSON({
 "schema_version": 4,
 "order": 90,
 "category": "快照",
 "title": "存储",
 "nav": [
  {
   "id": "files",
   "label": "文件",
   "cards": [
    {
     "id": "storage-mounts",
     "type": "table",
     "title": "挂载点",
     "sub": "容量每 15 秒刷新；选中挂载点后下方文件树以它为根",
     "load": "mounts",
     "data_path": "rows",
     "page_size": 10,
     "refresh_ms": 15000,
     "columns": [
      {
       "key": "mount",
       "label": "挂载点",
       "min_width": 160,
       "format": "mono"
      },
      {
       "key": "fstype",
       "label": "类型",
       "width": 100
      },
      {
       "key": "dev",
       "label": "设备",
       "min_width": 160,
       "format": "mono"
      },
      {
       "key": "total_kb",
       "label": "总量",
       "width": 110,
       "format": "kbytes"
      },
      {
       "key": "used_kb",
       "label": "已用",
       "width": 110,
       "format": "kbytes"
      },
      {
       "key": "free_kb",
       "label": "可用",
       "width": 110,
       "format": "kbytes"
      },
      {
       "key": "use_pct",
       "label": "使用率",
       "width": 120,
       "format": "progress",
       "warn_at": 80,
       "danger_at": 90
      }
     ],
     "empty": "没有可显示的挂载点",
     "select": "single",
     "select_key": "mount",
     "auto_select": true
    },
    {
     "id": "storage-files",
     "type": "filetree",
     "title": "文件管理",
     "sub": "点选上方挂载点切换根目录；目录默认不统计，点大小列「统计」或右键按需统计，勾选目录可批量统计占用；Shift 点击可范围多选，选中目录会自动全选下级（展开后也补选），勾选可批量移动/删除；表头可排序，右键空白处刷新/上一级/新建/全展开收起",
     "span": 2,
     "mount_from_sel": true,
     "root": "/",
     "max_read": 65536,
     "ops": {
      "list": "file_list",
      "stat": "file_stat",
      "read": "file_read",
      "mkdir": "file_mkdir",
      "create": "file_create",
      "delete": "file_delete",
      "move": "file_move",
      "usage": "file_usage"
     }
    }
   ]
  },
  {
   "id": "stats",
   "label": "统计",
   "cards": [
    {
     "id": "storage-tree",
     "type": "tree",
     "title": "目录与大文件",
     "sub": "选择挂载点后点「开始扫描」；目录占用按 du 口径统计",
     "load": "tree",
     "load_params": {
      "mount": "/",
      "depth": 1
     },
     "filter": {
      "key": "mount",
      "options_from": "rows",
      "option_label": "mount",
      "option_value": "mount",
      "placeholder": "选择挂载点"
     },
     "refresh_ms": 3000,
     "columns": [
      {
       "key": "p",
       "label": "名称",
       "min_width": 240,
       "format": "mono"
      },
      {
       "key": "b",
       "label": "大小",
       "width": 110,
       "format": "bytes"
      },
      {
       "key": "n",
       "label": "文件数",
       "width": 100
      },
      {
       "key": "t",
       "label": "类型",
       "width": 90
      }
     ],
     "empty": "扫描中，或这一层没有子项",
     "lazy": true,
     "options_load": "mounts",
     "cancel_op": "cancel",
     "mount_from_sel": true
    },
    {
     "id": "storage-text",
     "type": "text",
     "title": "统计口径",
     "sub": "只读；与 df 的差额来自目录自身占用的块",
     "load": "about",
     "key": "text",
     "plain": true,
     "no_refresh": true
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysinfo_storage::id,
        rt_plugin_meta_sysinfo_storage::name,
        rt_plugin_meta_sysinfo_storage::version,
        rt_plugin_meta_sysinfo_storage::description,
    kUi,
    kOps,
    rt_plugin_meta_sysinfo_storage::arch,
    nullptr,
    rt_plugin_meta_sysinfo_storage::default_enabled,
    __DATE__,
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_host = host;
    rtstorage::setLogSink(hostLog);
    static rtstorage::Jobs jobs;
    g_jobs = &jobs;
    // 落盘缓存放在插件自己的数据目录：升级/回滚换的是 .so，缓存不必重扫。
    std::string dir = (host && host->data_dir) ? host->data_dir() : "";
    if (!dir.empty()) g_jobs->configure(dir + "/state");
    return 0;
}

__attribute__((visibility("default"))) void rt_plugin_shutdown(void) {
    if (g_jobs) g_jobs->stop();
}

static json runPlugin(const std::string& name, const json& p) {
    json out;
    if (!g_jobs) {
        out = json{{"ok", false}, {"error", "插件未初始化"}};
    }
    else if (name == "about") {
        out = json{{"ok", true}, {"data", json{{"text",
            "「文件」页按层级树浏览设备文件系统：勾选后可批量删除/移动，右键行可打开、属性、新建，"
            "双击目录进入，也可直接输入绝对路径跳转。文件支持文本 / HEX / 尾部三种查看方式；"
            "删除目录会递归删除全部子项且不可恢复，移动目录到自身或子目录会被拒绝。\n\n"
            "「统计」页按 du 口径统计分区内目录占用：块计、不跨分区、硬链接只算一次。"
            "整盘遍历在单核设备上会持续占 CPU 和磁盘，默认不扫描，选挂载点后点「开始扫描」才执行。\n\n"
            "扫描结果落在本地缓存，重启 agent 后需要重新扫描。"
            "与「已用」的差额：du 只统计目录里的文件块，各级目录自身的块也计入父项，"
            "所以子项之和会略小于父项，也不等于 df 的已用（df 还含保留块与元数据）。"}}}};
    }
    else if (name == "mounts") {
        out = json{{"ok", true}, {"data", mountsJson()}};
    }
    else if (name == "tree") {
        out = json{{"ok", true}, {"data", tree(p)}};
    }
    else if (name == "cancel") {
        std::string mount = p.value("mount", std::string("/"));
        std::string path = p.value("path", std::string());
        int depth = p.value("depth", 1);
        if (depth < 0) depth = 0;
        if (depth > 64) depth = 64;
        std::string err;
        if (!g_jobs->cancel(mount, path, depth, err)) out = json{{"ok", false}, {"error", err}};
        else out = json{{"ok", true}, {"data", json{{"state", "cancelled"}}}};
    }
    else if (name == "push") {
        std::string key, body;
        uint32_t gen = 0;
        bool done = false;
        if (g_jobs->takePush(key, gen, done, body)) {
            json d;
            d["key"] = key;
            d["gen"] = gen;
            d["done"] = done;
            d["body"] = body;
            out = json{{"ok", true}, {"data", d}};
        }
        else {
            out = json{{"ok", true}, {"data", json::object()}};
        }
    }
    else if (name == "file_list") {
        out = rtstorage::fileList(p);
    }
    else if (name == "file_stat") {
        out = rtstorage::fileStat(p);
    }
    else if (name == "file_read") {
        out = rtstorage::fileRead(p);
    }
    else if (name == "file_create") {
        out = rtstorage::fileCreate(p);
    }
    else if (name == "file_mkdir") {
        out = rtstorage::fileMkdir(p);
    }
    else if (name == "file_delete") {
        out = rtstorage::fileDelete(p);
    }
    else if (name == "file_move") {
        out = rtstorage::fileMove(p);
    }
    else if (name == "file_usage") {
        out = rtstorage::fileUsage(p);
    }
    else {
        out = json{{"ok", false}, {"error", "不支持的操作: " + name}};
    }
    return out;
}

RT_PLUGIN_INVOKE(runPlugin, "目录统计返回异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"
