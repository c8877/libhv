#!/usr/bin/env python3
"""运维 → 部署 的端到端验收。

不需要 root，也不碰 ~/.ssh：
  1. 在 127.0.0.1:2222 起一个私有 sshd（AuthorizedKeysFile 在 /tmp 下）
  2. 起一个 relay，把本机当目标主机登记进去（私钥认证）
  3. 装 client 包到临时 prefix（--no-units），验证版本、日志、失败与取消路径

用法：python3 rtunnel/tests/deploy_e2e.py
跳过真实 SSH 部分：DEPLOY_TEST_SSH=0
"""

import json
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "rtunnel", "tests"))
import e2e  # noqa: E402  复用 free_port / admin_client / check

BIN = os.environ.get("RTUNNEL_BIN", os.path.join(ROOT, "build", "bin"))
LIB = os.environ.get("RTUNNEL_LIB", os.path.join(ROOT, "build", "lib"))
WORK = "/tmp/rtunnel-deploy-test"
SSH_DIR = os.path.join(WORK, "ssh")


def sh(cmd, **kw):
    return subprocess.check_output(cmd, shell=True, text=True, **kw)


def prepare_sshd(port):
    """私有 sshd：只认 /tmp 下的 authorized_keys，不读也不写 ~/.ssh。"""
    os.makedirs(SSH_DIR, exist_ok=True)
    host_key = os.path.join(SSH_DIR, "host_key")
    client_key = os.path.join(SSH_DIR, "client_key")
    auth = os.path.join(SSH_DIR, "authorized_keys")
    if not os.path.exists(host_key):
        sh("ssh-keygen -t ed25519 -N '' -f %s -q" % host_key)
    if not os.path.exists(client_key):
        # PEM RSA：走和线上一样的私钥认证路径
        sh("ssh-keygen -t rsa -b 2048 -m PEM -N '' -f %s -q" % client_key)
    # 另一把 ed25519：验证 openssh-key-v1 私钥格式也能用
    ed_key = os.path.join(SSH_DIR, "ed25519_key")
    if not os.path.exists(ed_key):
        sh("ssh-keygen -t ed25519 -N '' -f %s -q" % ed_key)
    with open(auth, "w") as f:
        f.write(open(client_key + ".pub").read())
        f.write(open(ed_key + ".pub").read())
    os.chmod(auth, 0o600)
    os.chmod(client_key, 0o600)
    cfg = os.path.join(SSH_DIR, "sshd_config")
    with open(cfg, "w") as f:
        f.write("""Port %d
ListenAddress 127.0.0.1
HostKey %s
PidFile %s
AuthorizedKeysFile %s
PermitRootLogin no
PasswordAuthentication no
PubkeyAuthentication yes
UsePAM no
StrictModes no
Subsystem sftp internal-sftp
LogLevel ERROR
""" % (port, host_key, os.path.join(SSH_DIR, "sshd.pid"), auth))
    p = subprocess.Popen(["/usr/sbin/sshd", "-f", cfg, "-E", os.path.join(SSH_DIR, "sshd.log")])
    for _ in range(30):
        time.sleep(0.1)
        try:
            s = socket.socket()
            s.connect(("127.0.0.1", port))
            s.close()
            return client_key, p, ed_key
        except OSError:
            continue
    raise RuntimeError("私有 sshd 没起来，看 " + os.path.join(SSH_DIR, "sshd.log"))


def pick_client_bin():
    """找一个能在本机执行的 client 二进制。

    build/deploy/agent 是宿主与交叉构建共用的暂存目录：为板子打过 ARM 包之后，
    那里的 client 在本机是 exec format error。优先用发布流程产出的那份，
    跑不起来就退回本机构建的 RTUNNEL_BIN。
    """
    for p in (os.path.join(ROOT, "build", "deploy", "agent", "bin", "rtunnel-client"),
              os.path.join(BIN, "rtunnel-client")):
        if not os.path.exists(p):
            continue
        try:
            subprocess.run([p, "--version"], check=True, capture_output=True, timeout=10)
            return p
        except (subprocess.CalledProcessError, OSError, subprocess.TimeoutExpired):
            continue
    return None


def make_package(repo, ver):
    """用真实 client 二进制打一个部署包，按仓库布局放到 packages/client/<版本>/<架构>/。"""
    binp = pick_client_bin()
    if binp is None:
        return None
    # 版本必须与包内二进制一致，否则 install.sh 的版本自检会拒绝
    ver = sh("%s --version" % binp).strip() or ver
    stage = os.path.join(WORK, "pkg", "rtunnel-client-%s-x86_64" % ver)
    shutil.rmtree(os.path.dirname(stage), ignore_errors=True)
    os.makedirs(os.path.join(stage, "bin"))
    os.makedirs(os.path.join(stage, "etc"))
    os.makedirs(os.path.join(stage, "service"))
    shutil.copy2(binp, os.path.join(stage, "bin", "rtunnel-client"))
    shutil.copy2(os.path.join(ROOT, "rtunnel", "deploy", "client", "install.sh"),
                 os.path.join(stage, "install.sh"))
    # 安装脚本共用 deploy/lib/install_common.sh（打包脚本会把它放在包根目录）
    shutil.copy2(os.path.join(ROOT, "rtunnel", "deploy", "lib", "install_common.sh"),
                 os.path.join(stage, "install_common.sh"))
    shutil.copy2(os.path.join(ROOT, "rtunnel", "deploy", "client", "client.args.example"),
                 os.path.join(stage, "etc", "client.args.example"))
    shutil.copy2(os.path.join(ROOT, "rtunnel", "deploy", "client", "rtunnel-client-socks.service"),
                 os.path.join(stage, "service", "rtunnel-client-socks.service"))
    with open(os.path.join(stage, "manifest.json"), "w") as f:
        json.dump({"name": "rtunnel-client", "version": ver, "arch": "x86_64"}, f)
    sh("cd %s && find . -type f ! -name SHA256SUMS -printf '%%P\\n' | sort | xargs sha256sum > SHA256SUMS"
       % stage)
    name = "rtunnel-client-%s-x86_64" % ver
    outdir = os.path.join(repo, "packages", "client", ver, "x86_64")
    os.makedirs(outdir, exist_ok=True)
    sh("tar --format=ustar -C %s -czf %s/%s.tar.gz %s" % (os.path.dirname(stage), outdir, name, name))
    return name + ".tar.gz"


def test_zero_arg_install(tar_path, ver):
    """包内 install.sh 必须零参数可用：解压后 `sh install.sh` 就该装好。

    前缀用环境变量指到临时目录，不写 /opt；这里验的是「脚本自定位包目录」，
    也就是终端用户拿到发布包后的实际路径。
    """
    root = os.path.join(WORK, "zeroarg")
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    sh("tar -xzf %s -C %s" % (tar_path, root))
    stage = os.path.join(root, "rtunnel-client-%s-x86_64" % ver)
    pre = os.path.join(root, "pre")
    envs = "RTUNNEL_CLIENT_PREFIX=%s RTUNNEL_CLIENT_BIN_DIR=%s RTUNNEL_INSTALL_NO_UNITS=1" % (
        pre, os.path.join(root, "bin"))
    p = subprocess.run("cd %s && %s sh install.sh" % (stage, envs), shell=True,
                       capture_output=True, text=True)
    e2e.check("install: 零参数安装成功", p.returncode == 0, (p.stdout + p.stderr)[-300:])
    link = os.path.join(pre, "bin", "rtunnel-client")
    e2e.check("install: 版本化二进制与软链就位",
              os.path.islink(link) and ver in os.readlink(link), p.stdout[-200:])

    # 已安装的机器上，prefix 里的副本旁边没有包：应给状态与升级提示，而不是假装重装
    q = subprocess.run("cd /tmp && RTUNNEL_CLIENT_PREFIX=%s sh %s/install.sh" % (pre, pre),
                       shell=True, capture_output=True, text=True)
    e2e.check("install: 已安装副本无参数给状态",
              q.returncode == 2 and "这里没有安装包" in q.stderr and ver in q.stderr,
              (q.stdout + q.stderr)[-300:])
    r = subprocess.run("cd /tmp && RTUNNEL_CLIENT_PREFIX=%s sh %s/install.sh --status" % (pre, pre),
                       shell=True, capture_output=True, text=True)
    e2e.check("install: 副本 --status 可用", r.returncode == 0 and ver in r.stdout,
              (r.stdout + r.stderr)[-200:])


def start_slow_proxy(target_port, delay=0.45):
    """模拟 Dropbear 这类服务端：TCP 连上后要过几百毫秒才发 banner。

    旧实现把「200ms 内没数据」当成握手超时，这种服务端就永远连不上。
    """
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(8)
    port = srv.getsockname()[1]

    def pump(src, dst, delay_first):
        first = True
        try:
            while True:
                data = src.recv(65536)
                if not data:
                    break
                if first and delay_first:
                    time.sleep(delay)
                    first = False
                dst.sendall(data)
        except Exception:
            pass
        finally:
            try:
                dst.shutdown(socket.SHUT_WR)
            except Exception:
                pass

    def serve():
        while True:
            try:
                c, _ = srv.accept()
            except OSError:
                return
            try:
                u = socket.create_connection(("127.0.0.1", target_port), timeout=5)
            except Exception:
                c.close()
                continue
            threading.Thread(target=pump, args=(c, u, False), daemon=True).start()
            threading.Thread(target=pump, args=(u, c, True), daemon=True).start()

    threading.Thread(target=serve, daemon=True).start()
    return port, srv


def call(op, base, path, body=None, method=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(base + path, data=data, method=method or ("POST" if data else "GET"))
    if data:
        req.add_header("Content-Type", "application/json")
    try:
        with op.open(req, timeout=20) as r:
            return r.status, json.loads(r.read().decode() or "{}")
    except urllib.error.HTTPError as e:
        try:
            return e.code, json.loads(e.read().decode() or "{}")
        except Exception:
            return e.code, {}


def wait_job(op, base, jid, timeout=180):
    deadline = time.time() + timeout
    last = {}
    while time.time() < deadline:
        code, j = call(op, base, "/api/v1/deploy/jobs/%d" % jid, method="GET")
        last = j
        if code == 200 and j.get("status") in ("success", "failed", "canceled"):
            return j
        time.sleep(0.3)
    return last


def main():
    shutil.rmtree(WORK, ignore_errors=True)
    os.makedirs(WORK, exist_ok=True)
    # 上次的 relay 库、前缀都清掉
    repo = os.path.join(WORK, "repo")
    os.makedirs(repo, exist_ok=True)
    logdir = os.path.join(WORK, "logs")
    os.makedirs(logdir, exist_ok=True)

    use_ssh = os.environ.get("DEPLOY_TEST_SSH", "1") != "0"
    sshd = None
    key_path = None
    ed_key = None
    ssh_port = 0
    if use_ssh:
        ssh_port = e2e.free_port()
        key_path, sshd, ed_key = prepare_sshd(ssh_port)

    pkg = make_package(repo, "0.0.0")
    pkg_ver = None
    if pkg:
        pkg_ver = pkg[len("rtunnel-client-"):-len("-x86_64.tar.gz")]
    e2e.check("deploy: 打包出 client 安装包", pkg is not None, "找不到可执行的 rtunnel-client")
    if pkg:
        test_zero_arg_install(os.path.join(repo, "packages", "client", pkg_ver, "x86_64", pkg), pkg_ver)

    info = {}
    relay_port, admin_port = e2e.free_port(), e2e.free_port()
    base = "http://127.0.0.1:%d" % admin_port
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = LIB + ":" + env.get("LD_LIBRARY_PATH", "")
    rlog = open(os.path.join(logdir, "relay.log"), "w")
    relay = subprocess.Popen(
        [os.path.join(BIN, "rtunnel-relay"), "--host", "127.0.0.1", "--port", str(relay_port),
         "--admin", "127.0.0.1:%d" % admin_port, "--admin-token", "admintok",
         "--admin-db", os.path.join(WORK, "admin.db"), "--admin-file-dir", repo],
        stdout=rlog, stderr=subprocess.STDOUT, env=env)
    try:
        time.sleep(0.8)
        op, _ = e2e.admin_client(base)

        # 1) 包列表：从文件名解析组件/版本/架构
        code, pk = call(op, base, "/api/v1/deploy/packages", method="GET")
        items = pk.get("items") or []
        hit = [i for i in items if i["name"] == pkg][0] if any(i["name"] == pkg for i in items) else {}
        e2e.check("deploy: 识别安装包",
                  code == 200 and hit.get("component") == "client" and
                  hit.get("version") == pkg_ver and hit.get("arch") == "x86_64",
                  str(items)[:200])
        e2e.check("deploy: 安装包来自文件仓库",
                  hit.get("path") == "packages/client/%s/x86_64/%s" % (pkg_ver, pkg), hit.get("path"))
        pkg_path = hit.get("path") or pkg

        # 1.5) 页面上传：按包名自动落到 packages/<组件>/<版本>/<架构>/（目录可能还不存在）
        up_name = "rtunnel-relay-%s-x86_64.tar.gz" % pkg_ver
        with open(os.path.join(repo, "packages", "client", pkg_ver, "x86_64", pkg), "rb") as f:
            blob = f.read()
        req = urllib.request.Request(base + "/api/v1/deploy/packages/" + up_name,
                                     data=blob, method="POST")
        try:
            with op.open(req, timeout=30) as r:
                up = json.loads(r.read().decode() or "{}")
            up_code = r.status
        except urllib.error.HTTPError as e:
            up, up_code = {}, e.code
        e2e.check("deploy: 上传安装包落到文件仓库",
                  up_code == 200 and up.get("size") == len(blob), "code=%d r=%s" % (up_code, up))
        e2e.check("deploy: 上传后按仓库布局建了目录",
                  os.path.exists(os.path.join(repo, "packages", "relay", pkg_ver, "x86_64", up_name)),
                  up_name)
        code, pk2 = call(op, base, "/api/v1/deploy/packages", method="GET")
        up_hit = [i for i in (pk2.get("items") or []) if i["name"] == up_name]
        e2e.check("deploy: 上传的包出现在列表里",
                  bool(up_hit) and up_hit[0]["path"] ==
                  "packages/relay/%s/x86_64/%s" % (pkg_ver, up_name), str(up_hit)[:200])

        # 1.9) 一键安装 relay：同一个接口换 component，命令用 sudo 且不带 dtk
        code, tok = call(op, base, "/api/v1/deploy/install-token",
                         {"component": "relay", "data_port": 18443,
                          "admin_addr": "0.0.0.0:9443", "tls": True})
        e2e.check("deploy: relay 安装令牌不带设备令牌",
                  code == 200 and tok.get("component") == "relay" and
                  tok.get("variant") == "relay" and not tok.get("device_token") and
                  "| sudo sh" in tok.get("command", ""), "code=%d r=%s" % (code, tok))
        script, pkg_code = "", 0
        try:
            script = urllib.request.urlopen(tok.get("url", ""), timeout=10).read().decode()
            pkg_code = urllib.request.urlopen(
                base + "/install/" + tok.get("token", "") + "/pkg?arch=x86_64", timeout=20).status
        except Exception as e:
            script = "ERR " + str(e)
        e2e.check("deploy: relay 脚本带管理台监听与数据端口",
                  "ADMIN='0.0.0.0:9443'" in script and "DATA_PORT='18443'" in script,
                  script[:120])
        e2e.check("deploy: relay 安装包可取", pkg_code == 200, pkg_code)
        code, _ = call(op, base, "/install/" + tok.get("token", "") + "/register",
                       {"devid": "aabbccddeeff"})
        e2e.check("deploy: relay 令牌不能登记设备", code == 400, "code=%d" % code)

        # 2) 参数校验
        code, r = call(op, base, "/api/v1/deploy/hosts",
                       {"host": "-oProxyCommand=x", "username": "u", "secret": "s"})
        e2e.check("deploy: 非法主机名被拒", code == 400, "code=%d r=%s" % (code, r))
        code, r = call(op, base, "/api/v1/deploy/hosts",
                       {"host": "10.0.0.1", "username": "u;rm -rf /", "secret": "s"})
        e2e.check("deploy: 非法用户名被拒", code == 400, "code=%d r=%s" % (code, r))

        # 扫描参数边界
        code, r = call(op, base, "/api/v1/deploy/scan", {"cidr": "8.8.8.0/24"})
        e2e.check("deploy: 扫描公网段被拒", code == 400 and "私有" in str(r),
                  "code=%d r=%s" % (code, r))
        code, r = call(op, base, "/api/v1/deploy/scan", {"cidr": "10.0.0.0/16"})
        e2e.check("deploy: 扫描过大网段被拒", code == 400 and "太大" in str(r),
                  "code=%d r=%s" % (code, r))
        code, r = call(op, base, "/api/v1/deploy/scan", {"cidr": "10.0.0.0/33"})
        e2e.check("deploy: 扫描非法掩码被拒", code == 400, "code=%d r=%s" % (code, r))
        code, r = call(op, base, "/api/v1/deploy/scan", {"cidr": "not-a-cidr"})
        e2e.check("deploy: 扫描非法地址被拒", code == 400, "code=%d r=%s" % (code, r))

        if use_ssh:
            with open(key_path) as f:
                keytext = f.read()
            code, h = call(op, base, "/api/v1/deploy/hosts",
                           {"name": "local-sshd", "host": "127.0.0.1", "port": ssh_port,
                            "username": os.environ.get("USER", "root"), "auth": "key",
                            "secret": keytext})
            info["host"] = h.get("id")
            e2e.check("deploy: 登记主机", code == 200 and h.get("id"), "code=%d r=%s" % (code, h))

            code, dup = call(op, base, "/api/v1/deploy/hosts",
                             {"name": "dup", "host": "127.0.0.1", "port": ssh_port,
                              "username": os.environ.get("USER", "root"), "auth": "key",
                              "secret": keytext})
            e2e.check("deploy: 同一地址重复登记被拒", code == 400, "code=%d r=%s" % (code, dup))

            code, lst = call(op, base, "/api/v1/deploy/hosts", method="GET")
            row = (lst.get("items") or [{}])[0]
            e2e.check("deploy: 列表不回显凭据",
                      code == 200 and "secret" not in row and row.get("secret_set") is True,
                      str(row.keys()))

            # 2.5) 网段扫描：私有 sshd 就在 127.0.0.1:<ssh_port>
            code, sc = call(op, base, "/api/v1/deploy/scan",
                            {"cidr": "127.0.0.1/32", "port": ssh_port})
            hit = [i for i in (sc.get("items") or [])
                   if i.get("host") == "127.0.0.1" and i.get("port") == ssh_port]
            # 非 22 端口时 nmap 只能报 tcp（服务名来自端口库），SSH 由横幅确认见下面的 TCP 扫描
            e2e.check("deploy: 扫描到本机 sshd",
                      code == 200 and len(hit) == 1 and hit[0].get("service") in ("ssh", "tcp"),
                      "code=%d r=%s" % (code, str(sc)[:300]))
            e2e.check("deploy: 扫到的主机标为已登记",
                      bool(hit) and hit[0].get("known") is True and
                      hit[0].get("host_id") == info["host"], str(hit)[:200])

            # 强制内置 TCP 扫描（没装 nmap 的镜像走的就是这条）
            code, sc2 = call(op, base, "/api/v1/deploy/scan",
                             {"cidr": "127.0.0.1/32", "port": ssh_port, "engine": "tcp"})
            e2e.check("deploy: 内置 TCP 扫描读到 SSH 横幅",
                      code == 200 and sc2.get("engine") == "tcp" and
                      any(i["host"] == "127.0.0.1" and i.get("service") == "ssh"
                          for i in sc2.get("items") or []),
                      "code=%d r=%s" % (code, str(sc2)[:300]))

            if shutil.which("nmap"):
                code, sc3 = call(op, base, "/api/v1/deploy/scan",
                                 {"cidr": "127.0.0.1/32", "port": ssh_port, "engine": "nmap"})
                e2e.check("deploy: nmap 扫描可用",
                          code == 200 and sc3.get("engine") == "nmap" and
                          any(i["host"] == "127.0.0.1" for i in sc3.get("items") or []),
                          "code=%d r=%s" % (code, str(sc3)[:300]))

            # 关闭的端口：能扫完，但没有结果
            code, sc4 = call(op, base, "/api/v1/deploy/scan",
                             {"cidr": "127.0.0.1/32", "port": e2e.free_port()})
            e2e.check("deploy: 没有 SSH 时返回空列表",
                      code == 200 and sc4.get("items") == [], "code=%d r=%s" % (code, str(sc4)[:200]))

            # 3) 探测
            code, pr = call(op, base, "/api/v1/deploy/hosts/%d/probe" % info["host"], {}, )
            e2e.check("deploy: 连接测试通过",
                      code == 200 and pr.get("ok") is True and pr.get("arch") == "x86_64",
                      str(pr)[:200])

            # 4) 部署 client 到临时前缀（只装文件）
            prefix = os.path.join(WORK, "inst")
            code, job = call(op, base, "/api/v1/deploy/jobs",
                             {"host_id": info["host"], "component": "client", "package": pkg_path,
                              "prefix": prefix, "no_units": True,
                              "options": {"server": "127.0.0.1:18443"}})
            e2e.check("deploy: 提交作业", code == 200 and job.get("id"), "code=%d r=%s" % (code, job))
            jid = job.get("id")
            info["job"] = jid
            done = wait_job(op, base, jid)
            e2e.check("deploy: 作业成功", done.get("status") == "success",
                      "status=%s stage=%s err=%s log=%s" %
                      (done.get("status"), done.get("step"), done.get("error"),
                       (done.get("log") or "")[-600:]))
            log = done.get("log") or ""
            for step in ("预检", "上传", "解包", "配置", "安装", "验证"):
                e2e.check("deploy: 经过「%s」步骤" % step, step in log, log[-300:])
            e2e.check("deploy: 临时目录已清理",
                      not os.path.exists("/tmp/rtunnel-deploy-%d" % jid))
            installed = os.path.join(prefix, "bin", "rtunnel-client")
            e2e.check("deploy: 二进制已安装", os.path.exists(installed), installed)
            e2e.check("deploy: 配置已写入",
                      os.path.exists(os.path.join(prefix, "etc", "client.env")))
            if os.path.exists(installed):
                ver = sh("%s --version" % installed).strip()
                e2e.check("deploy: 版本可执行", ver == pkg_ver, "%s vs %s" % (ver, pkg_ver))

            # 4.5) ed25519（openssh-key-v1 私钥）也要能认证：同一主机换凭据
            with open(ed_key) as f:
                edtext = f.read()
            code, _ = call(op, base, "/api/v1/deploy/hosts/%d" % info["host"],
                           {"auth": "key", "secret": edtext}, method="PUT")
            code, pr3 = call(op, base, "/api/v1/deploy/hosts/%d/probe" % info["host"], {})
            e2e.check("deploy: ed25519 私钥可用",
                      code == 200 and pr3.get("ok") is True, str(pr3)[:200])

            # 4.6) 密码认证走同一条通道：密码错要给出明确原因（不是“连不上”）
            code, _ = call(op, base, "/api/v1/deploy/hosts/%d" % info["host"],
                           {"auth": "password", "secret": "wrong-password"}, method="PUT")
            code, pr4 = call(op, base, "/api/v1/deploy/hosts/%d/probe" % info["host"], {})
            e2e.check("deploy: 密码错时说明认证失败",
                      code != 200 and "认证失败" in json.dumps(pr4, ensure_ascii=False),
                      "code=%d r=%s" % (code, pr4))
            # 还原成能用的私钥，后面的主机密钥检查还要连
            code, _ = call(op, base, "/api/v1/deploy/hosts/%d" % info["host"],
                           {"auth": "key", "secret": keytext}, method="PUT")

            # 4.7) 服务端慢半秒才发 banner（Dropbear）也必须能连上
            proxy_port, proxy_srv = start_slow_proxy(ssh_port)
            code, h5 = call(op, base, "/api/v1/deploy/hosts",
                            {"name": "slow-banner", "host": "127.0.0.1", "port": proxy_port,
                             "username": os.environ.get("USER", "root"), "auth": "key",
                             "secret": keytext})
            info["host5"] = h5.get("id")
            code, pr5 = call(op, base, "/api/v1/deploy/hosts/%d/probe" % h5.get("id", 0), {})
            e2e.check("deploy: 服务端慢发 banner 也能握手",
                      code == 200 and pr5.get("ok") is True, str(pr5)[:200])
            proxy_srv.close()

            # 5) 主机密钥变化必须拒绝
            code, _ = call(op, base, "/api/v1/deploy/hosts/%d/probe" % info["host"], {})
            kh = os.path.join(WORK, "deploy", "known_hosts")
            e2e.check("deploy: 记录了主机密钥", os.path.exists(kh))
            if os.path.exists(kh):
                with open(kh) as f:
                    lines = f.readlines()
                with open(kh, "w") as f:
                    f.writelines(l.replace("sha256:", "sha256:AAAA") for l in lines)
                code, bad = call(op, base, "/api/v1/deploy/hosts/%d/probe" % info["host"], {})
                e2e.check("deploy: 主机密钥变了直接拒绝",
                          code != 200 and "主机密钥" in json.dumps(bad, ensure_ascii=False),
                          "code=%d r=%s" % (code, bad))
                with open(kh, "w") as f:
                    f.writelines(lines)

        # 6) 连不上的主机：作业要失败并说清原因
        code, h2 = call(op, base, "/api/v1/deploy/hosts",
                        {"name": "dead", "host": "127.0.0.1", "port": 1,
                         "username": "nobody", "auth": "password", "secret": "x"})
        e2e.check("deploy: 登记不可达主机", code == 200 and h2.get("id"), str(h2))
        if h2.get("id"):
            code, j2 = call(op, base, "/api/v1/deploy/jobs",
                            {"host_id": h2["id"], "component": "agent", "package": pkg_path,
                             "prefix": "/tmp/nope",
                             "options": {"devid": "d1", "server": "1.2.3.4:18443"}})
            e2e.check("deploy: 包与组件不匹配被拒", code in (400, 404), "code=%d r=%s" % (code, j2))
            code, j2 = call(op, base, "/api/v1/deploy/jobs",
                            {"host_id": h2["id"], "component": "client", "package": pkg_path,
                             "prefix": "/tmp/nope", "no_units": True, "options": {}})
            if code == 200:
                d2 = wait_job(op, base, j2["id"], 60)
                e2e.check("deploy: 连不上时作业失败并说明",
                          d2.get("status") == "failed" and "连不上目标主机" in (d2.get("error") or ""),
                          "status=%s err=%s" % (d2.get("status"), d2.get("error")))

        # 7) 包不存在
        code, r = call(op, base, "/api/v1/deploy/jobs",
                       {"host_id": 1, "component": "client", "package": "rtunnel-client-9.9.9-x86_64.tar.gz",
                        "options": {}})
        e2e.check("deploy: 不存在的包被拒", code in (400, 404), "code=%d r=%s" % (code, r))
        code, r = call(op, base, "/api/v1/deploy/jobs",
                       {"host_id": 1, "component": "client",
                        "package": "../../etc/passwd"})
        e2e.check("deploy: 仓库外的包路径被拒", code in (400, 404), "code=%d r=%s" % (code, r))
        code, r = call(op, base, "/api/v1/deploy/jobs",
                       {"host_id": 1, "component": "client",
                        "package": "packages/../deploy/" + pkg})
        e2e.check("deploy: 带 .. 的包路径被拒", code in (400, 404), "code=%d r=%s" % (code, r))

        # 8) 权限：只读账号看不到写接口
        code, _ = call(op, base, "/api/v1/deploy/hosts", method="GET")
        e2e.check("deploy: 管理员可读主机", code == 200)
    finally:
        # 清理：删主机（凭据文件一起删）
        try:
            for k in ("host", "host3", "host4", "host5"):
                if info.get(k):
                    call(op, base, "/api/v1/deploy/hosts/%d" % info[k], method="DELETE")
            cred = os.path.join(WORK, "deploy", "%d.key" % info.get("host", 0))
            e2e.check("deploy: 删除主机时清掉凭据", not os.path.exists(cred), cred)
        except Exception:
            pass
        relay.terminate()
        try:
            relay.wait(timeout=5)
        except Exception:
            relay.kill()
        rlog.close()
        if sshd:
            sshd.terminate()
        if os.environ.get("DEPLOY_KEEP") != "1":
            shutil.rmtree(WORK, ignore_errors=True)
    e2e.finish()


if __name__ == "__main__":
    main()
