#!/usr/bin/env python3
"""relay 自更新 e2e：打包 → A/B 槽位安装 → 仓库更新切槽 → 退出等 service 拉起。

不依赖 systemd：用 --no-units 装到临时前缀，用「软链启动 → 进程退出 → 按同一
软链重新拉起」模拟 Restart=always；验证软链在 a/b 槽之间交替，且新进程版本正确。
"""

import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import urllib.error

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import e2e  # noqa: E402


def static_bin(*names):
    for n in names:
        p = os.path.join(ROOT, "build_static", "bin", n)
        if os.path.exists(p):
            return p
    return os.path.join(e2e.BIN, names[0])


def run(cmd, env=None, timeout=180):
    p = subprocess.run(cmd, env=env or dict(os.environ), capture_output=True, text=True,
                       timeout=timeout)
    return p.returncode, (p.stdout or "") + (p.stderr or "")


def main():
    tmp = tempfile.mkdtemp(prefix="rtunnel-selfupd-")
    proc = None
    log = None
    try:
        deploy = os.path.join(tmp, "deploy")
        for sub in ("relay/bin", "agent/bin"):
            os.makedirs(os.path.join(deploy, sub), exist_ok=True)
        relay_bin = static_bin("rtunnel-relay-embedded", "rtunnel-relay")
        client_bin = static_bin("rtunnel-client")
        shutil.copy2(relay_bin, os.path.join(deploy, "relay/bin/rtunnel-relay"))
        shutil.copy2(client_bin, os.path.join(deploy, "agent/bin/rtunnel-client"))
        ver = subprocess.check_output([os.path.join(deploy, "relay/bin/rtunnel-relay"),
                                       "--version"]).decode().strip()
        env = dict(os.environ, RTUNNEL_DEPLOY_DIR=deploy, RTUNNEL_ARCH="x86_64",
                   LD_LIBRARY_PATH=e2e.LIB + ":" + os.environ.get("LD_LIBRARY_PATH", ""))

        pkgout = os.path.join(tmp, "packages")
        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/build_packages.sh"),
                       "--component", "relay", "--out", pkgout, ver], env)
        e2e.check("selfpkg: relay 打包成功", rc == 0, out[-400:])
        pkg = os.path.join(pkgout, "rtunnel-relay-x86_64-release-%s.tar.gz" % ver)
        e2e.check("selfpkg: 生成 relay 包", os.path.isfile(pkg), pkg)

        # 不再有启动看门狗；service 无条件拉起软链（退出码 0 是主动停机不拉起）
        rc, out = run(["tar", "-tzf", pkg], env)
        e2e.check("selfpkg: 包内没有 relay-boot-check.sh",
                  ("rtunnel-relay-x86_64-release-%s/bin/relay-boot-check.sh" % ver) not in out, "")
        rc, unit = run(["tar", "-xzOf", pkg,
                        "rtunnel-relay-x86_64-release-%s/service/rtunnel-relay.service" % ver], env)
        e2e.check("selfpkg: unit 无条件拉起且不拦正常停机",
                  rc == 0 and "Restart=always" in unit and
                  "RestartPreventExitStatus=0" in unit and
                  "ExecStartPre" not in unit, unit)

        # 装到临时前缀（非 root，--no-units）
        ext = os.path.join(tmp, "ext")
        os.makedirs(ext)
        subprocess.check_call(["tar", "-xzf", pkg, "-C", ext])
        pkgroot = os.path.join(ext, "rtunnel-relay-x86_64-release-%s" % ver)
        prefix = os.path.join(tmp, "prefix-relay")
        rc, out = run(["sh", os.path.join(pkgroot, "install.sh"), "--pkg-dir", pkgroot,
                       "--prefix", prefix, "--no-units"], env)
        e2e.check("selfpkg: 临时前缀安装成功", rc == 0, out[-400:])

        link = os.path.join(prefix, "bin/rtunnel-relay")
        e2e.check("selfpkg: 安装为 a/b 槽位并指向 a 槽",
                  os.path.islink(link) and os.readlink(link) == "rtunnel-relay-a" and
                  os.path.isfile(os.path.join(prefix, "bin/rtunnel-relay-a")) and
                  not os.path.exists(os.path.join(prefix, "bin/rtunnel-relay-b")),
                  os.readlink(link) if os.path.islink(link) else "not-link")
        rc, out = run([os.path.join(prefix, "install.sh"), "--status", "--prefix", prefix], env)
        e2e.check("selfpkg: --status 显示当前槽与版本",
                  rc == 0 and "rtunnel-relay-a" in out and ver in out, out[-300:])

        # 文件仓库 packages/relay/<ver>/<arch>/
        fdir = os.path.join(tmp, "files")
        rdir = os.path.join(fdir, "packages", "relay", ver, "x86_64")
        os.makedirs(rdir)
        shutil.copy2(pkg, os.path.join(rdir, os.path.basename(pkg)))
        if os.path.exists(pkg + ".sha256"):
            shutil.copy2(pkg + ".sha256", os.path.join(rdir, os.path.basename(pkg) + ".sha256"))

        # 用安装布局里的软链启动，/proc/self/exe 指向槽位实体
        port, aport = e2e.free_port(), e2e.free_port()
        logpath = os.path.join(tmp, "relay.log")
        log = open(logpath, "w")

        def start_relay():
            return subprocess.Popen(
                [link,
                 "--host", "127.0.0.1", "--port", str(port),
                 "--admin", "127.0.0.1:%d" % aport, "--admin-token", "admintok",
                 "--admin-db", os.path.join(tmp, "admin.db"),
                 "--admin-file-dir", fdir],
                stdout=log, stderr=subprocess.STDOUT, env=env)

        base = "http://127.0.0.1:%d" % aport
        proc = start_relay()
        e2e.wait_http(base)
        op, call = e2e.admin_client(base)

        st = call("GET", "/api/v1/relay/self-update")
        e2e.check("selfupd: 状态可读且支持自更新", st.get("manageable") is True, st)
        e2e.check("selfupd: 列出仓库里的 relay 包与当前版本",
                  st.get("version") == ver and
                  any(p.get("version") == ver for p in st.get("packages", [])), st)
        e2e.check("selfupd: 架构一致", st.get("arch") == "x86_64", st.get("arch"))

        # 降级默认拒绝
        try:
            call("POST", "/api/v1/relay/self-update", {"version": "0.0.1"})
            e2e.check("selfupd: 降级/不存在版本被拒", False, "no error")
        except urllib.error.HTTPError as e:
            body = e.read().decode("utf-8", "ignore")
            e2e.check("selfupd: 降级/不存在版本被拒",
                      e.code in (400, 404) and ("降级" in body or "没有 relay" in body),
                      "%d %s" % (e.code, body))

        # 同版本重装（force=true）：写空闲 b 槽、切软链，进程自己退出等 service 拉起
        old_pid = proc.pid
        res = call("POST", "/api/v1/relay/self-update", {"version": ver, "force": True})
        e2e.check("selfupd: 安装请求返回重启标记",
                  res.get("ok") is True and res.get("restarting") is True and
                  res.get("version") == ver and res.get("installed", "").endswith("rtunnel-relay-b"),
                  res)
        try:
            rc = proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            rc = None
        e2e.check("selfupd: 进程主动退出（非 0）等待 service 拉起", rc == 75, "rc=%s" % rc)
        e2e.check("selfupd: 软链切到 b 槽且 a 槽保留",
                  os.readlink(link) == "rtunnel-relay-b" and
                  os.path.isfile(os.path.join(prefix, "bin/rtunnel-relay-a")) and
                  os.path.isfile(os.path.join(prefix, "bin/rtunnel-relay-b")),
                  os.readlink(link))
        prevf = os.path.join(prefix, "state/previous")
        e2e.check("selfupd: previous 记录上一槽",
                  os.path.isfile(prevf) and
                  open(prevf).read().split("\t")[0] == "rtunnel-relay-a",
                  open(prevf).read() if os.path.isfile(prevf) else "")
        e2e.check("selfupd: 不留 pending 标记",
                  not os.path.exists(os.path.join(prefix, "state/pending")), "")

        # 模拟 service 按软链重新拉起（Restart=always）
        proc = start_relay()
        e2e.wait_http(base)
        _, call2 = e2e.admin_client(base)
        ov = call2("GET", "/api/v1/overview")
        e2e.check("selfupd: 拉起后管理台恢复且版本一致",
                  ov is not None and ov.get("version") == ver and proc.pid != old_pid, ov)
        comm = open("/proc/%d/comm" % proc.pid).read().strip()
        e2e.check("selfupd: 拉起后进程名保持 rtunnel-relay（看护脚本靠 pgrep -x）",
                  comm == "rtunnel-relay", comm)
        txt = open(logpath).read()
        e2e.check("selfupd: 日志记录槽位切换与新进程监听",
                  "self-update slot rtunnel-relay-a -> rtunnel-relay-b" in txt and
                  "exit 75 for service restart" in txt and
                  txt.count("listening on 127.0.0.1") >= 2,
                  txt[-500:])

        # 再更新一次：从 b 切回 a
        _, call3 = e2e.admin_client(base)
        res2 = call3("POST", "/api/v1/relay/self-update", {"version": ver, "force": True})
        e2e.check("selfupd: 第二次更新写空闲 a 槽",
                  res2.get("ok") is True and
                  res2.get("installed", "").endswith("rtunnel-relay-a"), res2)
        try:
            rc2 = proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            rc2 = None
        e2e.check("selfupd: 第二次更新后进程退出且软链切回 a",
                  rc2 == 75 and os.readlink(link) == "rtunnel-relay-a",
                  "rc=%s link=%s" % (rc2, os.readlink(link)))
        proc = start_relay()
        e2e.wait_http(base)
        _, call4 = e2e.admin_client(base)
        ov2 = call4("GET", "/api/v1/overview")
        e2e.check("selfupd: 第二次拉起后版本一致",
                  ov2 is not None and ov2.get("version") == ver, ov2)
    finally:
        if proc is not None:
            e2e.stop(proc)
        if log is not None:
            log.close()
        shutil.rmtree(tmp, ignore_errors=True)
    return e2e.finish()


if __name__ == "__main__":
    sys.exit(main())
