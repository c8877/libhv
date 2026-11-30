// 文件推送：relay 主动把文件塞给 agent（窗口流控 + 分块），以及 tty/指标/校验类请求。
#include "relay_server.hpp"

#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/endpoint.hpp"
#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "common/token_util.hpp"
#include "relay_options.hpp"
#include "hsocket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

static const uint64_t FILE_WINDOW = 256 * 1024;
static const size_t   FILE_CHUNK  = rtnp::MAX_PAYLOAD;

static bool sendFileChunk(RelayConn* a, uint32_t tid, FilePush& p) {
    if (!p.fp || p.sent >= p.size) return false;
    size_t want = (size_t)((p.size - p.sent) > FILE_CHUNK ? FILE_CHUNK : (p.size - p.sent));
    std::vector<char> buf(want);
    size_t got = fread(buf.data(), 1, want, p.fp);
    if (got == 0) return false;
    rtnp::send(a->io, rtnp::FILE_DATA, tid, buf.data(), (uint16_t)got);
    p.sent += got;
    return true;
}

static bool pumpFile(RelayConn* a, uint32_t tid, FilePush& p) {
    while (p.sent < p.size && p.sent - p.received < FILE_WINDOW) {
        if (!sendFileChunk(a, tid, p)) return false;
    }
    return true;
}

bool RelayServer::startFilePush(const char* devid, const char* path, const char* dir,
                                const char* name, uint64_t size, const std::string& sha,
                                std::string& err, uint32_t& tid) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    FILE* fp = fopen(path, "rb");
    if (!fp) { err = "open failed"; return false; }
    tid = ++push_seq;
    FilePush p;
    p.fp = fp;
    p.size = size;
    p.devid = devid;
    p.name = name;
    p.sha = sha;
    p.phase = 0;
    pushes[tid] = p;
    rtnp::Writer w;
    w.str(dir && dir[0] ? dir : "");
    w.str(name);
    w.u64(size);
    w.str(sha.c_str());
    rtnp::send(a->io, rtnp::FILE_BEGIN, tid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::fileDirOf(const char* devid) {
    auto it = caps_file_dir.find(devid);
    return it == caps_file_dir.end() ? std::string() : it->second;
}

bool RelayServer::startTtyList(const char* devid, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    rid = ++tty_list_seq;
    rtnp::send(a->io, rtnp::TTY_LIST_REQ, rid, NULL, 0);
    return true;
}

std::string RelayServer::takeTtyListResult(uint32_t rid) {
    auto it = tty_list_results.find(rid);
    if (it == tty_list_results.end()) return std::string();
    std::string s = it->second;
    tty_list_results.erase(it);
    return s;
}

bool RelayServer::hasAgent(const char* devid) { return findAgent(devid) != NULL; }

bool RelayServer::startMetricQuery(const char* devid, const std::string& json, uint32_t& rid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    rid = ++metric_query_seq;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::METRICS_QUERY, rid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::takeMetricData(uint32_t rid) {
    auto it = metric_data_results.find(rid);
    if (it == metric_data_results.end()) return std::string();
    std::string s = it->second;
    metric_data_results.erase(it);
    return s;
}

std::string RelayServer::takeMetricStatus(const std::string& devid) {
    auto it = metric_status.find(devid);
    if (it == metric_status.end()) return std::string();
    std::string s = it->second;
    metric_status.erase(it);
    return s;
}

bool RelayServer::pushMetricCfg(const char* devid, const std::string& json) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return false;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::METRICS_CFG, 0, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::pushTtyCfg(const char* devid, const std::string& json) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return false;
    rtnp::Writer w;
    w.str(json.c_str());
    rtnp::send(a->io, rtnp::TTY_CFG_SET, 0, w.data, (uint16_t)w.len);
    return true;
}

bool RelayServer::startFileCheck(const char* devid, const char* dir, const char* name,
                                 uint32_t& cid, std::string& err) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) { err = "device offline"; return false; }
    cid = ++check_seq;
    rtnp::Writer w;
    w.str(dir && dir[0] ? dir : "");
    w.str(name);
    rtnp::send(a->io, rtnp::FILE_CHECK_REQ, cid, w.data, (uint16_t)w.len);
    return true;
}

std::string RelayServer::takeCheckResult(uint32_t cid) {
    auto it = check_results.find(cid);
    if (it == check_results.end()) return std::string();
    std::string s = it->second;
    check_results.erase(it);
    return s;
}

bool RelayServer::cancelFilePush(uint32_t tid) {
    auto it = pushes.find(tid);
    if (it == pushes.end()) return false;
    if (it->second.fp) fclose(it->second.fp);
    nlohmann::json r;
    r["ok"] = false;
    r["error"] = "canceled";
    push_results[tid] = r.dump();
    pushes.erase(it);
    return true;
}

std::string RelayServer::pushProgress(uint32_t tid) {
    nlohmann::json j;
    auto pit = pushes.find(tid);
    if (pit != pushes.end()) {
        j["found"] = true;
        j["done"] = false;
        j["sent"] = pit->second.sent;
        j["size"] = pit->second.size;
        return j.dump();
    }
    auto rit = push_results.find(tid);
    if (rit != push_results.end()) {
        auto r = nlohmann::json::parse(rit->second, nullptr, false);
        j["found"] = true;
        j["done"] = true;
        j["ok"] = r.is_discarded() ? false : r.value("ok", false);
        j["received"] = r.is_discarded() ? 0 : r.value("received", (uint64_t)0);
        j["size"] = j["received"];
        if (!r.is_discarded() && r.contains("error")) j["error"] = r["error"];
        return j.dump();
    }
    j["found"] = false;
    return j.dump();
}

void RelayServer::onFileAck(RelayConn* c, const rtnp::Frame* f) {
    auto it = pushes.find(f->sid);
    if (it == pushes.end()) return;
    FilePush& p = it->second;
    rtnp::Reader rr(f->payload, f->len);
    static char ackbuf[1024];
    rr.str(ackbuf, sizeof ackbuf);
    auto j = nlohmann::json::parse(rr.err ? std::string() : std::string(ackbuf), nullptr, false);
    auto fail = [&](const std::string& e) {
        if (p.fp) fclose(p.fp);
        nlohmann::json r;
        r["ok"] = false;
        r["error"] = e;
        push_results[f->sid] = r.dump();
        pushes.erase(it);
    };
    if (j.is_discarded() || !j.value("ok", false)) {
        fail(j.is_discarded() ? "bad ack" : j.value("error", std::string("agent error")));
        return;
    }
    uint64_t received = j.value("received", (uint64_t)0);
    if (p.phase == 0) {
        if (received > p.size) { fail("received > size"); return; }
        p.received = received;
        p.sent = received;
        if (p.fp) fseek(p.fp, (long)received, SEEK_SET);
        p.phase = 1;
        if (!pumpFile(c, f->sid, p)) fail("read failed");
        return;
    }
    if (p.phase == 1) {
        if (received > p.sent) { fail("received mismatch"); return; }
        p.received = received;
        if (p.sent >= p.size && p.received >= p.size) {
            p.phase = 2;
            rtnp::Writer w;
            w.str(p.sha.c_str());
            rtnp::send(c->io, rtnp::FILE_END, f->sid, w.data, (uint16_t)w.len);
            return;
        }
        if (!pumpFile(c, f->sid, p)) fail("read failed");
        return;
    }
    // phase 2：完成
    if (p.fp) fclose(p.fp);
    nlohmann::json r;
    r["ok"] = true;
    r["received"] = received;
    push_results[f->sid] = r.dump();
    pushes.erase(it);
}
