#!/usr/bin/env python3
"""部署包自举 e2e：打包 → 发布到文件仓库 → 用 rtunnel-client 下载 → 安装 → 回滚。

不依赖 cmake：用 build/bin 下已构建的二进制组装一个最小 deploy 目录，
再跑 deploy/ 里的脚本，覆盖的是脚本与包格式本身。

场景：
  1. build_packages.sh 产出统一布局的 tar.gz + .sha256
  2. publish.sh 上传到 packages/<c>/<ver>/<arch>/ 并写 latest 指针
  3. publish 重复执行 → 全部 skip（幂等）
  4. rt-bootstrap.sh 用 client 下载 latest 并安装到临时 prefix
  5. 包被篡改 → bootstrap 校验失败（退出码 5），不切换软链
  6. install.sh --rollback 切回上一版
"""

import os
import shutil
import stat
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import dev_cred  # noqa: E402
import e2e  # noqa: E402

BIN, LIB = e2e.BIN, e2e.LIB


def static_bin(*names):
    """取静态构建的产物（打包只认静态单文件）。

    build/ 是共享构建，产物依赖 libhv.so，打包脚本会直接拒绝；build_static/ 才是
    发布用的。测试要跑打包流程，就得用后者，否则测的是「共享构建能不能打包」——它不能。
    """
    for n in names:
        p = os.path.join(ROOT, "build_static", "bin", n)
        if os.path.exists(p):
            return p
    return os.path.join(BIN, names[0])


RELAY_BIN = os.environ.get("RTUNNEL_RELAY_BIN") or static_bin("rtunnel-relay-embedded", "rtunnel-relay")
LOG = "/tmp/rtunnel-packages"
VER = subprocess.check_output([RELAY_BIN, "--version"],
                              env=dict(os.environ, LD_LIBRARY_PATH=LIB)).decode().strip()
DEPLOY = os.path.join(LOG, "deploy")
OUT = os.path.join(DEPLOY, "packages")


def env_with(path):
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = LIB + ":" + env.get("LD_LIBRARY_PATH", "")
    env["PATH"] = path + ":" + env.get("PATH", "")
    return env


def run(cmd, env, timeout=180):
    p = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=timeout)
    return p.returncode, (p.stdout or "") + (p.stderr or "")


def prepare_deploy():
    for sub in ("relay/bin", "agent/bin"):
        os.makedirs(os.path.join(DEPLOY, sub), exist_ok=True)
    for src, dst in (
        (RELAY_BIN, "relay/bin/rtunnel-relay"),
        (static_bin("rtunnel-client"), "agent/bin/rtunnel-client"),
        (static_bin("rtunnel-agent-noweb", "rtunnel-agent"), "agent/bin/rtunnel-agent"),
        (static_bin("rtunnel-agent-root"), "agent/bin/rtunnel-agent-root"),
    ):
        shutil.copy2(src, os.path.join(DEPLOY, dst))


def create_atk(base):
    _, call = e2e.admin_client(base)
    return call("POST", "/api/v1/admin-tokens", {"name": "pkg-test"})["token"]


def main():
    os.makedirs(LOG, exist_ok=True)
    for name in ("admin.db", "admin.db-wal", "admin.db-shm"):
        try:
            os.remove(os.path.join(LOG, name))
        except OSError:
            pass
    for d in ("files", "deploy"):
        p = os.path.join(LOG, d)
        if os.path.isdir(p):
            shutil.rmtree(p)
        os.makedirs(p, exist_ok=True)
    for name in os.listdir(LOG):
        if name.startswith("prefix-"):
            shutil.rmtree(os.path.join(LOG, name), ignore_errors=True)

    relay_port, admin_port = e2e.free_port(), e2e.free_port()
    base = "http://127.0.0.1:%d" % admin_port
    env = env_with(BIN)
    log = open(os.path.join(LOG, "relay.log"), "w")
    relay = subprocess.Popen(
        [RELAY_BIN, "--host", "127.0.0.1", "--port", str(relay_port),
         "--admin", "127.0.0.1:%d" % admin_port, "--admin-token", "admintok",
         "--admin-db", os.path.join(LOG, "admin.db"),
         "--admin-file-dir", os.path.join(LOG, "files")],
        stdout=log, stderr=subprocess.STDOUT, env=env)
    try:
        time.sleep(0.8)
        atk = create_atk(base)
        atk_file = os.path.join(LOG, "atk")
        with open(atk_file, "w") as f:
            f.write(atk + "\n")
        os.chmod(atk_file, stat.S_IRUSR | stat.S_IWUSR)
        env["RT"] = base
        env["ATK_FILE"] = atk_file
        env["RTUNNEL_ARCH"] = "x86_64"
        env["RTUNNEL_DEPLOY_DIR"] = DEPLOY
        env["RTUNNEL_CLIENT"] = static_bin("rtunnel-client")

        prepare_deploy()
        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/build_packages.sh"),
                       "--out", OUT], env)
        e2e.check("pkg: relay/client 打包成功", rc == 0, out[-400:])
        for f in ("rtunnel-relay", "rtunnel-client"):
            name = "%s-x86_64-release-%s.tar.gz" % (f, VER)
            e2e.check("pkg: 生成 %s" % name, os.path.isfile(os.path.join(OUT, name)), "")

        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/package_agent.sh")], env)
        e2e.check("pkg: agent 打包成功", rc == 0, out[-300:])
        agent_pkg = os.path.join(OUT, "rtunnel-agent-lite-x86_64-release-%s.tar.gz" % VER)
        e2e.check("pkg: 生成 agent lite 包", os.path.isfile(agent_pkg), "")
        rc, contents = run(["tar", "-tzf", agent_pkg], env)
        e2e.check("pkg: agent 包含独立 root helper 与 unit",
                  rc == 0 and "bin/rtunnel-agent-root" in contents and
                  "service/rtunnel-agent-root.service" in contents, contents[-200:])

        # 目录结构符合约定
        rc, out = run(["tar", "-tzf", os.path.join(OUT, "rtunnel-client-x86_64-release-%s.tar.gz" % VER)], env)
        e2e.check("pkg: client 包带一键启动脚本",
                  ("rtunnel-client-x86_64-release-%s/bin/rtunnel-client-web" % VER) in out, out[-200:])

        rc, out = run(["tar", "-tzf", os.path.join(OUT, "rtunnel-relay-x86_64-release-%s.tar.gz" % VER)], env)
        e2e.check("pkg: relay 包为顶层目录",
                  out.splitlines()[0].startswith("rtunnel-relay-x86_64-release-%s/" % VER), out[:120])
        for part in ("bin/rtunnel-relay", "bin/rtunnel-client", "bin/rt-bootstrap.sh",
                     "bin/restart.sh", "bin/install-boot.sh",
                     "install.sh", "manifest.json", "SHA256SUMS",
                     "service/rtunnel-relay.service"):
            e2e.check("pkg: relay 包含 %s" % part,
                      ("rtunnel-relay-x86_64-release-%s/" % VER + part) in out, "")

        # unit 里的 RELAY_ARGS 必须是 $VAR 形式：systemd 只对 $VAR 按空格拆分，
        # ${VAR} 会把整串参数当成一个 argv，relay 解析失败就打 Usage 退出 1。
        # 注释里会提到 ${RELAY_ARGS}（说明为什么不能用），所以先去掉注释行再判断。
        rc, unit = run(["tar", "-xzOf", os.path.join(OUT, "rtunnel-relay-x86_64-release-%s.tar.gz" % VER),
                        "rtunnel-relay-x86_64-release-%s/service/rtunnel-relay.service" % VER], env)
        effective = "\n".join(l for l in unit.splitlines() if not l.lstrip().startswith("#"))
        e2e.check("pkg: relay unit 用 $RELAY_ARGS 展开（不是 ${RELAY_ARGS}）",
                  rc == 0 and "$RELAY_ARGS" in effective and "${RELAY_ARGS}" not in effective,
                  effective[-300:])
        # 服务以 User=rtunnel 运行，WorkingDirectory 必须是 StateDirectory（可写）；
        # 指到 prefix（root 所有）时，相对路径 admin-tls 会 EACCES 起不来。
        e2e.check("pkg: relay unit 的 WorkingDirectory 落在状态目录",
                  "WorkingDirectory=@STATE_DIR@" in effective, effective[:400])
        e2e.check("pkg: relay unit 自更新后无条件拉起（正常停机除外）",
                  "Restart=always" in effective and "RestartPreventExitStatus=0" in effective and
                  "ExecStartPre" not in effective, effective[:400])

        # 自签证书的默认目录跟随库文件，不依赖 cwd：cwd=/ 时也应该落在 <db 目录>/admin-tls。
        tmp = os.path.join(LOG, "tlsdefault")
        shutil.rmtree(tmp, ignore_errors=True)
        os.makedirs(os.path.join(tmp, "db"))
        proc = subprocess.Popen(
            [RELAY_BIN, "--host", "127.0.0.1", "--port", str(e2e.free_port()),
             "--admin", "127.0.0.1:%d" % e2e.free_port(),
             "--admin-db", os.path.join(tmp, "db", "admin.db"),
             "--admin-token", "t", "--admin-tls-selfsigned"],
            cwd="/", stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            env=dict(os.environ, LD_LIBRARY_PATH=LIB))
        cert = os.path.join(tmp, "db", "admin-tls", "admin.crt")
        for _ in range(40):
            if os.path.exists(cert):
                break
            time.sleep(0.25)
        e2e.stop(proc)
        e2e.check("relay: 自签证书默认落在库文件旁（cwd 不可写也能起）",
                  os.path.exists(cert), tmp)

        # 发布
        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/publish.sh"),
                       "--component", "all", "--version", VER, "--arch", "x86_64"], env)
        e2e.check("publish: 全部组件成功", rc == 0, out[-400:])

        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/publish.sh"),
                       "--component", "all", "--version", VER, "--arch", "x86_64"], env)
        e2e.check("publish: 重复执行幂等", rc == 0 and "skip" in out, out[-300:])

        # 自举：client 先装到自己
        p_client = os.path.join(LOG, "prefix-client")
        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/rt-bootstrap.sh"),
                       "--component", "client", "--version", "latest", "--arch", "x86_64",
                       "--prefix", p_client, "--no-units"], env)
        e2e.check("bootstrap: client 安装成功", rc == 0, out[-400:])
        rc, out = run([os.path.join(p_client, "bin/rtunnel-client"), "--version"], env)
        e2e.check("bootstrap: client 版本正确", out.strip() == VER, out.strip())
        web = os.path.join(p_client, "bin/rtunnel-client-web")
        e2e.check("bootstrap: client 装上 Web 启动脚本",
                  os.path.isfile(web) and os.access(web, os.X_OK), web)

        # 自举：relay
        p_relay = os.path.join(LOG, "prefix-relay")
        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/rt-bootstrap.sh"),
                       "--component", "relay", "--version", "latest", "--arch", "x86_64",
                       "--prefix", p_relay, "--no-units"], env)
        e2e.check("bootstrap: relay 安装成功", rc == 0, out[-400:])
        rc, out = run([os.path.join(p_relay, "bin/rtunnel-relay"), "--version"], env)
        e2e.check("bootstrap: relay 版本正确", out.strip() == VER, out.strip())
        e2e.check("bootstrap: relay 安装为 a/b 槽位（首次指向 a 槽）",
                  os.readlink(os.path.join(p_relay, "bin/rtunnel-relay")) == "rtunnel-relay-a" and
                  os.path.isfile(os.path.join(p_relay, "bin/rtunnel-relay-a")), "")
        e2e.check("bootstrap: relay 带自举 client",
                  os.path.isfile(os.path.join(p_relay, "bin/rtunnel-client")), "")
        e2e.check("bootstrap: relay 带自举脚本",
                  os.path.isfile(os.path.join(p_relay, "rt-bootstrap.sh")), "")
        e2e.check("bootstrap: relay 带 restart.sh",
                  os.path.isfile(os.path.join(p_relay, "restart.sh")), "")
        e2e.check("bootstrap: relay 带 install-boot.sh",
                  os.path.isfile(os.path.join(p_relay, "install-boot.sh")), "")
        rc, out = run([os.path.join(p_relay, "install-boot.sh"), "--prefix", p_relay, "--print"], env)
        e2e.check("boot: 生成 @reboot 与存活看护",
                  rc == 0 and "@reboot" in out and "*/5 * * * *" in out and "restart.sh" in out, out)
        rc, out = run([os.path.join(p_relay, "install-boot.sh"), "--prefix", p_relay,
                       "--every", "0", "--print"], env)
        e2e.check("boot: 非法间隔被拒", rc == 2, "rc=%d" % rc)

        # 自举：agent（统一布局 bin/rtunnel-agent + manifest + SHA256SUMS）
        # agent 只允许升级已接入的设备：先放一份一键安装生成的 args（devid + dtk），
        # 再用同一个前缀验证「没有身份参数时拒绝安装」。
        p_agent = os.path.join(LOG, "prefix-agent")
        args_file = os.path.join(LOG, "rtunnel-agent.args")
        with open(args_file, "w") as f:
            f.write("--devid dev-pkg-test\n--dtk dtk-pkg-test\n")
        env_enrolled = dict(env, RTUNNEL_ARGS_FILE=args_file)

        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/rt-bootstrap.sh"),
                       "--component", "agent", "--version", "latest", "--arch", "x86_64",
                       "--variant", "lite", "--prefix", p_agent, "--no-units"],
                      dict(env, RTUNNEL_ARGS_FILE=os.path.join(LOG, "missing.args")))
        e2e.check("bootstrap: agent 未接入时拒绝安装",
                  rc == 2 and "首次接入" in out, "rc=%d out=%s" % (rc, out[-200:]))

        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/rt-bootstrap.sh"),
                       "--component", "agent", "--version", "latest", "--arch", "x86_64",
                       "--variant", "lite", "--prefix", p_agent, "--no-units"], env_enrolled)
        e2e.check("bootstrap: agent 安装成功", rc == 0, out[-400:])
        rc, out = run([os.path.join(p_agent, "bin/rtunnel-agent"), "--version"], env)
        e2e.check("bootstrap: agent 版本正确", out.strip() == VER, out.strip())
        e2e.check("bootstrap: 无 unit 安装不创建 root helper 执行目录",
                  not os.path.exists(os.path.join(p_agent, "bin/rtunnel-agent-root")), "")
        e2e.check("bootstrap: agent 安装为 a/b 槽位（首次指向 a 槽）",
                  os.readlink(os.path.join(p_agent, "bin/rtunnel-agent")) == "rtunnel-agent-a" and
                  os.path.isfile(os.path.join(p_agent, "bin/rtunnel-agent-a")), "")
        with open(os.path.join(p_agent, "state/slot-a")) as f:
            slot_meta = f.read()
        e2e.check("bootstrap: agent 槽位元数据记录版本与变体",
                  VER in slot_meta and "lite" in slot_meta, slot_meta)
        rc, out = run([os.path.join(p_agent, "install.sh"), "--status", "--prefix", p_agent], env)
        e2e.check("install: agent --status 显示当前槽与版本",
                  rc == 0 and "rtunnel-agent-a" in out and VER in out, out)

        # 再次安装同版本：写空闲 b 槽并留下 pending；boot-check 连续启动失败后切回 a 槽
        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/rt-bootstrap.sh"),
                       "--component", "agent", "--version", "latest", "--arch", "x86_64",
                       "--variant", "lite", "--prefix", p_agent, "--no-units"], env_enrolled)
        e2e.check("bootstrap: agent 第二次安装切到 b 槽",
                  rc == 0 and os.readlink(os.path.join(p_agent, "bin/rtunnel-agent")) == "rtunnel-agent-b" and
                  os.path.isfile(os.path.join(p_agent, "state/pending")), out[-300:])
        env_bc = dict(env, RTUNNEL_AGENT_PREFIX=p_agent, OTA_BOOT_TRIES="3")
        for _ in range(4):
            rc, out = run([os.path.join(p_agent, "bin/agent-boot-check.sh")], env_bc)
        e2e.check("boot-check: 连续启动失败回滚到上一槽并清 pending",
                  rc == 0 and os.readlink(os.path.join(p_agent, "bin/rtunnel-agent")) == "rtunnel-agent-a" and
                  not os.path.exists(os.path.join(p_agent, "state/pending")), out)
        e2e.check("bootstrap: agent 包不带 client 与 rt-bootstrap.sh",
                  not os.path.exists(os.path.join(p_agent, "bin/rtunnel-client")) and
                  not os.path.exists(os.path.join(p_agent, "rt-bootstrap.sh")), "")

        # status
        rc, out = run([os.path.join(p_relay, "install.sh"), "--status", "--prefix", p_relay], env)
        e2e.check("install: --status 显示当前槽与版本",
                  rc == 0 and "rtunnel-relay-a" in out and VER in out, out)

        # bootstrap 的 --status 应委派给已安装的 install.sh
        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/rt-bootstrap.sh"),
                       "--component", "relay", "--version", "latest", "--arch", "x86_64",
                       "--prefix", p_relay, "--no-units", "--status"], env)
        e2e.check("bootstrap: --status 委派给 install.sh",
                  rc == 0 and "rtunnel-relay-a" in out and VER in out, out[-200:])

        # 篡改：把仓库里的 client 包写坏，bootstrap 必须拒绝
        bad = os.path.join(LOG, "files/packages/client/%s/x86_64" % VER,
                           ("rtunnel-client-x86_64-release-%s.tar.gz" % VER))
        with open(bad, "wb") as f:
            f.write(b"not a tarball" * 64)
        os.utime(bad, None)
        p_bad = os.path.join(LOG, "prefix-bad")
        rc, out = run(["bash", os.path.join(ROOT, "rtunnel/deploy/rt-bootstrap.sh"),
                       "--component", "client", "--version", "latest", "--arch", "x86_64",
                       "--prefix", p_bad, "--no-units"], env)
        e2e.check("bootstrap: 篡改包被拒", rc == 5, "rc=%d out=%s" % (rc, out[-200:]))

        # 回滚：伪造一个上一版实体 + previous，验证切换
        old = os.path.join(p_relay, "bin/rtunnel-relay-1.4.129")
        shutil.copy2(os.path.join(p_relay, "bin/rtunnel-relay"), old)
        with open(os.path.join(p_relay, "state/previous"), "w") as f:
            f.write("rtunnel-relay-1.4.129\trtunnel-relay.service\n")
        rc, out = run([os.path.join(p_relay, "install.sh"), "--rollback",
                       "--prefix", p_relay], env)
        cur = os.readlink(os.path.join(p_relay, "bin/rtunnel-relay"))
        e2e.check("install: 回滚切换软链", rc == 0 and cur == "rtunnel-relay-1.4.129",
                  "rc=%d cur=%s" % (rc, cur))
    finally:
        relay.terminate()
        try:
            relay.wait(timeout=5)
        except subprocess.TimeoutExpired:
            relay.kill()
        log.close()


if __name__ == "__main__":
    main()
    sys.exit(e2e.finish())
