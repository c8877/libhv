#include "plugin_signer.hpp"

#include "common/fs_util.hpp"
#include "common/logging.hpp"
#include "common/plugin_sign.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <mutex>
#include <string>

namespace pluginsign {
namespace {

std::mutex g_mu;

std::string keyDir(const AdminConfig& cfg) {
    std::string p = cfg.db_path.empty() ? "rtunnel-admin.db" : cfg.db_path;
    size_t sl = p.find_last_of('/');
    if (sl == std::string::npos) return ".";
    if (sl == 0) return "/";
    return p.substr(0, sl);
}

std::string keyPath(const AdminConfig& cfg) {
    return keyDir(cfg) + "/plugin-signing.key";
}

std::string pubPath(const AdminConfig& cfg) {
    return keyDir(cfg) + "/plugin-signing.pub";
}

bool readAll(const std::string& path, std::string& out) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    out.clear();
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) out.append(buf, n);
    fclose(fp);
    return !out.empty();
}

bool writeAtomic(const std::string& path, const std::string& body, mode_t mode) {
    std::string tmp = path + ".tmp." + std::to_string((long)getpid());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t off = 0;
    bool ok = true;
    while (off < body.size()) {
        ssize_t n = write(fd, body.data() + off, body.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        off += (size_t)n;
    }
    if (ok && fsync(fd) != 0) ok = false;
    if (close(fd) != 0) ok = false;
    if (ok && chmod(tmp.c_str(), mode) != 0) ok = false;
    if (!ok) {
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

// 调用方持 g_mu。返回私钥 PEM（必要时生成密钥对）。
bool ensureKeys(const AdminConfig& cfg, std::string& priv_pem, std::string& pub_pem, std::string& err) {
    std::string kp = keyPath(cfg);
    std::string pp = pubPath(cfg);
    if (readAll(kp, priv_pem) && readAll(pp, pub_pem)) return true;
    std::string dir = keyDir(cfg);
    if (!rtfs::mkdirs(dir, 0755, &err)) return false;
    std::string npriv, npub;
    if (!rtutil::ed25519Generate(npriv, npub, err)) return false;
    // 先写私钥再写公钥：中途失败时下次会重新生成一对，不会出现只有公钥没私钥的半截状态。
    if (!writeAtomic(kp, npriv, 0600)) {
        err = "写入插件签名私钥失败: " + kp;
        return false;
    }
    if (!writeAtomic(pp, npub, 0644)) {
        err = "写入插件签名公钥失败: " + pp;
        unlink(kp.c_str());
        return false;
    }
    logf_("[plugin-sign] generated Ed25519 signing key: %s", pp.c_str());
    priv_pem = npriv;
    pub_pem = npub;
    return true;
}

} // namespace

std::string publicKeyPath(const AdminConfig& cfg) { return pubPath(cfg); }

bool publicKey(const AdminConfig& cfg, std::string& pub_pem, std::string& err) {
    std::lock_guard<std::mutex> lk(g_mu);
    std::string priv;
    return ensureKeys(cfg, priv, pub_pem, err);
}

bool signPackage(const AdminConfig& cfg, const std::string& data,
                 std::string& sig_hex, std::string& err) {
    std::lock_guard<std::mutex> lk(g_mu);
    std::string priv, pub;
    if (!ensureKeys(cfg, priv, pub, err)) return false;
    return rtutil::ed25519SignHex(priv, data, sig_hex, err);
}

} // namespace pluginsign
