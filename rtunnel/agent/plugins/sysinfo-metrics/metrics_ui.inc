const char* kOps = R"JSON([
 {"name":"about","title":"插件说明","write":false},
 {"name":"series_config","title":"采样配置","write":false},
 {"name":"series_points","title":"历史点位","write":false,"timeout_ms":9000},
 {"name":"series_latest","title":"最新点位","write":false},
 {"name":"candidates","title":"可添加指标","write":false},
 {"name":"proc_candidates","title":"进程候选","write":false,"timeout_ms":9000},
 {"name":"series_set","title":"保存采样配置","write":true,"timeout_ms":9000,"perm":"device.metrics.write"},
 {"name":"series_update","title":"修改采样项","write":true,"timeout_ms":9000,"perm":"device.metrics.write"},
 {"name":"series_add","title":"添加指标","write":true,"timeout_ms":9000,"perm":"device.metrics.write"},
 {"name":"series_add_proc","title":"添加进程指标","write":true,"timeout_ms":9000,"perm":"device.metrics.write"},
 {"name":"series_remove","title":"删除指标","write":true,"timeout_ms":9000,"perm":"device.metrics.write"}
])JSON";

const char* kUi = R"JSON({
 "schema_version": 3,
 "order": 80,
 "category": "快照",
 "title": "监控",
 "nav": [
  {
   "id": "curves",
   "label": "采样曲线",
   "cards": [
    {
     "id": "metrics-curves",
     "type": "chart",
     "title": "采样曲线",
     "sub": "选择指标查看采样点；曲线选择只保存在本机；采样启停/参数在「采样配置」",
     "config_op": "series_config",
     "points_op": "series_points",
     "latest_op": "series_latest",
     "refresh_ms": 2000,
     "selectable": true,
     "multi_select": true,
     "storage_key": "rtunnel.device.series",
     "readonly_local": true
    }
   ]
  },
  {
   "id": "config",
   "label": "采样配置",
   "cards": [
    {
     "id": "metrics-series",
     "type": "table",
     "title": "采样配置",
     "sub": "修改采样间隔、保留点数或启停指标；写入后立即生效",
     "load": "series_config",
     "data_path": "items",
     "page_size": 10,
     "readonly_local": true,
     "columns": [
      {
       "key": "label",
       "label": "指标",
       "min_width": 160
      },
      {
       "key": "series",
       "label": "标识",
       "min_width": 140,
       "format": "mono",
       "phone_hide": true
      },
      {
       "key": "interval_text",
       "label": "间隔",
       "width": 80
      },
      {
       "key": "keep_text",
       "label": "保留",
       "min_width": 150
      },
      {
       "key": "enabled",
       "label": "启用",
       "width": 76,
       "format": "tag"
      }
     ],
     "empty": "暂无采样配置",
     "actions": [
      {
       "label": "停用",
       "op": "series_update",
       "params": {
        "series": "$row.series",
        "enabled": false
       },
       "when": {
        "field": "enabled",
        "equals": true
       }
      },
      {
       "label": "启用",
       "op": "series_update",
       "params": {
        "series": "$row.series",
        "enabled": true
       },
       "when": {
        "field": "enabled",
        "equals": false
       }
      },
      {
       "label": "删除",
       "op": "series_remove",
       "params": {
        "series": "$row.series"
       },
       "danger": true,
       "confirm": "确定删除指标 $row.label？该指标的采样缓存会立即释放。"
      }
     ],
     "row_edit": {
      "op": "series_update",
      "title": "修改采样参数",
      "params": {
       "series": "$row.series"
      },
      "fields": [
       {
        "key": "interval_sec",
        "label": "采样间隔",
        "type": "number",
        "min": 1,
        "max": 300,
        "required": true
       },
       {
        "key": "points",
        "label": "保留点数",
        "type": "number",
        "min": 60,
        "max": 86400,
        "required": true
       }
      ]
     }
    },
    {
     "id": "metrics-add",
     "type": "table",
     "title": "可添加指标",
     "sub": "系统指标、网卡流量与串口流量；默认收起，展开后点行内「添加」",
     "load": "candidates",
     "data_path": "items",
     "page_size": 10,
     "readonly_local": true,
     "columns": [
      {
       "key": "label",
       "label": "指标",
       "min_width": 160
      },
      {
       "key": "series",
       "label": "标识",
       "min_width": 150,
       "format": "mono",
       "phone_hide": true
      },
      {
       "key": "kind",
       "label": "类型",
       "width": 86
      }
     ],
     "empty": "没有可添加的指标",
     "actions": [
      {
       "label": "添加",
       "op": "series_add",
       "params": {
        "series": "$row.series"
       },
       "success": "已添加指标"
      }
     ],
     "collapsible": true,
     "default_collapsed": true,
     "expand_text": "展开添加",
     "collapse_text": "收起"
    },
    {
     "id": "metrics-procs",
     "type": "table",
     "title": "添加进程指标",
     "sub": "采样间隔 1 秒、保留 30 分钟，CPU 为整机占比；默认收起，展开后搜索并加入",
     "load": "proc_candidates",
     "data_path": "items",
     "page_size": 10,
     "refresh_ms": 5000,
     "readonly_local": true,
     "search": {
      "key": "q",
      "server": true,
      "placeholder": "搜索进程名或 PID"
     },
     "columns": [
      {
       "key": "pid",
       "label": "PID",
       "width": 80,
       "align": "right"
      },
      {
       "key": "comm",
       "label": "进程",
       "min_width": 150
      },
      {
       "key": "user",
       "label": "用户",
       "width": 96,
       "phone_hide": true
      },
      {
       "key": "cpu_pct",
       "label": "CPU（整机）",
       "width": 100,
       "align": "right",
       "format": "percent"
      },
      {
       "key": "rss_kb",
       "label": "内存",
       "width": 100,
       "align": "right",
       "format": "kbytes"
      }
     ],
     "empty": "没有匹配的进程",
     "actions": [
      {
       "label": "加入 CPU",
       "op": "series_add_proc",
       "params": {
        "pid": "$row.pid",
        "kinds": [
         "cpu"
        ]
       },
       "when": {
        "field": "added_cpu",
        "equals": false
       }
      },
      {
       "label": "加入内存",
       "op": "series_add_proc",
       "params": {
        "pid": "$row.pid",
        "kinds": [
         "mem"
        ]
       },
       "when": {
        "field": "added_mem",
        "equals": false
       }
      }
     ],
     "collapsible": true,
     "default_collapsed": true,
     "expand_text": "展开添加",
     "collapse_text": "收起"
    }
   ]
  }
 ]
})JSON";
