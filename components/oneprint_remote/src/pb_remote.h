// OnePrint Remote Print v1 (Cross-Platform Padavan Linux & ESP32-S3 ESP-IDF 5.x):
// Outbound WSS control channel + 64 KiB HTTP Range pull + ECDH P-256 / AES-128-GCM
// streaming envelope decryptor feeding airprint/raster.c and printer_driver_t.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pb_usb_probe.h"

#ifdef PB_REMOTE
#include "airprint.h"
#include "printer_driver.h"

// ESP32-S3 N16R8 (8 MB Octal PSRAM) places range_pull_t (~132 KiB) in SPIRAM and
// keeps full 64 KiB chunk compatibility with Web Crypto and Cloud Relay IPPS.
// Define PB_REMOTE_NO_PSRAM only on bare 512 KB SRAM boards without external PSRAM.
#ifndef PB_REMOTE_CHUNK_PLAIN
#if defined(ESP_PLATFORM) && defined(PB_REMOTE_NO_PSRAM)
#define PB_REMOTE_CHUNK_PLAIN 16384u
#else
#define PB_REMOTE_CHUNK_PLAIN 65536u
#endif
#endif

#define PB_REMOTE_GCM_TAG 16u
#define PB_REMOTE_CHUNK_WIRE (PB_REMOTE_CHUNK_PLAIN + PB_REMOTE_GCM_TAG)
#define PB_REMOTE_HDR_LEN 108u
#define PB_REMOTE_MAX_JOB_BYTES (128ULL * 1024ULL * 1024ULL)

// Platform USB slot hooks supplied by pb_main.c (Padavan) or esp32 main bridge.
// pb_remote acquires and releases pb_slot_wait(slot, PB_USB_LOCAL, ...) around
// slot_open() .. slot_close(), so these callbacks only perform raw slot I/O.
typedef struct {
    void *ctx;
    unsigned idle_ms;
    int slot0_x_shift_hmm;
    bool (*probe_slot)(void *ctx, unsigned slot, pb_usb_printer_t *out, const printer_driver_t **drv_out);
    int (*slot_open)(void *ctx, unsigned slot, const printer_driver_t *drv);
    int (*slot_write)(void *ctx, unsigned slot, const uint8_t *data, size_t len);
    int (*slot_read)(void *ctx, unsigned slot, uint8_t *buf, size_t cap, uint32_t timeout_ms);
    int (*slot_sync)(void *ctx, unsigned slot, const char *what);
    void (*slot_close)(void *ctx, unsigned slot, bool link_ok);
} pb_remote_ops_t;

// OPR1 108-byte binary envelope header preceding chunk 0 in object storage:
//   [0..3]    "OPR1" magic
//   [4]       version = 1
//   [5]       flags: bits 0..1 = sides (0=one-sided, 1=long-edge, 2=short-edge), bit 2 = force_mono
//   [6..7]    copies (uint16_t BE, 1..99)
//   [8..23]   job_uuid (16-byte binary UUID; bound into HKDF info and per-chunk GCM AAD)
//   [24..88]  ephem_pub (65-byte uncompressed P-256 point 0x04 || X[32] || Y[32])
//   [89..91]  reserved (must be 0x000000)
//   [92..99]  total_plain_len (uint64_t BE, >0 exact URF/PWG byte count)
//   [100..103] chunk_plain_len (uint32_t BE, 16384 or 65536)
//   [104..107] reserved2 (must be 0x00000000)
typedef struct {
    uint8_t version;
    uint8_t sides;
    bool force_mono;
    uint16_t copies;
    uint8_t job_uuid[16];
    uint8_t ephem_pub[65];
    uint64_t total_plain_len;
    uint32_t chunk_plain_len;
} pb_remote_hdr_t;

void pb_remote_init(const pb_remote_ops_t *ops);
void pb_remote_start(void);
void pb_remote_stop(void);
void pb_remote_notify_usb_changed(void);
bool pb_remote_http(airprint_http_t *h, const char *method, const char *path);

// Exposed for deterministic host unit tests (Padavan EVP_PKEY* or ESP32 pb_pal_key_t*).
bool pb_remote_parse_hdr(const uint8_t raw[PB_REMOTE_HDR_LEN], pb_remote_hdr_t *out);
bool pb_remote_derive_keys(const uint8_t raw_hdr[PB_REMOTE_HDR_LEN], const void *device_key,
                           uint8_t cek_out[16], uint8_t base_nonce_out[12]);
bool pb_remote_decrypt_chunk(const uint8_t cek[16], const uint8_t base_nonce[12],
                             const uint8_t job_uuid[16], uint32_t chunk_idx, bool is_final,
                             const uint8_t *wire, size_t wire_len,
                             uint8_t *plain_out, size_t *plain_len_out);
#else
typedef struct { int unused; } pb_remote_ops_t;
static inline void pb_remote_init(const pb_remote_ops_t *ops) { (void)ops; }
static inline void pb_remote_start(void) {}
static inline void pb_remote_stop(void) {}
static inline void pb_remote_notify_usb_changed(void) {}
#endif
