// ESP32-S3 (ESP-IDF 5.x) Platform Abstraction Layer for OnePrint Remote Print v1:
// - WSS Control Plane: esp_tls + esp_crt_bundle + esp_vfs_eventfd + lwip select()
// - Range Data Plane: esp_http_client persistent Keep-Alive + TLS Session Tickets (zero /tmp spool)
// - Crypto: mbedTLS 3.x ECDH P-256 (32B zero-padded shared secret) + HMAC-SHA256 +
//           4 KiB 16-byte aligned internal DMA sliding-window AES-128-GCM decryptor
// - Storage & Tasks: encrypted NVS ("oneprint" namespace, 98B P-256 keypair blob) +
//                    internal-SRAM-stack FreeRTOS tasks + 8 MB Octal PSRAM buffer offload
//
// ESP-IDF CMakeLists.txt integration:
//   idf_component_register(
//       SRCS "pb_remote.c" "pb_remote_esp32.c" ...
//       REQUIRES esp-tls esp_http_client mbedtls nvs_flash vfs lwip
//   )
//   target_compile_definitions(${COMPONENT_LIB} PUBLIC PB_REMOTE=1)
//
// Recommended sdkconfig.defaults for ESP32-S3 N16R8:
//   CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS=y
//   CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y
//   CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y
//   CONFIG_MBEDTLS_DYNAMIC_BUFFER=y
//   CONFIG_MBEDTLS_HARDWARE_AES=y
//   CONFIG_MBEDTLS_HARDWARE_GCM=y
//   CONFIG_MBEDTLS_HARDWARE_SHA=y

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "pb_remote.h"

#if defined(PB_REMOTE) && (defined(ESP_PLATFORM) || defined(PB_REMOTE_ESP32_HOST_SIM))

#include "pb_remote_pal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <mbedtls/base64.h>
#include <mbedtls/cipher.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecp.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/version.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_tls.h"
#include "esp_vfs_eventfd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <sys/select.h>
#include <unistd.h>
#else
// Host simulation shim (-DPB_REMOTE_ESP32_HOST_SIM) allowing x86_64 ASan+UBSan
// verification of the exact mbedTLS P-256 keypair, NVS 98B blob layout, ECDH,
// HKDF, and 4 KiB DMA sliding-window AES-128-GCM decryptor against OpenSSL.
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#define DMA_ATTR __attribute__((aligned(16)))
#endif

#define ESP_NVS_NAMESPACE   "oneprint"
#define ESP_NVS_CLOUD_KEY   "cloud_v1"     // "2:<64-hex>" (matches Padavan oneprint_cloud_v1)
#define ESP_NVS_EC_BLOB_KEY "remote_ec_v1" // 98B binary blob: [0]=0x01 || d[32] || Q[65]
#define ESP_EC_BLOB_VERSION 0x01u
#define ESP_EC_BLOB_LEN     (1u + 32u + 65u)

// Internal SRAM stack sizes (bytes) — deliberately kept in internal DRAM rather than
// PSRAM while large 64 KiB + 4 KiB buffers live in 8 MB Octal PSRAM.
// Both tasks perform mbedTLS handshakes / X.509 certificate verification (>= 16 KiB).
#define ESP_WSS_TASK_STACK  16384u
#define ESP_JOB_TASK_STACK  16384u
#define ESP_TASK_PRIORITY   5u
_Static_assert(ESP_WSS_TASK_STACK >= 16384u && ESP_JOB_TASK_STACK >= 16384u,
               "TLS/HTTPS tasks require >= 16 KiB stack");

// 4 KiB 16-byte aligned internal DMA sliding window for hardware AES-128-GCM:
// Allocated on demand during active job decryption so idle builds pay 0 B of
// permanent internal DMA SRAM (preserving the 15 KiB contiguous internal block budget).
#define ESP_GCM_DMA_WIN     4096u

struct pb_pal_key {
    uint8_t d[32];  // P-256 private scalar (fixed 32-byte big-endian)
    uint8_t Q[65];  // Uncompressed P-256 public point (0x04 || X[32] || Y[32])
};

// ============================================================================
// Internal helpers & RNG

static int esp_hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void esp_to_hex(char *out, const uint8_t *in, size_t n)
{
    static const char h[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = h[in[i] >> 4];
        out[i * 2 + 1] = h[in[i] & 0x0f];
    }
    out[n * 2] = 0;
}

bool pb_pal_random(uint8_t *out, size_t len)
{
    if (!out) return false;
#ifdef ESP_PLATFORM
    esp_fill_random(out, len);
    return true;
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, out + got, len - got);
        if (n <= 0) { close(fd); return false; }
        got += (size_t)n;
    }
    close(fd);
    return true;
#endif
}

static int esp_mbedtls_rng(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    return pb_pal_random(buf, len) ? 0 : MBEDTLS_ERR_ECP_RANDOM_FAILED;
}

// ============================================================================
// 1. PSRAM-aware memory & constant-time zeroize

void *pb_pal_calloc_large(size_t nmemb, size_t size)
{
#ifdef ESP_PLATFORM
    void *p = heap_caps_calloc(nmemb, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
    return heap_caps_calloc(nmemb, size, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
#else
    return calloc(nmemb, size);
#endif
}

void *pb_pal_realloc_large(void *ptr, size_t size)
{
#ifdef ESP_PLATFORM
    void *p = heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
    return heap_caps_realloc(ptr, size, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
#else
    return realloc(ptr, size);
#endif
}

void pb_pal_free(void *ptr)
{
#ifdef ESP_PLATFORM
    heap_caps_free(ptr);
#else
    free(ptr);
#endif
}

void pb_pal_zeroize(void *buf, size_t len)
{
    if (buf && len)
        mbedtls_platform_zeroize(buf, len);
}

// ============================================================================
// 2. Wall clock & sleep

bool pb_pal_clock_valid(void)
{
    time_t now = time(NULL);
    return now > 0 && (uint64_t)now >= PB_PAL_MIN_VALID_CLOCK;
}

void pb_pal_sleep_ms(uint32_t ms)
{
#ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1u));
#else
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)((ms % 1000u) * 1000000L),
    };
    (void)nanosleep(&ts, NULL);
#endif
}

// ============================================================================
// 3. Persistent identity (NVS) & mbedTLS crypto (4 KiB DMA sliding-window GCM)

#ifdef ESP_PLATFORM
static SemaphoreHandle_t s_gcm_dma_mu = NULL;
static portMUX_TYPE s_gcm_init_spin = portMUX_INITIALIZER_UNLOCKED;

static void esp_gcm_lock(void)
{
    if (!s_gcm_dma_mu) {
        SemaphoreHandle_t cand = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_gcm_init_spin);
        if (!s_gcm_dma_mu) {
            s_gcm_dma_mu = cand;
            cand = NULL;
        }
        portEXIT_CRITICAL(&s_gcm_init_spin);
        if (cand) vSemaphoreDelete(cand);
    }
    xSemaphoreTake(s_gcm_dma_mu, portMAX_DELAY);
}

static void esp_gcm_unlock(void)
{
    if (s_gcm_dma_mu) xSemaphoreGive(s_gcm_dma_mu);
}
#else
static pthread_mutex_t s_gcm_dma_mu = PTHREAD_MUTEX_INITIALIZER;
static void esp_gcm_lock(void) { pthread_mutex_lock(&s_gcm_dma_mu); }
static void esp_gcm_unlock(void) { pthread_mutex_unlock(&s_gcm_dma_mu); }
#endif

static bool esp_sha256_once(const uint8_t *in, size_t len, uint8_t out[32])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return md && mbedtls_md(md, in, len, out) == 0;
}

static bool esp_sha1_once(const uint8_t *in, size_t len, uint8_t out[20])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    return md && mbedtls_md(md, in, len, out) == 0;
}

bool pb_pal_ws_compute_accept(const uint8_t nonce16[16],
                              char ws_key_out[32], char expected_accept_out[32])
{
    size_t olen = 0;
    if (mbedtls_base64_encode((unsigned char *)ws_key_out, 32, &olen, nonce16, 16) != 0)
        return false;
    ws_key_out[olen] = 0;

    char accept_in[128];
    uint8_t sha1_out[20];
    int n = snprintf(accept_in, sizeof(accept_in),
                     "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", ws_key_out);
    if (n <= 0 || (size_t)n >= sizeof(accept_in) ||
        !esp_sha1_once((const uint8_t *)accept_in, (size_t)n, sha1_out))
        return false;
    if (mbedtls_base64_encode((unsigned char *)expected_accept_out, 32, &olen, sha1_out, 20) != 0)
        return false;
    expected_accept_out[olen] = 0;
    return true;
}

// Validates or generates a P-256 keypair from/into a 98-byte NVS blob ([0]=0x01 || d[32] || Q[65]).
static bool esp_init_or_validate_ec_blob(uint8_t blob[ESP_EC_BLOB_LEN], bool have_existing,
                                         pb_pal_key_t *out_key, char spki_b64_out[136],
                                         bool *regenerated_out)
{
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point Q;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);

    bool ok = (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0);
    bool valid_existing = false;
    if (ok && have_existing && blob[0] == ESP_EC_BLOB_VERSION) {
        if (mbedtls_mpi_read_binary(&d, blob + 1, 32) == 0 &&
            mbedtls_ecp_point_read_binary(&grp, &Q, blob + 33, 65) == 0 &&
            mbedtls_ecp_check_privkey(&grp, &d) == 0 &&
            mbedtls_ecp_check_pubkey(&grp, &Q) == 0) {
            valid_existing = true;
        }
    }

    *regenerated_out = false;
    if (ok && !valid_existing) {
        size_t qlen = 0;
        if (mbedtls_ecp_gen_keypair(&grp, &d, &Q, esp_mbedtls_rng, NULL) != 0 ||
            mbedtls_mpi_write_binary(&d, blob + 1, 32) != 0 ||
            mbedtls_ecp_point_write_binary(&grp, &Q, MBEDTLS_ECP_PF_UNCOMPRESSED,
                                           &qlen, blob + 33, 65) != 0 ||
            qlen != 65) {
            ok = false;
        } else {
            blob[0] = ESP_EC_BLOB_VERSION;
            *regenerated_out = true;
        }
    }

    if (ok) {
        memcpy(out_key->d, blob + 1, 32);
        memcpy(out_key->Q, blob + 33, 65);

        // Assemble 91-byte DER SubjectPublicKeyInfo directly (26B OID prefix + 65B point).
        uint8_t spki[91];
        size_t b64_len = 0;
        memcpy(spki, pb_p256_spki_prefix, 26);
        memcpy(spki + 26, out_key->Q, 65);
        if (mbedtls_base64_encode((unsigned char *)spki_b64_out, 136, &b64_len, spki, 91) != 0)
            ok = false;
        else
            spki_b64_out[b64_len] = 0;
    }

    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ok;
}

#ifndef ESP_PLATFORM
// Host-simulation in-memory NVS mirror for deterministic unit tests.
static char s_sim_nvs_cloud[72] = "";
static uint8_t s_sim_nvs_ec_blob[ESP_EC_BLOB_LEN];
static bool s_sim_have_ec_blob = false;

void pb_esp32_sim_set_cloud_token(const char *cfg_str)
{
    snprintf(s_sim_nvs_cloud, sizeof(s_sim_nvs_cloud), "%s", cfg_str ? cfg_str : "");
}

void pb_esp32_sim_reset_nvs(void)
{
    memset(s_sim_nvs_cloud, 0, sizeof(s_sim_nvs_cloud));
    memset(s_sim_nvs_ec_blob, 0, sizeof(s_sim_nvs_ec_blob));
    s_sim_have_ec_blob = false;
}
#endif

bool pb_pal_load_identity(char bearer_out[65], char ref_out[28],
                          char spki_b64_out[136], pb_pal_key_t **key_out)
{
    if (!bearer_out || !ref_out || !spki_b64_out || !key_out)
        return false;

    char cloud_cfg[72] = {0};
    uint8_t ec_blob[ESP_EC_BLOB_LEN] = {0};
    bool have_blob = false;

#ifdef ESP_PLATFORM
    nvs_handle_t nvs = 0;
    if (nvs_open(ESP_NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK)
        return false;

    size_t cfg_len = sizeof(cloud_cfg);
    if (nvs_get_str(nvs, ESP_NVS_CLOUD_KEY, cloud_cfg, &cfg_len) != ESP_OK) {
        nvs_close(nvs);
        return false;
    }
    size_t blob_len = sizeof(ec_blob);
    if (nvs_get_blob(nvs, ESP_NVS_EC_BLOB_KEY, ec_blob, &blob_len) == ESP_OK &&
        blob_len == ESP_EC_BLOB_LEN) {
        have_blob = true;
    }
#else
    snprintf(cloud_cfg, sizeof(cloud_cfg), "%s", s_sim_nvs_cloud);
    if (s_sim_have_ec_blob) {
        memcpy(ec_blob, s_sim_nvs_ec_blob, ESP_EC_BLOB_LEN);
        have_blob = true;
    }
#endif

    bool valid_tok = (strlen(cloud_cfg) == 66 && cloud_cfg[0] == '2' && cloud_cfg[1] == ':');
    for (size_t i = 2; valid_tok && i < 66; i++) {
        if (esp_hex_nibble(cloud_cfg[i]) < 0)
            valid_tok = false;
    }
    if (!valid_tok) {
        pb_pal_zeroize(cloud_cfg, sizeof(cloud_cfg));
        pb_pal_zeroize(ec_blob, sizeof(ec_blob));
#ifdef ESP_PLATFORM
        nvs_close(nvs);
#endif
        return false;
    }

    memcpy(bearer_out, cloud_cfg + 2, 64);
    bearer_out[64] = 0;
    pb_pal_zeroize(cloud_cfg, sizeof(cloud_cfg));

    // Derive op-<24-hex> reference matching pb_cloud.c and cloud-relay/opr1.go byte-for-byte.
    uint8_t digest[32];
    char key_hash[65], reg_in[96], id_hex[25];
    if (!esp_sha256_once((const uint8_t *)bearer_out, 64, digest)) {
        pb_pal_zeroize(ec_blob, sizeof(ec_blob));
#ifdef ESP_PLATFORM
        nvs_close(nvs);
#endif
        return false;
    }
    esp_to_hex(key_hash, digest, 32);
    snprintf(reg_in, sizeof(reg_in), "OnePrint registration v1:%s", key_hash);
    (void)esp_sha256_once((const uint8_t *)reg_in, strlen(reg_in), digest);
    esp_to_hex(id_hex, digest, 12);
    snprintf(ref_out, 28, "op-%s", id_hex);
    pb_pal_zeroize(key_hash, sizeof(key_hash));
    pb_pal_zeroize(reg_in, sizeof(reg_in));
    pb_pal_zeroize(digest, sizeof(digest));

    pb_pal_key_t *key = calloc(1, sizeof(*key));
    if (!key) {
        pb_pal_zeroize(ec_blob, sizeof(ec_blob));
#ifdef ESP_PLATFORM
        nvs_close(nvs);
#endif
        return false;
    }

    bool regenerated = false;
    bool ok = esp_init_or_validate_ec_blob(ec_blob, have_blob, key, spki_b64_out, &regenerated);
    if (ok && regenerated) {
#ifdef ESP_PLATFORM
        if (nvs_set_blob(nvs, ESP_NVS_EC_BLOB_KEY, ec_blob, ESP_EC_BLOB_LEN) != ESP_OK ||
            nvs_commit(nvs) != ESP_OK) {
            ok = false;
        }
#else
        memcpy(s_sim_nvs_ec_blob, ec_blob, ESP_EC_BLOB_LEN);
        s_sim_have_ec_blob = true;
#endif
    }
    pb_pal_zeroize(ec_blob, sizeof(ec_blob));
#ifdef ESP_PLATFORM
    nvs_close(nvs);
#endif

    if (!ok) {
        pb_pal_free_key(key);
        return false;
    }
    *key_out = key;
    return true;
}

void pb_pal_free_key(pb_pal_key_t *key)
{
    if (!key) return;
    pb_pal_zeroize(key, sizeof(*key));
    free(key);
}

bool pb_pal_ecdh_p256(const pb_pal_key_t *device_key,
                      const uint8_t peer_uncompressed[65],
                      uint8_t shared_out[32])
{
    if (!device_key || !peer_uncompressed || !shared_out)
        return false;

    mbedtls_ecp_group grp;
    mbedtls_mpi d, z;
    mbedtls_ecp_point Qp;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&z);
    mbedtls_ecp_point_init(&Qp);

    // Fixed 32-byte mbedtls_mpi_write_binary guarantees leading-zero preservation (~1/256 keys).
    bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
              mbedtls_mpi_read_binary(&d, device_key->d, 32) == 0 &&
              mbedtls_ecp_point_read_binary(&grp, &Qp, peer_uncompressed, 65) == 0 &&
              mbedtls_ecp_check_pubkey(&grp, &Qp) == 0 &&
              mbedtls_ecdh_compute_shared(&grp, &z, &Qp, &d, esp_mbedtls_rng, NULL) == 0 &&
              mbedtls_mpi_write_binary(&z, shared_out, 32) == 0;

    mbedtls_ecp_point_free(&Qp);
    mbedtls_mpi_free(&z);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ok;
}

bool pb_pal_hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t mac_out[32])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return md && mbedtls_md_hmac(md, key, key_len, data, data_len, mac_out) == 0;
}

bool pb_pal_aes128_gcm_decrypt(const uint8_t cek[16], const uint8_t nonce[12],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *ct, size_t ct_len,
                               const uint8_t tag[16], uint8_t *plain_out)
{
    if (!cek || !nonce || !ct || !tag || !plain_out)
        return false;

    esp_gcm_lock();

#ifdef ESP_PLATFORM
    uint8_t *dma_in = heap_caps_malloc(ESP_GCM_DMA_WIN, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint8_t *dma_out = heap_caps_malloc(ESP_GCM_DMA_WIN + 16u, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    uint8_t *dma_in = malloc(ESP_GCM_DMA_WIN);
    uint8_t *dma_out = malloc(ESP_GCM_DMA_WIN + 16u);
#endif
    if (!dma_in || !dma_out) {
        pb_pal_free(dma_in);
        pb_pal_free(dma_out);
        esp_gcm_unlock();
        pb_pal_zeroize(plain_out, ct_len);
        return false;
    }

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    uint8_t calc_tag[16] = {0};
    size_t produced = 0;
    bool ok = (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, cek, 128) == 0);

#if MBEDTLS_VERSION_MAJOR >= 3
    if (ok) {
        ok = mbedtls_gcm_starts(&gcm, MBEDTLS_GCM_DECRYPT, nonce, 12) == 0 &&
             mbedtls_gcm_update_ad(&gcm, aad, aad_len) == 0;
    }
    for (size_t off = 0; ok && off < ct_len;) {
        size_t step = (ct_len - off > ESP_GCM_DMA_WIN) ? ESP_GCM_DMA_WIN : (ct_len - off);
        memcpy(dma_in, ct + off, step);
        size_t out_len = 0;
        if (mbedtls_gcm_update(&gcm, dma_in, step,
                               dma_out, ESP_GCM_DMA_WIN + 16u, &out_len) != 0) {
            ok = false;
            break;
        }
        if (out_len > 0) {
            if (produced + out_len > ct_len) {
                ok = false;
                break;
            }
            memcpy(plain_out + produced, dma_out, out_len);
            produced += out_len;
        }
        off += step;
    }
    if (ok) {
        size_t fin_len = 0;
        if (mbedtls_gcm_finish(&gcm, dma_out, 16u, &fin_len, calc_tag, 16u) == 0) {
            if (fin_len > 0) {
                if (produced + fin_len <= ct_len) {
                    memcpy(plain_out + produced, dma_out, fin_len);
                    produced += fin_len;
                } else {
                    ok = false;
                }
            }
        } else {
            ok = false;
        }
    }
#else
    if (ok) {
        ok = (mbedtls_gcm_starts(&gcm, MBEDTLS_GCM_DECRYPT, nonce, 12, aad, aad_len) == 0);
    }
    for (size_t off = 0; ok && off < ct_len;) {
        size_t step = (ct_len - off > ESP_GCM_DMA_WIN) ? ESP_GCM_DMA_WIN : (ct_len - off);
        memcpy(dma_in, ct + off, step);
        if (mbedtls_gcm_update(&gcm, step, dma_in, dma_out) != 0) {
            ok = false;
            break;
        }
        memcpy(plain_out + off, dma_out, step);
        produced += step;
        off += step;
    }
    if (ok && mbedtls_gcm_finish(&gcm, calc_tag, 16u) != 0) {
        ok = false;
    }
#endif

    // Constant-time 16-byte authentication tag comparison.
    uint8_t diff = 0;
    for (size_t i = 0; i < 16u; i++)
        diff |= (uint8_t)(calc_tag[i] ^ tag[i]);
    if (diff != 0 || produced != ct_len)
        ok = false;

    pb_pal_zeroize(dma_in, ESP_GCM_DMA_WIN);
    pb_pal_zeroize(dma_out, ESP_GCM_DMA_WIN + 16u);
    pb_pal_zeroize(calc_tag, sizeof(calc_tag));
    mbedtls_gcm_free(&gcm);
    pb_pal_free(dma_in);
    pb_pal_free(dma_out);
    esp_gcm_unlock();

    if (!ok)
        pb_pal_zeroize(plain_out, ct_len);
    return ok;
}

// ============================================================================
// 4.5.6. ESP-IDF Networking (esp_tls + esp_http_client) & FreeRTOS Tasks

#ifdef ESP_PLATFORM

struct pb_pal_wake {
    int efd;
};

struct pb_pal_tls {
    esp_tls_t *tls;
    int sockfd;
};

struct pb_pal_http {
    esp_http_client_handle_t client;
    uint8_t *dst;
    size_t got;
    size_t cap;
    bool overflow;
};

struct pb_pal_sync {
    SemaphoreHandle_t mu;
    SemaphoreHandle_t notify_sem;
};

struct pb_pal_thread {
    TaskHandle_t task;
    SemaphoreHandle_t done_sem;
    void (*fn)(void *);
    void *arg;
};

pb_pal_wake_t *pb_pal_wake_create(void)
{
    esp_vfs_eventfd_config_t cfg = { .max_fds = 5 };
    esp_err_t rc = esp_vfs_eventfd_register(&cfg);
    if (rc != ESP_OK && rc != ESP_ERR_INVALID_STATE)
        return NULL;

    int efd = eventfd(0, 0);
    if (efd < 0) return NULL;

    pb_pal_wake_t *w = calloc(1, sizeof(*w));
    if (!w) {
        close(efd);
        return NULL;
    }
    w->efd = efd;
    return w;
}

void pb_pal_wake_signal(pb_pal_wake_t *w)
{
    if (w && w->efd >= 0) {
        // esp_vfs_eventfd strictly requires an 8-byte uint64_t write.
        uint64_t inc = 1ULL;
        ssize_t r = write(w->efd, &inc, sizeof(inc));
        (void)r;
    }
}

void pb_pal_wake_destroy(pb_pal_wake_t *w)
{
    if (!w) return;
    if (w->efd >= 0) close(w->efd);
    free(w);
}

pb_pal_tls_t *pb_pal_tls_connect(const char *host, const char *port,
                                 const char *ca_file, uint32_t timeout_ms)
{
    (void)ca_file; // ESP32-S3 verifies against built-in esp_crt_bundle_attach
    if (!host || !port) return NULL;
    int port_num = atoi(port);
    if (port_num <= 0 || port_num > 65535) return NULL;

    esp_tls_t *tls = esp_tls_init();
    if (!tls) return NULL;

    esp_tls_cfg_t cfg = {
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = (int)timeout_ms,
        .common_name = host,
        .skip_common_name = false,
        .keep_alive_cfg = &(tls_keep_alive_cfg_t){
            .keep_alive_enable = true,
            .keep_alive_idle = 20,
            .keep_alive_interval = 5,
            .keep_alive_count = 3,
        },
    };

    if (esp_tls_conn_new_sync(host, (int)strlen(host), port_num, &cfg, tls) != 1) {
        esp_tls_conn_destroy(tls);
        return NULL;
    }

    int sockfd = -1;
    if (esp_tls_get_conn_sockfd(tls, &sockfd) != ESP_OK || sockfd < 0) {
        esp_tls_conn_destroy(tls);
        return NULL;
    }

    int one = 1;
    (void)setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    pb_pal_tls_t *t = calloc(1, sizeof(*t));
    if (!t) {
        esp_tls_conn_destroy(tls);
        return NULL;
    }
    t->tls = tls;
    t->sockfd = sockfd;
    return t;
}

int pb_pal_tls_write_all(pb_pal_tls_t *t, const void *buf, size_t len)
{
    if (!t || !t->tls) return -1;
    const uint8_t *p = buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = esp_tls_conn_write(t->tls, p + off, len - off);
        if (n == ESP_TLS_ERR_SSL_WANT_WRITE || n == ESP_TLS_ERR_SSL_WANT_READ) {
            pb_pal_sleep_ms(5u);
            continue;
        }
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

int pb_pal_tls_read_some(pb_pal_tls_t *t, void *buf, size_t len)
{
    if (!t || !t->tls) return PB_PAL_IO_ERR;
    ssize_t n = esp_tls_conn_read(t->tls, buf, len);
    if (n > 0) return (int)n;
    if (n == 0) return PB_PAL_IO_ERR;
    if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE ||
        errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        return PB_PAL_IO_AGAIN;
    return PB_PAL_IO_ERR;
}

bool pb_pal_tls_set_read_timeout(pb_pal_tls_t *t, uint32_t timeout_ms)
{
    if (!t || t->sockfd < 0) return false;
    struct timeval tv = {
        .tv_sec = (time_t)(timeout_ms / 1000u),
        .tv_usec = (suseconds_t)((timeout_ms % 1000u) * 1000u),
    };
    return setsockopt(t->sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0;
}

int pb_pal_tls_wait(pb_pal_tls_t *t, pb_pal_wake_t *wake,
                    uint32_t timeout_ms, bool *readable_out)
{
    if (!t || !t->tls || !readable_out) return -1;
    if (esp_tls_get_bytes_avail(t->tls) > 0) {
        *readable_out = true;
        return 0;
    }

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(t->sockfd, &rfds);
    int maxfd = t->sockfd;
    if (wake && wake->efd >= 0) {
        FD_SET(wake->efd, &rfds);
        if (wake->efd > maxfd) maxfd = wake->efd;
    }
    struct timeval tv = {
        .tv_sec = (time_t)(timeout_ms / 1000u),
        .tv_usec = (suseconds_t)((timeout_ms % 1000u) * 1000u),
    };
    int sr = select(maxfd + 1, &rfds, NULL, NULL, &tv);
    if (sr < 0 && errno != EINTR)
        return -1;
    if (sr > 0 && wake && wake->efd >= 0 && FD_ISSET(wake->efd, &rfds)) {
        uint64_t val = 0;
        ssize_t r = read(wake->efd, &val, sizeof(val));
        (void)r;
    }
    *readable_out = (sr > 0 && FD_ISSET(t->sockfd, &rfds)) ||
                    (esp_tls_get_bytes_avail(t->tls) > 0);
    return 0;
}

void pb_pal_tls_close(pb_pal_tls_t *t)
{
    if (!t) return;
    if (t->tls) esp_tls_conn_destroy(t->tls);
    free(t);
}

static esp_err_t esp_range_http_event_cb(esp_http_client_event_t *evt)
{
    if (evt->event_id != HTTP_EVENT_ON_DATA || !evt->user_data || evt->data_len <= 0)
        return ESP_OK;
    pb_pal_http_t *h = evt->user_data;
    size_t n = (size_t)evt->data_len;
    if (!h->dst || n > h->cap - h->got) {
        h->overflow = true;
        return ESP_FAIL;
    }
    memcpy(h->dst + h->got, evt->data, n);
    h->got += n;
    return ESP_OK;
}

pb_pal_http_t *pb_pal_http_open(const char *url, const char *ca_file,
                                uint32_t connect_timeout_ms, uint32_t io_timeout_ms)
{
    (void)ca_file;
    (void)connect_timeout_ms;
    if (!url) return NULL;

    pb_pal_http_t *h = calloc(1, sizeof(*h));
    if (!h) return NULL;

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = (int)io_timeout_ms,
        .disable_auto_redirect = true,
        .keep_alive_enable = true,
        .keep_alive_idle = 15,
        .keep_alive_interval = 5,
        .keep_alive_count = 3,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = esp_range_http_event_cb,
        .user_data = h,
    };
    h->client = esp_http_client_init(&cfg);
    if (!h->client) {
        free(h);
        return NULL;
    }
    return h;
}

bool pb_pal_http_fetch_range(pb_pal_http_t *h, uint64_t start, uint64_t end,
                             uint8_t *dst, size_t expected_len)
{
    if (!h || !h->client || !dst) return false;
    char range_hdr[64];
    snprintf(range_hdr, sizeof(range_hdr), "bytes=%llu-%llu",
             (unsigned long long)start, (unsigned long long)end);
    h->dst = dst;
    h->got = 0;
    h->cap = expected_len;
    h->overflow = false;

    if (esp_http_client_set_header(h->client, "Range", range_hdr) != ESP_OK)
        return false;
    if (esp_http_client_perform(h->client) != ESP_OK)
        return false;

    int status = esp_http_client_get_status_code(h->client);
    return !h->overflow &&
           (status == 206 || (start == 0 && status == 200)) &&
           h->got == expected_len;
}

void pb_pal_http_close(pb_pal_http_t *h)
{
    if (!h) return;
    if (h->client) esp_http_client_cleanup(h->client);
    free(h);
}

struct esp_post_ctx {
    char *buf;
    size_t len;
    size_t cap;
};

static esp_err_t esp_post_event_cb(esp_http_client_event_t *evt)
{
    if (evt->event_id != HTTP_EVENT_ON_DATA || !evt->user_data || evt->data_len <= 0)
        return ESP_OK;
    struct esp_post_ctx *c = evt->user_data;
    size_t n = (size_t)evt->data_len;
    if (n > c->cap - c->len - 1)
        return ESP_FAIL;
    memcpy(c->buf + c->len, evt->data, n);
    c->len += n;
    c->buf[c->len] = 0;
    return ESP_OK;
}

int pb_pal_https_post_json(const char *url, const char *ca_file,
                           const char *bearer_token, const char *json_body,
                           char *resp_out, size_t resp_cap, size_t *resp_len_out)
{
    (void)ca_file;
    if (!url || !bearer_token || !json_body || !resp_out || resp_cap < 2)
        return -1;
    resp_out[0] = 0;

    struct esp_post_ctx pctx = {.buf = resp_out, .len = 0, .cap = resp_cap};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 12000,
        .disable_auto_redirect = true,
        .buffer_size = 1024,
        .buffer_size_tx = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = esp_post_event_cb,
        .user_data = &pctx,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    char auth_hdr[128];
    snprintf(auth_hdr, sizeof(auth_hdr), "Bearer %s", bearer_token);
    int code = -1;
    if (esp_http_client_set_header(client, "Content-Type", "application/json") == ESP_OK &&
        esp_http_client_set_header(client, "Authorization", auth_hdr) == ESP_OK &&
        esp_http_client_set_post_field(client, json_body, (int)strlen(json_body)) == ESP_OK &&
        esp_http_client_perform(client) == ESP_OK) {
        code = esp_http_client_get_status_code(client);
    }
    pb_pal_zeroize(auth_hdr, sizeof(auth_hdr));
    esp_http_client_cleanup(client);
    if (resp_len_out) *resp_len_out = pctx.len;
    return code;
}

pb_pal_sync_t *pb_pal_sync_create(void)
{
    pb_pal_sync_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->mu = xSemaphoreCreateMutex();
    s->notify_sem = xSemaphoreCreateBinary();
    if (!s->mu || !s->notify_sem) {
        if (s->mu) vSemaphoreDelete(s->mu);
        if (s->notify_sem) vSemaphoreDelete(s->notify_sem);
        free(s);
        return NULL;
    }
    return s;
}

void pb_pal_sync_lock(pb_pal_sync_t *s)
{
    if (s && s->mu) xSemaphoreTake(s->mu, portMAX_DELAY);
}

void pb_pal_sync_unlock(pb_pal_sync_t *s)
{
    if (s && s->mu) xSemaphoreGive(s->mu);
}

void pb_pal_sync_wait(pb_pal_sync_t *s, uint32_t timeout_ms)
{
    if (!s || !s->mu || !s->notify_sem) return;
    // Binary semaphore latches notifications issued between Give(mu) and Take(notify_sem),
    // preventing lost wakeups for the single job_worker consumer loop.
    xSemaphoreGive(s->mu);
    (void)xSemaphoreTake(s->notify_sem, pdMS_TO_TICKS(timeout_ms ? timeout_ms : 1u));
    xSemaphoreTake(s->mu, portMAX_DELAY);
}

void pb_pal_sync_notify_all(pb_pal_sync_t *s)
{
    if (s && s->notify_sem) xSemaphoreGive(s->notify_sem);
}

void pb_pal_sync_destroy(pb_pal_sync_t *s)
{
    if (!s) return;
    if (s->notify_sem) vSemaphoreDelete(s->notify_sem);
    if (s->mu) vSemaphoreDelete(s->mu);
    free(s);
}

static void esp_task_trampoline(void *ctx)
{
    pb_pal_thread_t *th = ctx;
    th->fn(th->arg);
    xSemaphoreGive(th->done_sem);
    vTaskDelete(NULL);
}

pb_pal_thread_t *pb_pal_thread_start(const char *name, pb_pal_thread_role_t role,
                                     void (*fn)(void *), void *arg)
{
    pb_pal_thread_t *th = calloc(1, sizeof(*th));
    if (!th) return NULL;
    th->done_sem = xSemaphoreCreateBinary();
    if (!th->done_sem) {
        free(th);
        return NULL;
    }
    th->fn = fn;
    th->arg = arg;

    // xTaskCreate allocates task stacks strictly in internal DRAM (never PSRAM).
    uint32_t stack_bytes = (role == PB_PAL_ROLE_JOB) ? ESP_JOB_TASK_STACK : ESP_WSS_TASK_STACK;
    if (xTaskCreate(esp_task_trampoline, name ? name : "pb_rem",
                    stack_bytes, th, ESP_TASK_PRIORITY, &th->task) != pdPASS) {
        vSemaphoreDelete(th->done_sem);
        free(th);
        return NULL;
    }
    return th;
}

void pb_pal_thread_join(pb_pal_thread_t *th)
{
    if (!th) return;
    (void)xSemaphoreTake(th->done_sem, portMAX_DELAY);
    vSemaphoreDelete(th->done_sem);
    free(th);
}

#else // PB_REMOTE_ESP32_HOST_SIM stubs for non-crypto transport hooks on host builds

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
pb_pal_http_t *pb_pal_http_open(const char *u, const char *c, uint32_t ct, uint32_t io)
{ (void)u; (void)c; (void)ct; (void)io; return NULL; }
bool pb_pal_http_fetch_range(pb_pal_http_t *h, uint64_t s, uint64_t e, uint8_t *d, size_t l)
{ (void)h; (void)s; (void)e; (void)d; (void)l; return false; }
void pb_pal_http_close(pb_pal_http_t *h) { (void)h; }
int pb_pal_https_post_json(const char *u, const char *c, const char *b, const char *j,
                           char *ro, size_t rc, size_t *rl)
{ (void)u; (void)c; (void)b; (void)j; (void)ro; (void)rc; (void)rl; return -1; }
pb_pal_sync_t *pb_pal_sync_create(void) { return NULL; }
void pb_pal_sync_lock(pb_pal_sync_t *s) { (void)s; }
void pb_pal_sync_unlock(pb_pal_sync_t *s) { (void)s; }
void pb_pal_sync_wait(pb_pal_sync_t *s, uint32_t m) { (void)s; (void)m; }
void pb_pal_sync_notify_all(pb_pal_sync_t *s) { (void)s; }
void pb_pal_sync_destroy(pb_pal_sync_t *s) { (void)s; }
pb_pal_thread_t *pb_pal_thread_start(const char *n, pb_pal_thread_role_t r, void (*f)(void *), void *a)
{ (void)n; (void)r; (void)f; (void)a; return NULL; }
void pb_pal_thread_join(pb_pal_thread_t *th) { (void)th; }

#endif // ESP_PLATFORM

#endif // PB_REMOTE && (ESP_PLATFORM || PB_REMOTE_ESP32_HOST_SIM)
