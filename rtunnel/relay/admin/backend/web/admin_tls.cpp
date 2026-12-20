// 管理台 HTTPS 自签证书：生成 / 复用 / 续期。
#include "web/admin_tls.hpp"

#include "common/logging.hpp"
#include "common/fs_util.hpp"
#include "hssl.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#if defined(WITH_OPENSSL)
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>

#include <vector>

static std::string sslErr() {
    unsigned long e = ERR_get_error();
    char buf[256] = {0};
    if (e) ERR_error_string_n(e, buf, sizeof(buf));
    return buf[0] ? buf : "unknown openssl error";
}


static bool writeFile0600(const std::string& path, const std::string& data, std::string& err) {
    std::string tmp = path + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) { err = "open " + tmp + ": " + strerror(errno); return false; }
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = write(fd, data.data() + off, data.size() - off);
        if (n <= 0) {
            err = "write " + tmp + ": " + strerror(errno);
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        off += (size_t)n;
    }
    close(fd);
    chmod(tmp.c_str(), 0600);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        err = "rename " + tmp + ": " + strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

// 证书还在有效期且剩余天数 >= renew_days
static bool certStillGood(const std::string& path, int renew_days) {
    FILE* fp = fopen(path.c_str(), "r");
    if (!fp) return false;
    X509* x = PEM_read_X509(fp, NULL, NULL, NULL);
    fclose(fp);
    if (!x) return false;
    int pday = 0, psec = 0;
    bool ok = ASN1_TIME_diff(&pday, &psec, NULL, X509_getm_notAfter(x)) == 1 && pday >= renew_days;
    X509_free(x);
    return ok;
}

static std::string toPem(X509* x, EVP_PKEY* key, std::string& certPem, std::string& keyPem) {
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return sslErr();
    PEM_write_bio_X509(bio, x);
    char* p = NULL;
    long n = BIO_get_mem_data(bio, &p);
    certPem.assign(p ? p : "", n > 0 ? (size_t)n : 0);
    BIO_free(bio);

    bio = BIO_new(BIO_s_mem());
    if (!bio) return sslErr();
    PEM_write_bio_PrivateKey(bio, key, NULL, NULL, 0, NULL, NULL);
    p = NULL;
    n = BIO_get_mem_data(bio, &p);
    keyPem.assign(p ? p : "", n > 0 ? (size_t)n : 0);
    BIO_free(bio);
    return "";
}

static bool isIpLiteral(const std::string& host, bool& v6) {
    unsigned char buf[16];
    if (inet_pton(AF_INET, host.c_str(), buf) == 1) { v6 = false; return true; }
    if (inet_pton(AF_INET6, host.c_str(), buf) == 1) { v6 = true; return true; }
    return false;
}

static void appendSan(std::string& san, const std::string& item) {
    if (!san.empty()) san += ",";
    san += item;
}

// SAN：localhost + 主机名 + 本机所有 IP + 监听地址
static std::string buildSan(const std::string& extra_host) {
    char hostname[256] = {0};
    if (gethostname(hostname, sizeof(hostname) - 1) != 0) hostname[0] = '\0';

    std::string san;
    appendSan(san, "DNS:localhost");
    if (hostname[0] && strcmp(hostname, "localhost") != 0) {
        appendSan(san, std::string("DNS:") + hostname);
    }
    // 监听地址：0.0.0.0/:: 这类通配地址没有意义，跳过
    if (!extra_host.empty() && extra_host != "0.0.0.0" && extra_host != "::") {
        bool v6 = false;
        if (isIpLiteral(extra_host, v6)) {
            appendSan(san, "IP:" + extra_host);
        } else if (extra_host != "localhost") {
            appendSan(san, "DNS:" + extra_host);
        }
    }
    appendSan(san, "IP:127.0.0.1");
    appendSan(san, "IP:::1");

    struct ifaddrs* ifa = NULL;
    if (getifaddrs(&ifa) == 0) {
        std::vector<std::string> seen;
        seen.push_back("127.0.0.1");   // 上面已加入 SAN
        seen.push_back("::1");
        for (struct ifaddrs* i = ifa; i; i = i->ifa_next) {
            if (!i->ifa_addr) continue;
            char buf[INET6_ADDRSTRLEN] = {0};
            if (i->ifa_addr->sa_family == AF_INET) {
                auto* sin = (struct sockaddr_in*)i->ifa_addr;
                if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
            } else if (i->ifa_addr->sa_family == AF_INET6) {
                auto* sin6 = (struct sockaddr_in6*)i->ifa_addr;
                if (IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr)) continue;
                if (IN6_IS_ADDR_LOOPBACK(&sin6->sin6_addr)) continue;
                if (!inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf))) continue;
            } else {
                continue;
            }
            std::string ip = buf;
            bool dup = false;
            for (auto& s : seen) {
                if (s == ip) { dup = true; break; }
            }
            if (dup) continue;
            seen.push_back(ip);
            appendSan(san, "IP:" + ip);
        }
        freeifaddrs(ifa);
    }
    return san;
}

static bool generate(const std::string& /*dir*/, const std::string& extra_host, int days,
                     std::string& cert_path, std::string& key_path, std::string& err) {
    EVP_PKEY* pkey = NULL;
    X509* x = NULL;
    bool ok = false;
    char hostname[256] = {0};

    EC_KEY* ec = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    if (!ec) { err = "EC key init failed: " + sslErr(); return false; }
    if (!EC_KEY_generate_key(ec)) { err = "EC keygen failed: " + sslErr(); EC_KEY_free(ec); return false; }
    pkey = EVP_PKEY_new();
    if (!pkey || !EVP_PKEY_assign_EC_KEY(pkey, ec)) {
        err = "EVP_PKEY init failed: " + sslErr();
        EC_KEY_free(ec);
        if (pkey) EVP_PKEY_free(pkey);
        return false;
    }
    ec = NULL;   // pkey 接管

    x = X509_new();
    if (!x) { err = "X509_new failed"; goto done; }
    X509_set_version(x, 2);
    {
        unsigned char rnd[8] = {0};
        RAND_bytes(rnd, sizeof(rnd));
        unsigned long long serial = (unsigned long long)time(NULL);
        for (size_t i = 0; i < sizeof(rnd); ++i) serial = (serial << 8) ^ rnd[i];
        serial &= 0x7fffffffffffffffULL;
        ASN1_INTEGER_set_uint64(X509_get_serialNumber(x), serial);
    }
    X509_gmtime_adj(X509_getm_notBefore(x), -300);   // 容忍时钟偏差
    X509_gmtime_adj(X509_getm_notAfter(x), (long)days * 86400);

    if (gethostname(hostname, sizeof(hostname) - 1) != 0 || !hostname[0]) {
        snprintf(hostname, sizeof(hostname), "rtunnel-admin");
    }
    X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC,
                               (const unsigned char*)hostname, -1, -1, 0);
    X509_set_issuer_name(x, X509_get_subject_name(x));   // 自签：issuer = subject
    X509_set_pubkey(x, pkey);

    {
        X509V3_CTX v3;
        X509V3_set_ctx_nodb(&v3);
        X509V3_set_ctx(&v3, x, x, NULL, NULL, 0);
        struct Ext { int nid; const char* value; };
        const Ext exts[] = {
            {NID_basic_constraints, "critical,CA:FALSE"},
            {NID_key_usage, "critical,digitalSignature,keyEncipherment"},
            {NID_ext_key_usage, "serverAuth"},
        };
        for (const auto& e : exts) {
            X509_EXTENSION* ext = X509V3_EXT_conf_nid(NULL, &v3, e.nid, e.value);
            if (!ext) continue;
            X509_add_ext(x, ext, -1);
            X509_EXTENSION_free(ext);
        }
        std::string san = buildSan(extra_host);
        X509_EXTENSION* ext = X509V3_EXT_conf_nid(NULL, &v3, NID_subject_alt_name, san.c_str());
        if (!ext) { err = "SAN ext failed: " + sslErr(); goto done; }
        X509_add_ext(x, ext, -1);
        X509_EXTENSION_free(ext);
    }

    if (!X509_sign(x, pkey, EVP_sha256())) { err = "X509_sign failed: " + sslErr(); goto done; }

    {
        std::string certPem, keyPem, werr;
        std::string pemErr = toPem(x, pkey, certPem, keyPem);
        if (!pemErr.empty()) { err = "PEM encode failed: " + pemErr; goto done; }
        if (!writeFile0600(key_path, keyPem, werr)) { err = werr; goto done; }
        if (!writeFile0600(cert_path, certPem, werr)) { err = werr; goto done; }
    }
    ok = true;

done:
    if (x) X509_free(x);
    if (pkey) EVP_PKEY_free(pkey);
    return ok;
}
#endif  // WITH_OPENSSL

bool admin_tls_supported() {
#if defined(WITH_OPENSSL)
    return HV_WITH_SSL;
#else
    return false;
#endif
}

bool admin_tls_cert_pin(const std::string& cert_path, std::string& pin, std::string& err) {
#if !defined(WITH_OPENSSL)
    (void)cert_path; (void)pin;
    err = "built without OpenSSL (WITH_OPENSSL=OFF)";
    return false;
#else
    pin.clear();
    FILE* fp = fopen(cert_path.c_str(), "r");
    if (!fp) { err = "证书不可读: " + cert_path; return false; }
    X509* x = PEM_read_X509(fp, NULL, NULL, NULL);
    fclose(fp);
    if (!x) { err = "证书解析失败: " + cert_path; return false; }
    X509_PUBKEY* pk = X509_get_X509_PUBKEY(x);
    if (!pk) { err = "证书缺少公钥"; X509_free(x); return false; }
    int len = i2d_X509_PUBKEY(pk, NULL);
    if (len <= 0) { err = "公钥编码失败"; X509_free(x); return false; }
    std::vector<unsigned char> der((size_t)len);
    unsigned char* q = der.data();
    if (i2d_X509_PUBKEY(pk, &q) != len) { err = "公钥编码失败"; X509_free(x); return false; }
    X509_free(x);
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int mdlen = 0;
    if (EVP_Digest(der.data(), der.size(), md, &mdlen, EVP_sha256(), NULL) != 1 ||
        mdlen != 32) {
        err = "公钥摘要失败";
        return false;
    }
    static const char kB64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < 32; i += 3) {
        unsigned v = (unsigned)md[i] << 16;
        if (i + 1 < 32) v |= (unsigned)md[i + 1] << 8;
        if (i + 2 < 32) v |= md[i + 2];
        out += kB64[(v >> 18) & 63];
        out += kB64[(v >> 12) & 63];
        out += (i + 1 < 32) ? kB64[(v >> 6) & 63] : '=';
        out += (i + 2 < 32) ? kB64[v & 63] : '=';
    }
    pin = "sha256//" + out;
    return true;
#endif
}

bool admin_tls_cert_info(const std::string& cert_path, AdminTlsCertInfo& out, std::string& err) {
    out = AdminTlsCertInfo{};
#if !defined(WITH_OPENSSL)
    (void)cert_path;
    err = "built without OpenSSL (WITH_OPENSSL=OFF)";
    return false;
#else
    FILE* fp = fopen(cert_path.c_str(), "r");
    if (!fp) { err = "证书不可读: " + cert_path; return false; }
    X509* x = PEM_read_X509(fp, NULL, NULL, NULL);
    fclose(fp);
    if (!x) { err = "证书解析失败: " + cert_path; return false; }
    char buf[512];
    X509_NAME_oneline(X509_get_subject_name(x), buf, sizeof buf);
    out.subject = buf;
    X509_NAME_oneline(X509_get_issuer_name(x), buf, sizeof buf);
    out.issuer = buf;
    BIO* sb = BIO_new(BIO_s_mem());
    if (sb) {
        i2a_ASN1_INTEGER(sb, X509_get_serialNumber(x));
        char* sp = nullptr;
        long sn = BIO_get_mem_data(sb, &sp);
        if (sp && sn > 0) out.serial = std::string(sp, (size_t)sn);
        BIO_free(sb);
    }
    BIO* cb = BIO_new(BIO_s_mem());
    if (cb && PEM_write_bio_X509(cb, x) == 1) {
        char* cp = nullptr;
        long cn = BIO_get_mem_data(cb, &cp);
        if (cp && cn > 0) out.pem = std::string(cp, (size_t)cn);
    }
    BIO_free(cb);
    auto toMs = [](const ASN1_TIME* t, long long& ms) -> bool {
        struct tm tm{};
        if (ASN1_TIME_to_tm(t, &tm) != 1) return false;
        time_t tt = timegm(&tm);
        ms = (long long)tt * 1000;
        return true;
    };
    toMs(X509_getm_notBefore(x), out.not_before_ms);
    toMs(X509_getm_notAfter(x), out.not_after_ms);
    int pday = 0, psec = 0;
    if (ASN1_TIME_diff(&pday, &psec, NULL, X509_getm_notAfter(x)) == 1 && pday > 0) out.days_left = pday;
    else if (out.not_after_ms > 0) {
        long long now = (long long)time(NULL) * 1000;
        long long d = (out.not_after_ms - now) / 86400000;
        out.days_left = d > 0 ? (int)d : (d == 0 ? 0 : -1);
    }
    X509_free(x);
    std::string perr;
    admin_tls_cert_pin(cert_path, out.pin, perr);
    return true;
#endif
}

bool admin_tls_ensure_selfsigned(const std::string& dir, const std::string& extra_host,
                                 int days, int renew_days,
                                 std::string& cert_path, std::string& key_path,
                                 std::string& err) {
#if !defined(WITH_OPENSSL)
    (void)dir; (void)extra_host; (void)days; (void)renew_days;
    (void)cert_path; (void)key_path;
    err = "built without OpenSSL (WITH_OPENSSL=OFF)";
    return false;
#else
    cert_path = dir + "/admin.crt";
    key_path = dir + "/admin.key";
    if (days <= 0) days = 3650;
    if (renew_days <= 0) renew_days = 30;
    if (!rtfs::mkdirs(dir, 0700, &err)) return false;
    chmod(dir.c_str(), 0700);

    bool cert_ok = certStillGood(cert_path, renew_days);
    bool key_ok = access(key_path.c_str(), R_OK) == 0;
    if (cert_ok && key_ok) {
        logf_("[admin-tls] reuse %s", cert_path.c_str());
        return true;
    }

    logf_("[admin-tls] generating self-signed cert in %s (days=%d)", dir.c_str(), days);
    if (!generate(dir, extra_host, days, cert_path, key_path, err)) return false;
    logf_("[admin-tls] generated %s (SAN: localhost/hostname/local IPs)", cert_path.c_str());
    return true;
#endif
}

bool admin_tls_cert_days_left(const std::string& cert_path, int& days) {
#if !defined(WITH_OPENSSL)
    (void)cert_path; (void)days;
    return false;
#else
    FILE* fp = fopen(cert_path.c_str(), "r");
    if (!fp) return false;
    X509* x = PEM_read_X509(fp, NULL, NULL, NULL);
    fclose(fp);
    if (!x) return false;
    int pday = 0, psec = 0;
    bool ok = ASN1_TIME_diff(&pday, &psec, NULL, X509_getm_notAfter(x)) == 1;
    X509_free(x);
    days = pday;
    return ok;
#endif
}
