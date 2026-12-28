// Lightweight Platform Abstraction Layer (PAL) for OnePrint Remote Print v1:
// Bridges the pure-C11 OPR1/WSS/Raster core in pb_remote.c to:
//   1. Padavan Linux (OpenSSL + libcurl + NVRAM + pthread + pipe/poll)
//   2. ESP32-S3 ESP-IDF 5.x (esp_tls + esp_http_client + mbedTLS 4 KiB DMA + NVS + FreeRTOS/PSRAM)
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Minimum valid wall clock for TLS X.509 certificate verification (2025-01-01 UTC).
#define PB_PAL_MIN_VALID_CLOCK 1735689600ULL

// Logical worker role stack hints (mapped to internal SRAM stacks on ESP32-S3).
typedef enum {
    PB_PAL_ROLE_WSS = 0,
    PB_PAL_ROLE_JOB = 1,
} pb_pal_thread_role_t;

typedef enum {
    PB_PAL_IO_OK    =  0,
    PB_PAL_IO_ERR   = -1,
    PB_PAL_IO_AGAIN = -2,
} pb_pal_io_status_t;

// Opaque platform handles.
// Note: On Padavan Linux, pb_pal_key_t* aliases OpenSSL EVP_PKEY* directly so
// existing host unit tests passing EVP_PKEY* to pb_remote_derive_keys() stay 100% compatible.
typedef struct pb_pal_key pb_pal_key_t;
typedef struct pb_pal_wake pb_pal_wake_t;
typedef struct pb_pal_tls pb_pal_tls_t;
typedef struct pb_pal_http pb_pal_http_t;
typedef struct pb_pal_sync pb_pal_sync_t;
typedef struct pb_pal_thread pb_pal_thread_t;

// DER SubjectPublicKeyInfo prefix for uncompressed prime256v1 (26B + 65B point = 91B).
static const uint8_t pb_p256_spki_prefix[26] = {
    0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01,
    0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00,
};
// Preserve legacy static constant alias for white-box unit test tools/tests/remote-e2ee.c.
#define s_p256_spki_prefix pb_p256_spki_prefix

// --- 1. PSRAM-aware memory & constant-time zeroize ---
void *pb_pal_calloc_large(size_t nmemb, size_t size);
void *pb_pal_realloc_large(void *ptr, size_t size);
void pb_pal_free(void *ptr);
void pb_pal_zeroize(void *buf, size_t len);

// --- 2. Wall clock & delay ---
bool pb_pal_clock_valid(void);
void pb_pal_sleep_ms(uint32_t ms);

// --- 3. Persistent device identity (NVRAM / NVS) & cryptographic primitives ---
// MUST be called from internal-SRAM startup context before spawning PSRAM tasks.
bool pb_pal_load_identity(char bearer_out[65], char ref_out[28],
                          char spki_b64_out[136], pb_pal_key_t **key_out);
void pb_pal_free_key(pb_pal_key_t *key);

bool pb_pal_random(uint8_t *out, size_t len);
bool pb_pal_ws_compute_accept(const uint8_t nonce16[16],
                              char ws_key_out[32], char expected_accept_out[32]);

bool pb_pal_ecdh_p256(const pb_pal_key_t *device_key,
                      const uint8_t peer_uncompressed[65],
                      uint8_t shared_out[32]);
bool pb_pal_hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t mac_out[32]);
bool pb_pal_aes128_gcm_decrypt(const uint8_t cek[16], const uint8_t nonce[12],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *ct, size_t ct_len,
                               const uint8_t tag[16], uint8_t *plain_out);

// --- 4. Outbound TLS stream + event wakeup for RFC 6455 WSS control plane ---
pb_pal_wake_t *pb_pal_wake_create(void);
void pb_pal_wake_signal(pb_pal_wake_t *w);
void pb_pal_wake_destroy(pb_pal_wake_t *w);

pb_pal_tls_t *pb_pal_tls_connect(const char *host, const char *port,
                                 const char *ca_file, uint32_t timeout_ms);
int pb_pal_tls_write_all(pb_pal_tls_t *t, const void *buf, size_t len);
// Returns >0 bytes read, PB_PAL_IO_AGAIN (-2) on timeout/WANT_READ/TLS1.3 ticket, or PB_PAL_IO_ERR (-1).
int pb_pal_tls_read_some(pb_pal_tls_t *t, void *buf, size_t len);
bool pb_pal_tls_set_read_timeout(pb_pal_tls_t *t, uint32_t timeout_ms);
int pb_pal_tls_wait(pb_pal_tls_t *t, pb_pal_wake_t *wake,
                    uint32_t timeout_ms, bool *readable_out);
void pb_pal_tls_close(pb_pal_tls_t *t);

// --- 5. Keep-Alive HTTPS Range pull & SSRF-pinned JSON POST ---
pb_pal_http_t *pb_pal_http_open(const char *url, const char *ca_file,
                                uint32_t connect_timeout_ms, uint32_t io_timeout_ms);
bool pb_pal_http_fetch_range(pb_pal_http_t *h, uint64_t start, uint64_t end,
                             uint8_t *dst, size_t expected_len);
void pb_pal_http_close(pb_pal_http_t *h);

// Returns HTTP status code (e.g. 200/201) or -1 on transport error.
int pb_pal_https_post_json(const char *url, const char *ca_file,
                           const char *bearer_token, const char *json_body,
                           char *resp_out, size_t resp_cap, size_t *resp_len_out);

// --- 6. Synchronization & worker threads ---
pb_pal_sync_t *pb_pal_sync_create(void);
void pb_pal_sync_lock(pb_pal_sync_t *s);
void pb_pal_sync_unlock(pb_pal_sync_t *s);
void pb_pal_sync_wait(pb_pal_sync_t *s, uint32_t timeout_ms);
void pb_pal_sync_notify_all(pb_pal_sync_t *s);
void pb_pal_sync_destroy(pb_pal_sync_t *s);

pb_pal_thread_t *pb_pal_thread_start(const char *name, pb_pal_thread_role_t role,
                                     void (*fn)(void *), void *arg);
void pb_pal_thread_join(pb_pal_thread_t *th);

#ifdef __cplusplus
}
#endif
