// 存储插件（sysinfo-storage）：挂载点容量表；文件管理由宿主复用设备「文件」页签的
// FileManagerCard（schema 的 fs 卡片），插件本身只提供 mounts/about 两个只读 op。
// 目录占用统计入口已移除（文件管理器按需统计目录大小），不再维护扫描线程与快照推送。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"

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
 {"name":"mounts","title":"挂载点容量","write":false,"timeout_ms":8000}
])JSON";

// 文件管理复用设备详情「文件」页签的 FileManagerCard（宿主渲染 fs 卡片），插件不重复实现。
const char* kUi = R"JSON({
 "schema_version": 3,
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
     "sub": "容量每 15 秒刷新；点击行切换下方文件管理的根目录",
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
     "type": "fs",
     "title": "文件管理",
     "sub": "点击上方挂载点切换当前根目录；与设备详情「文件」页签共用 FileManagerCard + fs-ui（走设备 fs WS 通道，权限与设备文件页一致）",
     "path_from_sel": "mount",
     "span": 2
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
    rt_plugin_meta_sysinfo_storage::kind,
    rt_plugin_meta_sysinfo_storage::host_min,
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    (void)host;
    return 0;
}

static json runPlugin(const std::string& name, const json& p) {
    (void)p;
    json out;
    if (name == "about") {
        out = json{{"ok", true}, {"data", json{{"text",
            "本插件页面只包含挂载点容量表与文件管理；文件管理复用设备详情「文件」页签的同一前端"
            "（FileManagerCard + fs-ui），点击挂载点行会把文件管理根目录切到该挂载点。"}}}};
    }
    else if (name == "mounts") {
        out = json{{"ok", true}, {"data", mountsJson()}};
    }
    else {
        out = json{{"ok", false}, {"error", "不支持的操作: " + name}};
    }
    return out;
}

RT_PLUGIN_INVOKE(runPlugin, "挂载点查询异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"
