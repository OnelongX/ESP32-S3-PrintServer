// Portable C11 host regression suite for OnePrint Remote Print v1 (pb_remote.c).
// Exercises OPR1 envelope parsing, RFC 5869 HKDF-SHA256 header binding, chunked
// authenticated decryption & tamper/reorder/truncation rejection, multi-chunk HTTP
// Range streaming + multi-copy rewind into generic-pcl5e, WSS JSON job dispatch/cancel,
// and /api/settings/remote HTTP status without requiring OpenSSL, libcurl, or sockets.
#define PB_REMOTE 1
#define PB_REMOTE_EXTERNAL_PAL 1

#include "../components/oneprint_remote/src/pb_remote.c"

#include <assert.h>

extern const printer_driver_t generic_pcl5e_driver;

// ============================================================================
// Pure-C RFC 6234 SHA-256 & RFC 2104 HMAC-SHA256 (verified against RFC 4231)

static const uint32_t SHA256_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void sha256_block(uint32_t st[8], const uint8_t blk[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = be32(blk + i * 4);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    uint32_t e = st[4], f = st[5], g = st[6], h = st[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + SHA256_K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

static void sha256_buf(const uint8_t *data, size_t len, uint8_t out[32])
{
    uint32_t st[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    uint8_t blk[64];
    size_t off = 0;
    while (off + 64 <= len) {
        sha256_block(st, data + off);
        off += 64;
    }
    size_t rem = len - off;
    memset(blk, 0, sizeof(blk));
    if (rem) memcpy(blk, data + off, rem);
    blk[rem] = 0x80u;
    if (rem >= 56) {
        sha256_block(st, blk);
        memset(blk, 0, sizeof(blk));
    }
    uint64_t bits = (uint64_t)len * 8u;
    for (int i = 0; i < 8; i++)
        blk[56 + i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_block(st, blk);
    for (int i = 0; i < 8; i++)
        put_be32(out + i * 4, st[i]);
}

bool pb_pal_hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t mac_out[32])
{
    if (!mac_out) return false;
    uint8_t kblk[64];
    memset(kblk, 0, sizeof(kblk));
    if (key_len > 64) {
        sha256_buf(key, key_len, kblk);
    } else if (key_len) {
        memcpy(kblk, key, key_len);
    }
    uint8_t *inner = malloc(64 + data_len);
    if (!inner) return false;
    for (int i = 0; i < 64; i++) inner[i] = kblk[i] ^ 0x36u;
    if (data_len) memcpy(inner + 64, data, data_len);
    uint8_t ihash[32];
    sha256_buf(inner, 64 + data_len, ihash);
    free(inner);

    uint8_t outer[64 + 32];
    for (int i = 0; i < 64; i++) outer[i] = kblk[i] ^ 0x5cu;
    memcpy(outer + 64, ihash, 32);
    sha256_buf(outer, sizeof(outer), mac_out);
    return true;
}

// ============================================================================
// Deterministic Test PAL (AEAD + ECDH + in-memory HTTP Range + slot mock)

struct pb_pal_key { uint8_t priv[32]; };
struct pb_pal_sync { int locks; };
struct pb_pal_http { const uint8_t *blob; size_t len; };

static struct {
    const uint8_t *blob;
    size_t blob_len;
    unsigned http_opens;
    unsigned range_fetches;
    unsigned slot_waits;
    unsigned slot_releases;
    unsigned slot_opens;
    unsigned slot_closes;
    bool slot_last_link_ok;
    bool slot_busy;
    bool cancel_on_chunk1;
    uint8_t *wire_out;
    size_t wire_len, wire_cap;
    char http_status[64];
    char http_body[1024];
} M;

void *pb_pal_calloc_large(size_t nmemb, size_t size) { return calloc(nmemb, size); }
void *pb_pal_realloc_large(void *ptr, size_t size) { return realloc(ptr, size); }
void pb_pal_free(void *ptr) { free(ptr); }
void pb_pal_zeroize(void *buf, size_t len)
{
    volatile uint8_t *p = buf;
    for (size_t i = 0; i < len; i++) p[i] = 0;
}
bool pb_pal_clock_valid(void) { return true; }
void pb_pal_sleep_ms(uint32_t ms) { (void)ms; }
bool pb_pal_load_identity(char b[65], char r[28], char s[136], pb_pal_key_t **k)
{ (void)b; (void)r; (void)s; (void)k; return false; }
void pb_pal_free_key(pb_pal_key_t *key) { free(key); }
bool pb_pal_random(uint8_t *out, size_t len) { memset(out, 0x42, len); return true; }
bool pb_pal_ws_compute_accept(const uint8_t n[16], char k[32], char a[32])
{ (void)n; snprintf(k, 32, "testkey"); snprintf(a, 32, "testacc"); return true; }

bool pb_pal_ecdh_p256(const pb_pal_key_t *device_key,
                      const uint8_t peer_uncompressed[65],
                      uint8_t shared_out[32])
{
    if (!device_key || !peer_uncompressed || peer_uncompressed[0] != 0x04) return false;
    return pb_pal_hmac_sha256(device_key->priv, 32, peer_uncompressed, 65, shared_out);
}

// Deterministic authenticated stream cipher for host PAL testing:
// keystream block i = HMAC-SHA256(cek, nonce || be32(i));
// tag = HMAC-SHA256(cek, nonce || be32(aad_len) || aad || ct)[0..15].
static void test_aead_stream(const uint8_t cek[16], const uint8_t nonce[12],
                             const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t msg[16], ks[32];
    memcpy(msg, nonce, 12);
    for (size_t off = 0, blk = 0; off < len; off += 32, blk++) {
        put_be32(msg + 12, (uint32_t)blk);
        assert(pb_pal_hmac_sha256(cek, 16, msg, sizeof(msg), ks));
        size_t take = (len - off < 32) ? (len - off) : 32;
        for (size_t i = 0; i < take; i++)
            out[off + i] = in[off + i] ^ ks[i];
    }
}

static void test_aead_tag(const uint8_t cek[16], const uint8_t nonce[12],
                          const uint8_t *aad, size_t aad_len,
                          const uint8_t *ct, size_t ct_len, uint8_t tag[16])
{
    size_t total = 12 + 4 + aad_len + ct_len;
    uint8_t *buf = malloc(total);
    assert(buf);
    memcpy(buf, nonce, 12);
    put_be32(buf + 12, (uint32_t)aad_len);
    if (aad_len) memcpy(buf + 16, aad, aad_len);
    if (ct_len) memcpy(buf + 16 + aad_len, ct, ct_len);
    uint8_t mac[32];
    assert(pb_pal_hmac_sha256(cek, 16, buf, total, mac));
    memcpy(tag, mac, 16);
    free(buf);
}

static void test_aead_encrypt_chunk(const uint8_t cek[16], const uint8_t base_nonce[12],
                                    const uint8_t job_uuid[16], uint32_t chunk_idx, bool is_final,
                                    const uint8_t *plain, size_t plain_len, uint8_t *wire_out)
{
    uint8_t nonce[12], idx_be[4], aad[21];
    memcpy(nonce, base_nonce, 12);
    put_be32(idx_be, chunk_idx);
    for (int i = 0; i < 4; i++) nonce[8 + i] ^= idx_be[i];
    memcpy(aad, job_uuid, 16);
    memcpy(aad + 16, idx_be, 4);
    aad[20] = is_final ? 1u : 0u;
    test_aead_stream(cek, nonce, plain, wire_out, plain_len);
    test_aead_tag(cek, nonce, aad, sizeof(aad), wire_out, plain_len, wire_out + plain_len);
}

bool pb_pal_aes128_gcm_decrypt(const uint8_t cek[16], const uint8_t nonce[12],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *ct, size_t ct_len,
                               const uint8_t tag[16], uint8_t *plain_out)
{
    uint8_t expected[16];
    test_aead_tag(cek, nonce, aad, aad_len, ct, ct_len, expected);
    uint8_t diff = 0;
    for (int i = 0; i < 16; i++) diff |= (uint8_t)(expected[i] ^ tag[i]);
    if (diff != 0) return false;
    test_aead_stream(cek, nonce, ct, plain_out, ct_len);
    return true;
}

pb_pal_wake_t *pb_pal_wake_create(void) { return NULL; }
void pb_pal_wake_signal(pb_pal_wake_t *w) { (void)w; }
void pb_pal_wake_destroy(pb_pal_wake_t *w) { (void)w; }
pb_pal_tls_t *pb_pal_tls_connect(const char *h, const char *p, const char *c, uint32_t t)
{ (void)h; (void)p; (void)c; (void)t; return NULL; }
int pb_pal_tls_write_all(pb_pal_tls_t *t, const void *b, size_t l) { (void)t; (void)b; (void)l; return -1; }
int pb_pal_tls_read_some(pb_pal_tls_t *t, void *b, size_t l) { (void)t; (void)b; (void)l; return PB_PAL_IO_ERR; }
bool pb_pal_tls_set_read_timeout(pb_pal_tls_t *t, uint32_t m) { (void)t; (void)m; return false; }
int pb_pal_tls_wait(pb_pal_tls_t *t, pb_pal_wake_t *w, uint32_t m, bool *r)
{ (void)t; (void)w; (void)m; (void)r; return -1; }
void pb_pal_tls_close(pb_pal_tls_t *t) { (void)t; }

pb_pal_http_t *pb_pal_http_open(const char *url, const char *ca_file, uint32_t ct, uint32_t io)
{
    (void)url; (void)ca_file; (void)ct; (void)io;
    M.http_opens++;
    pb_pal_http_t *h = calloc(1, sizeof(*h));
    h->blob = M.blob;
    h->len = M.blob_len;
    return h;
}

bool pb_pal_http_fetch_range(pb_pal_http_t *h, uint64_t start, uint64_t end,
                             uint8_t *dst, size_t expected_len)
{
    M.range_fetches++;
    if (M.cancel_on_chunk1 && start > PB_REMOTE_HDR_LEN) {
        atomic_store(&R.cancel_active, true);
        return false;
    }
    if (!h || !h->blob || end < start || (size_t)(end - start + 1) != expected_len || end >= h->len)
        return false;
    memcpy(dst, h->blob + start, expected_len);
    return true;
}

void pb_pal_http_close(pb_pal_http_t *h) { free(h); }
int pb_pal_https_post_json(const char *u, const char *c, const char *b, const char *j,
                           char *ro, size_t rc, size_t *rl)
{ (void)u; (void)c; (void)b; (void)j; (void)ro; (void)rc; (void)rl; return 200; }

pb_pal_sync_t *pb_pal_sync_create(void) { return calloc(1, sizeof(pb_pal_sync_t)); }
void pb_pal_sync_lock(pb_pal_sync_t *s) { if (s) s->locks++; }
void pb_pal_sync_unlock(pb_pal_sync_t *s) { if (s) s->locks--; }
void pb_pal_sync_wait(pb_pal_sync_t *s, uint32_t m) { (void)s; (void)m; }
void pb_pal_sync_notify_all(pb_pal_sync_t *s) { (void)s; }
void pb_pal_sync_destroy(pb_pal_sync_t *s) { free(s); }
pb_pal_thread_t *pb_pal_thread_start(const char *n, pb_pal_thread_role_t r, void (*f)(void *), void *a)
{ (void)n; (void)r; (void)f; (void)a; return NULL; }
void pb_pal_thread_join(pb_pal_thread_t *th) { (void)th; }

uint64_t pb_now_ms(void) { return 1000; }
bool pb_slot_wait(unsigned slot, pb_usb_owner_t owner, unsigned timeout_ms,
                  pb_usb_cancel_fn cancelled, void *ctx)
{
    (void)slot; (void)owner; (void)timeout_ms;
    M.slot_waits++;
    if (M.slot_busy) return false;
    return !(cancelled && cancelled(ctx));
}
void pb_slot_release(unsigned slot, pb_usb_owner_t owner)
{ (void)slot; (void)owner; M.slot_releases++; }

void airprint_http_close_after_response(airprint_http_t *h) { (void)h; }
int airprint_http_read_body(airprint_http_t *h, void *buf, size_t max)
{ (void)h; if (buf && max) ((char *)buf)[0] = 0; return 0; }
void airprint_http_send_ex(airprint_http_t *h, const char *status, const char *ctype,
                           const char *extra, const void *body, size_t len)
{
    (void)h; (void)ctype; (void)extra;
    snprintf(M.http_status, sizeof(M.http_status), "%s", status ? status : "");
    size_t copy = len < sizeof(M.http_body) - 1 ? len : sizeof(M.http_body) - 1;
    if (body && copy) memcpy(M.http_body, body, copy);
    M.http_body[copy] = 0;
}

static bool mock_probe_slot(void *ctx, unsigned slot, pb_usb_printer_t *out, const printer_driver_t **drv_out)
{
    (void)ctx;
    if (slot != 0) return false;
    if (out) {
        memset(out, 0, sizeof(*out));
        snprintf(out->device_id, sizeof(out->device_id), "MFG:HP;MDL:LaserJet P2055dn;CMD:PCL;");
    }
    if (drv_out) *drv_out = &generic_pcl5e_driver;
    return true;
}

static int mock_slot_open(void *ctx, unsigned slot, const printer_driver_t *drv)
{ (void)ctx; (void)slot; (void)drv; M.slot_opens++; return 0; }

static int mock_slot_write(void *ctx, unsigned slot, const uint8_t *data, size_t len)
{
    (void)ctx; (void)slot;
    if (M.wire_len + len > M.wire_cap) {
        size_t cap = M.wire_cap ? M.wire_cap * 2 : 65536;
        while (cap < M.wire_len + len) cap *= 2;
        uint8_t *p = realloc(M.wire_out, cap);
        assert(p);
        M.wire_out = p;
        M.wire_cap = cap;
    }
    memcpy(M.wire_out + M.wire_len, data, len);
    M.wire_len += len;
    return 0;
}

static void mock_slot_close(void *ctx, unsigned slot, bool link_ok)
{ (void)ctx; (void)slot; M.slot_closes++; M.slot_last_link_ok = link_ok; }

// ============================================================================
// Test helpers & scenarios

static void build_valid_hdr(uint8_t raw[PB_REMOTE_HDR_LEN], const uint8_t uuid[16],
                            uint16_t copies, uint8_t flags, uint64_t total_plain, uint32_t chunk_plain)
{
    memset(raw, 0, PB_REMOTE_HDR_LEN);
    memcpy(raw, "OPR1", 4);
    raw[4] = 1;
    raw[5] = flags;
    raw[6] = (uint8_t)(copies >> 8);
    raw[7] = (uint8_t)copies;
    memcpy(raw + 8, uuid, 16);
    raw[24] = 0x04;
    for (int i = 1; i < 65; i++) raw[24 + i] = (uint8_t)(0x10 + i);
    for (int i = 0; i < 8; i++) raw[92 + i] = (uint8_t)(total_plain >> (56 - 8 * i));
    put_be32(raw + 100, chunk_plain);
}

// Build a synthetic 300 dpi A4 8-bit grayscale URF document (> 64 KiB so it spans 2 chunks).
static uint8_t *build_large_urf(size_t *out_len)
{
    const uint32_t w = 2480, h = 3508, dpi = 300;
    size_t cap = 128 * 1024;
    uint8_t *u = calloc(1, cap);
    assert(u);
    size_t p = 0;
    memcpy(u + p, "UNIRAST\0", 8); p += 8;
    put_be32(u + p, 1); p += 4; // 1 page
    uint8_t ph[32] = {0};
    ph[0] = 8; ph[1] = 0; // 8-bit gray
    put_be32(ph + 12, w);
    put_be32(ph + 16, h);
    put_be32(ph + 20, dpi);
    memcpy(u + p, ph, 32); p += 32;
    // Emit 260 non-blank rows with alternating literal bytes (~75 KiB > 65536 chunk) + rest blank.
    for (uint32_t y = 0; y < 260; y++) {
        u[p++] = 0; // repeat 1 row
        uint32_t x = 0;
        while (x < 256) {
            u[p++] = (uint8_t)(257 - 128); // 128 literal pixels
            for (int k = 0; k < 128; k++)
                u[p++] = (uint8_t)(((y * 13 + x + (uint32_t)k) & 1) ? 0x20 : 0xe0);
            x += 128;
        }
        u[p++] = 0x80; // rest of row white
    }
    uint32_t rem = h - 260;
    while (rem > 0) {
        uint32_t r = rem > 256 ? 256 : rem;
        u[p++] = (uint8_t)(r - 1);
        u[p++] = 0x80;
        rem -= r;
    }
    assert(p > PB_REMOTE_CHUNK_PLAIN && p < cap);
    *out_len = p;
    return u;
}

static void test_hmac_rfc4231(void)
{
    // RFC 4231 Test Case 2: Key = "Jefe", Data = "what do ya want for nothing?"
    static const uint8_t want[32] = {
        0x5b,0xdc,0xc1,0x46,0xbf,0x60,0x75,0x4e,0x6a,0x04,0x24,0x26,0x08,0x95,0x75,0xc7,
        0x5a,0x00,0x3f,0x08,0x9d,0x27,0x39,0x83,0x9d,0xec,0x58,0xb9,0x64,0xec,0x38,0x43,
    };
    uint8_t mac[32];
    assert(pb_pal_hmac_sha256((const uint8_t *)"Jefe", 4,
                              (const uint8_t *)"what do ya want for nothing?", 28, mac));
    assert(memcmp(mac, want, 32) == 0);
}

static void test_header_and_crypto(void)
{
    const uint8_t uuid[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    uint8_t raw[PB_REMOTE_HDR_LEN];
    pb_remote_hdr_t hdr;
    build_valid_hdr(raw, uuid, 2, 0x05, 100000, 65536);
    assert(pb_remote_parse_hdr(raw, &hdr));
    assert(hdr.version == 1 && hdr.sides == 1 && hdr.force_mono && hdr.copies == 2 &&
           hdr.total_plain_len == 100000 && hdr.chunk_plain_len == 65536);

    // 11 negative header checks
    uint8_t bad[PB_REMOTE_HDR_LEN];
    memcpy(bad, raw, sizeof(bad)); bad[0] = 'X'; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); bad[4] = 2; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); bad[5] = 0x08; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); bad[5] = 0x03; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); bad[6] = 0; bad[7] = 0; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); bad[6] = 0; bad[7] = 100; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); bad[24] = 0x02; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); bad[90] = 1; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); bad[107] = 1; assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); put_be32(bad + 100, 32768); assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad)); memset(bad + 92, 0, 8); assert(!pb_remote_parse_hdr(bad, &hdr));
    memcpy(bad, raw, sizeof(bad));
    uint64_t huge = PB_REMOTE_MAX_JOB_BYTES + 1;
    for (int i = 0; i < 8; i++) bad[92 + i] = (uint8_t)(huge >> (56 - 8 * i));
    assert(!pb_remote_parse_hdr(bad, &hdr));

    // Key derivation binds every header byte (copies, flags, pubkey, uuid)
    pb_pal_key_t dev_key;
    memset(dev_key.priv, 0x7a, sizeof(dev_key.priv));
    uint8_t cek[16], nonce[12], cek2[16], nonce2[12];
    assert(pb_remote_derive_keys(raw, &dev_key, cek, nonce));
    memcpy(bad, raw, sizeof(bad));
    bad[7] = 3; // change copies from 2 to 3
    assert(pb_remote_derive_keys(bad, &dev_key, cek2, nonce2));
    assert(memcmp(cek, cek2, 16) != 0 && memcmp(nonce, nonce2, 12) != 0);

    // Chunk encryption/decryption + tamper, reorder, splice, and truncation rejection
    const uint8_t pt[128] = "OnePrint E2EE chunk payload test vector";
    uint8_t wire[sizeof(pt) + PB_REMOTE_GCM_TAG], out[sizeof(pt)];
    size_t out_len = 0;
    test_aead_encrypt_chunk(cek, nonce, uuid, 0, false, pt, sizeof(pt), wire);
    assert(pb_remote_decrypt_chunk(cek, nonce, uuid, 0, false, wire, sizeof(wire), out, &out_len));
    assert(out_len == sizeof(pt) && memcmp(out, pt, sizeof(pt)) == 0);

    // Reorder (chunk_idx mismatch) must fail and zeroize out[]
    assert(!pb_remote_decrypt_chunk(cek, nonce, uuid, 1, false, wire, sizeof(wire), out, &out_len));
    assert(out_len == 0 && out[0] == 0 && out[10] == 0);
    // Premature EOF (is_final mismatch) must fail
    assert(!pb_remote_decrypt_chunk(cek, nonce, uuid, 0, true, wire, sizeof(wire), out, &out_len));
    // Cross-job UUID splice must fail
    uint8_t other_uuid[16];
    memcpy(other_uuid, uuid, 16); other_uuid[15] ^= 0xff;
    assert(!pb_remote_decrypt_chunk(cek, nonce, other_uuid, 0, false, wire, sizeof(wire), out, &out_len));
    // Tampered tag byte must fail
    wire[sizeof(wire) - 1] ^= 0x01;
    assert(!pb_remote_decrypt_chunk(cek, nonce, uuid, 0, false, wire, sizeof(wire), out, &out_len));
}

static uint8_t *pack_encrypted_blob(const uint8_t hdr_raw[PB_REMOTE_HDR_LEN], const pb_pal_key_t *dev_key,
                                    const uint8_t *plain, size_t plain_len, size_t *blob_len_out)
{
    pb_remote_hdr_t hdr;
    assert(pb_remote_parse_hdr(hdr_raw, &hdr));
    uint8_t cek[16], nonce[12];
    assert(pb_remote_derive_keys(hdr_raw, dev_key, cek, nonce));
    uint32_t chunks = (uint32_t)((plain_len + hdr.chunk_plain_len - 1) / hdr.chunk_plain_len);
    size_t total = PB_REMOTE_HDR_LEN + plain_len + (size_t)chunks * PB_REMOTE_GCM_TAG;
    uint8_t *blob = malloc(total);
    assert(blob);
    memcpy(blob, hdr_raw, PB_REMOTE_HDR_LEN);
    size_t poff = 0, boff = PB_REMOTE_HDR_LEN;
    for (uint32_t i = 0; i < chunks; i++) {
        size_t n = plain_len - poff;
        if (n > hdr.chunk_plain_len) n = hdr.chunk_plain_len;
        test_aead_encrypt_chunk(cek, nonce, hdr.job_uuid, i, i + 1 == chunks,
                                plain + poff, n, blob + boff);
        poff += n;
        boff += n + PB_REMOTE_GCM_TAG;
    }
    *blob_len_out = total;
    return blob;
}

static void reset_remote_state(pb_pal_key_t *dev_key)
{
    memset(&M, 0, sizeof(M));
    R.tx_head = R.tx_count = 0;
    R.q_head = R.q_count = 0;
    R.active_job_id[0] = 0;
    R.device_key = dev_key;
    snprintf(R.bearer_token, sizeof(R.bearer_token), "test-bearer-token");
    snprintf(R.reference, sizeof(R.reference), "OP-TEST-0001");
    snprintf(R.pubkey_spki_b64, sizeof(R.pubkey_spki_b64), "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE");
    atomic_store(&R.running, true);
    atomic_store(&R.cancel_active, false);
    R.ops = (pb_remote_ops_t){
        .probe_slot = mock_probe_slot,
        .slot_open = mock_slot_open,
        .slot_write = mock_slot_write,
        .slot_close = mock_slot_close,
    };
}

static void test_streaming_and_control_plane(void)
{
    pb_pal_key_t dev_key;
    memset(dev_key.priv, 0x33, sizeof(dev_key.priv));
    R.sync = pb_pal_sync_create();
    assert(R.sync);

    size_t urf_len = 0;
    uint8_t *urf = build_large_urf(&urf_len);
    const char *uuid_str = "11223344-5566-7788-99aa-bbccddeeff00";
    uint8_t uuid[16];
    assert(parse_uuid_bytes(uuid_str, uuid));

    uint8_t hdr_raw[PB_REMOTE_HDR_LEN];
    build_valid_hdr(hdr_raw, uuid, 2, 0x04, urf_len, 65536); // 2 copies, force_mono, 2 chunks
    size_t blob_len = 0;
    uint8_t *blob = pack_encrypted_blob(hdr_raw, &dev_key, urf, urf_len, &blob_len);

    // 1. Happy path: 2-chunk encrypted URF, 2 copies rewound via Range pull into generic-pcl5e
    reset_remote_state(&dev_key);
    M.blob = blob; M.blob_len = blob_len;
    remote_job_item_t item = {.used = true, .slot = 0};
    snprintf(item.job_id_str, sizeof(item.job_id_str), "%s", uuid_str);
    memcpy(item.job_uuid, uuid, 16);
    snprintf(item.blob_url, sizeof(item.blob_url), "https://r2.oneprint.cloud/jobs/1.opr1");
    execute_remote_job(&item);
    assert(M.http_opens == 1 && M.range_fetches == 5); // hdr + 2 chunks * 2 copies
    assert(M.slot_opens == 1 && M.slot_closes == 1 && M.slot_last_link_ok);
    assert(M.slot_waits == 1 && M.slot_releases == 1);
    assert(M.wire_len > 1000 && memcmp(M.wire_out, "\033%-12345X@PJL", 13) == 0);
    assert(R.tx_count == 2);
    assert(strstr(R.tx_msgs[1], "\"state\":\"completed\"") != NULL);
    assert(strstr(R.tx_msgs[1], "\"impressions\":2,\"sheets\":2") != NULL);
    free(M.wire_out);

    // 2. Cross-job UUID mismatch rejected before opening USB slot
    reset_remote_state(&dev_key);
    M.blob = blob; M.blob_len = blob_len;
    remote_job_item_t wrong = item;
    wrong.job_uuid[0] ^= 0xff;
    execute_remote_job(&wrong);
    assert(M.slot_opens == 0 && M.slot_waits == 0);
    assert(R.tx_count == 1 && strstr(R.tx_msgs[0], "envelope-auth-failed") != NULL);

    // 3. Non-HTTPS URL rejected before any HTTP request
    reset_remote_state(&dev_key);
    M.blob = blob; M.blob_len = blob_len;
    remote_job_item_t http_item = item;
    snprintf(http_item.blob_url, sizeof(http_item.blob_url), "http://169.254.169.254/latest");
    execute_remote_job(&http_item);
    assert(M.http_opens == 0 && M.slot_opens == 0);
    assert(R.tx_count == 1 && strstr(R.tx_msgs[0], "envelope-auth-failed") != NULL);

    // 4. Tampered chunk 1 tag mid-stream aborts cleanly & releases slot
    reset_remote_state(&dev_key);
    blob[blob_len - 1] ^= 0x80;
    M.blob = blob; M.blob_len = blob_len;
    execute_remote_job(&item);
    assert(M.slot_opens == 1 && M.slot_closes == 1 && M.slot_releases == 1);
    assert(R.tx_count == 2 && strstr(R.tx_msgs[1], "\"state\":\"aborted\"") != NULL);
    blob[blob_len - 1] ^= 0x80;
    free(M.wire_out);

    // 5. Mid-stream cancel reports canceled
    reset_remote_state(&dev_key);
    M.blob = blob; M.blob_len = blob_len;
    M.cancel_on_chunk1 = true;
    execute_remote_job(&item);
    assert(M.slot_opens == 1 && M.slot_closes == 1 && M.slot_releases == 1);
    assert(R.tx_count == 2 && strstr(R.tx_msgs[1], "\"state\":\"canceled\"") != NULL);
    free(M.wire_out);

    // 6. Control plane WSS JSON enqueue + duplicate dedupe + cancel + HTTP status
    reset_remote_state(&dev_key);
    char ws_msg[256];
    snprintf(ws_msg, sizeof(ws_msg),
             "{\"type\":\"job_notify\",\"slot\":0,\"job_id\":\"%s\",\"blob_url\":\"https://r2.oneprint.cloud/j\"}",
             uuid_str);
    handle_ws_text(ws_msg);
    handle_ws_text(ws_msg); // duplicate must be ignored
    assert(R.q_count == 1 && R.queue[0].used);
    assert(pb_remote_http(NULL, "GET", "/api/settings/remote"));
    assert(strstr(M.http_status, "200 OK") != NULL);
    assert(strstr(M.http_body, "\"enabled\":true") != NULL && strstr(M.http_body, "\"queued\":1") != NULL);
    assert(strstr(M.http_body, "\"slotsMask\":1") != NULL);

    free(blob);
    free(urf);
    pb_pal_sync_destroy(R.sync);
    R.sync = NULL;
}

int main(void)
{
    test_hmac_rfc4231();
    test_header_and_crypto();
    test_streaming_and_control_plane();
    puts("OnePrint Remote v1 (OPR1/HKDF/AEAD/Range/PCL5e/WSS) host tests OK");
    return 0;
}
