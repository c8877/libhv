#include "plugin_sign.hpp"

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <cstring>
#include <vector>

namespace rtutil {
namespace {

std::string bioToString(BIO* bio) {
    char* p = nullptr;
    long n = BIO_get_mem_data(bio, &p);
    if (!p || n <= 0) return std::string();
    return std::string(p, (size_t)n);
}

std::string toHex(const unsigned char* p, size_t n) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        out.push_back(kHex[p[i] >> 4]);
        out.push_back(kHex[p[i] & 15]);
    }
    return out;
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool fromHex(const std::string& s, std::vector<unsigned char>& out) {
    if (s.empty() || (s.size() % 2) != 0) return false;
    out.resize(s.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        int hi = hexVal(s[i * 2]);
        int lo = hexVal(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (unsigned char)((hi << 4) | lo);
    }
    return true;
}

EVP_PKEY* loadPrivate(const std::string& pem) {
    BIO* bio = BIO_new_mem_buf(pem.data(), (int)pem.size());
    if (!bio) return nullptr;
    EVP_PKEY* key = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    return key;
}

EVP_PKEY* loadPublic(const std::string& pem) {
    BIO* bio = BIO_new_mem_buf(pem.data(), (int)pem.size());
    if (!bio) return nullptr;
    EVP_PKEY* key = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    return key;
}

} // namespace

bool ed25519Generate(std::string& priv_pem, std::string& pub_pem, std::string& err) {
    priv_pem.clear();
    pub_pem.clear();
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    if (!ctx) {
        err = "创建 Ed25519 上下文失败";
        return false;
    }
    EVP_PKEY* key = nullptr;
    bool ok = EVP_PKEY_keygen_init(ctx) == 1 && EVP_PKEY_keygen(ctx, &key) == 1 && key != nullptr;
    EVP_PKEY_CTX_free(ctx);
    if (!ok) {
        err = "生成 Ed25519 密钥失败";
        return false;
    }
    BIO* priv = BIO_new(BIO_s_mem());
    BIO* pub = BIO_new(BIO_s_mem());
    bool pok = priv && pub && PEM_write_bio_PrivateKey(priv, key, nullptr, nullptr, 0, nullptr, nullptr) == 1 &&
               PEM_write_bio_PUBKEY(pub, key) == 1;
    if (pok) {
        priv_pem = bioToString(priv);
        pub_pem = bioToString(pub);
    } else {
        err = "导出 Ed25519 密钥失败";
    }
    BIO_free(priv);
    BIO_free(pub);
    EVP_PKEY_free(key);
    return pok && !priv_pem.empty() && !pub_pem.empty();
}

bool ed25519SignHex(const std::string& priv_pem, const std::string& data,
                    std::string& sig_hex, std::string& err) {
    sig_hex.clear();
    EVP_PKEY* key = loadPrivate(priv_pem);
    if (!key) {
        err = "解析签名私钥失败";
        return false;
    }
    EVP_MD_CTX* mctx = EVP_MD_CTX_new();
    bool ok = mctx && EVP_DigestSignInit(mctx, nullptr, nullptr, nullptr, key) == 1;
    size_t siglen = 0;
    if (ok)
        ok = EVP_DigestSign(mctx, nullptr, &siglen, (const unsigned char*)data.data(), data.size()) == 1 &&
             siglen == 64;
    std::vector<unsigned char> sig(siglen);
    if (ok)
        ok = EVP_DigestSign(mctx, sig.data(), &siglen, (const unsigned char*)data.data(), data.size()) == 1 &&
             siglen == 64;
    EVP_MD_CTX_free(mctx);
    EVP_PKEY_free(key);
    if (!ok) {
        err = "Ed25519 签名失败";
        return false;
    }
    sig_hex = toHex(sig.data(), sig.size());
    return true;
}

bool ed25519VerifyHex(const std::string& pub_pem, const std::string& sig_hex,
                      const std::string& data, std::string& err) {
    std::vector<unsigned char> sig;
    if (!fromHex(sig_hex, sig) || sig.size() != 64) {
        err = "签名格式不正确";
        return false;
    }
    EVP_PKEY* key = loadPublic(pub_pem);
    if (!key) {
        err = "解析信任公钥失败";
        return false;
    }
    EVP_MD_CTX* mctx = EVP_MD_CTX_new();
    bool ok = mctx && EVP_DigestVerifyInit(mctx, nullptr, nullptr, nullptr, key) == 1 &&
              EVP_DigestVerify(mctx, sig.data(), sig.size(),
                               (const unsigned char*)data.data(), data.size()) == 1;
    EVP_MD_CTX_free(mctx);
    EVP_PKEY_free(key);
    if (!ok) {
        err = "签名与内容不匹配";
        return false;
    }
    return true;
}

bool ed25519PubFingerprintHex(const std::string& pub_pem, std::string& hex, std::string& err) {
    hex.clear();
    EVP_PKEY* key = loadPublic(pub_pem);
    if (!key) { err = "解析公钥失败"; return false; }
    int len = i2d_PUBKEY(key, nullptr);
    if (len <= 0) { err = "公钥编码失败"; EVP_PKEY_free(key); return false; }
    std::vector<unsigned char> der((size_t)len);
    unsigned char* p = der.data();
    if (i2d_PUBKEY(key, &p) != len) {
        err = "公钥编码失败";
        EVP_PKEY_free(key);
        return false;
    }
    EVP_PKEY_free(key);
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int mdlen = 0;
    if (EVP_Digest(der.data(), der.size(), md, &mdlen, EVP_sha256(), nullptr) != 1 || mdlen != 32) {
        err = "公钥摘要失败";
        return false;
    }
    hex = toHex(md, mdlen);
    return true;
}

} // namespace rtutil
