#!/usr/bin/env python3
"""旧任务表迁移验收：distribution_tasks / relay_sync_task / deploy_jobs → 统一任务表。

造一个含三类旧行的库，起一次 relay 触发 migrate()，检查：
行数与字段落到 tasks/task_batches/task_events、旧表已删、标记位已写；
再起一次 relay，确认幂等（行数不变、不重复灌）。
"""

import json
import os
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))

OLD_SCHEMA = """
CREATE TABLE distribution_tasks(
 id INTEGER PRIMARY KEY AUTOINCREMENT,
 batch_id TEXT NOT NULL, devid TEXT NOT NULL, kind TEXT NOT NULL DEFAULT 'file',
 target_version TEXT NOT NULL DEFAULT '', file_name TEXT NOT NULL, file_size INTEGER NOT NULL,
 file_sha TEXT NOT NULL DEFAULT '', sub_dir TEXT NOT NULL DEFAULT '', target_path TEXT NOT NULL DEFAULT '',
 status TEXT NOT NULL DEFAULT 'scheduled', start_at_ms INTEGER NOT NULL DEFAULT 0,
 deadline_at_ms INTEGER NOT NULL DEFAULT 0, retry_count INTEGER NOT NULL DEFAULT 0,
 max_retries INTEGER NOT NULL DEFAULT 3, next_retry_ms INTEGER NOT NULL DEFAULT 0,
 extend_count INTEGER NOT NULL DEFAULT 0, sent INTEGER NOT NULL DEFAULT 0,
 error TEXT NOT NULL DEFAULT '', relay_tid INTEGER NOT NULL DEFAULT 0,
 actor TEXT NOT NULL DEFAULT '', created_ms INTEGER NOT NULL DEFAULT 0,
 started_ms INTEGER NOT NULL DEFAULT 0, finished_ms INTEGER NOT NULL DEFAULT 0,
 payload_rev INTEGER NOT NULL DEFAULT 0, wave INTEGER NOT NULL DEFAULT 0);
INSERT INTO distribution_tasks(batch_id,devid,kind,file_name,file_size,file_sha,sub_dir,target_path,
 status,start_at_ms,deadline_at_ms,max_retries,retry_count,sent,relay_tid,actor,created_ms)
VALUES('b1','devA','file','a.tar.gz',1234,'abc','','/opt/x','success',100,200,3,1,1234,7,'u',111);
INSERT INTO distribution_tasks(batch_id,devid,kind,target_version,file_name,file_size,status,
 start_at_ms,deadline_at_ms,payload_rev,wave,actor,created_ms,sent,error)
VALUES('b2','devB','relay','','sync1',0,'waiting',0,500,42,2,'u',112,0,'');

CREATE TABLE relay_sync_task(
 batch_id TEXT PRIMARY KEY, name TEXT NOT NULL DEFAULT '', list_json TEXT NOT NULL DEFAULT '',
 list_rev INTEGER NOT NULL DEFAULT 0, allow_leave INTEGER NOT NULL DEFAULT 0,
 mode TEXT NOT NULL DEFAULT 'once', wave_size INTEGER NOT NULL DEFAULT 0,
 wave_interval_s INTEGER NOT NULL DEFAULT 0, fail_threshold_pct INTEGER NOT NULL DEFAULT 0,
 total_waves INTEGER NOT NULL DEFAULT 1, current_wave INTEGER NOT NULL DEFAULT 0,
 wave_done_ms INTEGER NOT NULL DEFAULT 0, status TEXT NOT NULL DEFAULT 'scheduled',
 start_at_ms INTEGER NOT NULL DEFAULT 0, deadline_at_ms INTEGER NOT NULL DEFAULT 0,
 max_retries INTEGER NOT NULL DEFAULT 3, actor TEXT NOT NULL DEFAULT '',
 created_ms INTEGER NOT NULL DEFAULT 0, finished_ms INTEGER NOT NULL DEFAULT 0);
INSERT INTO relay_sync_task(batch_id,name,list_json,list_rev,allow_leave,mode,wave_size,
 total_waves,current_wave,status,start_at_ms,deadline_at_ms,actor,created_ms)
VALUES('b2','sync1','[{"host":"1.2.3.4","port":443}]',42,1,'wave',1,2,1,'running',0,500,'u',112);

CREATE TABLE deploy_jobs(
 id INTEGER PRIMARY KEY AUTOINCREMENT, host_id INTEGER NOT NULL DEFAULT 0,
 host TEXT NOT NULL DEFAULT '', username TEXT NOT NULL DEFAULT '',
 component TEXT NOT NULL DEFAULT '', version TEXT NOT NULL DEFAULT '',
 arch TEXT NOT NULL DEFAULT '', variant TEXT NOT NULL DEFAULT '', pkg TEXT NOT NULL DEFAULT '',
 prefix TEXT NOT NULL DEFAULT '', options TEXT NOT NULL DEFAULT '',
 status TEXT NOT NULL DEFAULT 'queued', step TEXT NOT NULL DEFAULT '', log TEXT NOT NULL DEFAULT '',
 error TEXT NOT NULL DEFAULT '', actor TEXT NOT NULL DEFAULT '',
 created_ms INTEGER NOT NULL DEFAULT 0, started_ms INTEGER NOT NULL DEFAULT 0, finished_ms INTEGER NOT NULL DEFAULT 0);
INSERT INTO deploy_jobs(host_id,host,username,component,version,pkg,options,status,step,log,actor,
 created_ms,started_ms,finished_ms)
VALUES(3,'10.0.0.9','root','agent','1.4.250','agent.tgz','{"no_units":true}','success','完成',
 'line1' || char(10) || 'line2' || char(10),'u',113,114,115);
"""

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print(("  ok   " if ok else "  FAIL ") + name + (("  " + str(detail)) if detail and not ok else ""))


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def wait_http(base, timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            urllib.request.urlopen(base + "/", timeout=1.0).close()
            return True
        except urllib.error.HTTPError:
            return True
        except Exception:
            time.sleep(0.05)
    return False


def start_relay(db_path, log_path):
    port, admin = free_port(), free_port()
    env = dict(os.environ)
    f = open(log_path, "w")
    p = subprocess.Popen(
        [os.path.join(BIN, "rtunnel-relay"), "--host", "127.0.0.1", "--port", str(port),
         "--admin", "127.0.0.1:%d" % admin, "--admin-token", "t",
         "--admin-db", db_path, "--log-level", "warn"],
        stdout=f, stderr=subprocess.STDOUT, env=env)
    return p, f, "http://127.0.0.1:%d" % admin


def stop(p, f):
    try:
        p.send_signal(signal.SIGTERM)
        p.wait(timeout=8)
    except (OSError, subprocess.TimeoutExpired):
        p.kill()
    f.close()


def main():
    d = tempfile.mkdtemp(prefix="rtunnel-task-migrate-")
    db_path = os.path.join(d, "old.db")
    db = sqlite3.connect(db_path)
    db.executescript(OLD_SCHEMA)
    db.commit()
    db.close()

    p, f, base = start_relay(db_path, os.path.join(d, "r1.log"))
    check("relay 启动并完成迁移", wait_http(base))
    time.sleep(0.5)
    stop(p, f)

    db = sqlite3.connect(db_path)
    rows = db.execute("SELECT kind,target,status FROM tasks ORDER BY id").fetchall()
    check("三类旧行都迁进 tasks", len(rows) == 3, rows)
    check("文件行保留成功状态", ("file", "devA", "success") in rows, rows)
    check("中继行保留 wave/rev",
          db.execute("SELECT wave,payload_rev FROM tasks WHERE target='devB'").fetchone() == (2, 42))
    deploy = db.execute("SELECT target,host_id,component,version,options,step,status"
                        " FROM tasks WHERE kind='deploy'").fetchone()
    check("部署行字段映射", deploy == ("10.0.0.9", 3, "agent", "1.4.250",
                                      '{"no_units":true}', "完成", "success"), deploy)
    check("日志转事件", db.execute("SELECT COUNT(*) FROM task_events").fetchone()[0] == 1)
    batch = db.execute("SELECT id,kind,name,list_rev,allow_leave,mode,total_waves,current_wave"
                       " FROM task_batches").fetchone()
    check("中继批次迁移", batch == ("b2", "relay", "sync1", 42, 1, "wave", 2, 1), batch)
    left = [r[0] for r in db.execute(
        "SELECT name FROM sqlite_master WHERE type='table'"
        " AND name IN ('distribution_tasks','relay_sync_task','deploy_jobs')")]
    check("旧表已删除", not left, left)
    marker = db.execute("SELECT value FROM settings WHERE key='task_migrated'").fetchone()
    check("写了迁移标记", marker and marker[0] == "1", marker)
    before = db.execute("SELECT COUNT(*) FROM tasks").fetchone()[0]
    db.close()

    # 第二次启动：标记位已存在，不应重复灌
    p, f, base = start_relay(db_path, os.path.join(d, "r2.log"))
    wait_http(base)
    time.sleep(0.5)
    stop(p, f)
    db = sqlite3.connect(db_path)
    after = db.execute("SELECT COUNT(*) FROM tasks").fetchone()[0]
    events = db.execute("SELECT COUNT(*) FROM task_events").fetchone()[0]
    db.close()
    check("二次启动幂等", before == after == 3, (before, after))
    check("事件不重复写入", events == 1, events)

    failed = [r for r in results if not r[1]]
    print("\n%d/%d 通过" % (len(results) - len(failed), len(results)))
    if failed:
        print("日志目录：" + d)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
