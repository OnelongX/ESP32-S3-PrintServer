// Portable C WebRTC DataChannel P2P responder (STUN/ICE + DTLS 1.2 + SCTP + DCEP).
// Single ciphersuite: TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 (0xC02B) with RFC 7627 EMS.
// Zero change to sdkconfig.defaults (does not require CONFIG_MBEDTLS_SSL_PROTO_DTLS).
#include "webrtc_p2p.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "psa/crypto.h"
#define WP_LOGI(fmt, ...) ESP_LOGI("webrtc_p2p", fmt, ##__VA_ARGS__)
#define WP_LOGW(fmt, ...) ESP_LOGW("webrtc_p2p", fmt, ##__VA_ARGS__)
static void *wp_calloc_bulk(size_t n, size_t sz) {
    void *p = heap_caps_calloc(n, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : calloc(n, sz);
}
static uint64_t wp_now_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000LL); }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#define WP_LOGI(fmt, ...) fprintf(stderr, "[webrtc_p2p] " fmt "\n", ##__VA_ARGS__)
#define WP_LOGW(fmt, ...) fprintf(stderr, "[webrtc_p2p WARN] " fmt "\n", ##__VA_ARGS__)
static void *wp_calloc_bulk(size_t n, size_t sz) { return calloc(n, sz); }
static uint64_t wp_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}
#endif

// ============================================================================
// Byte helpers & CRC-32 / CRC-32C
// ============================================================================

static inline uint16_t rd16(const uint8_t *p) { return ((uint16_t)p[0] << 8) | p[1]; }
static inline uint32_t rd24(const uint8_t *p) { return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }
static inline uint32_t rd32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr24(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 16); p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)v; }
static inline void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static inline void wr48(uint8_t *p, uint64_t v) {
    for (int i = 5; i >= 0; --i) { p[i] = (uint8_t)(v & 0xffu); v >>= 8; }
}

static uint32_t crc32_ieee(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint32_t crc32c_sctp(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// ============================================================================
// Portable Crypto Layer (PSA on ESP32-S3, OpenSSL on native host)
// ============================================================================

#ifdef ESP_PLATFORM
typedef struct {
    psa_key_id_t id;
    bool valid;
} wp_p256_t;

static bool wp_random(uint8_t *buf, size_t len) { esp_fill_random(buf, len); return true; }

static bool wp_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    size_t olen = 0;
    return psa_hash_compute(PSA_ALG_SHA_256, data, len, out, 32, &olen) == PSA_SUCCESS && olen == 32;
}

static bool wp_hmac(psa_algorithm_t alg, const uint8_t *key, size_t klen,
                    const uint8_t *data, size_t dlen, uint8_t *out, size_t out_len) {
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attr, alg);
    psa_key_id_t kid = 0;
    if (psa_import_key(&attr, key, klen, &kid) != PSA_SUCCESS) return false;
    size_t olen = 0;
    psa_status_t st = psa_mac_compute(kid, alg, data, dlen, out, out_len, &olen);
    psa_destroy_key(kid);
    return st == PSA_SUCCESS && olen == out_len;
}
static bool wp_hmac_sha1(const uint8_t *k, size_t kl, const uint8_t *d, size_t dl, uint8_t o[20]) {
    return wp_hmac(PSA_ALG_HMAC(PSA_ALG_SHA_1), k, kl, d, dl, o, 20);
}
static bool wp_hmac_sha256(const uint8_t *k, size_t kl, const uint8_t *d, size_t dl, uint8_t o[32]) {
    return wp_hmac(PSA_ALG_HMAC(PSA_ALG_SHA_256), k, kl, d, dl, o, 32);
}

static bool wp_p256_gen(wp_p256_t *k, uint8_t pub65[65], bool for_ecdh) {
    memset(k, 0, sizeof(*k));
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    if (for_ecdh) {
        psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
        psa_set_key_algorithm(&attr, PSA_ALG_ECDH);
    } else {
        psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH);
        psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    }
    if (psa_generate_key(&attr, &k->id) != PSA_SUCCESS) return false;
    size_t olen = 0;
    if (psa_export_public_key(k->id, pub65, 65, &olen) != PSA_SUCCESS || olen != 65 || pub65[0] != 0x04) {
        psa_destroy_key(k->id);
        return false;
    }
    k->valid = true;
    return true;
}

static void wp_p256_free(wp_p256_t *k) {
    if (k && k->valid) { psa_destroy_key(k->id); k->valid = false; }
}

static size_t asn1_encode_uint32b(uint8_t *out, const uint8_t in[32]) {
    size_t s = 0;
    while (s < 31 && in[s] == 0) s++;
    bool pad = (in[s] & 0x80) != 0;
    size_t n = 32 - s + (pad ? 1 : 0);
    out[0] = 0x02;
    out[1] = (uint8_t)n;
    size_t p = 2;
    if (pad) out[p++] = 0x00;
    memcpy(out + p, in + s, 32 - s);
    return p + (32 - s);
}

static bool wp_p256_sign_hash_der(wp_p256_t *k, const uint8_t hash32[32], uint8_t *der, size_t *der_len) {
    uint8_t raw[64];
    size_t rlen = 0;
    if (!k->valid || psa_sign_hash(k->id, PSA_ALG_ECDSA(PSA_ALG_SHA_256), hash32, 32, raw, sizeof(raw), &rlen) != PSA_SUCCESS || rlen != 64)
        return false;
    uint8_t tmp[80];
    size_t rl = asn1_encode_uint32b(tmp, raw);
    size_t sl = asn1_encode_uint32b(tmp + rl, raw + 32);
    der[0] = 0x30;
    der[1] = (uint8_t)(rl + sl);
    memcpy(der + 2, tmp, rl + sl);
    *der_len = 2 + rl + sl;
    return true;
}

static bool wp_p256_ecdh(wp_p256_t *k, const uint8_t peer65[65], uint8_t out32[32]) {
    size_t olen = 0;
    return k->valid && psa_raw_key_agreement(PSA_ALG_ECDH, k->id, peer65, 65, out32, 32, &olen) == PSA_SUCCESS && olen == 32;
}

static bool wp_gcm_encrypt(const uint8_t key16[16], const uint8_t iv12[12],
                           const uint8_t *aad, size_t aad_len,
                           const uint8_t *pt, size_t pt_len, uint8_t *ct_and_tag) {
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, 128);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_GCM);
    psa_key_id_t kid = 0;
    if (psa_import_key(&attr, key16, 16, &kid) != PSA_SUCCESS) return false;
    size_t olen = 0;
    psa_status_t st = psa_aead_encrypt(kid, PSA_ALG_GCM, iv12, 12, aad, aad_len, pt, pt_len, ct_and_tag, pt_len + 16, &olen);
    psa_destroy_key(kid);
    return st == PSA_SUCCESS && olen == pt_len + 16;
}

static bool wp_gcm_decrypt(const uint8_t key16[16], const uint8_t iv12[12],
                           const uint8_t *aad, size_t aad_len,
                           const uint8_t *ct_and_tag, size_t ct_tag_len, uint8_t *pt) {
    if (ct_tag_len < 16) return false;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, 128);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_GCM);
    psa_key_id_t kid = 0;
    if (psa_import_key(&attr, key16, 16, &kid) != PSA_SUCCESS) return false;
    size_t olen = 0;
    psa_status_t st = psa_aead_decrypt(kid, PSA_ALG_GCM, iv12, 12, aad, aad_len, ct_and_tag, ct_tag_len, pt, ct_tag_len - 16, &olen);
    psa_destroy_key(kid);
    return st == PSA_SUCCESS && olen == ct_tag_len - 16;
}
#else
typedef struct {
    EVP_PKEY *pkey;
} wp_p256_t;

static bool wp_random(uint8_t *buf, size_t len) { return RAND_bytes(buf, (int)len) == 1; }
static bool wp_sha256(const uint8_t *data, size_t len, uint8_t out[32]) { return SHA256(data, len, out) != NULL; }
static bool wp_hmac_sha1(const uint8_t *k, size_t kl, const uint8_t *d, size_t dl, uint8_t o[20]) {
    unsigned int olen = 20;
    return HMAC(EVP_sha1(), k, (int)kl, d, dl, o, &olen) != NULL && olen == 20;
}
static bool wp_hmac_sha256(const uint8_t *k, size_t kl, const uint8_t *d, size_t dl, uint8_t o[32]) {
    unsigned int olen = 32;
    return HMAC(EVP_sha256(), k, (int)kl, d, dl, o, &olen) != NULL && olen == 32;
}
static bool wp_p256_gen(wp_p256_t *k, uint8_t pub65[65], bool for_ecdh) {
    (void)for_ecdh;
    k->pkey = NULL;
    EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
    if (!pctx) return false;
    bool ok = EVP_PKEY_keygen_init(pctx) > 0 &&
              EVP_PKEY_CTX_set_ec_paramgen_curve_nid(pctx, NID_X9_62_prime256v1) > 0 &&
              EVP_PKEY_keygen(pctx, &k->pkey) > 0;
    EVP_PKEY_CTX_free(pctx);
    if (!ok || !k->pkey) return false;
    size_t len = 65;
    if (EVP_PKEY_get_octet_string_param(k->pkey, "pub", pub65, 65, &len) != 1 || len != 65 || pub65[0] != 0x04) {
        EVP_PKEY_free(k->pkey);
        k->pkey = NULL;
        return false;
    }
    return true;
}
static void wp_p256_free(wp_p256_t *k) {
    if (k && k->pkey) { EVP_PKEY_free(k->pkey); k->pkey = NULL; }
}
static bool wp_p256_sign_hash_der(wp_p256_t *k, const uint8_t hash32[32], uint8_t *der, size_t *der_len) {
    if (!k->pkey) return false;
    EVP_PKEY_CTX *sctx = EVP_PKEY_CTX_new(k->pkey, NULL);
    if (!sctx) return false;
    size_t siglen = 80;
    bool ok = EVP_PKEY_sign_init(sctx) > 0 &&
              EVP_PKEY_CTX_set_signature_md(sctx, EVP_sha256()) > 0 &&
              EVP_PKEY_sign(sctx, der, &siglen, hash32, 32) > 0;
    EVP_PKEY_CTX_free(sctx);
    if (ok) *der_len = siglen;
    return ok;
}
static bool wp_p256_ecdh(wp_p256_t *k, const uint8_t peer65[65], uint8_t out32[32]) {
    if (!k->pkey) return false;
    EVP_PKEY *peer = NULL;
    EVP_PKEY_CTX *gctx = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
    if (!gctx) return false;
    // Build peer EVP_PKEY via OSSL_PARAM
    EC_GROUP *grp = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    EC_KEY *eck = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    EC_POINT *pt = grp ? EC_POINT_new(grp) : NULL;
    bool ok = grp && eck && pt &&
              EC_POINT_oct2point(grp, pt, peer65, 65, NULL) == 1 &&
              EC_KEY_set_public_key(eck, pt) == 1;
    if (ok) {
        peer = EVP_PKEY_new();
        ok = peer && EVP_PKEY_set1_EC_KEY(peer, eck) == 1;
    }
    EC_POINT_free(pt);
    EC_KEY_free(eck);
    EC_GROUP_free(grp);
    EVP_PKEY_CTX_free(gctx);
    if (!ok) { EVP_PKEY_free(peer); return false; }
    EVP_PKEY_CTX *dctx = EVP_PKEY_CTX_new(k->pkey, NULL);
    size_t slen = 32;
    ok = dctx && EVP_PKEY_derive_init(dctx) > 0 &&
         EVP_PKEY_derive_set_peer(dctx, peer) > 0 &&
         EVP_PKEY_derive(dctx, out32, &slen) > 0 && slen == 32;
    EVP_PKEY_CTX_free(dctx);
    EVP_PKEY_free(peer);
    return ok;
}
static bool wp_gcm_encrypt(const uint8_t key16[16], const uint8_t iv12[12],
                           const uint8_t *aad, size_t aad_len,
                           const uint8_t *pt, size_t pt_len, uint8_t *ct_and_tag) {
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    int len = 0, flen = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_128_gcm(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, NULL) == 1 &&
              EVP_EncryptInit_ex(ctx, NULL, NULL, key16, iv12) == 1 &&
              (!aad_len || EVP_EncryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1) &&
              (!pt_len || EVP_EncryptUpdate(ctx, ct_and_tag, &len, pt, (int)pt_len) == 1) &&
              EVP_EncryptFinal_ex(ctx, ct_and_tag + len, &flen) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, ct_and_tag + pt_len) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}
static bool wp_gcm_decrypt(const uint8_t key16[16], const uint8_t iv12[12],
                           const uint8_t *aad, size_t aad_len,
                           const uint8_t *ct_and_tag, size_t ct_tag_len, uint8_t *pt) {
    if (ct_tag_len < 16) return false;
    size_t ct_len = ct_tag_len - 16;
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    int len = 0, flen = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_gcm(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, NULL) == 1 &&
              EVP_DecryptInit_ex(ctx, NULL, NULL, key16, iv12) == 1 &&
              (!aad_len || EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len) == 1) &&
              (!ct_len || EVP_DecryptUpdate(ctx, pt, &len, ct_and_tag, (int)ct_len) == 1) &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, (void *)(ct_and_tag + ct_len)) == 1 &&
              EVP_DecryptFinal_ex(ctx, pt + len, &flen) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}
#endif

// ============================================================================
// TLS 1.2 PRF-SHA256 & Ephemeral X.509v3 P-256 Certificate
// ============================================================================

static bool tls_prf_sha256(const uint8_t *secret, size_t slen, const char *label,
                           const uint8_t *seed, size_t seed_len, uint8_t *out, size_t out_len) {
    size_t llen = strlen(label);
    uint8_t ls[128];
    if (llen + seed_len > sizeof(ls)) return false;
    memcpy(ls, label, llen);
    memcpy(ls + llen, seed, seed_len);
    size_t lslen = llen + seed_len;

    uint8_t A[32], buf[32 + sizeof(ls)], P[32];
    if (!wp_hmac_sha256(secret, slen, ls, lslen, A)) return false;
    size_t pos = 0;
    while (pos < out_len) {
        memcpy(buf, A, 32);
        memcpy(buf + 32, ls, lslen);
        if (!wp_hmac_sha256(secret, slen, buf, 32 + lslen, P)) return false;
        size_t take = out_len - pos < 32 ? out_len - pos : 32;
        memcpy(out + pos, P, take);
        pos += take;
        if (pos < out_len && !wp_hmac_sha256(secret, slen, A, 32, A)) return false;
    }
    return true;
}

static size_t der_tlv(uint8_t *dst, uint8_t tag, const uint8_t *val, size_t len) {
    size_t p = 0;
    dst[p++] = tag;
    if (len < 128) {
        dst[p++] = (uint8_t)len;
    } else if (len < 256) {
        dst[p++] = 0x81;
        dst[p++] = (uint8_t)len;
    } else {
        dst[p++] = 0x82;
        dst[p++] = (uint8_t)(len >> 8);
        dst[p++] = (uint8_t)len;
    }
    if (len) memcpy(dst + p, val, len);
    return p + len;
}

static bool build_self_signed_cert(wp_p256_t *key, const uint8_t pub65[65],
                                   uint8_t *cert_out, size_t *cert_len, char fp_hex[96]) {
    static const uint8_t ver_v3[] = {0xA0, 0x03, 0x02, 0x01, 0x02};
    static const uint8_t alg_ecdsa_sha256[] = {0x30, 0x0A, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02};
    // CN=OnePrint-P2P
    static const uint8_t name_dn[] = {
        0x30, 0x17, 0x31, 0x15, 0x30, 0x13, 0x06, 0x03, 0x55, 0x04, 0x03,
        0x0C, 0x0C, 'O','n','e','P','r','i','n','t','-','P','2','P'
    };
    // Validity: 250101000000Z .. 350101000000Z
    static const uint8_t validity[] = {
        0x30, 0x1E,
        0x17, 0x0D, '2','5','0','1','0','1','0','0','0','0','0','0','Z',
        0x17, 0x0D, '3','5','0','1','0','1','0','0','0','0','0','0','Z'
    };
    static const uint8_t spki_alg[] = {
        0x30, 0x13,
        0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01,
        0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07
    };

    uint8_t serial_val[8];
    wp_random(serial_val, sizeof(serial_val));
    serial_val[0] = (serial_val[0] & 0x7Fu) | 0x01u;

    uint8_t spki_body[128], spki[140], pub_bs[66];
    pub_bs[0] = 0x00;
    memcpy(pub_bs + 1, pub65, 65);
    size_t sp = 0;
    memcpy(spki_body + sp, spki_alg, sizeof(spki_alg)); sp += sizeof(spki_alg);
    sp += der_tlv(spki_body + sp, 0x03, pub_bs, sizeof(pub_bs));
    size_t spki_len = der_tlv(spki, 0x30, spki_body, sp);

    uint8_t tbs_body[320], tbs[340];
    size_t tp = 0;
    memcpy(tbs_body + tp, ver_v3, sizeof(ver_v3)); tp += sizeof(ver_v3);
    tp += der_tlv(tbs_body + tp, 0x02, serial_val, sizeof(serial_val));
    memcpy(tbs_body + tp, alg_ecdsa_sha256, sizeof(alg_ecdsa_sha256)); tp += sizeof(alg_ecdsa_sha256);
    memcpy(tbs_body + tp, name_dn, sizeof(name_dn)); tp += sizeof(name_dn);
    memcpy(tbs_body + tp, validity, sizeof(validity)); tp += sizeof(validity);
    memcpy(tbs_body + tp, name_dn, sizeof(name_dn)); tp += sizeof(name_dn);
    memcpy(tbs_body + tp, spki, spki_len); tp += spki_len;
    size_t tbs_len = der_tlv(tbs, 0x30, tbs_body, tp);

    uint8_t tbs_hash[32], sig_der[80];
    size_t sig_len = 0;
    if (!wp_sha256(tbs, tbs_len, tbs_hash) ||
        !wp_p256_sign_hash_der(key, tbs_hash, sig_der, &sig_len) ||
        sig_len > sizeof(sig_der))
        return false;

    uint8_t sig_bs[84], cert_body[480];
    sig_bs[0] = 0x00;
    memcpy(sig_bs + 1, sig_der, sig_len);
    size_t cp = 0;
    memcpy(cert_body + cp, tbs, tbs_len); cp += tbs_len;
    memcpy(cert_body + cp, alg_ecdsa_sha256, sizeof(alg_ecdsa_sha256)); cp += sizeof(alg_ecdsa_sha256);
    cp += der_tlv(cert_body + cp, 0x03, sig_bs, 1 + sig_len);
    *cert_len = der_tlv(cert_out, 0x30, cert_body, cp);

    uint8_t fp[32];
    if (!wp_sha256(cert_out, *cert_len, fp)) return false;
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0;
    for (int i = 0; i < 32; ++i) {
        if (i) fp_hex[o++] = ':';
        fp_hex[o++] = hx[fp[i] >> 4];
        fp_hex[o++] = hx[fp[i] & 0x0F];
    }
    fp_hex[o] = 0;
    return true;
}

// ============================================================================
// Session State Structure (allocated in PSRAM on demand)
// ============================================================================

#define WP_MAX_REMOTE_CANDS 12
#define WP_MAX_FLIGHT_MSGS 6
#define WP_REASM_SLOTS 64
#define WP_REASM_SLOT_MAX 1536
#define WP_DTLS_HS_BUF 12288
#define WP_DTLS_RX_MAX 4096
#define WP_MSG_MAX 65536

typedef struct {
    struct sockaddr_storage addr;
    socklen_t len;
    int family;
} wp_addr_t;

typedef struct {
    bool used;
    uint32_t tsn;
    uint16_t len;
    uint8_t flags;
    uint32_t ppid;
    uint16_t sid;
    uint8_t data[WP_REASM_SLOT_MAX];
} wp_sctp_slot_t;

struct webrtc_p2p {
    webrtc_p2p_cfg_t cfg;
    int sock4;
    int sock6;
    uint16_t port4;
    uint16_t port6;
    bool close_req;
    bool handoff_req;
    bool peer_closed;
    uint64_t last_rx_ms;

    // ICE
    char local_ufrag[16];
    char local_pwd[32];
    char remote_ufrag[64];
    char remote_pwd[128];
    char mid[32];
    uint16_t sctp_port;
    wp_addr_t remote_cands[WP_MAX_REMOTE_CANDS];
    int n_remote_cands;
    wp_addr_t peer;
    bool peer_valid;
    int peer_sock;
    uint64_t last_punch_ms;

    // Cert & DTLS 1.2
    wp_p256_t cert_key;
    uint8_t cert_pub[65];
    uint8_t cert_der[512];
    size_t cert_len;
    char fp_hex[96];

    wp_p256_t ecdhe_key;
    uint8_t ecdhe_pub[65];
    uint8_t client_random[32];
    uint8_t server_random[32];
    bool use_ems;
    bool got_ch;
    bool got_cke;
    bool got_ccs;
    bool dtls_ready;
    uint16_t hs_send_seq;
    uint64_t dtls_seq0;
    uint64_t dtls_seq1;

    uint8_t client_key[16];
    uint8_t server_key[16];
    uint8_t client_iv[4];
    uint8_t server_iv[4];
    uint8_t master_secret[48];

    // Handshake transcript (raw concatenated normalized handshake messages)
    uint8_t hs_transcript[WP_DTLS_HS_BUF];
    size_t hs_transcript_len;

    // Incoming DTLS handshake fragment reassembly (for >MTU Chrome PQ ClientHello)
    uint8_t hs_rx_buf[WP_DTLS_RX_MAX];
    uint8_t hs_rx_mask[WP_DTLS_RX_MAX / 8];
    uint8_t hs_rx_type;
    uint16_t hs_rx_seq;
    uint32_t hs_rx_mlen;
    uint32_t hs_rx_have;
    bool hs_rx_active;

    // DTLS flight 1 retransmit cache
    uint8_t flight1[WP_MAX_FLIGHT_MSGS][1200];
    size_t flight1_len[WP_MAX_FLIGHT_MSGS];
    int flight1_cnt;
    uint64_t last_flight1_ms;

    // SCTP & DCEP
    bool sctp_est;
    bool dc_open;
    uint16_t dc_sid;
    uint32_t local_vtag;
    uint32_t remote_vtag;
    uint32_t local_tsn;
    uint16_t local_ssn[16];
    uint32_t cum_tsn;
    bool cum_tsn_init;
    wp_sctp_slot_t slots[WP_REASM_SLOTS];

    // Reassembled multi-fragment SCTP user message (up to 64 KiB + NUL terminator)
    uint8_t msg_buf[WP_MSG_MAX + 1];
    size_t msg_len;
    uint32_t msg_ppid;
    bool msg_active;

    // PSRAM-backed packet/crypto scratch buffers (keeps FreeRTOS worker stack < 1.5 KiB)
    uint8_t rx_buf[1600];
    uint8_t stun_chk[512];
    uint8_t dtls_pt[1600];
    uint8_t dtls_tx_rec[1500];
    uint8_t dtls_tx_hs[1200];
    uint8_t dtls_tx_cert[600];
    uint8_t sctp_chk[1500];
    uint8_t sctp_tx_pkt[1380];
    uint8_t sctp_tx_ch[1240];
    wp_sctp_slot_t sctp_in_slot;
};

static void wp_rand_token(char *out, size_t len) {
    static const char al[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    uint8_t r[32];
    wp_random(r, len > sizeof(r) ? sizeof(r) : len);
    for (size_t i = 0; i < len; ++i) out[i] = al[r[i] % (sizeof(al) - 1)];
    out[len] = 0;
}

static int wp_udp_send(webrtc_p2p_t *p, const wp_addr_t *dst, const uint8_t *buf, size_t len) {
    int s = (dst->family == AF_INET6) ? p->sock6 : p->sock4;
    if (s < 0) return -1;
    return (int)sendto(s, (const char *)buf, len, 0, (const struct sockaddr *)&dst->addr, dst->len);
}

// ============================================================================
// STUN / ICE (RFC 5389 / RFC 8445)
// ============================================================================

static void stun_append_integrity_and_fp(uint8_t *pkt, size_t *pos, const char *pwd) {
    // Set STUN length to include MESSAGE-INTEGRITY (24 bytes) before computing HMAC-SHA1
    size_t mi_len = (*pos - 20) + 24;
    wr16(pkt + 2, (uint16_t)mi_len);
    uint8_t hmac[20];
    wp_hmac_sha1((const uint8_t *)pwd, strlen(pwd), pkt, *pos, hmac);
    wr16(pkt + *pos, 0x0008);
    wr16(pkt + *pos + 2, 20);
    memcpy(pkt + *pos + 4, hmac, 20);
    *pos += 24;

    // Set STUN length to include FINGERPRINT (8 bytes) before computing CRC-32
    size_t fp_len = (*pos - 20) + 8;
    wr16(pkt + 2, (uint16_t)fp_len);
    uint32_t crc = crc32_ieee(pkt, *pos) ^ 0x5354554Eu;
    wr16(pkt + *pos, 0x8028);
    wr16(pkt + *pos + 2, 4);
    wr32(pkt + *pos + 4, crc);
    *pos += 8;
}

static void stun_send_binding_req(webrtc_p2p_t *p, const wp_addr_t *dst) {
    if (!p->remote_ufrag[0] || !p->remote_pwd[0]) return;
    uint8_t pkt[256];
    memset(pkt, 0, sizeof(pkt));
    wr16(pkt + 0, 0x0001); // Binding Request
    wr32(pkt + 4, 0x2112A442u);
    wp_random(pkt + 8, 12);
    size_t pos = 20;

    // USERNAME = remote_ufrag:local_ufrag
    char uname[96];
    int ulen = snprintf(uname, sizeof(uname), "%s:%s", p->remote_ufrag, p->local_ufrag);
    if (ulen <= 0 || ulen >= (int)sizeof(uname)) return;
    wr16(pkt + pos, 0x0006);
    wr16(pkt + pos + 2, (uint16_t)ulen);
    memcpy(pkt + pos + 4, uname, (size_t)ulen);
    pos += 4 + (((size_t)ulen + 3u) & ~3u);

    // ICE-CONTROLLED (0x8029)
    wr16(pkt + pos, 0x8029);
    wr16(pkt + pos + 2, 8);
    wp_random(pkt + pos + 4, 8);
    pos += 12;

    // PRIORITY (0x0024)
    wr16(pkt + pos, 0x0024);
    wr16(pkt + pos + 2, 4);
    wr32(pkt + pos + 4, 1853824767u);
    pos += 8;

    stun_append_integrity_and_fp(pkt, &pos, p->remote_pwd);
    wp_udp_send(p, dst, pkt, pos);
}

static void stun_handle_packet(webrtc_p2p_t *p, const uint8_t *pkt, size_t len, const wp_addr_t *from, int sock) {
    if (len < 20 || rd32(pkt + 4) != 0x2112A442u) return;
    uint16_t mtype = rd16(pkt);
    uint16_t mlen = rd16(pkt + 2);
    if ((size_t)mlen + 20 > len) return;

    if (mtype == 0x0101) {
        // Binding Success Response to our outbound punch — latch peer if not yet set
        if (!p->peer_valid) {
            p->peer = *from;
            p->peer_valid = true;
            p->peer_sock = sock;
        }
        return;
    }
    if (mtype != 0x0001) return; // Only respond to Binding Requests

    // Verify USERNAME prefix and MESSAGE-INTEGRITY (HMAC-SHA1 with local_pwd)
    bool user_ok = false, mi_ok = false, use_cand = false;
    size_t pos = 20, end = 20 + mlen;
    while (pos + 4 <= end) {
        uint16_t atype = rd16(pkt + pos);
        uint16_t alen = rd16(pkt + pos + 2);
        if (pos + 4 + alen > end) break;
        const uint8_t *aval = pkt + pos + 4;
        if (atype == 0x0006) {
            size_t ulen = strlen(p->local_ufrag);
            if (alen > ulen && memcmp(aval, p->local_ufrag, ulen) == 0 && aval[ulen] == ':')
                user_ok = true;
        } else if (atype == 0x0025) {
            use_cand = true;
        } else if (atype == 0x0008 && alen == 20) {
            if (pos <= sizeof(p->stun_chk)) {
                memcpy(p->stun_chk, pkt, pos);
                wr16(p->stun_chk + 2, (uint16_t)((pos - 20) + 24));
                uint8_t expected[20];
                if (wp_hmac_sha1((const uint8_t *)p->local_pwd, strlen(p->local_pwd), p->stun_chk, pos, expected) &&
                    memcmp(expected, aval, 20) == 0) {
                    mi_ok = true;
                }
            }
        }
        pos += 4 + (((size_t)alen + 3u) & ~3u);
    }
    if (!user_ok || !mi_ok) return;

    // Update nominated peer address
    if (!p->peer_valid || use_cand) {
        p->peer = *from;
        p->peer_valid = true;
        p->peer_sock = sock;
    }

    // Build STUN Binding Success Response (0x0101)
    uint8_t resp[160];
    memset(resp, 0, sizeof(resp));
    wr16(resp + 0, 0x0101);
    memcpy(resp + 4, pkt + 4, 16); // Magic cookie + Transaction ID
    size_t rp = 20;

    // XOR-MAPPED-ADDRESS (0x0020)
    if (from->family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)&from->addr;
        uint16_t xport = ntohs(sin->sin_port) ^ 0x2112u;
        uint32_t xip = ntohl(sin->sin_addr.s_addr) ^ 0x2112A442u;
        wr16(resp + rp, 0x0020);
        wr16(resp + rp + 2, 8);
        resp[rp + 4] = 0;
        resp[rp + 5] = 0x01; // IPv4
        wr16(resp + rp + 6, xport);
        wr32(resp + rp + 8, xip);
        rp += 12;
    } else if (from->family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)&from->addr;
        uint16_t xport = ntohs(sin6->sin6_port) ^ 0x2112u;
        wr16(resp + rp, 0x0020);
        wr16(resp + rp + 2, 20);
        resp[rp + 4] = 0;
        resp[rp + 5] = 0x02; // IPv6
        wr16(resp + rp + 6, xport);
        const uint8_t *a6 = (const uint8_t *)&sin6->sin6_addr;
        for (int i = 0; i < 16; ++i) resp[rp + 8 + i] = a6[i] ^ pkt[4 + i];
        rp += 24;
    }

    stun_append_integrity_and_fp(resp, &rp, p->local_pwd);
    wp_udp_send(p, from, resp, rp);
}

static bool stun_discover_srflx(int sock4, char ip_out[48], uint16_t *port_out) {
    static const char *const servers[] = {"stun.qq.com", "stun.miwifi.com"};
    static struct in_addr cached_addr[2];
    static bool cached_ok[2];
    static uint64_t cached_until_ms = 0;

    uint8_t txid[12];
    wp_random(txid, 12);
    uint8_t req[20];
    wr16(req + 0, 0x0001);
    wr16(req + 2, 0);
    wr32(req + 4, 0x2112A442u);
    memcpy(req + 8, txid, 12);

    uint64_t start_ms = wp_now_ms();
    bool cache_valid = (cached_until_ms > start_ms) && (cached_ok[0] || cached_ok[1]);
    if (!cache_valid) {
        cached_ok[0] = cached_ok[1] = false;
        for (int i = 0; i < 2; ++i) {
            if (i > 0 && cached_ok[0] && wp_now_ms() - start_ms >= 80) break;
            struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM};
            struct addrinfo *res = NULL;
            if (getaddrinfo(servers[i], "3478", &hints, &res) == 0 && res) {
                cached_addr[i] = ((const struct sockaddr_in *)res->ai_addr)->sin_addr;
                cached_ok[i] = true;
                freeaddrinfo(res);
            }
        }
        if (cached_ok[0] || cached_ok[1]) cached_until_ms = wp_now_ms() + 600000ULL;
    }

    bool sent_any = false;
    for (int i = 0; i < 2; ++i) {
        if (!cached_ok[i]) continue;
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(3478);
        dst.sin_addr = cached_addr[i];
        if (sendto(sock4, (const char *)req, sizeof(req), 0, (const struct sockaddr *)&dst, sizeof(dst)) == (int)sizeof(req))
            sent_any = true;
    }
    if (!sent_any) return false;

    uint64_t deadline = wp_now_ms() + 220;
    while (wp_now_ms() < deadline) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock4, &rfds);
        uint64_t rem = deadline - wp_now_ms();
        struct timeval tv = {.tv_sec = (long)(rem / 1000), .tv_usec = (long)((rem % 1000) * 1000)};
        if (select(sock4 + 1, &rfds, NULL, NULL, &tv) <= 0) break;
        uint8_t buf[256];
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int n = (int)recvfrom(sock4, (char *)buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        if (n < 28 || rd16(buf) != 0x0101 || rd32(buf + 4) != 0x2112A442u || memcmp(buf + 8, txid, 12) != 0)
            continue;
        size_t mlen = rd16(buf + 2);
        size_t pos = 20, end = (20 + mlen <= (size_t)n) ? 20 + mlen : (size_t)n;
        while (pos + 4 <= end) {
            uint16_t atype = rd16(buf + pos);
            uint16_t alen = rd16(buf + pos + 2);
            if (pos + 4 + alen > end) break;
            if (atype == 0x0020 && alen == 8 && buf[pos + 5] == 0x01) {
                uint16_t port = rd16(buf + pos + 6) ^ 0x2112u;
                uint32_t ip = rd32(buf + pos + 8) ^ 0x2112A442u;
                struct in_addr ina = {.s_addr = htonl(ip)};
                if (inet_ntop(AF_INET, &ina, ip_out, 48)) {
                    *port_out = port;
                    return true;
                }
            }
            pos += 4 + (((size_t)alen + 3u) & ~3u);
        }
    }
    return false;
}

// ============================================================================
// DTLS 1.2 Server (TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 = 0xC02B)
// ============================================================================

static void dtls_transcript_add(webrtc_p2p_t *p, uint8_t hs_type, uint16_t msg_seq, const uint8_t *body, size_t blen) {
    if (p->hs_transcript_len + 12 + blen > sizeof(p->hs_transcript)) return;
    uint8_t *dst = p->hs_transcript + p->hs_transcript_len;
    dst[0] = hs_type;
    wr24(dst + 1, (uint32_t)blen);
    wr16(dst + 4, msg_seq);
    wr24(dst + 6, 0);
    wr24(dst + 9, (uint32_t)blen);
    if (blen) memcpy(dst + 12, body, blen);
    p->hs_transcript_len += 12 + blen;
}

static bool dtls_send_record(webrtc_p2p_t *p, uint8_t ctype, uint16_t epoch, const uint8_t *payload, size_t plen, bool cache_f1) {
    if (!p->peer_valid || plen > 1400) return false;
    uint8_t *rec = p->dtls_tx_rec;
    uint64_t seq = (epoch == 0) ? p->dtls_seq0++ : p->dtls_seq1++;
    rec[0] = ctype;
    rec[1] = 0xFE;
    rec[2] = 0xFD; // DTLS 1.2
    wr16(rec + 3, epoch);
    wr48(rec + 5, seq);

    size_t total_len = 0;
    if (epoch == 0) {
        wr16(rec + 11, (uint16_t)plen);
        if (plen) memcpy(rec + 13, payload, plen);
        total_len = 13 + plen;
    } else {
        uint8_t nonce[12], explicit_iv[8], aad[13];
        wr16(explicit_iv, epoch);
        wr48(explicit_iv + 2, seq);
        memcpy(nonce, p->server_iv, 4);
        memcpy(nonce + 4, explicit_iv, 8);
        wr16(aad + 0, epoch);
        wr48(aad + 2, seq);
        aad[8] = ctype;
        aad[9] = 0xFE;
        aad[10] = 0xFD;
        wr16(aad + 11, (uint16_t)plen);

        wr16(rec + 11, (uint16_t)(8 + plen + 16));
        memcpy(rec + 13, explicit_iv, 8);
        if (!wp_gcm_encrypt(p->server_key, nonce, aad, 13, payload, plen, rec + 21))
            return false;
        total_len = 13 + 8 + plen + 16;
    }
    if (cache_f1 && p->flight1_cnt < WP_MAX_FLIGHT_MSGS && total_len <= sizeof(p->flight1[0])) {
        memcpy(p->flight1[p->flight1_cnt], rec, total_len);
        p->flight1_len[p->flight1_cnt] = total_len;
        p->flight1_cnt++;
    }
    return wp_udp_send(p, &p->peer, rec, total_len) > 0;
}

static bool dtls_send_hs(webrtc_p2p_t *p, uint8_t hs_type, const uint8_t *body, size_t blen, uint16_t epoch, bool cache_f1) {
    uint16_t seq = p->hs_send_seq++;
    dtls_transcript_add(p, hs_type, seq, body, blen);
    uint8_t *msg = p->dtls_tx_hs;
    if (12 + blen > sizeof(p->dtls_tx_hs)) return false;
    msg[0] = hs_type;
    wr24(msg + 1, (uint32_t)blen);
    wr16(msg + 4, seq);
    wr24(msg + 6, 0);
    wr24(msg + 9, (uint32_t)blen);
    if (blen) memcpy(msg + 12, body, blen);
    return dtls_send_record(p, 22, epoch, msg, 12 + blen, cache_f1);
}

static void dtls_retransmit_flight1(webrtc_p2p_t *p) {
    if (!p->peer_valid || p->got_cke || p->flight1_cnt <= 0) return;
    for (int i = 0; i < p->flight1_cnt; ++i)
        wp_udp_send(p, &p->peer, p->flight1[i], p->flight1_len[i]);
    p->last_flight1_ms = wp_now_ms();
}

static void dtls_send_server_flight1(webrtc_p2p_t *p) {
    p->flight1_cnt = 0;
    wp_random(p->server_random, 32);

    // 1. ServerHello
    uint8_t sh[128];
    size_t sp = 0;
    sh[sp++] = 0xFE; sh[sp++] = 0xFD;
    memcpy(sh + sp, p->server_random, 32); sp += 32;
    sh[sp++] = 0; // session_id len = 0
    sh[sp++] = 0xC0; sh[sp++] = 0x2B; // TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256
    sh[sp++] = 0x00; // null compression
    // Extensions: renegotiation_info (ff01) + ec_point_formats (000b) + optional extended_master_secret (0017)
    size_t ext_len_pos = sp;
    sp += 2;
    // renegotiation_info: ff 01 00 01 00
    wr16(sh + sp, 0xFF01); wr16(sh + sp + 2, 1); sh[sp + 4] = 0; sp += 5;
    // ec_point_formats: 00 0b 00 02 01 00
    wr16(sh + sp, 0x000B); wr16(sh + sp + 2, 2); sh[sp + 4] = 1; sh[sp + 5] = 0; sp += 6;
    if (p->use_ems) {
        wr16(sh + sp, 0x0017); wr16(sh + sp + 2, 0); sp += 4;
    }
    wr16(sh + ext_len_pos, (uint16_t)(sp - ext_len_pos - 2));
    dtls_send_hs(p, 2, sh, sp, 0, true);

    // 2. Certificate
    uint8_t *cert_msg = p->dtls_tx_cert;
    wr24(cert_msg + 0, (uint32_t)(p->cert_len + 3));
    wr24(cert_msg + 3, (uint32_t)p->cert_len);
    memcpy(cert_msg + 6, p->cert_der, p->cert_len);
    dtls_send_hs(p, 11, cert_msg, 6 + p->cert_len, 0, true);

    // 3. ServerKeyExchange (ECDHE secp256r1 + ECDSA-SHA256 signature)
    uint8_t params[69];
    params[0] = 0x03; // named_curve
    params[1] = 0x00; params[2] = 0x17; // secp256r1
    params[3] = 65;
    memcpy(params + 4, p->ecdhe_pub, 65);

    uint8_t sign_in[32 + 32 + 69], sign_hash[32], sig_der[80];
    size_t sig_len = 0;
    memcpy(sign_in, p->client_random, 32);
    memcpy(sign_in + 32, p->server_random, 32);
    memcpy(sign_in + 64, params, sizeof(params));
    wp_sha256(sign_in, sizeof(sign_in), sign_hash);
    wp_p256_sign_hash_der(&p->cert_key, sign_hash, sig_der, &sig_len);

    uint8_t ske[200];
    memcpy(ske, params, sizeof(params));
    ske[69] = 0x04; // SHA256
    ske[70] = 0x03; // ECDSA
    wr16(ske + 71, (uint16_t)sig_len);
    memcpy(ske + 73, sig_der, sig_len);
    dtls_send_hs(p, 12, ske, 73 + sig_len, 0, true);

    // 4. ServerHelloDone
    dtls_send_hs(p, 14, NULL, 0, 0, true);
    p->last_flight1_ms = wp_now_ms();
}

static void sctp_handle_packet(webrtc_p2p_t *p, const uint8_t *pkt, size_t len);

static void dtls_process_complete_hs(webrtc_p2p_t *p, uint8_t htype, uint16_t mseq, const uint8_t *body, uint32_t mlen) {
    if (htype == 1) { // ClientHello
        WP_LOGI("DTLS rx ClientHello (mlen=%u, got_ch=%d)", (unsigned)mlen, p->got_ch ? 1 : 0);
        if (p->got_ch) {
            // Retransmitted ClientHello -> retransmit Server Flight 1
            dtls_retransmit_flight1(p);
            return;
        }
        if (mlen < 38) return;
        memcpy(p->client_random, body + 2, 32);
        size_t pos = 34;
        if (pos >= mlen) return;
        pos += 1 + body[pos]; // session_id
        if (pos >= mlen) return;
        pos += 1 + body[pos]; // cookie
        if (pos + 2 > mlen) return;
        pos += 2 + rd16(body + pos); // cipher_suites
        if (pos >= mlen) return;
        pos += 1 + body[pos]; // compression_methods
        p->use_ems = false;
        if (pos + 2 <= mlen) {
            size_t elen = rd16(body + pos);
            pos += 2;
            size_t eend = (pos + elen <= mlen) ? pos + elen : mlen;
            while (pos + 4 <= eend) {
                uint16_t et = rd16(body + pos);
                uint16_t el = rd16(body + pos + 2);
                if (et == 0x0017) p->use_ems = true;
                pos += 4 + el;
            }
        }
        p->got_ch = true;
        p->hs_transcript_len = 0;
        p->hs_send_seq = 0;
        dtls_transcript_add(p, htype, mseq, body, mlen);
        dtls_send_server_flight1(p);
    } else if (htype == 11 || htype == 15) { // Client Certificate / CertificateVerify
        WP_LOGI("DTLS rx htype=%u (mlen=%u)", (unsigned)htype, (unsigned)mlen);
        dtls_transcript_add(p, htype, mseq, body, mlen);
    } else if (htype == 16) { // ClientKeyExchange
        WP_LOGI("DTLS rx ClientKeyExchange (mlen=%u)", (unsigned)mlen);
        if (!p->got_ch || p->got_cke || mlen < 66 || body[0] != 65 || body[1] != 0x04) return;
        dtls_transcript_add(p, htype, mseq, body, mlen);
        uint8_t pms[32];
        if (!wp_p256_ecdh(&p->ecdhe_key, body + 1, pms)) return;
        if (p->use_ems) {
            uint8_t shash[32];
            wp_sha256(p->hs_transcript, p->hs_transcript_len, shash);
            tls_prf_sha256(pms, 32, "extended master secret", shash, 32, p->master_secret, 48);
        } else {
            uint8_t seed[64];
            memcpy(seed, p->client_random, 32);
            memcpy(seed + 32, p->server_random, 32);
            tls_prf_sha256(pms, 32, "master secret", seed, 64, p->master_secret, 48);
        }
        uint8_t kseed[64], kb[40];
        memcpy(kseed, p->server_random, 32);
        memcpy(kseed + 32, p->client_random, 32);
        tls_prf_sha256(p->master_secret, 48, "key expansion", kseed, 64, kb, 40);
        memcpy(p->client_key, kb + 0, 16);
        memcpy(p->server_key, kb + 16, 16);
        memcpy(p->client_iv, kb + 32, 4);
        memcpy(p->server_iv, kb + 36, 4);
        p->got_cke = true;
    } else if (htype == 20) { // Finished (encrypted under epoch 1)
        if (!p->got_cke || !p->got_ccs || mlen != 12 || p->dtls_ready) return;
        uint8_t h1[32], want[12];
        wp_sha256(p->hs_transcript, p->hs_transcript_len, h1);
        tls_prf_sha256(p->master_secret, 48, "client finished", h1, 32, want, 12);
        if (memcmp(want, body, 12) != 0) {
            WP_LOGW("DTLS client Finished mismatch");
            return;
        }
        dtls_transcript_add(p, htype, mseq, body, mlen);
        // Send Server ChangeCipherSpec + Server Finished
        uint8_t ccs = 1;
        dtls_send_record(p, 20, 0, &ccs, 1, false);
        uint8_t h2[32], sv[12];
        wp_sha256(p->hs_transcript, p->hs_transcript_len, h2);
        tls_prf_sha256(p->master_secret, 48, "server finished", h2, 32, sv, 12);
        dtls_send_hs(p, 20, sv, 12, 1, false);
        p->dtls_ready = true;
        WP_LOGI("DTLS 1.2 handshake complete (ems=%d)", p->use_ems ? 1 : 0);
    }
}

static void dtls_handle_handshake_msg(webrtc_p2p_t *p, const uint8_t *hs, size_t len) {
    if (len < 12) return;
    uint8_t htype = hs[0];
    uint32_t mlen = rd24(hs + 1);
    uint16_t mseq = rd16(hs + 4);
    uint32_t foff = rd24(hs + 6);
    uint32_t flen = rd24(hs + 9);
    if (12 + flen > len || foff + flen > mlen) return;
    if (foff == 0 && flen == mlen) {
        dtls_process_complete_hs(p, htype, mseq, hs + 12, mlen);
        return;
    }
    // Fragmented handshake message (e.g. Chrome PQ ClientHello > MTU)
    if (mlen == 0 || mlen > WP_DTLS_RX_MAX) return;
    if (!p->hs_rx_active || p->hs_rx_seq != mseq || p->hs_rx_type != htype || p->hs_rx_mlen != mlen) {
        p->hs_rx_active = true;
        p->hs_rx_type = htype;
        p->hs_rx_seq = mseq;
        p->hs_rx_mlen = mlen;
        p->hs_rx_have = 0;
        memset(p->hs_rx_mask, 0, (mlen + 7u) / 8u);
    }
    const uint8_t *src = hs + 12;
    for (uint32_t i = 0; i < flen; ++i) {
        uint32_t idx = foff + i;
        p->hs_rx_buf[idx] = src[i];
        uint8_t bit = (uint8_t)(1u << (idx & 7u));
        if (!(p->hs_rx_mask[idx >> 3] & bit)) {
            p->hs_rx_mask[idx >> 3] |= bit;
            p->hs_rx_have++;
        }
    }
    if (p->hs_rx_have == mlen) {
        p->hs_rx_active = false;
        dtls_process_complete_hs(p, htype, mseq, p->hs_rx_buf, mlen);
    }
}

static void dtls_handle_datagram(webrtc_p2p_t *p, const uint8_t *buf, size_t len, const wp_addr_t *from, int sock) {
    if (!p->peer_valid) {
        p->peer = *from;
        p->peer_valid = true;
        p->peer_sock = sock;
    }
    size_t pos = 0;
    while (pos + 13 <= len) {
        uint8_t ctype = buf[pos];
        uint16_t epoch = rd16(buf + pos + 3);
        uint16_t rlen = rd16(buf + pos + 11);
        if (pos + 13 + rlen > len) break;
        const uint8_t *rec = buf + pos + 13;

        if (epoch == 0) {
            if (ctype == 22) {
                dtls_handle_handshake_msg(p, rec, rlen);
            } else if (ctype == 20 && rlen >= 1 && rec[0] == 1) {
                WP_LOGI("DTLS rx ChangeCipherSpec");
                p->got_ccs = true;
            } else if (ctype == 21 && rlen >= 2) {
                WP_LOGW("DTLS rx epoch-0 Alert level=%u desc=%u", (unsigned)rec[0], (unsigned)rec[1]);
            }
        } else if (epoch == 1 && p->got_cke && rlen >= 24) {
            uint8_t nonce[12], aad[13];
            uint8_t *pt = p->dtls_pt;
            size_t pt_len = rlen - 24;
            if (pt_len <= sizeof(p->dtls_pt)) {
                memcpy(nonce, p->client_iv, 4);
                memcpy(nonce + 4, rec, 8); // explicit_iv
                memcpy(aad, buf + pos + 3, 8); // epoch(2) || seq(6)
                aad[8] = ctype;
                aad[9] = buf[pos + 1];
                aad[10] = buf[pos + 2];
                wr16(aad + 11, (uint16_t)pt_len);
                if (wp_gcm_decrypt(p->client_key, nonce, aad, 13, rec + 8, rlen - 8, pt)) {
                    if (ctype == 22) {
                        dtls_handle_handshake_msg(p, pt, pt_len);
                    } else if (ctype == 23 && p->dtls_ready) {
                        sctp_handle_packet(p, pt, pt_len);
                    } else if (ctype == 21 && pt_len >= 2 && pt[1] == 0) {
                        p->peer_closed = true;
                        p->close_req = true; // close_notify
                    }
                }
            }
        }
        pos += 13 + rlen;
    }
}

// ============================================================================
// SCTP over DTLS + RFC 8832 DCEP
// ============================================================================

static void sctp_send_chunks(webrtc_p2p_t *p, uint32_t vtag, const uint8_t *chunks, size_t clen) {
    if (!p->dtls_ready || 12 + clen > 1360) return;
    uint8_t *pkt = p->sctp_tx_pkt;
    wr16(pkt + 0, p->sctp_port);
    wr16(pkt + 2, p->sctp_port);
    wr32(pkt + 4, vtag);
    wr32(pkt + 8, 0);
    memcpy(pkt + 12, chunks, clen);
    uint32_t crc = crc32c_sctp(pkt, 12 + clen);
    // SCTP checksum is little-endian on the wire (RFC 4960)
    pkt[8] = (uint8_t)(crc & 0xFFu);
    pkt[9] = (uint8_t)((crc >> 8) & 0xFFu);
    pkt[10] = (uint8_t)((crc >> 16) & 0xFFu);
    pkt[11] = (uint8_t)((crc >> 24) & 0xFFu);
    dtls_send_record(p, 23, 1, pkt, 12 + clen, false);
}

static void sctp_send_data(webrtc_p2p_t *p, uint16_t sid, uint32_t ppid, const uint8_t *data, size_t dlen) {
    if (!p->sctp_est || dlen > 1200) return;
    uint8_t *ch = p->sctp_tx_ch;
    size_t padded = (16 + dlen + 3u) & ~3u;
    memset(ch, 0, padded);
    ch[0] = 0; // DATA
    ch[1] = 0x03; // B | E (single-fragment ordered)
    wr16(ch + 2, (uint16_t)(16 + dlen));
    wr32(ch + 4, p->local_tsn++);
    wr16(ch + 8, sid);
    wr16(ch + 10, p->local_ssn[sid & 15u]++);
    wr32(ch + 12, ppid);
    if (dlen) memcpy(ch + 16, data, dlen);
    sctp_send_chunks(p, p->remote_vtag, ch, padded);
}

static void sctp_send_sack(webrtc_p2p_t *p) {
    uint8_t ch[96];
    memset(ch, 0, sizeof(ch));
    ch[0] = 3; // SACK
    ch[1] = 0;
    uint32_t rwnd = p->cfg.get_rwnd ? p->cfg.get_rwnd(p->cfg.ctx) : 65536u;
    wr32(ch + 4, p->cum_tsn);
    wr32(ch + 8, rwnd);

    // Collect gap-ack blocks for any buffered out-of-order TSNs
    uint16_t gaps = 0;
    int i = 1;
    while (i < WP_REASM_SLOTS && gaps < 16) {
        uint32_t t = p->cum_tsn + (uint32_t)i;
        wp_sctp_slot_t *s = &p->slots[t % WP_REASM_SLOTS];
        if (s->used && s->tsn == t) {
            uint16_t start = (uint16_t)i;
            while (i + 1 < WP_REASM_SLOTS) {
                uint32_t t2 = p->cum_tsn + (uint32_t)(i + 1);
                wp_sctp_slot_t *s2 = &p->slots[t2 % WP_REASM_SLOTS];
                if (s2->used && s2->tsn == t2) i++;
                else break;
            }
            wr16(ch + 16 + gaps * 4, start);
            wr16(ch + 18 + gaps * 4, (uint16_t)i);
            gaps++;
        }
        i++;
    }
    wr16(ch + 12, gaps);
    wr16(ch + 14, 0);
    wr16(ch + 2, (uint16_t)(16 + gaps * 4));
    sctp_send_chunks(p, p->remote_vtag, ch, 16 + gaps * 4);
}

static void sctp_deliver_user_msg(webrtc_p2p_t *p, uint16_t sid, uint32_t ppid, const uint8_t *data, size_t len) {
    if (ppid == 50) { // DCEP
        if (len >= 1 && data[0] == 0x03) { // DATA_CHANNEL_OPEN
            p->dc_sid = sid;
            uint8_t ack = 0x02; // DATA_CHANNEL_ACK
            sctp_send_data(p, sid, 50, &ack, 1);
            if (!p->dc_open) {
                p->dc_open = true;
                WP_LOGI("WebRTC DataChannel OPEN (sid=%u)", (unsigned)sid);
                if (p->cfg.on_open) p->cfg.on_open(p->cfg.ctx, p);
            }
        }
    } else if (ppid == 51 || ppid == 56) { // UTF-8 String (56 = empty)
        if (p->cfg.on_text && len <= WP_MSG_MAX) {
            if (data != p->msg_buf && len > 0) {
                memcpy(p->msg_buf, data, len);
            }
            p->msg_buf[len] = 0;
            p->cfg.on_text(p->cfg.ctx, p, (const char *)p->msg_buf, len);
        }
    } else if (ppid == 53 || ppid == 57) { // Binary (57 = empty)
        if (p->cfg.on_binary && p->cfg.on_binary(p->cfg.ctx, p, data, len) < 0) {
            p->close_req = true;
        }
    }
}

static void sctp_consume_ordered(webrtc_p2p_t *p, wp_sctp_slot_t *s) {
    bool is_b = (s->flags & 0x02) != 0;
    bool is_e = (s->flags & 0x01) != 0;
    if (is_b && is_e) {
        sctp_deliver_user_msg(p, s->sid, s->ppid, s->data, s->len);
        p->msg_active = false;
        p->msg_len = 0;
    } else if (is_b) {
        p->msg_active = true;
        p->msg_ppid = s->ppid;
        memcpy(p->msg_buf, s->data, s->len);
        p->msg_len = s->len;
    } else if (p->msg_active) {
        if (p->msg_len + s->len <= WP_MSG_MAX) {
            memcpy(p->msg_buf + p->msg_len, s->data, s->len);
            p->msg_len += s->len;
            if (is_e) {
                sctp_deliver_user_msg(p, s->sid, p->msg_ppid, p->msg_buf, p->msg_len);
                p->msg_active = false;
                p->msg_len = 0;
            }
        } else {
            p->msg_active = false;
            p->msg_len = 0;
        }
    }
}

static void sctp_handle_packet(webrtc_p2p_t *p, const uint8_t *pkt, size_t len) {
    if (len < 16) return;
    // Verify CRC-32C
    uint8_t *check = p->sctp_chk;
    if (len > sizeof(p->sctp_chk)) return;
    memcpy(check, pkt, len);
    uint32_t got_crc = (uint32_t)pkt[8] | ((uint32_t)pkt[9] << 8) | ((uint32_t)pkt[10] << 16) | ((uint32_t)pkt[11] << 24);
    memset(check + 8, 0, 4);
    if (crc32c_sctp(check, len) != got_crc) return;

    size_t pos = 12;
    bool need_sack = false;
    while (pos + 4 <= len) {
        uint8_t ctype = pkt[pos];
        uint8_t cflags = pkt[pos + 1];
        uint16_t clen = rd16(pkt + pos + 2);
        if (clen < 4 || pos + clen > len) break;
        const uint8_t *cval = pkt + pos + 4;
        size_t cvlen = clen - 4;

        if (ctype == 1 && cvlen >= 16) { // INIT -> INIT-ACK
            p->remote_vtag = rd32(cval + 0);
            uint32_t peer_tsn = rd32(cval + 12);
            p->cum_tsn = peer_tsn - 1u;
            p->cum_tsn_init = true;
            wp_random((uint8_t *)&p->local_vtag, 4);
            if (!p->local_vtag) p->local_vtag = 0x12345678u;
            p->local_tsn = 1;
            memset(p->local_ssn, 0, sizeof(p->local_ssn));

            uint8_t ack[64];
            memset(ack, 0, sizeof(ack));
            ack[0] = 2; // INIT-ACK
            wr16(ack + 2, 20 + 16); // header(20) + State Cookie param(16)
            wr32(ack + 4, p->local_vtag);
            wr32(ack + 8, 65536u); // a_rwnd (< WP_REASM_SLOTS * MTU)
            wr16(ack + 12, 16); // outbound streams
            wr16(ack + 14, 16); // inbound streams
            wr32(ack + 16, p->local_tsn);
            // Parameter 7: State Cookie (12 bytes value)
            wr16(ack + 20, 7);
            wr16(ack + 22, 16);
            memcpy(ack + 24, "ONEPRINTCOOK", 12);
            sctp_send_chunks(p, p->remote_vtag, ack, 36);
        } else if (ctype == 10) { // COOKIE-ECHO -> COOKIE-ACK
            p->sctp_est = true;
            uint8_t cack[4] = {11, 0, 0, 4};
            sctp_send_chunks(p, p->remote_vtag, cack, 4);
        } else if (ctype == 4) { // HEARTBEAT -> HEARTBEAT-ACK
            uint8_t hb[256];
            if (clen <= sizeof(hb)) {
                memcpy(hb, pkt + pos, clen);
                hb[0] = 5;
                size_t padded = (clen + 3u) & ~3u;
                while (clen < padded) hb[clen++] = 0;
                sctp_send_chunks(p, p->remote_vtag, hb, padded);
            }
        } else if (ctype == 7) { // SHUTDOWN -> SHUTDOWN-ACK
            uint8_t sack[4] = {8, 0, 0, 4};
            sctp_send_chunks(p, p->remote_vtag, sack, 4);
            p->peer_closed = true;
            p->close_req = true;
        } else if (ctype == 0 && cvlen >= 12) { // DATA
            uint32_t tsn = rd32(cval + 0);
            uint16_t sid = rd16(cval + 4);
            uint32_t ppid = rd32(cval + 8);
            const uint8_t *ud = cval + 12;
            size_t ulen = cvlen - 12;
            need_sack = true;
            if (!p->cum_tsn_init) { p->cum_tsn = tsn - 1u; p->cum_tsn_init = true; }
            int32_t diff = (int32_t)(tsn - p->cum_tsn);
            if (diff == 1) {
                if (ulen <= WP_REASM_SLOT_MAX) {
                    wp_sctp_slot_t *in_slot = &p->sctp_in_slot;
                    in_slot->used = true;
                    in_slot->tsn = tsn;
                    in_slot->len = (uint16_t)ulen;
                    in_slot->flags = cflags;
                    in_slot->ppid = ppid;
                    in_slot->sid = sid;
                    if (ulen) memcpy(in_slot->data, ud, ulen);
                    p->cum_tsn = tsn;
                    sctp_consume_ordered(p, in_slot);
                    // Drain any contiguous buffered TSNs
                    for (;;) {
                        uint32_t nxt = p->cum_tsn + 1u;
                        wp_sctp_slot_t *s = &p->slots[nxt % WP_REASM_SLOTS];
                        if (!s->used || s->tsn != nxt) break;
                        p->cum_tsn = nxt;
                        sctp_consume_ordered(p, s);
                        s->used = false;
                    }
                }
            } else if (diff > 1 && diff < WP_REASM_SLOTS && ulen <= WP_REASM_SLOT_MAX) {
                wp_sctp_slot_t *s = &p->slots[tsn % WP_REASM_SLOTS];
                if (!s->used || s->tsn != tsn) {
                    s->used = true;
                    s->tsn = tsn;
                    s->len = (uint16_t)ulen;
                    s->flags = cflags;
                    s->ppid = ppid;
                    s->sid = sid;
                    memcpy(s->data, ud, ulen);
                }
            }
        }
        pos += (clen + 3u) & ~3u;
    }
    if (need_sack && p->sctp_est) sctp_send_sack(p);
}

// ============================================================================
// SDP Offer Parser & SDP Answer Builder
// ============================================================================

static void parse_offer_sdp(webrtc_p2p_t *p, const char *sdp) {
    strcpy(p->mid, "0");
    p->sctp_port = 5000;
    const char *line = sdp;
    while (line && *line) {
        const char *eol = strpbrk(line, "\r\n");
        size_t llen = eol ? (size_t)(eol - line) : strlen(line);
        char buf[256];
        if (llen >= sizeof(buf)) llen = sizeof(buf) - 1;
        memcpy(buf, line, llen);
        buf[llen] = 0;

        if (!strncmp(buf, "a=ice-ufrag:", 12) && !p->remote_ufrag[0]) {
            snprintf(p->remote_ufrag, sizeof(p->remote_ufrag), "%.63s", buf + 12);
        } else if (!strncmp(buf, "a=ice-pwd:", 10) && !p->remote_pwd[0]) {
            snprintf(p->remote_pwd, sizeof(p->remote_pwd), "%.127s", buf + 10);
        } else if (!strncmp(buf, "a=mid:", 6)) {
            snprintf(p->mid, sizeof(p->mid), "%.31s", buf + 6);
        } else if (!strncmp(buf, "a=sctp-port:", 12)) {
            int sp = atoi(buf + 12);
            if (sp > 0 && sp <= 65535) p->sctp_port = (uint16_t)sp;
        } else if (!strncmp(buf, "a=candidate:", 12) && p->n_remote_cands < WP_MAX_REMOTE_CANDS) {
            // a=candidate:<found> <comp> <proto> <prio> <ip> <port> typ <type> ...
            char fnd[64], proto[16], ip[64];
            int comp = 0, port = 0;
            unsigned prio = 0;
            if (sscanf(buf + 12, "%63s %d %15s %u %63s %d", fnd, &comp, proto, &prio, ip, &port) == 6 &&
                comp == 1 && strcasecmp(proto, "udp") == 0 && port > 0 && port <= 65535) {
                wp_addr_t cand;
                memset(&cand, 0, sizeof(cand));
                struct in_addr a4;
                struct in6_addr a6;
                if (inet_pton(AF_INET, ip, &a4) == 1) {
                    struct sockaddr_in *sin = (struct sockaddr_in *)&cand.addr;
                    sin->sin_family = AF_INET;
                    sin->sin_port = htons((uint16_t)port);
                    sin->sin_addr = a4;
                    cand.len = sizeof(*sin);
                    cand.family = AF_INET;
                    p->remote_cands[p->n_remote_cands++] = cand;
                } else if (inet_pton(AF_INET6, ip, &a6) == 1) {
                    struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)&cand.addr;
                    sin6->sin6_family = AF_INET6;
                    sin6->sin6_port = htons((uint16_t)port);
                    sin6->sin6_addr = a6;
                    cand.len = sizeof(*sin6);
                    cand.family = AF_INET6;
                    p->remote_cands[p->n_remote_cands++] = cand;
                }
            }
        }
        line = eol;
        while (line && (*line == '\r' || *line == '\n')) line++;
    }
}

static bool get_local_ipv4(const webrtc_p2p_cfg_t *cfg, char out[48]) {
    if (cfg->override_ipv4 && cfg->override_ipv4[0]) {
        snprintf(out, 48, "%s", cfg->override_ipv4);
        return true;
    }
#ifdef ESP_PLATFORM
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (sta && esp_netif_get_ip_info(sta, &info) == ESP_OK && info.ip.addr != 0) {
        struct in_addr a = {.s_addr = info.ip.addr};
        return inet_ntop(AF_INET, &a, out, 48) != NULL;
    }
#else
    strcpy(out, "127.0.0.1");
    return true;
#endif
    return false;
}

static bool get_local_global_ipv6(char out[64]) {
#ifdef ESP_PLATFORM
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_ip6_addr_t addrs[4];
    int n = sta ? esp_netif_get_all_ip6(sta, addrs) : 0;
    for (int i = 0; i < n; ++i) {
        const uint8_t *b = (const uint8_t *)&addrs[i].addr;
        // Global unicast 2000::/3
        if ((b[0] & 0xE0u) == 0x20u) {
            struct in6_addr a6;
            memcpy(&a6, addrs[i].addr, 16);
            if (inet_ntop(AF_INET6, &a6, out, 64)) return true;
        }
    }
#else
    (void)out;
#endif
    return false;
}

// ============================================================================
// Public API
// ============================================================================

webrtc_p2p_t *webrtc_p2p_create(const webrtc_p2p_cfg_t *cfg,
                                const char *offer_sdp,
                                char *answer_out,
                                size_t answer_cap) {
    if (!cfg || !offer_sdp || !answer_out || answer_cap < 512) return NULL;
    webrtc_p2p_t *p = (webrtc_p2p_t *)wp_calloc_bulk(1, sizeof(*p));
    if (!p) return NULL;
    p->cfg = *cfg;
    p->sock4 = -1;
    p->sock6 = -1;

    parse_offer_sdp(p, offer_sdp);
    if (!p->remote_ufrag[0] || !p->remote_pwd[0]) {
        webrtc_p2p_destroy(p);
        return NULL;
    }
    wp_rand_token(p->local_ufrag, 8);
    wp_rand_token(p->local_pwd, 24);

    if (!wp_p256_gen(&p->cert_key, p->cert_pub, false) ||
        !wp_p256_gen(&p->ecdhe_key, p->ecdhe_pub, true) ||
        !build_self_signed_cert(&p->cert_key, p->cert_pub, p->cert_der, &p->cert_len, p->fp_hex)) {
        webrtc_p2p_destroy(p);
        return NULL;
    }

    // Bind IPv4 UDP socket
    p->sock4 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (p->sock4 < 0) { webrtc_p2p_destroy(p); return NULL; }
    int rcvbuf = 262144;
    setsockopt(p->sock4, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    struct sockaddr_in b4;
    memset(&b4, 0, sizeof(b4));
    b4.sin_family = AF_INET;
    b4.sin_addr.s_addr = htonl(INADDR_ANY);
    b4.sin_port = htons(cfg->bind_port);
    if (bind(p->sock4, (struct sockaddr *)&b4, sizeof(b4)) < 0) { webrtc_p2p_destroy(p); return NULL; }
    socklen_t b4len = sizeof(b4);
    if (getsockname(p->sock4, (struct sockaddr *)&b4, &b4len) < 0) { webrtc_p2p_destroy(p); return NULL; }
    p->port4 = ntohs(b4.sin_port);

    // Optional IPv6 UDP socket
    char ip6[64] = "";
    if (get_local_global_ipv6(ip6)) {
        p->sock6 = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (p->sock6 >= 0) {
            int one = 1;
            setsockopt(p->sock6, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
            struct sockaddr_in6 b6;
            memset(&b6, 0, sizeof(b6));
            b6.sin6_family = AF_INET6;
            b6.sin6_port = 0;
            if (bind(p->sock6, (struct sockaddr *)&b6, sizeof(b6)) == 0) {
                socklen_t b6len = sizeof(b6);
                if (getsockname(p->sock6, (struct sockaddr *)&b6, &b6len) == 0)
                    p->port6 = ntohs(b6.sin6_port);
            } else {
                close(p->sock6);
                p->sock6 = -1;
            }
        }
    }

    char lan4[48] = "", srflx4[48] = "";
    uint16_t srflx_port = 0;
    bool has_lan4 = get_local_ipv4(cfg, lan4);
    bool has_srflx = !cfg->disable_stun && stun_discover_srflx(p->sock4, srflx4, &srflx_port);

    char cands[512] = "";
    size_t cl = 0;
    if (has_lan4) {
        cl += (size_t)snprintf(cands + cl, sizeof(cands) - cl,
                               "a=candidate:1 1 udp 2122260223 %s %u typ host\r\n",
                               lan4, (unsigned)p->port4);
    }
    if (p->sock6 >= 0 && ip6[0] && cl < sizeof(cands)) {
        cl += (size_t)snprintf(cands + cl, sizeof(cands) - cl,
                               "a=candidate:2 1 udp 2122252543 %s %u typ host\r\n",
                               ip6, (unsigned)p->port6);
    }
    if (has_srflx && (!has_lan4 || strcmp(srflx4, lan4) != 0 || srflx_port != p->port4) && cl < sizeof(cands)) {
        cl += (size_t)snprintf(cands + cl, sizeof(cands) - cl,
                               "a=candidate:3 1 udp 1686052607 %s %u typ srflx raddr %s rport %u\r\n",
                               srflx4, (unsigned)srflx_port, has_lan4 ? lan4 : "0.0.0.0", (unsigned)p->port4);
    }

    int n = snprintf(answer_out, answer_cap,
                     "v=0\r\n"
                     "o=- 42 2 IN IP4 127.0.0.1\r\n"
                     "s=-\r\n"
                     "t=0 0\r\n"
                     "a=group:BUNDLE %s\r\n"
                     "m=application %u UDP/DTLS/SCTP webrtc-datachannel\r\n"
                     "c=IN IP4 %s\r\n"
                     "a=ice-ufrag:%s\r\n"
                     "a=ice-pwd:%s\r\n"
                     "a=fingerprint:sha-256 %s\r\n"
                     "a=setup:passive\r\n"
                     "a=mid:%s\r\n"
                     "a=sctp-port:%u\r\n"
                     "a=max-message-size:65536\r\n"
                     "%s"
                     "a=end-of-candidates\r\n",
                     p->mid, (unsigned)p->port4, has_lan4 ? lan4 : "0.0.0.0",
                     p->local_ufrag, p->local_pwd, p->fp_hex, p->mid,
                     (unsigned)p->sctp_port, cands);
    if (n <= 0 || (size_t)n >= answer_cap) {
        webrtc_p2p_destroy(p);
        return NULL;
    }
    return p;
}

int webrtc_p2p_send_text(webrtc_p2p_t *p, const char *text, size_t len) {
    if (!p || !p->dc_open || !text || len > 1200) return -1;
    sctp_send_data(p, p->dc_sid, 51, (const uint8_t *)text, len);
    return 0;
}

void webrtc_p2p_request_close(webrtc_p2p_t *p) {
    if (p) p->close_req = true;
}

void webrtc_p2p_request_handoff(webrtc_p2p_t *p) {
    if (p) p->handoff_req = true;
}

bool webrtc_p2p_peer_closed(const webrtc_p2p_t *p) {
    return !p || p->peer_closed;
}

int webrtc_p2p_poll(webrtc_p2p_t *p, uint32_t wait_ms) {
    if (!p) return -1;
    bool was_close_req = p->close_req;
    uint64_t now = wp_now_ms();

    // Active outbound ICE STUN hole-punching every 150ms until DTLS completes
    if (!p->dtls_ready && p->n_remote_cands > 0 && now - p->last_punch_ms >= 150) {
        for (int i = 0; i < p->n_remote_cands; ++i)
            stun_send_binding_req(p, &p->remote_cands[i]);
        p->last_punch_ms = now;
    }
    // DTLS flight 1 retransmission every 400ms
    if (p->got_ch && !p->got_cke && now - p->last_flight1_ms >= 400) {
        dtls_retransmit_flight1(p);
    }

    int total_rx = 0;
    uint32_t cur_wait = wait_ms;
    for (int iter = 0; iter < 16 && !p->peer_closed; ++iter) {
        if (!was_close_req && p->close_req) break;
        fd_set rfds;
        FD_ZERO(&rfds);
        int maxfd = -1;
        if (p->sock4 >= 0) { FD_SET(p->sock4, &rfds); if (p->sock4 > maxfd) maxfd = p->sock4; }
        if (p->sock6 >= 0) { FD_SET(p->sock6, &rfds); if (p->sock6 > maxfd) maxfd = p->sock6; }
        if (maxfd < 0) return -1;
        struct timeval tv = {.tv_sec = (long)(cur_wait / 1000u), .tv_usec = (long)((cur_wait % 1000u) * 1000u)};
        int r = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) break;
        cur_wait = 0;

        int socks[2] = {p->sock4, p->sock6};
        for (int si = 0; si < 2; ++si) {
            int s = socks[si];
            if (s < 0 || !FD_ISSET(s, &rfds)) continue;
            wp_addr_t from;
            memset(&from, 0, sizeof(from));
            from.len = sizeof(from.addr);
            int n = (int)recvfrom(s, (char *)p->rx_buf, sizeof(p->rx_buf), 0, (struct sockaddr *)&from.addr, &from.len);
            if (n <= 0) continue;
            from.family = from.addr.ss_family;
            p->last_rx_ms = wp_now_ms();
            total_rx++;
            // RFC 7983 demultiplexing
            if (p->rx_buf[0] <= 3) {
                stun_handle_packet(p, p->rx_buf, (size_t)n, &from, s);
            } else if (p->rx_buf[0] >= 20 && p->rx_buf[0] <= 63) {
                dtls_handle_datagram(p, p->rx_buf, (size_t)n, &from, s);
            }
        }
    }
    return total_rx;
}

int webrtc_p2p_run(webrtc_p2p_t *p, uint32_t connect_timeout_ms, uint32_t idle_timeout_ms) {
    if (!p) return -1;
    uint64_t start_ms = wp_now_ms();
    p->last_rx_ms = start_ms;

    while (!p->close_req && !p->handoff_req && !p->peer_closed) {
        if (p->cfg.stop && p->cfg.stop(p->cfg.ctx)) return -1;
        uint64_t now = wp_now_ms();
        if (!p->dc_open && now - start_ms >= connect_timeout_ms) {
            WP_LOGW("P2P connect timeout (%ums, peer=%d, ch=%d, cke=%d, ccs=%d, dtls=%d, sctp=%d)",
                    (unsigned)connect_timeout_ms, p->peer_valid ? 1 : 0, p->got_ch ? 1 : 0,
                    p->got_cke ? 1 : 0, p->got_ccs ? 1 : 0, p->dtls_ready ? 1 : 0, p->sctp_est ? 1 : 0);
            return -1;
        }
        if (p->dc_open && now - p->last_rx_ms >= idle_timeout_ms) {
            WP_LOGW("P2P idle timeout");
            return -1;
        }
        if (webrtc_p2p_poll(p, 50) < 0) return -1;
    }
    return 0;
}

void webrtc_p2p_destroy(webrtc_p2p_t *p) {
    if (!p) return;
    if (p->sock4 >= 0) close(p->sock4);
    if (p->sock6 >= 0) close(p->sock6);
    wp_p256_free(&p->cert_key);
    wp_p256_free(&p->ecdhe_key);
    memset(p, 0, sizeof(*p));
    free(p);
}
