// 安全与账号插件（sysop-sec）：包装 sysop_sec.cpp 的实现。
//
// 一个插件只负责一组 op，安装/卸载/重载互不影响；ABI 与调用约定见
// agent/plugin/rt_plugin.h，界面由 ui_json 描述。
#include "rt_plugin.h"
#include "sysop_groups.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

using nlohmann::json;

namespace {

const char* kOps = R"JSON([
 {
  "name": "firewall",
  "title": "防火墙规则",
  "write": false,
  "timeout_ms": 12000
 },
 {
  "name": "fw",
  "title": "防火墙规则",
  "write": false,
  "timeout_ms": 12000
 },
 {
  "name": "fw_add",
  "title": "添加防火墙规则",
  "write": true,
  "timeout_ms": 12000
 },
 {
  "name": "fw_del",
  "title": "删除防火墙规则",
  "write": true,
  "timeout_ms": 12000
 },
 {
  "name": "users",
  "title": "账号与会话",
  "write": false
 },
 {
  "name": "user_lock",
  "title": "锁定/解锁账号",
  "write": true
 },
 {
  "name": "check_password",
  "title": "校验口令",
  "write": true
 }
])JSON";

const char* kUi = R"JSON({
 "title": "安全与账号",
 "nav": [
  {
   "id": "fw",
   "label": "防火墙",
   "cards": [
    {
     "id": "fw-text",
     "type": "text",
     "title": "规则",
     "load": "firewall",
     "data_path": "sections[0].text"
    },
    {
     "id": "fw-form",
     "type": "form",
     "title": "添加规则",
     "sub": "token 形式，例如 allow tcp 22",
     "fields": [
      {
       "key": "rule",
       "label": "规则",
       "required": true,
       "placeholder": "allow tcp 22"
      }
     ],
     "submit": "fw_add",
     "submit_text": "添加",
     "confirm": "会立即修改防火墙，继续？"
    }
   ]
  },
  {
   "id": "users",
   "label": "用户",
   "cards": [
    {
     "id": "users-table",
     "type": "table",
     "title": "账号",
     "load": "users",
     "data_path": "users",
     "page_size": 12,
     "columns": [
      {
       "key": "name",
       "label": "用户名",
       "min_width": 140,
       "format": "mono"
      },
      {
       "key": "uid",
       "label": "UID",
       "width": 90
      },
      {
       "key": "system",
       "label": "系统账号",
       "width": 100,
       "format": "bool"
      },
      {
       "key": "locked",
       "label": "锁定",
       "width": 80,
       "format": "bool"
      },
      {
       "key": "has_password",
       "label": "有密码",
       "width": 90,
       "format": "bool"
      },
      {
       "key": "home",
       "label": "主目录",
       "min_width": 160
      }
     ],
     "actions": [
      {
       "label": "锁定",
       "op": "user_lock",
       "params": {
        "name": "$row.name",
        "action": "lock"
       },
       "confirm": "锁定后该账号无法用密码登录，继续？",
       "success": "已锁定"
      },
      {
       "label": "解锁",
       "op": "user_lock",
       "params": {
        "name": "$row.name",
        "action": "unlock"
       },
       "confirm": "解锁后该账号可以重新用密码登录，继续？",
       "success": "已解锁"
      }
     ]
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-sec",
    "安全与账号",
    "1.1.0",
    "防火墙规则、账号列表与锁定、口令校验",
    kUi,
    kOps,
    "all",
    nullptr,
    1,
    __DATE__,
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) char* rt_plugin_invoke(const char* op, const char* params_json) {
    json p = params_json ? json::parse(params_json, nullptr, false) : json::object();
    if (p.is_discarded() || !p.is_object()) p = json::object();
    std::string name = op ? op : "";
    json out = rtsysop::runGroupSec(name, p);
    if (!out.is_object()) out = json{{"ok", false}, {"error", "安全与账号返回异常"}};
    std::string body = out.dump();
    char* s = (char*)malloc(body.size() + 1);
    if (!s) return nullptr;
    memcpy(s, body.data(), body.size());
    s[body.size()] = '\0';
    return s;
}

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"
