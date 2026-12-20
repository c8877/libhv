// 证书面：台账查询 / OpenSSL 签发 / 吊销（黑名单即刻生效）
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "cpputil/json.hpp"
#include "web/admin_tls.hpp"
#include "plugins/plugin_signer.hpp"
#include "common/plugin_sign.hpp"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <atomic>

using nlohmann::json;

// 签发参数：自动模式只填身份，手动模式把 SAN/密钥/用途都放开。
struct CertIssueOpts {
    std::string cn;
    std::string primary;                 // 台账与文件名用的身份（第一个 DNS SAN）
    struct SanItem { std::string type; std::string value; };
    std::vector<SanItem> sans;
    int days = 30;
    std::string key_type = "ec";         // ec | rsa
    std::string curve = "prime256v1";    // prime256v1 | secp384r1 | secp521r1
    int key_bits = 2048;                 // rsa: 2048 | 3072 | 4096
    std::vector<std::string> key_usage;
    std::vector<std::string> eku;
};

static std::string readFileText(const std::string& path) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return std::string();
    std::string out;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) out.append(buf, n);
    fclose(fp);
    return out;
}

#if defined(WITH_OPENSSL)
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/ec.h>

static std::string bioToString(BIO* b) {
    char* p = NULL;
    long n = BIO_get_mem_data(b, &p);
    return std::string(p, n);
}

static bool loadCA(const AdminConfig& cfg, X509** ca, EVP_PKEY** caKey) {
    *ca = NULL;
    *caKey = NULL;
    FILE* fp = fopen(cfg.ca_cert.c_str(), "r");
    if (!fp) return false;
    *ca = PEM_read_X509(fp, NULL, NULL, NULL);
    fclose(fp);
    fp = fopen(cfg.ca_key.c_str(), "r");
    if (!fp) { X509_free(*ca); *ca = NULL; return false; }
    *caKey = PEM_read_PrivateKey(fp, NULL, NULL, NULL);
    fclose(fp);
    return *ca && *caKey;
}

// CSR 签名：私钥不出设备，relay 只做 CA 签名。身份取 CSR 的 SAN（缺省回退 CN），
// 签出的证书统一写入 SAN，保证能通过 relay 的 SAN==身份校验。
static bool validSan(const std::string& s);
static int signCsr(const AdminConfig& cfg, const std::string& csrPem, int days,
                   std::string& sanOut, std::string& certPem, unsigned long long& serial) {
    BIO* in = BIO_new_mem_buf(csrPem.data(), (int)csrPem.size());
    X509_REQ* req = PEM_read_bio_X509_REQ(in, NULL, NULL, NULL);
    BIO_free(in);
    if (!req) return -1;

    int rc = -1;
    X509* ca = NULL;
    EVP_PKEY* caKey = NULL;
    EVP_PKEY* pkey = NULL;
    X509* x = NULL;
    BIO* out = NULL;
    STACK_OF(X509_EXTENSION)* exts = NULL;

    do {
        if (X509_REQ_verify(req, X509_REQ_get_pubkey(req)) != 1) break;   // CSR 自签名校验

        exts = X509_REQ_get_extensions(req);
        if (exts) {
            for (int i = 0; i < sk_X509_EXTENSION_num(exts); ++i) {
                X509_EXTENSION* e = sk_X509_EXTENSION_value(exts, i);
                if (OBJ_obj2nid(X509_EXTENSION_get_object(e)) != NID_subject_alt_name) continue;
                BIO* b = BIO_new(BIO_s_mem());
                X509V3_EXT_print(b, e, 0, 0);
                char* p = NULL;
                long n = BIO_get_mem_data(b, &p);
                std::string s(p, n);
                size_t pos = s.find("DNS:");
                if (pos != std::string::npos) {
                    sanOut = s.substr(pos + 4);
                    size_t end = sanOut.find_first_of(", \n");
                    if (end != std::string::npos) sanOut = sanOut.substr(0, end);
                }
                BIO_free(b);
                break;
            }
        }
        if (sanOut.empty()) {
            // 回退：用 subject CN 作为身份
            X509_NAME* subj = X509_REQ_get_subject_name(req);
            int idx = X509_NAME_get_index_by_NID(subj, NID_commonName, -1);
            if (idx >= 0) {
                ASN1_STRING* cn = X509_NAME_ENTRY_get_data(X509_NAME_get_entry(subj, idx));
                sanOut.assign((const char*)ASN1_STRING_get0_data(cn), ASN1_STRING_length(cn));
            }
        }
        if (!validSan(sanOut)) break;

        pkey = X509_REQ_get_pubkey(req);
        if (!pkey) break;
        if (!loadCA(cfg, &ca, &caKey)) break;

        x = X509_new();
        if (!x) break;
        X509_set_version(x, 2);
        serial = (unsigned long long)time(NULL);
        ASN1_INTEGER_set_uint64(X509_get_serialNumber(x), serial);
        X509_gmtime_adj(X509_get_notBefore(x), 0);
        X509_gmtime_adj(X509_get_notAfter(x), (long)days * 86400);
        X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC,
                                   (const unsigned char*)sanOut.c_str(), -1, -1, 0);
        X509_set_issuer_name(x, X509_get_subject_name(ca));
        {
            X509V3_CTX v3ctx;
            X509V3_set_ctx_nodb(&v3ctx);
            X509V3_set_ctx(&v3ctx, ca, x, NULL, NULL, 0);
            std::string sanExt = "DNS:" + sanOut;
            X509_EXTENSION* ext = X509V3_EXT_conf_nid(NULL, &v3ctx, NID_subject_alt_name, sanExt.c_str());
            if (ext) {
                X509_add_ext(x, ext, -1);
                X509_EXTENSION_free(ext);
            }
        }
        X509_set_pubkey(x, pkey);
        if (!X509_sign(x, caKey, EVP_sha256())) break;

        out = BIO_new(BIO_s_mem());
        PEM_write_bio_X509(out, x);
        certPem = bioToString(out);
        rc = 0;
    } while (0);

    if (out) BIO_free(out);
    if (x) X509_free(x);
    if (pkey) EVP_PKEY_free(pkey);
    if (ca) X509_free(ca);
    if (caKey) EVP_PKEY_free(caKey);
    if (exts) sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);
    X509_REQ_free(req);
    return rc;
}

static int curveNidOf(const std::string& name) {
    if (name == "secp384r1") return NID_secp384r1;
    if (name == "secp521r1") return NID_secp521r1;
    return NID_X9_62_prime256v1;
}

static bool genPkey(const CertIssueOpts& o, EVP_PKEY** pkey) {
    EVP_PKEY_CTX* kctx = NULL;
    bool ec = o.key_type != "rsa";
    kctx = EVP_PKEY_CTX_new_id(ec ? EVP_PKEY_EC : EVP_PKEY_RSA, NULL);
    if (!kctx) return false;
    bool ok = EVP_PKEY_keygen_init(kctx) > 0;
    if (ok && ec) ok = EVP_PKEY_CTX_set_ec_paramgen_curve_nid(kctx, curveNidOf(o.curve)) > 0;
    if (ok && !ec) ok = EVP_PKEY_CTX_set_rsa_keygen_bits(kctx, o.key_bits) > 0;
    if (ok) ok = EVP_PKEY_keygen(kctx, pkey) > 0;
    EVP_PKEY_CTX_free(kctx);
    return ok;
}

static void addExt(X509* x, X509* ca, int nid, const std::string& value) {
    X509V3_CTX v3ctx;
    X509V3_set_ctx_nodb(&v3ctx);
    X509V3_set_ctx(&v3ctx, ca, x, NULL, NULL, 0);
    X509_EXTENSION* ext = X509V3_EXT_conf_nid(NULL, &v3ctx, nid, const_cast<char*>(value.c_str()));
    if (ext) {
        X509_add_ext(x, ext, -1);
        X509_EXTENSION_free(ext);
    }
}

static unsigned long long nextSerial() {
    static std::atomic<unsigned long long> last{0};
    unsigned long long v = last.load(std::memory_order_relaxed);
    unsigned long long want = (unsigned long long)time(NULL) * 1000;
    for (;;) {
        if (want <= v) want = v + 1;
        if (last.compare_exchange_weak(v, want)) return want;
    }
}

static std::string joinList(const std::vector<std::string>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += ",";
        out += v[i];
    }
    return out;
}

static int issueCert(const AdminConfig& cfg, const CertIssueOpts& o,
                     std::string& certPem, std::string& keyPem,
                     unsigned long long& serial) {
    int rc = -1;
    X509* ca = NULL;
    EVP_PKEY* caKey = NULL;
    X509* x = NULL;
    EVP_PKEY* pkey = NULL;
    BIO* bio = NULL;
    std::string sanExt;

    if (!loadCA(cfg, &ca, &caKey)) goto done;
    if (!genPkey(o, &pkey)) goto done;

    x = X509_new();
    if (!x) goto done;
    X509_set_version(x, 2);
    serial = nextSerial();
    ASN1_INTEGER_set_uint64(X509_get_serialNumber(x), serial);
    X509_gmtime_adj(X509_get_notBefore(x), 0);
    X509_gmtime_adj(X509_get_notAfter(x), (long)o.days * 86400);
    X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC,
                               (const unsigned char*)o.cn.c_str(), -1, -1, 0);
    X509_set_issuer_name(x, X509_get_subject_name(ca));

    for (size_t i = 0; i < o.sans.size(); ++i) {
        if (i) sanExt += ",";
        sanExt += (o.sans[i].type == "ip" ? "IP:" : "DNS:") + o.sans[i].value;
    }
    if (!sanExt.empty()) addExt(x, ca, NID_subject_alt_name, sanExt);
    addExt(x, ca, NID_basic_constraints, "critical,CA:FALSE");
    if (!o.key_usage.empty()) addExt(x, ca, NID_key_usage, joinList(o.key_usage));
    if (!o.eku.empty()) addExt(x, ca, NID_ext_key_usage, joinList(o.eku));
    addExt(x, ca, NID_subject_key_identifier, "hash");
    addExt(x, ca, NID_authority_key_identifier, "keyid:always");

    X509_set_pubkey(x, pkey);
    if (!X509_sign(x, caKey, EVP_sha256())) goto done;

    bio = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(bio, x);
    certPem = bioToString(bio);
    BIO_free(bio);
    bio = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(bio, pkey, NULL, NULL, 0, NULL, NULL);
    keyPem = bioToString(bio);
    rc = 0;

done:
    if (bio) BIO_free(bio);
    if (pkey) EVP_PKEY_free(pkey);
    if (x) X509_free(x);
    if (ca) X509_free(ca);
    if (caKey) EVP_PKEY_free(caKey);
    return rc;
}
#endif

// devid 命名规则（同 A 侧）：字母开头，[A-Za-z0-9._-]{0,63}
static bool validSan(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    if (!isalpha((unsigned char)s[0])) return false;
    for (char c : s) {
        if (!isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

// SAN 取值：DNS 允许通配符，IP 必须是合法地址；两者都不允许逗号/空白，
// 否则拼接扩展时会变成额外的 SAN 条目。
static bool validDnsSan(const std::string& s) {
    if (s.empty() || s.size() > 253) return false;
    for (unsigned char c : s) {
        if (!isalnum(c) && c != '.' && c != '-' && c != '_' && c != '*') return false;
    }
    return true;
}

static bool validIpSan(const std::string& s) {
    unsigned char buf[16];
    return inet_pton(AF_INET, s.c_str(), buf) == 1 ||
           inet_pton(AF_INET6, s.c_str(), buf) == 1;
}

static bool oneOf(const std::string& v, std::initializer_list<const char*> allowed) {
    for (const char* a : allowed) if (v == a) return true;
    return false;
}


// 台账快照：/certs 与 AI 工具共用同一份，避免两处各读一遍 index.txt
// 证书台账 → JSON。管理面其它模块（AI 工具）也用它，所以放在头文件里声明。
std::string certsJson(const AdminDeps& d) {
    return callRelayVia(d, [d]() {
        json arr = json::array();
        uint64_t now = d.relay->nowMs();
        FILE* fp = fopen((d.relay->certDir() + "/index.txt").c_str(), "r");
        if (fp) {
            char line[512];
            while (fgets(line, sizeof(line), fp)) {
                char san[128] = {0}, role[32] = {0};
                unsigned long long serial = 0, issue = 0, expire = 0;
                if (sscanf(line, "%127[^|]|%31[^|]|%llu|%llu|%llu", san, role, &serial, &issue,
                           &expire) != 5)
                    continue;
                json j;
                j["san"] = san;
                j["role"] = role;
                j["serial"] = serial;
                j["issue_ms"] = issue;
                j["expire_ms"] = expire;
                if (d.relay->isRevoked(san)) j["status"] = "revoked";
                else if (expire && expire < now) j["status"] = "expired";
                else if (expire && expire < now + 30ULL * 86400 * 1000) j["status"] = "expiring";
                else j["status"] = "valid";
                arr.push_back(j);
            }
            fclose(fp);
        }
        return arr.dump();
    });
}

static void handleCerts(const AdminDeps& d, const HttpContextPtr& ctx) {
    ctx->send(certsJson(d));
}

static void handleCertIssue(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    json req = reqBodyObj(ctx);
    CertIssueOpts o;
    std::string certRole = req.value("role", "device");
    o.days = req.value("days", 30);
    o.cn = req.value("cn", "");
    o.key_type = req.value("key_type", "ec");
    o.curve = req.value("curve", "prime256v1");
    o.key_bits = req.value("key_bits", 2048);

    if (certRole != "device" && certRole != "user" && certRole != "server") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "role must be device/user/server");
        return;
    }
    if (o.days < 1 || o.days > 3650) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "days must be 1..3650");
        return;
    }
    if (o.key_type != "ec" && o.key_type != "rsa") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "key_type must be ec/rsa");
        return;
    }
    if (o.key_type == "ec" &&
        !oneOf(o.curve, {"prime256v1", "secp384r1", "secp521r1"})) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "curve must be prime256v1/secp384r1/secp521r1");
        return;
    }
    if (o.key_type == "rsa" && o.key_bits != 2048 && o.key_bits != 3072 && o.key_bits != 4096) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "key_bits must be 2048/3072/4096");
        return;
    }

    // sans 优先；老调用只传 san 时按一个 DNS 条目处理
    auto it = req.find("sans");
    if (it != req.end() && it->is_array()) {
        for (const auto& v : *it) {
            if (!v.is_object()) {
                apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad sans item");
                return;
            }
            std::string type = v.value("type", "dns");
            std::string val = v.value("value", "");
            if (type == "dns" && validDnsSan(val)) {
                o.sans.push_back({"dns", val});
            } else if (type == "ip" && validIpSan(val)) {
                o.sans.push_back({"ip", val});
            } else {
                apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad san type/value: " + type + " " + val);
                return;
            }
        }
    } else {
        std::string san = req.value("san", "");
        if (!san.empty()) o.sans.push_back({"dns", san});
    }
    if (o.sans.empty() || o.sans.size() > 16) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "need 1..16 SAN entries");
        return;
    }
    // 台账/文件名用第一个 DNS SAN；只有 IP SAN 时退回 CN
    for (const auto& s : o.sans) {
        if (s.type == "dns") { o.primary = s.value; break; }
    }
    if (o.primary.empty()) o.primary = o.cn;
    if (!validSan(o.primary)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "identity (first DNS SAN or CN) must match [A-Za-z][A-Za-z0-9._-]{0,63}");
        return;
    }
    if (o.cn.empty()) o.cn = o.primary;
    if (o.cn.size() > 64) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "cn too long");
        return;
    }

    // 用途：不传时按角色给默认值
    auto readList = [&req](const char* key) {
        std::vector<std::string> out;
        auto it = req.find(key);
        if (it != req.end() && it->is_array()) {
            for (const auto& v : *it) if (v.is_string()) out.push_back(v.get<std::string>());
        }
        return out;
    };
    o.key_usage = readList("key_usage");
    o.eku = readList("ext_key_usage");
    for (const auto& u : o.key_usage) {
        if (!oneOf(u, {"digitalSignature", "nonRepudiation", "keyEncipherment",
                       "dataEncipherment", "keyAgreement"})) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad key_usage: " + u);
            return;
        }
    }
    for (const auto& u : o.eku) {
        if (!oneOf(u, {"serverAuth", "clientAuth", "codeSigning", "emailProtection"})) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad ext_key_usage: " + u);
            return;
        }
    }
    if (o.key_usage.empty()) {
        o.key_usage = (certRole == "server")
                          ? std::vector<std::string>{"digitalSignature", "keyEncipherment"}
                          : std::vector<std::string>{"digitalSignature"};
    }
    if (o.eku.empty()) o.eku = {certRole == "server" ? "serverAuth" : "clientAuth"};

    const AdminConfig& cfg = *d.cfg;
    if (cfg.ca_cert.empty() || cfg.ca_key.empty() || cfg.cert_dir.empty()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "ca/cert-dir not configured");
        return;
    }

#if defined(WITH_OPENSSL)
    std::string certPem, keyPem;
    unsigned long long serial = 0;
    if (issueCert(cfg, o, certPem, keyPem, serial) != 0) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "issue failed");
        return;
    }
    unsigned long long issueMs = (unsigned long long)time(NULL) * 1000;
    unsigned long long expireMs = issueMs + (unsigned long long)o.days * 86400 * 1000;

    // 落盘：crt/key（0600）+ index.txt 台账
    mkdir(cfg.cert_dir.c_str(), 0700);
    std::string base = cfg.cert_dir + "/" + o.primary;
    FILE* fp = fopen((base + ".crt").c_str(), "w");
    if (fp) { fputs(certPem.c_str(), fp); fclose(fp); chmod((base + ".crt").c_str(), 0600); }
    fp = fopen((base + ".key").c_str(), "w");
    if (fp) { fputs(keyPem.c_str(), fp); fclose(fp); chmod((base + ".key").c_str(), 0600); }
    fp = fopen((cfg.cert_dir + "/index.txt").c_str(), "a");
    if (fp) {
        fprintf(fp, "%s|%s|%llu|%llu|%llu\n", o.primary.c_str(), certRole.c_str(), serial,
                issueMs, expireMs);
        fclose(fp);
    }

    writeAudit(d, role, "certs.issue",
               o.primary + " days=" + std::to_string(o.days) + " key=" + o.key_type +
                   (o.key_type == "rsa" ? "/" + std::to_string(o.key_bits) : "/" + o.curve));
    json j;
    j["san"] = o.primary;
    j["cn"] = o.cn;
    j["serial"] = serial;
    j["expire_ms"] = expireMs;
    j["cert"] = certPem;
    j["key"] = keyPem;
    j["ca"] = readFileText(cfg.ca_cert);
    apiJson(ctx, j);
#else
    apiError(ctx, HTTP_STATUS_NOT_IMPLEMENTED, "built without OpenSSL");
#endif
}

static void handleCertCa(const AdminDeps& d, const HttpContextPtr& ctx) {
    const AdminConfig& cfg = *d.cfg;
    std::string pem = cfg.ca_cert.empty() ? std::string() : readFileText(cfg.ca_cert);
    if (pem.empty()) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "ca certificate not configured");
        return;
    }
    json j;
    j["cert"] = pem;
    apiJson(ctx, j);
}

static void handleCertRevoke(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    json req = reqBodyObj(ctx);
    std::string san = req.value("san", "");
    if (san.empty()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad san");
        return;
    }
    callRelayVia(d, [d, &san]() {
        d.relay->revokeSan(san);
        return std::string();
    });
    writeAudit(d, role, "certs.revoke", san);
    json j;
    j["san"] = san;
    j["revoked"] = true;
    apiJson(ctx, j);
}

static void handleCertSign(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    json req = reqBodyObj(ctx);
    std::string csrPem = req.value("csr", "");
    int days = req.value("days", 30);
    if (csrPem.empty() || days < 1 || days > 3650) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad csr or days");
        return;
    }
    const AdminConfig& cfg = *d.cfg;
    if (cfg.ca_cert.empty() || cfg.ca_key.empty() || cfg.cert_dir.empty()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "ca/cert-dir not configured");
        return;
    }
#if defined(WITH_OPENSSL)
    std::string san, certPem;
    unsigned long long serial = 0;
    if (signCsr(cfg, csrPem, days, san, certPem, serial) != 0) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "csr parse/verify failed or bad identity");
        return;
    }
    unsigned long long issueMs = (unsigned long long)time(NULL) * 1000;
    unsigned long long expireMs = issueMs + (unsigned long long)days * 86400 * 1000;

    // 只落 crt（私钥不出设备，relay 不接触）
    mkdir(cfg.cert_dir.c_str(), 0700);
    std::string base = cfg.cert_dir + "/" + san;
    FILE* fp = fopen((base + ".crt").c_str(), "w");
    if (fp) {
        fputs(certPem.c_str(), fp);
        fclose(fp);
        chmod((base + ".crt").c_str(), 0600);
    }
    fp = fopen((cfg.cert_dir + "/index.txt").c_str(), "a");
    if (fp) {
        fprintf(fp, "%s|%s|%llu|%llu|%llu\n", san.c_str(), req.value("role", "device").c_str(),
                serial, issueMs, expireMs);
        fclose(fp);
    }

    writeAudit(d, role, "certs.sign", san + " days=" + std::to_string(days));
    json j;
    j["san"] = san;
    j["serial"] = serial;
    j["expire_ms"] = expireMs;
    j["cert"] = certPem;
    apiJson(ctx, j);
#else
    apiError(ctx, HTTP_STATUS_NOT_IMPLEMENTED, "built without OpenSSL");
#endif
}

// CSR 预检：只解析、不签名、不落库。
// 页面在签名前把 CN / SAN / 算法显示出来（粘错的 CSR 一眼能看出来）；
// 表单 AI 也靠这份信息判断该给多长有效期——它读不了 PEM 里的 base64。
static void handleCertCsrInspect(const AdminDeps& d, const HttpContextPtr& ctx) {
    (void)d;
    json req = reqBodyObj(ctx);
    std::string pem = req.value("csr", std::string());
    if (pem.empty() || pem.size() > 64 * 1024) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "csr 为空或过大");
        return;
    }
#if !defined(WITH_OPENSSL)
    apiError(ctx, HTTP_STATUS_BAD_REQUEST, "构建时未启用 OpenSSL，无法解析 CSR");
#else
    BIO* in = BIO_new_mem_buf(pem.data(), (int)pem.size());
    X509_REQ* reqx = PEM_read_bio_X509_REQ(in, NULL, NULL, NULL);
    BIO_free(in);
    if (!reqx) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "不是合法的 CSR PEM");
        return;
    }

    json data;
    data["sans"] = json::array();
    std::string cn;
    X509_NAME* subj = X509_REQ_get_subject_name(reqx);
    int idx = X509_NAME_get_index_by_NID(subj, NID_commonName, -1);
    if (idx >= 0) {
        ASN1_STRING* s = X509_NAME_ENTRY_get_data(X509_NAME_get_entry(subj, idx));
        cn.assign((const char*)ASN1_STRING_get0_data(s), ASN1_STRING_length(s));
    }
    STACK_OF(X509_EXTENSION)* exts = X509_REQ_get_extensions(reqx);
    if (exts) {
        for (int i = 0; i < sk_X509_EXTENSION_num(exts); ++i) {
            X509_EXTENSION* e = sk_X509_EXTENSION_value(exts, i);
            if (OBJ_obj2nid(X509_EXTENSION_get_object(e)) != NID_subject_alt_name) continue;
            GENERAL_NAMES* names = (GENERAL_NAMES*)X509V3_EXT_d2i(e);
            if (!names) continue;
            for (int j = 0; j < sk_GENERAL_NAME_num(names); ++j) {
                GENERAL_NAME* gn = sk_GENERAL_NAME_value(names, j);
                if (gn->type == GEN_DNS) {
                    ASN1_STRING* s = gn->d.dNSName;
                    if (!s) continue;
                    std::string v((const char*)ASN1_STRING_get0_data(s), ASN1_STRING_length(s));
                    if (v.empty()) continue;
                    data["sans"].push_back({{"type", "dns"}, {"value", v}});
                } else if (gn->type == GEN_IPADD) {
                    ASN1_OCTET_STRING* s = gn->d.iPAddress;
                    if (!s) continue;
                    int n = ASN1_STRING_length(s);
                    const unsigned char* p = ASN1_STRING_get0_data(s);
                    char buf[64] = {0};
                    if (n == 4 && inet_ntop(AF_INET, p, buf, sizeof(buf)))
                        data["sans"].push_back({{"type", "ip"}, {"value", buf}});
                    else if (n == 16 && inet_ntop(AF_INET6, p, buf, sizeof(buf)))
                        data["sans"].push_back({{"type", "ip"}, {"value", buf}});
                }
            }
            GENERAL_NAMES_free(names);
        }
        sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);
    }
    EVP_PKEY* pkey = X509_REQ_get_pubkey(reqx);
    if (pkey) {
        int id = EVP_PKEY_base_id(pkey);
        data["key_type"] = id == EVP_PKEY_RSA ? "rsa" : (id == EVP_PKEY_EC ? "ec" : "other");
        data["key_bits"] = EVP_PKEY_bits(pkey);
        data["self_signed"] = X509_REQ_verify(reqx, pkey) == 1;
        EVP_PKEY_free(pkey);
    } else {
        data["key_type"] = "other";
        data["key_bits"] = 0;
        data["self_signed"] = false;
    }
    data["cn"] = cn;
    X509_REQ_free(reqx);

    json resp;
    resp["ok"] = true;
    resp["data"] = data;
    ctx->send(resp.dump(-1, ' ', false, json::error_handler_t::replace));
#endif
}

// GET /api/v1/security/overview —— 安全页：管理台 TLS 证书、插件签名公钥与接入安全等级
static void handleSecurityOverview(const AdminDeps& d, const HttpContextPtr& ctx) {
    json out = json::object();
    json tls = json::object();
    tls["addr"] = d.cfg->addr;
    tls["tls_enabled"] = !d.cfg->tls_active_cert.empty();
    tls["self_signed"] = d.cfg->tls_selfsigned && d.cfg->tls_cert.empty();
    tls["allow_plaintext"] = d.cfg->allow_plaintext;
    tls["cert_path"] = d.cfg->tls_active_cert;
    if (!d.cfg->tls_active_cert.empty()) {
        AdminTlsCertInfo info;
        std::string err;
        if (admin_tls_cert_info(d.cfg->tls_active_cert, info, err)) {
            tls["subject"] = info.subject;
            tls["issuer"] = info.issuer;
            tls["serial"] = info.serial;
            tls["not_before_ms"] = info.not_before_ms;
            tls["not_after_ms"] = info.not_after_ms;
            tls["days_left"] = info.days_left;
            tls["pin"] = info.pin;
            tls["cert_pem"] = info.pem;
        } else {
            tls["error"] = err;
        }
    }
    out["admin_tls"] = tls;

    json ps = json::object();
    std::string pub, pkerr;
    if (pluginsign::publicKey(*d.cfg, pub, pkerr)) {
        ps["ready"] = true;
        ps["public_key"] = pub;
        ps["pub_path"] = pluginsign::publicKeyPath(*d.cfg);
        ps["device_path"] = "/opt/data/etc/rtunnel-agent.plugin-pub.pem";
        std::string fp, ferr;
        if (rtutil::ed25519PubFingerprintHex(pub, fp, ferr)) ps["fingerprint"] = fp;
    } else {
        ps["ready"] = false;
        ps["error"] = pkerr;
    }
    out["plugin_sign"] = ps;

    int profile = d.settings ? d.settings->intOf("security.profile", 1) : 1;
    out["security_profile"] = profile;
    out["cert_warn_days"] = d.settings ? d.settings->intOf("alert.cert_warn_days", 30) : 30;
    out["cert_crit_days"] = d.settings ? d.settings->intOf("alert.cert_crit_days", 7) : 7;
    apiJson(ctx, out);
}

// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerCertRoutes() {
    AdminDeps d = deps();
    onRoute(d, "cert.read", "GET", "/api/v1/certs", handleCerts);
    onRoute(d, "cert.read", "GET", "/api/v1/security/overview", handleSecurityOverview);
    onRoute(d, "cert.read", "GET", "/api/v1/certs/ca", handleCertCa);
    onRoute(d, "cert.read", "POST", "/api/v1/certs/csr/inspect", handleCertCsrInspect);
    onRoleRoute(d, "cert.write", "POST", "/api/v1/certs/issue", handleCertIssue);
    onRoleRoute(d, "cert.write", "POST", "/api/v1/certs/revoke", handleCertRevoke);
    onRoleRoute(d, "cert.write", "POST", "/api/v1/certs/sign", handleCertSign);
}
