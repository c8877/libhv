# 系统监控

监控的采样引擎、配置与历史点位都在插件里：

- 后台采样线程按各指标的间隔采集，写入每个指标自己的环形缓冲；
- 采样配置存放在插件数据目录 `series.json`（宿主 `data_dir()` 提供的 `plugins/sysinfo-metrics/series.json`），
  升级/重启保留，首启默认 `cpu/mem/load`；
- 指标支持 `cpu`、`mem`、`load`、`temp`、`net:<网卡>`、`serial:<串口>`、
  `proc:<pid>:cpu|mem`。

| op | 写 | 说明 |
|---|---|---|
| `series_config` | 否 | 采样配置、指标元数据与候选指标 |
| `series_points` | 否 | 历史点位（`since_ts` 增量，`max_points` 限流） |
| `series_latest` | 否 | 各指标最新点位（供实时订阅） |
| `candidates` | 否 | 尚未加入配置的系统/网卡/串口指标 |
| `proc_candidates` | 否 | 进程候选（可添加 CPU/内存指标） |
| `series_set` | 是 | 整体替换采样配置 |
| `series_update` | 是 | 修改单个指标的间隔、保留点数或启用状态 |
| `series_add` | 是 | 添加系统/网卡/串口指标 |
| `series_add_proc` | 是 | 添加进程 CPU/内存指标 |
| `series_remove` | 是 | 删除指标并释放缓存 |
| `about` | 否 | 插件说明 |

## 界面

- **采样曲线**：`chart` 卡片，按指标单位分图；选中项保存在浏览器本地。
- **采样配置**：配置表（行内启用/停用、删除、编辑间隔/保留点数）、可添加指标表与进程候选表。
  本地页只读，采样配置只在管理台修改。

## 权限

写 op 需要 `device.metrics.write`（管理台按插件 op 声明的 `perm` 校验），
本地页的写入口在 agent 本地接口与渲染层同时禁用。
