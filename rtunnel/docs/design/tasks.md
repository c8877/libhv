# 任务模型：分发 / OTA / 中继下发 / 部署作业

目标：把「往一批目标投递一个动作，并按状态、重试、截止、取消推进」这件事收敛成一套记录和
一个调度内核；执行语义（SSH、relay 帧、设备命令）留在各自的 runner 里，不强行合并。

本文是任务模型的唯一依据。旧实现的三张表（`distribution_tasks` / `relay_sync_task` /
`deploy_jobs`）已由 `tasks` / `task_batches` / `task_events` 取代，迁移过程见 §9。

落地进度见 §14。

```
                  ┌──────────────── TaskEngine（1 个 tick，1s）────────────────┐
  due/queued ───▶ │ claim → start(kind) → poll → 迁移/退避/截止 → finish/emit │
                  └───────┬───────────────┬────────────────┬─────────────────┘
                          │               │                │
                   file runner      ota runner       relay runner      deploy runner
                   (relay 帧)       (relay 帧)       (批次 + relay 帧)  (worker + SSH)
                          │               │                │                │
                     kind=file        kind=ota         kind=relay        kind=deploy
```

## 1. 迁移前的现状（历史）

> 这一节描述的是收敛之前的状态，只用于理解为什么要统一；当前实现已经全部落到
> `tasks` / `task_batches` / `task_events`，见 §3–§5 和 §14。

| | 分发 / OTA | 中继列表下发 | 部署作业 | 自愈（operations） |
|---|---|---|---|---|
| 表 | `distribution_tasks`（`kind=file/ota`） | `relay_sync_task` + 同表 `kind=relay` 逐设备行 | `deploy_jobs` | `operations` |
| 驱动 | `distLoop()` 1s tick（`deploy/dist_scheduler.cpp:16`） | `relaySyncLoop()` 1s tick（`relay/relay_sync.cpp:25`） | API 里 `d.spawn` 起线程（`deploy/api_deploy_jobs.cpp:158`） | API 里 `d.spawn` 同步跑完（`ops/api_operations.cpp:322`） |
| 目标 | 多设备 | 多设备，分批 | 单主机（SSH） | 单设备 |
| 状态 | 行 scheduled/queued/running/success/failed/timeout/canceled/conflict/unsupported；OTA 阶段在 `progress.phase` | 批次 scheduled/running/paused/success/failed/partial/canceled + 行状态 | queued/running/success/failed/canceled + `step` | planned/pending_approval/approved/rejected/running/applied/verified/failed |
| 重试 | 行级，30/60/120s，截止前有效（`:47-56`） | 批次失败率闸门 + 行级 | 无 | 无 |
| 取消 | 状态 + 撤销传输（`cancelFilePush`/`cancelOtaApply`） | 批次暂停/取消 + 行置 cancelled | 内存 set（`dCancelAdd/dCancelClear`） | 无（同步执行） |
| 审批 | 无 | 无 | 无 | 有（`approver`/`approved_ms`） |
| 页面 | `pages/tasks/index.vue` | `pages/relay-list.vue` | `pages/deploy.vue` | `pages/operations.vue` |

已经共享的部分：

- 逐设备行只有一个模型：`relay_sync` 直接往 `distribution_tasks` 写 `kind='relay'` 的行
  （`relay/admin_db_relay.cpp:2`、`:337`），进度、取消、超时都复用 `distUpdate`/`distProgress`。
- `distribution_tasks` 从设计时的 22 列长到 26 列（`kind`、`target_version`、`payload_rev`、`wave` 都是后加的，
  迁移见 `core/db_schema.cpp:497-526`），file/ota/relay 共用同一批列、靠 `kind` 分支。
- 任务页已存在，只是数据源限定 `kind != 'relay'`（`deploy/admin_db_dist.cpp:154`）。

没共享的部分，按重复次数排：

1. 状态词表与终态判断：`canceled` 与 `cancelled` 两个拼写并存（分发 vs 中继批次）。
2. 重试/退避/截止：只有分发有完整实现，其余各写各的。
3. tick 壳：`while (!waitStop(1000)) { try { tick(); } catch (...) {} }` 两份。
4. 取消：三种机制（帧撤销、状态标记、内存 set）。
5. 事件与审计：`task.success`/`task.failed`（分发）与 `deploy.job.*`（部署）两套命名。
6. 列表/详情 JSON：`distList`/`distSummary`、`relayTaskOverall`/`relayTaskWaveStats`、
   `deployJobList` 各拼一份。

## 2. 任务是什么

一个任务 = **目标 × 动作 × 策略**：

- 目标：一台设备（`devid`）、一台主机（SSH 地址），或一批（`batch_id` + 逐行）；
- 动作：推文件、装 OTA、下发 relay 列表、跑安装脚本、执行命令；
- 策略：何时开始、重试几次、退避多久、什么时候算超时、能否取消、要不要审批。

批次不是新概念，是任务的集合：`task_batches` 只放「怎么分批、失败率闸门、当前第几批」，
逐目标的状态仍在任务行上。中继下发现有的 `relay_sync_task` 就是这种批次。

审批不是任务的属性：`operations` 记录的是「谁提议、谁批准、批准了什么」，批准之后才产生
执行任务。两者分开，权限和审计才不会混。

## 3. 记录模型

三张表，替代 `distribution_tasks` + `relay_sync_task` + `deploy_jobs`：

```sql
tasks(
  id, kind, batch_id, target,          -- target: devid 或 host 地址
  payload, progress,                   -- JSON，见下
  status, attempt, max_attempts, next_run_ms, deadline_ms,
  error, actor, created_ms, started_ms, finished_ms
);
task_batches(
  id, kind, name, payload, status,
  wave_size, wave_interval_s, fail_threshold_pct, current_wave, total_waves,
  actor, created_ms, started_ms, finished_ms
);
task_events(id, task_id, ts_ms, level, step, message);
```

`payload` 按 kind 放各自的字段，不再给表加列：

| kind | payload 示例 |
|---|---|
| `file` | `{"file":"a.tar.gz","size":123,"sha":"...","dir":"/opt/x","sub":"pkg"}` |
| `ota` | `{"version":"1.4.241","file":"...","sha":"...","arch":"aarch64"}` |
| `relay` | `{"list_rev":42,"allow_leave":false}`（逐行只需 `target`） |
| `deploy` | `{"host_id":3,"component":"agent","version":"1.4.241","pkg":"...","options":{...}}` |

`progress` 由 runner 写，结构由 kind 自己定，页面只读固定几个键：

```json
{"sent": 1048576, "total": 2097152, "phase": "installing", "step": "上传安装包", "pct": 50}
```

`task_events` 承接部署作业现在的 `step + log`（`deploy_jobs.log` 是整段追加文本），
也让 OTA 的 verifying → installing → confirming 有可回看的阶段历史。

## 4. 状态机

通用状态（所有 kind 共用，写进字典常量，不再手写字面量）：

```
scheduled ──▶ queued ──▶ running ──▶ success
                 ▲          │
                 │          ├── 可重试 ──▶ queued（next_run_ms = now + backoff[attempt]）
                 │          ├── 重试用尽 ──▶ failed
                 │          ├── 超过 deadline ──▶ timeout
                 │          └── 用户取消 ──▶ canceled
scheduled/queued ──▶ canceled
```

约束：

- 行状态只允许上面这些；`verifying/installing/confirming` 是 **ota runner 内部阶段**，
  写 `progress.phase`，不占 `status`。
- 批次状态：`scheduled/running/paused/success/failed/partial/canceled`；`partial` 只出现在批次上
  （无失败但仍有离线未完成的行）。
- `canceled` 统一一个拼写；现有 `cancelled`（`relay/relay_sync.cpp:130`）迁移时改掉。
- 终态集合：`success/failed/timeout/canceled`；进入终态必须写 `finished_ms`、发事件、记审计。

状态迁移用一张表描述，engine 校验非法跳转（现在是各 handler 自己 `if status != ...`）：

```cpp
bool taskCanMove(TaskPhase from, TaskPhase to);
```

## 5. 调度内核

一个线程，一个 tick，所有 kind 共用：

```cpp
void TaskEngine::tick() {
    for (auto& t : db.dueTasks(now)) {          // status IN (scheduled,queued) AND next_run_ms <= now
        if (t.kind == "file" || t.kind == "ota" || t.kind == "relay") {
            auto& r = runner(t.kind);
            if (r.busy(t.target)) continue;      // 同一设备同时只跑一个传输类任务
            if (!r.start(t, err)) { retryOrFail(t, err); continue; }
            db.markRunning(t.id, now);
        }
        else if (t.kind == "deploy") {
            // 线程自驱动的 kind：start() 自己 spawn，engine 只负责超时与取消
            if (!runner(t.kind).start(t, err)) retryOrFail(t, err);
            else db.markRunning(t.id, now);
        }
    }
    for (auto& t : db.runningTasks()) {
        auto& r = runner(t.kind);
        TaskProgress p;
        if (!r.poll(t, p, err)) { retryOrFail(t, err); continue; }
        db.saveProgress(t.id, p);
        if (p.done) finish(t, p.ok, p.error);
        else if (now >= t.deadline_ms) { r.cancel(t); finish(t, false, "deadline exceeded", timeout); }
    }
}
```

规则：

- **claim 只有 engine 做**：`UPDATE ... SET status='running' WHERE id=? AND status='queued'`，
  避免两个 tick 抢同一行（现在 tick 是唯一写者，但取消/重试接口也会改状态，必须用条件更新）。
- **退避可配**：`RetryPolicy{delays_ms[], max_attempts, extend_once, extend_max_ms}`；
  默认沿用 30/60/120s，分发页的「延长截止」映射成 `extend_once`。
- **截止优先于重试**：`now + backoff >= deadline` 时直接 timeout，不再排队。
- **取消走两段**：接口置 `cancel_requested`（或 status），engine 在下一 tick 调 `runner.cancel()`，
  成功撤销传输后再落 `canceled`；runner 没有可撤销资源时直接落。
- **线程自驱动的 kind**（deploy）：`start()` 内 `d.spawn`，worker 通过 `taskProgress/taskEvent/taskFinish`
  写库并上报心跳；engine 只检查 `deadline` 与取消。这是刻意的例外，写进 runner 接口说明，
  不要为了「纯」把 SSH 执行塞回 tick。
- **线程归属**：engine 替换现有的 `distLoop()` 与 `relaySyncLoop()` 两个 worker
  （`core/admin_server.cpp:245-246`），只留一个线程跑 tick；`AdminServer::waitStop()` 负责退出。
  deploy 的 worker 与 engine 并发写库，`AdminDb` 自带锁，worker 只能写自己那条任务的
  `progress`/`events`，不得改别的行。
- **依赖注入**：`TaskEngine` 构造时拿 `AdminServer*`（或 `AdminDeps`），runner 构造时拿 `AdminDeps`
  与 `relay_` 指针；不引入全局单例。需要 relay 状态时在 runner 内 `callRelay(...)`，
  与 `distTick` 现在的写法一致（`deploy/dist_scheduler.cpp:115` 起）。

## 6. Runner 接口

```cpp
// 落地的形态：一个 kind（或一个 kind 的一个阶段）一个 tick。
// 行状态每次从 tasks 表重读，status + next_run_ms 决定这一行该做什么，
// 所以 queued->起传输（start）与 running->查进度（poll）是同一次 tick 内的分支。
// 拆成两个接口要每 tick 扫两遍表、再加一套 claim 协议，行为不会变。
struct TaskStage {
    std::string                        name;   // 日志与排障用
    bool                               batch;  // 批次阶段先跑
    std::function<void(long long now)> tick;   // 行级：queued 起传输 / running 推进阶段
};

class TaskEngine {
  public:
    void add(TaskStage s);
    void tick(long long now);   // 批次 -> 行级，逐阶段异常隔离
};
```

当前注册的三个阶段（`core/admin_server.cpp` 的 `start()`）：

| 阶段 | batch | 实现 | 职责 |
|---|---|---|---|
| `relay-batches` | 是 | `relayBatchTick` | 启动到点批次、波次闸门、截止收尾、释放下一波 |
| `relay-rows` | 否 | `relaySyncTick` | ACK 对齐、补发、ACK 超时重试、上线后下发 |
| `file-ota` | 否 | `distTick` | 并发上限、传输、OTA 阶段推进（`progress.phase`） |

`cancel` 不放在阶段接口里：分发/中继的取消是改库状态（`canceled`），下一 tick 自然收敛；
部署作业是线程自驱动，用 `TaskCancelSet` 内存标记。两条路都在接口层写入，engine 不参与。

线程约定（这是最容易出错的地方，必须写在接口注释里）：

- 阶段 `tick` 都在 engine 线程（管理台 worker）调用，**不允许**直接摸 relay 的连接表或
  `hloop_t`；要 relay 状态就 `callRelay(...)`（`distTick` 现在就是这么做的）。
- 会阻塞的动作（SSH、设备命令）由作业自己 `d.spawn` 到 worker；阶段 tick 只读内存/DB 里的进度，不等待。
- OTA 的阶段推进留在 `distTick` 里：`pushProgress → startOtaApply → otaApplyProgress`
  三步按 `progress.phase` 分支（`deploy/dist_scheduler.cpp:72` 起），engine 不认识这些阶段。

## 7. 事件、审计、权限

- 事件统一 `task.created / task.started / task.progress / task.success / task.failed / task.timeout / task.canceled`，
  payload 固定 `{task_id, kind, batch_id, target, status, error}`；`task.progress` 只在跨 10% 时发，避免刷屏。
- 审计动作统一 `task.<kind>.<action>`（如 `task.deploy.create`、`task.relay.cancel`），
  取代现在的 `deploy.job.*`。
- 权限仍按 kind 求值，统一接口不新增 `tasks.read`：

| kind | 读 | 写 |
|---|---|---|
| `file` / `ota` | `dist.read` | `dist.write` |
| `relay` | `relay.read` | `relay.write` |
| `deploy` | `deploy.read` | `deploy.write` |
| `exec`（若把自愈执行变成任务） | `device.view` | `playbook.write` |

混合列表（`/api/v1/tasks`）的过滤规则必须写死：

1. 先按调用者拥有的权限点筛 kind：没有 `relay.read` 就不返回 relay 行，以此类推；
2. 有设备维度的 kind（file/ota/relay 逐设备行）再套设备范围：
   `devScopeRestricted()` 时用 `myDevidsOf(d)` 过滤，与现在的分发列表一致
   （`deploy/api_dist.cpp:195-202`）；
3. `deploy` 的主机不是设备，不套设备范围，只认 `deploy.read`；
4. 批次行按批次所属 kind 的读权限返回，批次下的逐设备行仍按第 2 条过滤。

## 8. 接口与页面

保留现有 per-kind 路径（内部适配到 `tasks`，页面不必一次改完），新增统一入口：

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/v1/tasks?kind=&status=&batch=&q=&page=` | 全部 kind 的列表 |
| GET | `/api/v1/tasks/summary?kind=` | 分组计数（待跑/进行/成功/失败） |
| GET | `/api/v1/tasks/:id` | 详情 + progress + events |
| POST | `/api/v1/tasks/:id/{retry,cancel}` | 通用动作，权限按 kind 校验 |
| GET/POST | `/api/v1/task-batches` | relay 下发的批次（原 `relay-sync/tasks`） |

页面合并方式：

- `pages/tasks/index.vue` 已存在（file/ota），把数据源换成 `/api/v1/tasks`，加 kind 列与 tab；
- 批次行从 `task-batches` 进详情，逐设备行复用同一个表格；
- `pages/deploy.vue` 只留「新建部署」向导，作业列表与日志进任务页（日志用 `task_events` 渲染）；
- `pages/relay-list.vue` 只留地址字典与列表编辑，同步任务列表进任务页；
- 不新增表格实现，继续用 `el-table`/`el-pagination`，与服务、文件页保持同一套交互。

## 9. 迁移步骤（已完成）

> 下面三段是当时的落地顺序，保留下来方便回溯；结果见 §14。

按可独立交付切三段，前一段不依赖后一段：

**L1 内核（不动表、不动 API）**

1. `ops/task_core.{hpp,cpp}`：`TaskPhase` 与迁移表、`RetryPolicy`、`taskEmit()`、`taskAudit()`、
   `runTicker(interval, fn)`。
2. `dist_scheduler`/`relay_sync` 改用它：tick 壳、退避计算、终态事件、`canceled` 拼写。
3. deploy 的取消集合改成内核里的 `CancelSet`；事件名逐步切到 `task.*`（页面只读 status，不读事件名）。
4. 这一步不改数据库，`deploy_e2e`/`e2e`/`permission_e2e` 是主要回归面。

**L2 记录统一（一次迁移，不留双读）**

1. `db_schema.cpp` 建 `tasks`/`task_batches`/`task_events`，启动迁移从三张旧表灌入：
   `distribution_tasks → tasks(kind 原样)`，`relay_sync_task → task_batches`，
   `deploy_jobs → tasks(kind='deploy') + task_events`。
2. 仓库约定「开发阶段不写兼容层」（`rtunnel/docs/README.md` 末尾），旧表在迁移后删除，
   不留双写/双读；旧库升级走一次 `migrate()`。
3. DB 访问层保留函数名（`distList` 等改为查 `tasks`），API 响应字段不变：用生成列把老字段
   映射出来，SQL 基本不用改（仓库自带 SQLite 3.51，支持 VIRTUAL 生成列）：

   ```sql
   ALTER TABLE tasks ADD COLUMN devid TEXT GENERATED ALWAYS AS (target) VIRTUAL;
   ALTER TABLE tasks ADD COLUMN file_name TEXT
       GENERATED ALWAYS AS (json_extract(payload, '$.file')) VIRTUAL;
   ALTER TABLE tasks ADD COLUMN target_version TEXT
       GENERATED ALWAYS AS (json_extract(payload, '$.version')) VIRTUAL;
   ```

   生成列只用于读；写入仍然只写 `target`/`payload`，避免两处真相。
4. 迁移必须幂等：`migrate()` 每次启动都跑，用 `settings` 里的 `task_migrated=1` 做标记，
   并且校验旧表行数与 `tasks` 行数一致后才删旧表；中途失败回滚，下次启动重试。
5. 补一条迁移用例：造一个含三种旧行的库，跑 `migrate()`，断言行数、状态、payload 关键字段；
   再跑一次 `migrate()`，断言行数不变（幂等）。

**L3 接口与页面**

1. 新增 `/api/v1/tasks*`；per-kind 路由保留，内部转发。
2. 任务页接统一接口；部署/中继页面收窄为各自的编辑入口。
3. UI 用例按页面拆：`admin/tasks`（列表/筛选/动作）、`admin/deploy`（新建向导）、
   `admin/relay-list`（字典与批次详情）。

## 10. 不做的事

- **不把 `operations` 并进 `tasks`**：它是审批对象（提议、批准、驳回），执行才产生任务。
  以后要做「批准后自动生成 exec 任务」，在批准处 `taskCreate(kind='exec')` 即可。
- **不把 OTA 阶段做成通用状态**：`verifying/installing/confirming` 只有 OTA 有，
  放 `progress.phase` 就够，engine 不该为它加分支。
- **不为了统一改掉设备执行语义**：relay 帧、SSH、设备 HTTP 各自留在 runner 里。
- **不新建一套前端表格/弹层**：任务页复用 `el-table` 与现有组件（`AGENTS.md` 的前端规则）。
- **不让统一接口绕过权限**：kind → 权限点映射固定，新增 kind 必须同时声明权限点。

## 11. 风险与回归清单

| 风险 | 处理 |
|---|---|
| 迁移把状态迁错（尤其 `cancelled`/`canceled`、`partial` 批次） | 迁移用例覆盖三种旧行；状态词表集中定义，禁止手写字符串 |
| tick 条件更新漏了取消/重试并发 | claim 用 `WHERE status=...` 条件更新；取消走 `cancel_requested` 两段式 |
| 部署线程自驱动绕过 engine 超时 | worker 必须写心跳；engine 对 deploy 只做 deadline/cancel |
| 页面合并后丢掉「部署作业日志」 | `task_events` 承接 `deploy_jobs.log`，详情页保留原日志视图 |
| 一次性改四个页面导致 UI 用例大面积失效 | L2 保持 API 字段不变，L3 再迁页面；每步跑 `run-ui.sh` 对应套件 |

回归命令（按阶段）：

```bash
# L1
python3 rtunnel/tests/e2e.py && python3 rtunnel/tests/deploy_e2e.py
python3 rtunnel/tests/permission_e2e.py
rtunnel/tests/ui/run-ui.sh admin/tables admin/deploy admin/relay-list
# L2
bash rtunnel/tests/dist_scope_e2e.sh     # 分发/OTA 范围与状态
bash rtunnel/tests/ota_e2e.sh            # OTA 阶段（需要对应架构的安装包）
python3 rtunnel/tests/deploy_e2e.py
# L3
rtunnel/tests/ui/run-ui.sh admin/tasks admin/deploy admin/relay-list local/page
```

## 12. 验收标准

抽完的标志，缺一条都算没落地：

1. 全仓库只有一处任务 tick（`TaskEngine::tick`），`distLoop`/`relaySyncLoop` 删除；
2. 只有一处退避计算（`taskRetryDelayMs`），`dist_scheduler`/`relay_sync` 里的 `30/60/120`、
   `5/15/30` 变成命名策略常量；
3. 取消的判定只有一处：单行取消统一走 `AdminDb::taskSetCanceled()`（写 `status=canceled`，
   库是真相，重启后仍是取消态；中继批次取消走 `relayTaskCancelPending`，粒度是整批），
   部署作业写内存 `TaskCancelSet`（worker 正阻塞在 SSH 读循环里，需要一个立即能被看到的信号）；
   除这三处入口外，调用方不得自己拼取消状态；
4. 只有一处终态判断（`taskStatusIsTerminal`），`canceled` 拼写统一；
5. `file/ota/relay/deploy` 四个 kind 都有 e2e：`dist_scope_e2e.sh`、`ota_e2e.sh`、
   `deploy_e2e.py`、`relay_sync_e2e.py`（once/波次、暂停继续取消、统一视图）；
6. `/api/v1/tasks` 覆盖四类；任务页能按 kind 过滤、进详情、执行 retry/cancel；
7. 旧表已删除，`task_migrate_e2e.py` 覆盖行映射、旧表删除与二次启动幂等。

## 13. 待定

1. `task_batches` 是否也要支持 `fail_threshold_pct` 以外的闸门（例如按版本/架构过滤）？
2. 任务保留策略：`task_events` 会持续增长，按天裁剪还是跟任务一起删？
3. 自愈执行是否改成 `kind='exec'` 的任务（批准后生成），还是维持同步执行？

## 14. 实现状态

| 项 | 状态 | 位置 |
|---|---|---|
| 终态词表 / 退避策略 / 取消集合 | 已完成 | `ops/task_core.{hpp,cpp}` |
| 单一线程推进所有 kind | 已完成 | `ops/task_engine.cpp` 的 `taskLoop()`，替换 `distLoop`/`relaySyncLoop` |
| `tasks` / `task_batches` / `task_events` | 已完成 | `core/db_schema.cpp` |
| 旧表迁移（含行数校验、幂等、日志转事件） | 已完成 | `ops/task_migrate.cpp` |
| 三个适配层改读写新表 | 已完成 | `deploy/admin_db_dist.cpp`、`relay/admin_db_relay.cpp`、`deploy/admin_db_deploy.cpp` |
| 统一读接口 | 已完成 | `ops/api_tasks.cpp`：`GET /api/v1/tasks`、`/summary`、`/:id`、`/:id/events` |
| 页面统一 | 已完成 | 任务页 `pages/tasks/` 走 `/api/v1/tasks`，按 kind 过滤；详情含事件时间线 |
| OTA 阶段降到 `progress.phase` | 已完成 | `db_schema.cpp` 启动时把旧 `status` 搬进 `progress.phase`；前端按 phase 显示 |
| 调度收口（engine + 阶段 + 共用收尾） | 已完成 | `ops/task_engine.{hpp,cpp}`、`taskLoop()`；失败重试/成功事件在 `AdminServer::taskFail/taskFinishOk` |

说明：

- 生成列让旧读法（`devid`/`file_name`/`sent`/`step`/`host`/`options`…）不用改 SQL，写入只写
  `target`/`payload`/`progress`；`deploy_jobs.log` 变成 `task_events` 的逐条追加，读取时按序拼回。
- 迁移只在有旧表时执行；结束后 `settings.task_migrated=1`，重复启动是无操作。
- 中继的 `waiting`（等下一批）与 `pending`（待设备上线）保留为 relay 内部状态；
  OTA 的 `verifying/installing/confirming` 已降到 `progress.phase`，`status` 始终是 `running`。
