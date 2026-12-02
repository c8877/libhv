// 文件仓库与存储：上传分片收尾、过期分片清理、目录扫描（storage）。
#include "agent_app.hpp"
#include "agent_util.hpp"
#include "common/gzip_util.hpp"
#include "common/stream_util.hpp"
#include "common/sha256.hpp"
#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/logging.hpp"
#include "common/shell_spawn.hpp"
#include "fs_session.hpp"
#include "net_service.hpp"
#include "proc_service.hpp"
#include "storage_service.hpp"
#include "exec_service.hpp"
#include "../common/net_scan.hpp"
#include "../common/nmap_run.hpp"
#include "../common/device_fp.hpp"
#include "../common/token_util.hpp"
#include "ota_pkg.hpp"
#include "ota_internal.hpp"
#ifdef RTUNNEL_AGENT_WEB
#include "agent_web.hpp"
#endif
#include "agent_post.hpp"

#include <stdio.h>
#include <sys/utsname.h>
#include <sys/statvfs.h>
#include <sys/stat.h>
#include <errno.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/sysinfo.h>
#include <sys/reboot.h>
#include <shadow.h>
#include <crypt.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <string.h>
#include <unistd.h>
#include <fstream>
#include <chrono>
#include <pthread.h>
#include <set>
#include <sstream>
#include <thread>
#include <vector>
#if defined(WITH_OPENSSL)
#include "openssl/evp.h"
#include "openssl/x509.h"
#include "openssl/pem.h"
#include "openssl/bio.h"
#endif

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <pty.h>


struct FileRx {
    FILE* fp = nullptr;
    uint64_t expect = 0;
    uint64_t written = 0;
    std::string name;
    std::string dest;
};

static std::map<uint32_t, FileRx> g_file_rx;

// 递归建目录（等价 mkdir -p），不经过 shell
static bool mkdirP(const std::string& path) {
    std::string cur;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i != path.size() && path[i] != '/') continue;
        if (i == 0) continue;
        cur.assign(path, 0, i);
        if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
    }
    return true;
}

std::string AgentApp::sha256File(const std::string& path) {
    return rtutil::sha256File(path);
}

void AgentApp::handleFileFrame(const rtnp::Frame* f) {
    auto sendAck = [&](bool ok, uint64_t received, const std::string& err) {
        nlohmann::json j;
        j["ok"] = ok;
        j["received"] = received;
        if (!err.empty()) j["error"] = err;
        std::string s = j.dump();
        rtnp::Writer w;
        w.str(s.c_str());
        rtnp::send(io, rtnp::FILE_ACK, f->sid, w.data, (uint16_t)w.len);
    };
    if (f->type == rtnp::FILE_BEGIN) {
        rtnp::Reader r(f->payload, f->len);
        char dir[256] = {0};
        r.str(dir, sizeof(dir));
        char name[256] = {0};
        r.str(name, sizeof(name));
        uint64_t size = r.u64();
        char sha[80] = {0};
        r.str(sha, sizeof(sha));
        bool bad_dir = false;
        for (const char* p = dir; *p; ++p) {
            if (!(isalnum((unsigned char)*p) || *p == '/' || *p == '.' || *p == '_' || *p == '-')) {
                bad_dir = true;
                break;
            }
        }
        if (strstr(dir, "..") || dir[0] == '/') bad_dir = true;
        if (r.err || name[0] == '\0' || strstr(name, "..") || strchr(name, '/') || size == 0 || bad_dir) {
            sendAck(false, 0, "bad begin");
            return;
        }
        std::string target = file_dir;
        if (dir[0]) target += "/" + std::string(dir);
        if (!target.empty() && !mkdirP(target)) {
            sendAck(false, 0, "mkdir failed");
            return;
        }
        std::string dest = target + "/" + name;
        std::string part = dest + ".part";
        uint64_t have = 0;
        struct stat st {};
        if (stat(part.c_str(), &st) == 0 && st.st_size > 0 && (uint64_t)st.st_size <= size) {
            have = (uint64_t)st.st_size;
        }
        FILE* fp = fopen(part.c_str(), have ? "ab" : "wb");
        if (!fp) {
            sendAck(false, 0, "open failed");
            return;
        }
        FileRx rx;
        rx.fp = fp;
        rx.expect = size;
        rx.written = have;
        rx.name = name;
        rx.dest = dest;
        g_file_rx[f->sid] = rx;
        if (have) logf_("[agent] resume %s at %llu", name, (unsigned long long)have);
        sendAck(true, have, "");
        return;
    }
    auto it = g_file_rx.find(f->sid);
    if (it == g_file_rx.end()) {
        sendAck(false, 0, "no transfer");
        return;
    }
    FileRx& rx = it->second;
    if (f->type == rtnp::FILE_DATA) {
        if (f->len > 0 && fwrite(f->payload, 1, f->len, rx.fp) != f->len) {
            sendAck(false, rx.written, "write failed");
            return;
        }
        rx.written += f->len;
        sendAck(true, rx.written, "");
        return;
    }
    // FILE_END
    fflush(rx.fp);
    fsync(fileno(rx.fp));
    fclose(rx.fp);
    rx.fp = nullptr;
    std::string part = rx.dest + ".part";
    std::string want = sha256File(part);
    rtnp::Reader r(f->payload, f->len);
    char expect[80] = {0};
    r.str(expect, sizeof(expect));
    if (want.empty() || strcmp(want.c_str(), expect) != 0) {
        unlink(part.c_str());
        g_file_rx.erase(it);
        sendAck(false, rx.written, "sha256 mismatch");
        return;
    }
    if (rename(part.c_str(), rx.dest.c_str()) != 0) {
        unlink(part.c_str());
        g_file_rx.erase(it);
        sendAck(false, rx.written, "rename failed");
        return;
    }
    logf_("[agent] file received: %s (%llu bytes)", rx.dest.c_str(), (unsigned long long)rx.written);
    g_file_rx.erase(it);
    sendAck(true, rx.written, "");
}

void AgentApp::cleanupParts(const std::string& dir, time_t cutoff) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        std::string p = dir + "/" + e->d_name;
        struct stat st {};
        if (stat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            cleanupParts(p, cutoff);
        }
        else if (st.st_mtime < cutoff) {
            size_t n = strlen(e->d_name);
            if (n > 5 && strcmp(e->d_name + n - 5, ".part") == 0) unlink(p.c_str());
        }
    }
    closedir(d);
}


bool AgentApp::storageSubmit(std::function<void()> fn) {
    return workerSubmit(std::move(fn), false);
}

#ifdef RTUNNEL_AGENT_WEB
std::string AgentApp::storageSync(const std::function<std::string()>& fn) {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    std::string out;
    if (!storageSubmit([&]() {
            std::string r = fn();
            {
                std::lock_guard<std::mutex> lk(m);
                out.swap(r);
                done = true;
            }
            cv.notify_one();
        })) {
        return std::string();
    }
    std::unique_lock<std::mutex> lk(m);
    cv.wait(lk, [&]() { return done || worker_stop_.load(); });
    return out;
}
#endif

// 扫描一个挂载点，返回 rtstorage 的 JSON。relay 的 STORAGE_REQ 与本地页共用。
// 目录统计：只返回「当前快照」，没扫完也立即回（state=running），
// 真正的遍历在 storage_jobs 的后台线程里继续；本地页与 relay 的 STORAGE_REQ 共用。
std::string AgentApp::storageTreeJson(const nlohmann::json& req) {
    using nlohmann::json;
    std::string mount = req.value("mount", std::string("/"));
    std::string path = req.value("path", std::string());
    // depth 是相对 path 的回传层级：1 = 只回直接子项
    int depth = req.value("depth", 1);
    if (depth < 0) depth = 0;
    if (depth > 64) depth = 64;
    bool force = req.value("force", false);
    bool push_now = req.value("ensure", false);

    rtstorage::Jobs::Snapshot snap;
    std::string err;
    if (!storage_jobs_.acquire(mount, path, depth, force, push_now, snap, err)) {
        json j;
        j["ok"] = false;
        j["error"] = err;
        j["mount"] = mount;
        j["path"] = path;
        j["nodes"] = json::array();
        return j.dump();
    }
    if (snap.has) return snap.body;

    // 还没扫出第一份快照：先给分区容量，前端据此显示「扫描中」而不是空白
    json j;
    j["ok"] = true;
    j["state"] = snap.state;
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

void AgentApp::handleStorageReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint32_t sid = f->sid;
    json rj = json::object();
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        std::string req = r.strBytes();
        auto j = json::parse(req, nullptr, false);
        if (!j.is_discarded() && j.is_object()) rj = j;
    }
    // ensure：新 relay 只是让后台任务跑起来，不回任何帧；进度与最终结果都靠
    // STORAGE_SNAP 推送 + relay 侧缓存。老 relay 不带这个字段，仍等到扫完再回整棵树。
    const bool ensure = rj.value("ensure", false);
    if (ensure) {
        // acquire 只在第一次请求时读盘/入队，之后就是刷新 last_req_ms 让任务别被取消
        if (!storageSubmit([this, rj]() { storageTreeJson(rj); })) {
            // 队列满：丢这一次也没关系，页面 2s 后会再催
        }
        return;
    }
    if (!storageSubmit([this, sid, rj]() {
            std::string body = storageTreeJson(rj);
            {
                // 老 relay 只认「一次请求一棵树」：在这里等扫描结束，最多 22s。
                // 超过就回当前快照（带 state=running），比原来 20s 强行截断更完整。
                for (int i = 0; i < 44 && !worker_stop_.load(); ++i) {
                    json cur = json::parse(body, nullptr, false);
                    if (cur.is_discarded() || !cur.value("ok", false)) break;
                    std::string st = cur.value("state", std::string("done"));
                    if (st != "running" && st != "queued" && st != "starting") break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    body = storageTreeJson(rj);
                }
            }
            json meta;
            json info = json::parse(body, nullptr, false);
            if (info.is_discarded() || !info.value("ok", false)) {
                meta["ok"] = false;
                meta["mount"] = rj.value("mount", std::string("/"));
                meta["path"] = rj.value("path", std::string());
                meta["error"] = info.is_discarded() ? std::string("bad scan result")
                                                    : info.value("error", std::string("scan failed"));
            }
            else {
                meta["ok"] = true;
                meta["mount"] = info.value("mount", rj.value("mount", std::string("/")));
                meta["path"] = info.value("path", rj.value("path", std::string()));
                meta["state"] = info.value("state", std::string("done"));
            }
            ChunkPost* p = new ChunkPost;
            memset(&p->ev, 0, sizeof p->ev);
            p->ev.cb = chunkPostCb;
            p->ev.userdata = p;
            p->app = this;
            p->sid = sid;
            p->info_type = rtnp::STORAGE_INFO;
            p->data_type = rtnp::STORAGE_DATA;
            p->end_type = rtnp::STORAGE_END;
            p->ok = meta.value("ok", false);
            if (p->ok) {
                // 整份响应（元信息 + nodes）压成 gzip 上传，relay 直接原样透传给浏览器。
                // 首字节标记：'\1' 压缩、'\0' 明文，和 metrics 帧保持一致。
                std::string plain = info.dump();
                std::string gz;
                if (gzipCompress(plain, gz, 6)) {
                    p->body.assign(1, '\1');
                    p->body += gz;
                    meta["gz"] = 1;
                }
                else {
                    p->body.assign(1, '\0');
                    p->body += plain;
                    meta["gz"] = 0;
                }
            }
            p->meta = meta.dump();
            json end;
            end["ok"] = p->ok;
            end["size"] = (long long)p->body.size();
            if (!p->ok) end["error"] = meta["error"];
            p->end = end.dump();
            hloop_post_event(loop, &p->ev);
        })) {
        json e;
        e["ok"] = false;
        e["error"] = "busy";
        e["mount"] = rj.value("mount", std::string("/"));
        e["path"] = rj.value("path", std::string());
        sendJsonFrame(io, rtnp::STORAGE_INFO, sid, e);
        sendJsonFrame(io, rtnp::STORAGE_END, sid, e);
    }
}

// 定时把有新内容的快照推给 relay：大分区扫描期间每 3 秒一次，扫完补推一次。
// 这样页面读的是 relay 缓存，设备再慢也不占着请求；关掉页面后 relay 仍留着结果。
void AgentApp::storagePushTick() {
    if (!io) return;
    std::string key, body;
    uint32_t gen = 0;
    bool done = false;
    if (!storage_jobs_.takePush(key, gen, done, body)) return;
    // payload: u32 gen + u16 part + u16 total + u8 flags + str key + bytes chunk
    const size_t kChunk = 24 * 1024;
    size_t total = (body.size() + kChunk - 1) / kChunk;
    if (total == 0) total = 1;
    if (total > 65535) return;
    for (size_t i = 0; i < total; ++i) {
        size_t off = i * kChunk;
        size_t n = std::min(kChunk, body.size() - off);
        rtnp::Writer w;
        w.u32(gen);
        w.u16((uint16_t)i);
        w.u16((uint16_t)total);
        w.u8((uint8_t)((body.size() > 0 && body[0] == '\1' ? 0x01 : 0x00) | (done ? 0x02 : 0x00)));
        w.str(key.c_str());
        w.strn(body.data() + off, n);
        rtnp::send(io, rtnp::STORAGE_SNAP, 0, w.data, (uint16_t)w.len);
    }
}
