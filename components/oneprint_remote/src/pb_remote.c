// OnePrint Remote Print v1 (Cross-Platform Core + Padavan Linux Default PAL):
// - Control plane: outbound TLS 1.2+ RFC 6455 WSS client (pb_remote_pal.h)
// - Data plane: on-demand 64 KiB HTTPS Range pull (Keep-Alive, zero /tmp spool)
// - Security: ECDH P-256 + HKDF-SHA256 + RFC 8188 chunked AES-128-GCM (tag verified per chunk)
// - Execution: pb_slot_wait(PB_USB_LOCAL) -> airprint/raster.c -> printer_driver_t
//
// Build targets:
//   - Padavan Linux (default): compiles both core and built-in OpenSSL/libcurl/NVRAM/pthread PAL.
//   - ESP32-S3 (ESP_PLATFORM): compiles only pure-C11 core; link with pb_remote_esp32.c.
//   - Host cross-PAL tests (-DPB_REMOTE_EXTERNAL_PAL): link core against external PAL (e.g. mbedTLS).
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "pb_remote.h"

#ifdef PB_REMOTE

#include "pb_config.h"
#include "pb_remote_pal.h"
#include "pb_scheduler.h"
#include "raster.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef PB_REMOTE_TEST
#include "pb_remote_test_config.h"
#else
#ifndef REMOTE_WSS_HOST
#define REMOTE_WSS_HOST "oneprint.cloud"
#endif
#ifndef REMOTE_WSS_PORT
#define REMOTE_WSS_PORT "443"
#endif
#ifndef REMOTE_WSS_PATH
#define REMOTE_WSS_PATH "/api/v1/remote/ws"
#endif
#ifndef REMOTE_CA_FILE
#define REMOTE_CA_FILE "/etc_ro/oneprint-cloud-roots.pem"
#endif
#endif

#define WS_PING_INTERVAL_MS 25000u
#define WS_PONG_TIMEOUT_MS  10000u
#define WS_MAX_FRAME         4096u
#define REMOTE_QUEUE_CAP        8u

typedef struct {
    bool used;
    unsigned slot;
    char job_id_str[37];        // canonical UUID string from WSS control plane
    uint8_t job_uuid[16];       // parsed 16-byte binary UUID
    char blob_url[384];         // pre-signed HTTPS R2 / OSS / relay object URL
} remote_job_item_t;

static struct {
    pb_remote_ops_t ops;
    pb_pal_sync_t *sync;
    pb_pal_wake_t *wake;

    pb_pal_key_t *device_key;
    char pubkey_spki_b64[136];
    char bearer_token[65];
    char reference[28];
    const char *status;

    atomic_bool running;
    atomic_bool caps_dirty;
    atomic_bool cancel_active;
    char active_job_id[37];

    remote_job_item_t queue[REMOTE_QUEUE_CAP];
    unsigned q_head, q_count;

    // Outbound JSON status ring pushed by job_worker -> sent by wss_worker
    char tx_msgs[8][384];
    unsigned tx_head, tx_count;

    pb_pal_thread_t *wss_thread;
    pb_pal_thread_t *job_thread;
} R = {
    .status = "off",
};

// ============================================================================
// Portable big-endian & hex/UUID helpers (zero OS dependencies)

static uint16_t be16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint64_t be64(const uint8_t *p)
{
    return (uint64_t)be32(p) << 32 | be32(p + 4);
}
static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_uuid_bytes(const char *s, uint8_t out[16])
{
    if (strlen(s) != 36) return false;
    size_t bi = 0;
    for (size_t i = 0; i < 36;) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i++] != '-') return false;
            continue;
        }
        int a = hex_nibble(s[i]), b = hex_nibble(s[i + 1]);
        if (a < 0 || b < 0 || bi >= 16) return false;
        out[bi++] = (uint8_t)((a << 4) | b);
        i += 2;
    }
    return bi == 16;
}

static unsigned slot_paper_flags(const printer_driver_t *d)
{
    unsigned f = 0;
    for (int i = 0; d && i < d->npapers; i++) {
        const char *name = d->papers[i].name;
        if (!name) continue;
        if (!strcmp(name, "A4")) f |= 1u;
        else if (!strcmp(name, "Letter")) f |= 2u;
        else if (!strcmp(name, "4x6")) f |= 4u;
        else if (!strcmp(name, "Legal")) f |= 8u;
        else if (!strcmp(name, "A3")) f |= 16u;
        else if (!strcmp(name, "A5")) f |= 32u;
    }
    return f;
}

static unsigned probe_online_slots_mask(void)
{
    unsigned mask = 0;
    for (unsigned s = 0; s < PB_USB_SLOTS; s++) {
        pb_usb_printer_t u = {0};
        const printer_driver_t *d = NULL;
        if (R.ops.probe_slot && R.ops.probe_slot(R.ops.ctx, s, &u, &d) && d && !d->usb_ipp)
            mask |= (1u << s);
    }
    return mask;
}

static void set_status(const char *st)
{
    if (R.sync) pb_pal_sync_lock(R.sync);
    R.status = st;
    if (R.sync) pb_pal_sync_unlock(R.sync);
}

static void queue_ws_tx(const char *json)
{
    if (!R.sync) return;
    pb_pal_sync_lock(R.sync);
    if (R.tx_count < 8) {
        unsigned idx = (R.tx_head + R.tx_count) % 8;
        snprintf(R.tx_msgs[idx], sizeof(R.tx_msgs[idx]), "%s", json);
        R.tx_count++;
    }
    pb_pal_sync_unlock(R.sync);
    if (R.wake) pb_pal_wake_signal(R.wake);
}

// ============================================================================
// Envelope parsing, ECDH P-256 + RFC 5869 HKDF-SHA256 & chunked AES-128-GCM

bool pb_remote_parse_hdr(const uint8_t raw[PB_REMOTE_HDR_LEN], pb_remote_hdr_t *out)
{
    if (!raw || !out || memcmp(raw, "OPR1", 4) != 0 || raw[4] != 1)
        return false;
    if (raw[24] != 0x04 || (raw[89] | raw[90] | raw[91]) != 0 || be32(raw + 104) != 0)
        return false;
    uint8_t flags = raw[5];
    if ((flags & ~0x07u) != 0 || (flags & 0x03u) > 2)
        return false;
    uint16_t copies = be16(raw + 6);
    uint64_t total_plain = be64(raw + 92);
    uint32_t chunk_plain = be32(raw + 100);
    if (copies < 1 || copies > 99)
        return false;
    if (chunk_plain != 16384u && chunk_plain != 65536u)
        return false;
    if (total_plain == 0 || total_plain > PB_REMOTE_MAX_JOB_BYTES)
        return false;

    out->version = raw[4];
    out->sides = (uint8_t)(flags & 0x03u);
    out->force_mono = (flags & 0x04u) != 0;
    out->copies = copies;
    memcpy(out->job_uuid, raw + 8, 16);
    memcpy(out->ephem_pub, raw + 24, 65);
    out->total_plain_len = total_plain;
    out->chunk_plain_len = chunk_plain;
    return true;
}

// Portable RFC 5869 HKDF-SHA256 built atop pb_pal_hmac_sha256().
static bool hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                        const uint8_t *salt, size_t salt_len,
                        const uint8_t *info, size_t info_len,
                        uint8_t *okm, size_t okm_len)
{
    if (okm_len > 64 || info_len > 256) return false;
    uint8_t prk[32], t[32], blk[32 + 256 + 1];
    if (!pb_pal_hmac_sha256(salt, salt_len, ikm, ikm_len, prk))
        return false;

    size_t generated = 0;
    uint8_t counter = 1;
    bool ok = true;
    while (generated < okm_len) {
        size_t blen = 0;
        if (counter > 1) {
            memcpy(blk, t, 32);
            blen += 32;
        }
        memcpy(blk + blen, info, info_len);
        blen += info_len;
        blk[blen++] = counter;
        if (!pb_pal_hmac_sha256(prk, 32, blk, blen, t)) {
            ok = false;
            break;
        }
        size_t take = (okm_len - generated < 32) ? (okm_len - generated) : 32;
        memcpy(okm + generated, t, take);
        generated += take;
        counter++;
    }
    pb_pal_zeroize(prk, sizeof(prk));
    pb_pal_zeroize(t, sizeof(t));
    pb_pal_zeroize(blk, sizeof(blk));
    return ok;
}

bool pb_remote_derive_keys(const uint8_t raw_hdr[PB_REMOTE_HDR_LEN], const void *device_key,
                           uint8_t cek_out[16], uint8_t base_nonce_out[12])
{
    pb_remote_hdr_t hdr;
    if (!device_key || !cek_out || !base_nonce_out || !pb_remote_parse_hdr(raw_hdr, &hdr))
        return false;

    uint8_t shared[32], okm[28];
    bool ok = pb_pal_ecdh_p256((const pb_pal_key_t *)device_key, hdr.ephem_pub, shared);
    if (ok) {
        // Bind the entire 108-byte OPR1 header into HKDF info so altering any
        // header metadata field invalidates chunk 0's GCM authentication tag.
        static const char label[] = "OnePrint-E2EE-v1";
        uint8_t info[sizeof(label) - 1 + PB_REMOTE_HDR_LEN];
        memcpy(info, label, sizeof(label) - 1);
        memcpy(info + sizeof(label) - 1, raw_hdr, PB_REMOTE_HDR_LEN);
        ok = hkdf_sha256(shared, 32, hdr.job_uuid, 16, info, sizeof(info), okm, sizeof(okm));
        if (ok) {
            memcpy(cek_out, okm, 16);
            memcpy(base_nonce_out, okm + 16, 12);
        }
        pb_pal_zeroize(info, sizeof(info));
    }
    pb_pal_zeroize(shared, sizeof(shared));
    pb_pal_zeroize(okm, sizeof(okm));
    return ok;
}

bool pb_remote_decrypt_chunk(const uint8_t cek[16], const uint8_t base_nonce[12],
                             const uint8_t job_uuid[16], uint32_t chunk_idx, bool is_final,
                             const uint8_t *wire, size_t wire_len,
                             uint8_t *plain_out, size_t *plain_len_out)
{
    if (!cek || !base_nonce || !job_uuid || !wire || wire_len <= PB_REMOTE_GCM_TAG ||
        !plain_out || !plain_len_out)
        return false;

    const size_t ct_len = wire_len - PB_REMOTE_GCM_TAG;
    uint8_t nonce[12];
    memcpy(nonce, base_nonce, 12);
    uint8_t idx_be[4];
    put_be32(idx_be, chunk_idx);
    for (int i = 0; i < 4; i++)
        nonce[8 + i] ^= idx_be[i];

    // 21-byte AAD prevents cross-job splicing, chunk reordering, and premature EOF truncation.
    uint8_t aad[21];
    memcpy(aad, job_uuid, 16);
    memcpy(aad + 16, idx_be, 4);
    aad[20] = is_final ? 1u : 0u;

    bool ok = pb_pal_aes128_gcm_decrypt(cek, nonce, aad, sizeof(aad),
                                        wire, ct_len, wire + ct_len, plain_out);
    pb_pal_zeroize(nonce, sizeof(nonce));
    if (!ok) {
        pb_pal_zeroize(plain_out, ct_len);
        *plain_len_out = 0;
        return false;
    }
    *plain_len_out = ct_len;
    return true;
}

// ============================================================================
// Data Plane: 64 KiB HTTPS Range pull -> AES-128-GCM -> raster_decode -> driver

typedef struct {
    pb_pal_http_t *http;
    const remote_job_item_t *item;
    pb_remote_hdr_t hdr;
    uint8_t cek[16];
    uint8_t base_nonce[12];

    uint32_t next_chunk;
    uint32_t total_chunks;
    uint64_t bytes_decrypted;
    bool eof_authenticated;

    uint8_t wire_buf[PB_REMOTE_HDR_LEN + PB_REMOTE_CHUNK_WIRE];
    uint8_t plain_buf[PB_REMOTE_CHUNK_PLAIN];
    size_t plain_pos, plain_len;
} range_pull_t;

static bool https_url_safe(const char *url)
{
    if (strncmp(url, "https://", 8) != 0) return false;
    for (const char *p = url; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    return true;
}

static bool fetch_exact_range(range_pull_t *rp, uint64_t start, uint64_t end)
{
    size_t expected = (size_t)(end - start + 1);
    if (expected > sizeof(rp->wire_buf)) return false;

    for (int attempt = 0; attempt < 3; attempt++) {
        if (atomic_load(&R.cancel_active) || !atomic_load(&R.running))
            return false;
        if (pb_pal_http_fetch_range(rp->http, start, end, rp->wire_buf, expected))
            return true;
        pb_pal_sleep_ms(200u * (uint32_t)(attempt + 1));
    }
    return false;
}

static bool pull_init_envelope(range_pull_t *rp)
{
    if (!https_url_safe(rp->item->blob_url))
        return false;
    rp->http = pb_pal_http_open(rp->item->blob_url, REMOTE_CA_FILE, 6000u, 25000u);
    if (!rp->http)
        return false;

    if (!fetch_exact_range(rp, 0, PB_REMOTE_HDR_LEN - 1))
        return false;
    if (!pb_remote_parse_hdr(rp->wire_buf, &rp->hdr))
        return false;
    // Prevent cross-job replay: envelope UUID must match WSS-dispatched job_id.
    if (memcmp(rp->hdr.job_uuid, rp->item->job_uuid, 16) != 0)
        return false;
    if (rp->hdr.chunk_plain_len > PB_REMOTE_CHUNK_PLAIN)
        return false;
    if (!pb_remote_derive_keys(rp->wire_buf, R.device_key, rp->cek, rp->base_nonce))
        return false;

    rp->total_chunks = (uint32_t)((rp->hdr.total_plain_len + rp->hdr.chunk_plain_len - 1) /
                                  rp->hdr.chunk_plain_len);
    rp->next_chunk = 0;
    rp->bytes_decrypted = 0;
    rp->eof_authenticated = false;
    return rp->total_chunks > 0;
}

static void pull_cleanup(range_pull_t *rp)
{
    if (rp->http) {
        pb_pal_http_close(rp->http);
        rp->http = NULL;
    }
    pb_pal_zeroize(rp->cek, sizeof(rp->cek));
    pb_pal_zeroize(rp->base_nonce, sizeof(rp->base_nonce));
    pb_pal_zeroize(rp->plain_buf, sizeof(rp->plain_buf));
}

// raster_read_fn implementation: pulls & authenticates one 64 KiB GCM chunk on demand.
static int remote_raster_read(void *ctx, uint8_t *buf, size_t n)
{
    range_pull_t *rp = ctx;
    if (atomic_load(&R.cancel_active))
        return -1;
    if (rp->plain_pos == rp->plain_len) {
        if (rp->eof_authenticated)
            return 0;
        if (rp->next_chunk >= rp->total_chunks)
            return -1;

        const bool is_final = (rp->next_chunk + 1 == rp->total_chunks);
        const uint64_t rem_plain = rp->hdr.total_plain_len - rp->bytes_decrypted;
        const size_t chunk_plain = is_final ? (size_t)rem_plain : (size_t)rp->hdr.chunk_plain_len;
        const size_t chunk_wire = chunk_plain + PB_REMOTE_GCM_TAG;
        const uint64_t offset = PB_REMOTE_HDR_LEN +
                                (uint64_t)rp->next_chunk *
                                    ((uint64_t)rp->hdr.chunk_plain_len + PB_REMOTE_GCM_TAG);

        if (!fetch_exact_range(rp, offset, offset + chunk_wire - 1))
            return -1;
        size_t got_plain = 0;
        if (!pb_remote_decrypt_chunk(rp->cek, rp->base_nonce, rp->hdr.job_uuid,
                                     rp->next_chunk, is_final,
                                     rp->wire_buf, chunk_wire,
                                     rp->plain_buf, &got_plain) ||
            got_plain != chunk_plain)
            return -1;

        rp->plain_pos = 0;
        rp->plain_len = got_plain;
        rp->bytes_decrypted += got_plain;
        rp->next_chunk++;
        if (is_final)
            rp->eof_authenticated = (rp->bytes_decrypted == rp->hdr.total_plain_len);
    }

    size_t take = rp->plain_len - rp->plain_pos;
    if (take > n) take = n;
    memcpy(buf, rp->plain_buf + rp->plain_pos, take);
    rp->plain_pos += take;
    return (int)take;
}

// Raster -> printer_driver_t pipeline (mirrors airprint.c:1406-1501)
typedef struct {
    unsigned slot;
    const printer_driver_t *drv;
    const char *device_id;
    printer_io_t io;
    void *drv_job;
    int dpi;
    uint8_t req_sides;
    bool force_mono;
    bool force_gray;
    uint8_t *gray_row;
    int gray_w;
    bool write_failed;
    int last_w, last_h;
    int impressions;
    int sheets;
} remote_pipe_t;

static int rpipe_write(void *ctx, const uint8_t *data, size_t len)
{
    remote_pipe_t *p = ctx;
    if (!R.ops.slot_write || R.ops.slot_write(R.ops.ctx, p->slot, data, len) < 0) {
        p->write_failed = true;
        return -1;
    }
    return 0;
}

static int rpipe_read(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    remote_pipe_t *p = ctx;
    return R.ops.slot_read ? R.ops.slot_read(R.ops.ctx, p->slot, buf, cap, timeout_ms) : -1;
}

static int rpipe_sync(void *ctx, const char *what)
{
    remote_pipe_t *p = ctx;
    return R.ops.slot_sync ? R.ops.slot_sync(R.ops.ctx, p->slot, what) : 0;
}

static bool rpipe_stopped(void *ctx)
{
    (void)ctx;
    return atomic_load(&R.cancel_active) || !atomic_load(&R.running);
}

static int rpipe_page_begin(void *user, const raster_page_t *pg)
{
    remote_pipe_t *p = user;
    const printer_driver_t *d = p->drv;
    if (rpipe_stopped(p)) return 1;
    if (!printer_driver_has_dpi(d, pg->dpi)) return 2;
    if (!p->drv_job) {
        int paper = printer_driver_paper_for(d, pg->width, pg->height, pg->dpi);
        p->io = (printer_io_t){
            .write = rpipe_write,
            .sync = R.ops.slot_sync ? rpipe_sync : NULL,
            .read = (!strncmp(d->id, "canon-capt", 10) && R.ops.slot_read) ? rpipe_read : NULL,
            .stopped = rpipe_stopped,
            .ctx = p,
            .x_shift_hmm = p->slot == 0 ? R.ops.slot0_x_shift_hmm : 0,
            .sides = printer_driver_duplex(d, p->device_id) ? (int)p->req_sides : 0,
        };
        p->dpi = pg->dpi;
        p->drv_job = d->job_begin(d, &p->io, pg->dpi, paper);
        if (!p->drv_job) return 3;
    } else if (pg->dpi != p->dpi) {
        return 2;
    }
    bool fg = (!d->color || p->force_mono) && pg->bytes_pp == 3;
    if (fg && (p->gray_w != pg->width || !p->gray_row)) {
        uint8_t *row = pb_pal_realloc_large(p->gray_row, (size_t)pg->width);
        if (!row) return 3;
        p->gray_row = row;
        p->gray_w = pg->width;
    }
    p->last_w = pg->width;
    p->last_h = pg->height;
    p->force_gray = fg;
    return d->page_begin(p->drv_job, pg->width, pg->height, fg ? 1 : pg->bytes_pp) ? 4 : 0;
}

static int rpipe_line(void *user, int y, const uint8_t *px)
{
    remote_pipe_t *p = user;
    if (rpipe_stopped(p)) return 1;
    const uint8_t *row = px;
    if (p->force_gray && px) {
        uint8_t *g = p->gray_row;
        for (int x = 0; x < p->gray_w; x++) {
            const uint8_t *q = px + (size_t)x * 3u;
            g[x] = (uint8_t)((q[0] * 77u + q[1] * 150u + q[2] * 29u) >> 8);
        }
        row = g;
    }
    return p->drv->page_line(p->drv_job, y, row) ? 4 : 0;
}

static int rpipe_page_end(void *user, const raster_page_t *pg)
{
    remote_pipe_t *p = user;
    if (p->drv->page_end(p->drv_job)) return 4;
    p->impressions++;
    if (!p->io.sides || (pg->page & 1))
        p->sheets++;
    return 0;
}

static bool sched_cancel_cb(void *ctx)
{
    (void)ctx;
    return atomic_load(&R.cancel_active) || !atomic_load(&R.running);
}

static void execute_remote_job(const remote_job_item_t *item)
{
    char msg[384];
    // Allocated in SPIRAM on ESP32-S3 (~132 KiB: 0 B internal SRAM consumed).
    range_pull_t *rp = pb_pal_calloc_large(1, sizeof(*rp));
    if (!rp) return;
    rp->item = item;

    if (!pull_init_envelope(rp)) {
        snprintf(msg, sizeof(msg),
                 "{\"type\":\"job_status\",\"job_id\":\"%s\",\"state\":\"aborted\",\"reason\":\"envelope-auth-failed\"}",
                 item->job_id_str);
        queue_ws_tx(msg);
        pull_cleanup(rp);
        pb_pal_free(rp);
        return;
    }

    unsigned wait_ms = (R.ops.idle_ms ? R.ops.idle_ms : 5000u) + 15000u;
    if (!pb_slot_wait(item->slot, PB_USB_LOCAL, wait_ms, sched_cancel_cb, NULL)) {
        const char *st = atomic_load(&R.cancel_active) ? "canceled" : "aborted";
        const char *rs = atomic_load(&R.cancel_active) ? "job-canceled-by-user" : "slot-busy-timeout";
        snprintf(msg, sizeof(msg),
                 "{\"type\":\"job_status\",\"job_id\":\"%s\",\"state\":\"%s\",\"reason\":\"%s\"}",
                 item->job_id_str, st, rs);
        queue_ws_tx(msg);
        pull_cleanup(rp);
        pb_pal_free(rp);
        return;
    }

    pb_usb_printer_t usb_info = {0};
    const printer_driver_t *drv = NULL;
    bool opened = R.ops.probe_slot && R.ops.probe_slot(R.ops.ctx, item->slot, &usb_info, &drv) &&
                  drv && !drv->usb_ipp && drv->job_begin && drv->page_begin &&
                  drv->page_line && drv->page_end && drv->job_end &&
                  R.ops.slot_open && R.ops.slot_open(R.ops.ctx, item->slot, drv) == 0;
    if (!opened) {
        pb_slot_release(item->slot, PB_USB_LOCAL);
        snprintf(msg, sizeof(msg),
                 "{\"type\":\"job_status\",\"job_id\":\"%s\",\"state\":\"aborted\",\"reason\":\"printer-offline\"}",
                 item->job_id_str);
        queue_ws_tx(msg);
        pull_cleanup(rp);
        pb_pal_free(rp);
        return;
    }

    snprintf(msg, sizeof(msg),
             "{\"type\":\"job_status\",\"job_id\":\"%s\",\"state\":\"processing\",\"reason\":\"job-printing\"}",
             item->job_id_str);
    queue_ws_tx(msg);

    remote_pipe_t pipe = {
        .slot = item->slot,
        .drv = drv,
        .device_id = usb_info.device_id,
        .req_sides = rp->hdr.sides,
        .force_mono = rp->hdr.force_mono,
    };
    raster_cb_t cb = {.page_begin = rpipe_page_begin, .line = rpipe_line, .page_end = rpipe_page_end};

    int rc = 0, first_pages = 0;
    for (uint16_t copy = 0; copy < rp->hdr.copies; copy++) {
        if (copy > 0) {
            // Align odd-page duplex sets onto a fresh physical sheet (mirrors airprint.c:1727).
            if (pipe.io.sides && (first_pages & 1) &&
                (drv->page_begin(pipe.drv_job, pipe.last_w, pipe.last_h, 1) || drv->page_end(pipe.drv_job))) {
                rc = -1;
                break;
            }
            // Zero-/tmp-spool multi-copy: rewind chunk cursor to 0 and re-pull 64 KiB chunks.
            rp->next_chunk = 0;
            rp->bytes_decrypted = 0;
            rp->plain_pos = rp->plain_len = 0;
            rp->eof_authenticated = false;
        }
        rc = raster_decode(remote_raster_read, rp, &cb, &pipe);
        if (copy == 0) first_pages = rc;
        if (rc <= 0 || !rp->eof_authenticated || atomic_load(&R.cancel_active))
            break;
    }

    bool link_ok = true;
    if (pipe.drv_job && drv->job_end(pipe.drv_job) != 0)
        link_ok = false;
    if (pipe.write_failed)
        link_ok = false;
    if (R.ops.slot_close)
        R.ops.slot_close(R.ops.ctx, item->slot, link_ok);
    pb_slot_release(item->slot, PB_USB_LOCAL);
    pb_pal_free(pipe.gray_row);

    bool canceled = atomic_load(&R.cancel_active);
    bool ok = !canceled && link_ok && rc > 0 && rp->eof_authenticated;
    snprintf(msg, sizeof(msg),
             "{\"type\":\"job_status\",\"job_id\":\"%s\",\"state\":\"%s\",\"reason\":\"%s\","
             "\"impressions\":%d,\"sheets\":%d}",
             item->job_id_str,
             canceled ? "canceled" : ok ? "completed" : "aborted",
             canceled ? "job-canceled-by-user" : ok ? "job-completed-successfully" : "document-or-device-error",
             pipe.impressions, pipe.sheets);
    queue_ws_tx(msg);

    pull_cleanup(rp);
    pb_pal_free(rp);
}

static void job_worker_main(void *arg)
{
    (void)arg;
    while (atomic_load(&R.running)) {
        remote_job_item_t item = {0};
        bool have_item = false;
        pb_pal_sync_lock(R.sync);
        while (R.q_count == 0 && atomic_load(&R.running))
            pb_pal_sync_wait(R.sync, 1000u);
        if (R.q_count > 0 && atomic_load(&R.running)) {
            item = R.queue[R.q_head];
            R.q_head = (R.q_head + 1) % REMOTE_QUEUE_CAP;
            R.q_count--;
            have_item = true;
            if (item.used) {
                snprintf(R.active_job_id, sizeof(R.active_job_id), "%s", item.job_id_str);
                atomic_store(&R.cancel_active, false);
            }
        }
        pb_pal_sync_unlock(R.sync);

        if (have_item && item.used) {
            execute_remote_job(&item);
            pb_pal_sync_lock(R.sync);
            R.active_job_id[0] = 0;
            atomic_store(&R.cancel_active, false);
            pb_pal_sync_unlock(R.sync);
        } else if (have_item && item.job_id_str[0]) {
            char cmsg[256];
            snprintf(cmsg, sizeof(cmsg),
                     "{\"type\":\"job_status\",\"job_id\":\"%s\",\"state\":\"canceled\",\"reason\":\"job-canceled-by-user\"}",
                     item.job_id_str);
            queue_ws_tx(cmsg);
        }
    }
}

// ============================================================================
// Control Plane: Portable RFC 6455 WSS Client over pb_pal_tls_t

static int tls_read_exact(pb_pal_tls_t *tls, void *buf, size_t len)
{
    uint8_t *p = buf;
    size_t got = 0;
    while (got < len) {
        int n = pb_pal_tls_read_some(tls, p + got, len - got);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static pb_pal_tls_t *wss_connect(void)
{
    if (!pb_pal_clock_valid())
        return NULL;

    pb_pal_tls_t *tls = pb_pal_tls_connect(REMOTE_WSS_HOST, REMOTE_WSS_PORT, REMOTE_CA_FILE, 10000u);
    if (!tls)
        return NULL;

    uint8_t nonce[16];
    char ws_key[32], expected_accept[32], host_hdr[128], req[640], resp[1024];
    if (!pb_pal_random(nonce, sizeof(nonce)) ||
        !pb_pal_ws_compute_accept(nonce, ws_key, expected_accept)) {
        pb_pal_tls_close(tls);
        return NULL;
    }

    if (strcmp(REMOTE_WSS_PORT, "443") == 0)
        snprintf(host_hdr, sizeof(host_hdr), "%s", REMOTE_WSS_HOST);
    else
        snprintf(host_hdr, sizeof(host_hdr), "%s:%s", REMOTE_WSS_HOST, REMOTE_WSS_PORT);

    int req_len = snprintf(req, sizeof(req),
                           "GET %s HTTP/1.1\r\n"
                           "Host: %s\r\n"
                           "Upgrade: websocket\r\n"
                           "Connection: Upgrade\r\n"
                           "Authorization: Bearer %s\r\n"
                           "X-OnePrint-Ref: %s\r\n"
                           "Sec-WebSocket-Key: %s\r\n"
                           "Sec-WebSocket-Version: 13\r\n\r\n",
                           REMOTE_WSS_PATH, host_hdr, R.bearer_token, R.reference, ws_key);
    bool ok = req_len > 0 && (size_t)req_len < sizeof(req) &&
              pb_pal_tls_write_all(tls, req, (size_t)req_len) == 0;
    pb_pal_zeroize(req, sizeof(req));
    if (!ok) {
        pb_pal_tls_close(tls);
        return NULL;
    }

    size_t rpos = 0;
    while (rpos + 1 < sizeof(resp)) {
        if (tls_read_exact(tls, resp + rpos, 1) < 0) {
            pb_pal_tls_close(tls);
            return NULL;
        }
        rpos++;
        resp[rpos] = 0;
        if (rpos >= 4 && !memcmp(resp + rpos - 4, "\r\n\r\n", 4))
            break;
    }
    if (strncmp(resp, "HTTP/1.1 101", 12) != 0 ||
        (resp[12] != ' ' && resp[12] != '\r') ||
        !strstr(resp, expected_accept)) {
        pb_pal_tls_close(tls);
        return NULL;
    }
    (void)pb_pal_tls_set_read_timeout(tls, 2000u);
    return tls;
}

static int wss_send_frame(pb_pal_tls_t *tls, uint8_t opcode, const void *payload, size_t len)
{
    if (len > WS_MAX_FRAME) return -1;
    uint8_t hdr[14], mask[4];
    if (!pb_pal_random(mask, 4)) return -1;
    size_t hlen = 0;
    hdr[hlen++] = (uint8_t)(0x80u | (opcode & 0x0fu));
    if (len < 126) {
        hdr[hlen++] = (uint8_t)(0x80u | len);
    } else {
        hdr[hlen++] = 0x80u | 126u;
        hdr[hlen++] = (uint8_t)(len >> 8);
        hdr[hlen++] = (uint8_t)(len & 0xffu);
    }
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;
    if (pb_pal_tls_write_all(tls, hdr, hlen) < 0) return -1;
    if (len > 0) {
        // Chunked 256B stack masking avoids placing a 4 KiB array on ESP32-S3's 6 KiB WSS stack.
        uint8_t masked[256];
        const uint8_t *src = payload;
        size_t off = 0;
        while (off < len) {
            size_t step = (len - off > sizeof(masked)) ? sizeof(masked) : (len - off);
            for (size_t i = 0; i < step; i++)
                masked[i] = src[off + i] ^ mask[(off + i) & 3u];
            if (pb_pal_tls_write_all(tls, masked, step) < 0) return -1;
            off += step;
        }
    }
    return 0;
}

static int wss_recv_frame(pb_pal_tls_t *tls, uint8_t *opcode_out, char *buf, size_t cap)
{
    uint8_t h[2];
    int n0 = pb_pal_tls_read_some(tls, h, 1);
    if (n0 == PB_PAL_IO_AGAIN)
        return PB_PAL_IO_AGAIN;
    if (n0 <= 0)
        return -1;
    if (tls_read_exact(tls, h + 1, 1) < 0) return -1;
    *opcode_out = h[0] & 0x0fu;
    bool masked = (h[1] & 0x80u) != 0;
    size_t len = h[1] & 0x7fu;
    if (len == 126) {
        uint8_t ext[2];
        if (tls_read_exact(tls, ext, 2) < 0) return -1;
        len = be16(ext);
    } else if (len == 127) {
        return -1; // control plane never accepts >64KB frames
    }
    if (len >= cap || len > WS_MAX_FRAME) return -1;
    uint8_t mask[4] = {0};
    if (masked && tls_read_exact(tls, mask, 4) < 0) return -1;
    if (len > 0 && tls_read_exact(tls, buf, len) < 0) return -1;
    if (masked) {
        for (size_t i = 0; i < len; i++)
            buf[i] = (char)((uint8_t)buf[i] ^ mask[i & 3u]);
    }
    buf[len] = 0;
    return (int)len;
}

// Minimal zero-allocation JSON helpers for fixed control frames.
static bool json_str_field(const char *json, const char *key, char *out, size_t cap)
{
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '"') {
        if (*p == '\\' || (unsigned char)*p < 0x20 || i + 1 >= cap) return false;
        out[i++] = *p++;
    }
    if (*p != '"') return false;
    out[i] = 0;
    return true;
}

static unsigned json_u32_field(const char *json, const char *key, unsigned def_val)
{
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return def_val;
    p += strlen(pat);
    while (*p == ' ') p++;
    if (*p < '0' || *p > '9') return def_val;
    return (unsigned)strtoul(p, NULL, 10);
}

static size_t json_put_str(char *dst, size_t pos, size_t cap, const char *s)
{
    if (pos + 2 >= cap) return cap;
    dst[pos++] = '"';
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c >= 0x7f) continue;
        if (c == '"' || c == '\\') {
            if (pos + 3 >= cap) return cap;
            dst[pos++] = '\\';
        } else if (pos + 2 >= cap) {
            return cap;
        }
        dst[pos++] = (char)c;
    }
    dst[pos++] = '"';
    dst[pos] = 0;
    return pos;
}

static int send_slot_caps(pb_pal_tls_t *tls, char *scratch, size_t scratch_cap)
{
    size_t p = (size_t)snprintf(scratch, scratch_cap,
                                "{\"type\":\"hello_caps\",\"ref\":\"%s\",\"release\":\"%s\","
                                "\"pubkey_p256\":\"%s\",\"max_chunk\":%u,\"slots\":[",
                                R.reference, PB_RELEASE, R.pubkey_spki_b64,
                                (unsigned)PB_REMOTE_CHUNK_PLAIN);
    bool comma = false;
    for (unsigned s = 0; s < PB_USB_SLOTS; s++) {
        pb_usb_printer_t u = {0};
        const printer_driver_t *d = NULL;
        bool online = R.ops.probe_slot && R.ops.probe_slot(R.ops.ctx, s, &u, &d) && d && !d->usb_ipp;
        if (!online) continue;
        int dup = printer_driver_duplex(d, u.device_id);
        if (p + 128 >= scratch_cap) return -1;
        p += (size_t)snprintf(scratch + p, scratch_cap - p, "%s{\"slot\":%u,\"driver\":", comma ? "," : "", s);
        p = json_put_str(scratch, p, scratch_cap, d->id);
        if (p + 96 >= scratch_cap) return -1;
        p += (size_t)snprintf(scratch + p, scratch_cap - p, ",\"model\":");
        p = json_put_str(scratch, p, scratch_cap, d->make_model);
        if (p + 96 >= scratch_cap) return -1;
        p += (size_t)snprintf(scratch + p, scratch_cap - p,
                              ",\"color\":%s,\"duplex\":%d,\"papers\":%u,"
                              "\"margins\":[%d,%d,%d,%d],\"dpi\":[",
                              d->color ? "true" : "false", dup, slot_paper_flags(d),
                              d->margin_left, d->margin_right, d->margin_top, d->margin_bottom);
        for (int r = 0; r < d->nresolutions; r++)
            p += (size_t)snprintf(scratch + p, scratch_cap - p, "%s%d", r ? "," : "", d->resolutions[r]);
        p += (size_t)snprintf(scratch + p, scratch_cap - p, "]}");
        comma = true;
    }
    p += (size_t)snprintf(scratch + p, scratch_cap - p, "]}");
    return p < scratch_cap ? wss_send_frame(tls, 0x1, scratch, p) : -1;
}

static void handle_ws_text(const char *json)
{
    char type[32] = "";
    if (!json_str_field(json, "type", type, sizeof(type))) return;

    if (!strcmp(type, "job_notify")) {
        remote_job_item_t item = {.used = true};
        item.slot = json_u32_field(json, "slot", 0);
        if (item.slot >= PB_USB_SLOTS ||
            !json_str_field(json, "job_id", item.job_id_str, sizeof(item.job_id_str)) ||
            !parse_uuid_bytes(item.job_id_str, item.job_uuid) ||
            !json_str_field(json, "blob_url", item.blob_url, sizeof(item.blob_url)) ||
            !https_url_safe(item.blob_url))
            return;

        pb_pal_sync_lock(R.sync);
        bool dup = (R.active_job_id[0] && !strcmp(R.active_job_id, item.job_id_str));
        for (unsigned n = 0; !dup && n < R.q_count; n++) {
            unsigned idx = (R.q_head + n) % REMOTE_QUEUE_CAP;
            if (R.queue[idx].used && !strcmp(R.queue[idx].job_id_str, item.job_id_str))
                dup = true;
        }
        if (!dup && R.q_count < REMOTE_QUEUE_CAP) {
            unsigned idx = (R.q_head + R.q_count) % REMOTE_QUEUE_CAP;
            R.queue[idx] = item;
            R.q_count++;
            pb_pal_sync_notify_all(R.sync);
        }
        pb_pal_sync_unlock(R.sync);
    } else if (!strcmp(type, "job_cancel")) {
        char jid[37] = "";
        if (!json_str_field(json, "job_id", jid, sizeof(jid))) return;
        pb_pal_sync_lock(R.sync);
        if (R.active_job_id[0] && !strcmp(R.active_job_id, jid))
            atomic_store(&R.cancel_active, true);
        for (unsigned n = 0; n < R.q_count; n++) {
            unsigned idx = (R.q_head + n) % REMOTE_QUEUE_CAP;
            if (!strcmp(R.queue[idx].job_id_str, jid))
                R.queue[idx].used = false;
        }
        pb_pal_sync_unlock(R.sync);
    } else if (!strcmp(type, "sync_caps")) {
        atomic_store(&R.caps_dirty, true);
    }
}

static void wss_worker_main(void *arg)
{
    (void)arg;
    // Allocate 4 KiB frame buffer in PSRAM/heap so ESP32-S3 WSS internal SRAM stack stays <= 6 KiB.
    char *frame_buf = pb_pal_calloc_large(1, WS_MAX_FRAME);
    if (!frame_buf) {
        set_status("mem_error");
        return;
    }

    uint32_t backoff_ms = 1000u;
    while (atomic_load(&R.running)) {
        set_status("connecting");
        pb_pal_tls_t *tls = wss_connect();
        if (!tls) {
            set_status("offline");
            uint32_t wait_step = 0;
            uint32_t target = backoff_ms < 60000u ? backoff_ms : 60000u;
            while (wait_step < target && atomic_load(&R.running)) {
                pb_pal_sleep_ms(250u);
                wait_step += 250u;
            }
            if (backoff_ms < 60000u) backoff_ms *= 2u;
            continue;
        }

        backoff_ms = 1000u;
        atomic_store(&R.caps_dirty, true);
        set_status("online");

        uint64_t last_ping = pb_now_ms(), pong_deadline = 0;
        while (atomic_load(&R.running)) {
            if (atomic_exchange(&R.caps_dirty, false) &&
                send_slot_caps(tls, frame_buf, WS_MAX_FRAME) < 0)
                break;

            for (;;) {
                char out_msg[384] = "";
                pb_pal_sync_lock(R.sync);
                if (R.tx_count > 0) {
                    snprintf(out_msg, sizeof(out_msg), "%s", R.tx_msgs[R.tx_head]);
                    R.tx_head = (R.tx_head + 1) % 8;
                    R.tx_count--;
                }
                pb_pal_sync_unlock(R.sync);
                if (!out_msg[0]) break;
                if (wss_send_frame(tls, 0x1, out_msg, strlen(out_msg)) < 0)
                    goto reconnect;
            }

            uint64_t now = pb_now_ms();
            if (pong_deadline && now >= pong_deadline)
                break;
            if (!pong_deadline && now - last_ping >= WS_PING_INTERVAL_MS) {
                if (wss_send_frame(tls, 0x9, "op", 2) < 0) break;
                last_ping = now;
                pong_deadline = now + WS_PONG_TIMEOUT_MS;
            }

            bool readable = false;
            if (pb_pal_tls_wait(tls, R.wake, 1000u, &readable) < 0)
                break;
            if (readable) {
                uint8_t opcode = 0;
                int flen = wss_recv_frame(tls, &opcode, frame_buf, WS_MAX_FRAME);
                if (flen == PB_PAL_IO_AGAIN) continue;
                if (flen < 0 || opcode == 0x8) break;
                if (opcode == 0x9 && wss_send_frame(tls, 0xA, frame_buf, (size_t)flen) < 0) break;
                if (opcode == 0xA) pong_deadline = 0;
                if (opcode == 0x1) handle_ws_text(frame_buf);
            }
        }
reconnect:
        pb_pal_tls_close(tls);
    }
    pb_pal_free(frame_buf);
}

// ============================================================================
// Public lifecycle & Workbench HTTP endpoints (/api/settings/remote*)

void pb_remote_init(const pb_remote_ops_t *ops)
{
    if (ops) R.ops = *ops;
}

void pb_remote_start(void)
{
    if (atomic_load(&R.running)) return;
    if (!R.sync) {
        R.sync = pb_pal_sync_create();
        if (!R.sync) {
            R.status = "sync_error";
            return;
        }
    }
    R.wake = pb_pal_wake_create();
    if (!R.wake) {
        R.status = "wake_error";
        return;
    }

    // Invoked synchronously on main startup thread (internal SRAM stack on ESP32-S3)
    // so NVS/NVRAM key generation never triggers PSRAM-stack flash cache assertions.
    if (!pb_pal_load_identity(R.bearer_token, R.reference, R.pubkey_spki_b64, &R.device_key)) {
        pb_pal_wake_destroy(R.wake);
        R.wake = NULL;
        set_status("key_error");
        return;
    }

    atomic_store(&R.running, true);
    R.job_thread = pb_pal_thread_start("pb_rem_job", PB_PAL_ROLE_JOB, job_worker_main, NULL);
    if (!R.job_thread) {
        atomic_store(&R.running, false);
        pb_pal_wake_destroy(R.wake);
        R.wake = NULL;
        set_status("thread_error");
        return;
    }
    R.wss_thread = pb_pal_thread_start("pb_rem_wss", PB_PAL_ROLE_WSS, wss_worker_main, NULL);
    if (!R.wss_thread) {
        atomic_store(&R.running, false);
        pb_pal_sync_notify_all(R.sync);
        pb_pal_thread_join(R.job_thread);
        R.job_thread = NULL;
        pb_pal_wake_destroy(R.wake);
        R.wake = NULL;
        set_status("thread_error");
        return;
    }
}

void pb_remote_stop(void)
{
    if (!atomic_exchange(&R.running, false)) return;
    atomic_store(&R.cancel_active, true);
    if (R.sync) pb_pal_sync_notify_all(R.sync);
    if (R.wake) pb_pal_wake_signal(R.wake);
    if (R.wss_thread) {
        pb_pal_thread_join(R.wss_thread);
        R.wss_thread = NULL;
    }
    if (R.job_thread) {
        pb_pal_thread_join(R.job_thread);
        R.job_thread = NULL;
    }
    if (R.wake) {
        pb_pal_wake_destroy(R.wake);
        R.wake = NULL;
    }
    if (R.device_key) {
        pb_pal_free_key(R.device_key);
        R.device_key = NULL;
    }
    pb_pal_zeroize(R.bearer_token, sizeof(R.bearer_token));
    set_status("off");
}

void pb_remote_notify_usb_changed(void)
{
    atomic_store(&R.caps_dirty, true);
    if (R.wake) pb_pal_wake_signal(R.wake);
}

static void handle_mint_ipps_token(airprint_http_t *h)
{
    char req_json[256] = {0};
    int rlen = airprint_http_read_body(h, req_json, sizeof(req_json) - 1);
    if (rlen <= 0) {
        airprint_http_send_ex(h, "400 Bad Request", "application/json",
                              "Cache-Control: no-store\r\n", "{\"error\":\"invalid_body\"}", 24);
        return;
    }
    req_json[rlen] = 0;

    unsigned slot = json_u32_field(req_json, "slot", 0);
    unsigned ttl_hours = json_u32_field(req_json, "ttlHours", 0);
    bool pdf_mode = strstr(req_json, "\"pdfMode\":true") != NULL;
    if (slot >= PB_USB_SLOTS || ttl_hours > 87600u) {
        airprint_http_send_ex(h, "400 Bad Request", "application/json",
                              "Cache-Control: no-store\r\n", "{\"error\":\"invalid_params\"}", 26);
        return;
    }
    if (!R.bearer_token[0] || !R.reference[0] || !pb_pal_clock_valid()) {
        airprint_http_send_ex(h, "503 Service Unavailable", "application/json",
                              "Cache-Control: no-store\r\n", "{\"error\":\"remote_not_ready\"}", 28);
        return;
    }

    // Security invariant: Bearer token is ONLY sent to the pinned REMOTE_WSS_HOST over TLS.
    char url[192], post_body[256], resp_buf[768];
    if (strcmp(REMOTE_WSS_PORT, "443") == 0)
        snprintf(url, sizeof(url), "https://%s/api/v1/tokens", REMOTE_WSS_HOST);
    else
        snprintf(url, sizeof(url), "https://%s:%s/api/v1/tokens", REMOTE_WSS_HOST, REMOTE_WSS_PORT);
    snprintf(post_body, sizeof(post_body),
             "{\"device_ref\":\"%s\",\"slot\":%u,\"label\":\"OnePrint USB %u\",\"pdf_mode\":%s,\"ttl_hours\":%u}",
             R.reference, slot, slot + 1u, pdf_mode ? "true" : "false", ttl_hours);

    size_t resp_len = 0;
    int code = pb_pal_https_post_json(url, REMOTE_CA_FILE, R.bearer_token, post_body,
                                      resp_buf, sizeof(resp_buf), &resp_len);
    if ((code == 200 || code == 201) && resp_len > 2 && resp_buf[0] == '{') {
        airprint_http_send_ex(h, "200 OK", "application/json",
                              "Cache-Control: no-store\r\n", resp_buf, resp_len);
    } else {
        airprint_http_send_ex(h, "502 Bad Gateway", "application/json",
                              "Cache-Control: no-store\r\n", "{\"error\":\"relay_unreachable\"}", 29);
    }
}

bool pb_remote_http(airprint_http_t *h, const char *method, const char *path)
{
    size_t npath = strcspn(path, "?#");
    if (npath == sizeof("/api/settings/remote/token") - 1 &&
        strncmp(path, "/api/settings/remote/token", npath) == 0) {
        if (strcmp(method, "POST") != 0) {
            airprint_http_close_after_response(h);
            airprint_http_send_ex(h, "405 Method Not Allowed", "application/json",
                                  "Allow: POST\r\nCache-Control: no-store\r\n", "{}", 2);
            return true;
        }
        handle_mint_ipps_token(h);
        return true;
    }
    if (npath != sizeof("/api/settings/remote") - 1 ||
        strncmp(path, "/api/settings/remote", npath) != 0)
        return false;
    if (strcmp(method, "GET") != 0) {
        airprint_http_close_after_response(h);
        airprint_http_send_ex(h, "405 Method Not Allowed", "application/json",
                              "Allow: GET\r\nCache-Control: no-store\r\n", "{}", 2);
        return true;
    }

    char relay_url[160], active_id[37] = "", body[640];
    if (strcmp(REMOTE_WSS_PORT, "443") == 0)
        snprintf(relay_url, sizeof(relay_url), "https://%s", REMOTE_WSS_HOST);
    else
        snprintf(relay_url, sizeof(relay_url), "https://%s:%s", REMOTE_WSS_HOST, REMOTE_WSS_PORT);

    const char *st = "off";
    unsigned q_cnt = 0;
    bool enabled = (R.bearer_token[0] != 0);
    if (R.sync) pb_pal_sync_lock(R.sync);
    st = R.status ? R.status : "off";
    q_cnt = R.q_count;
    snprintf(active_id, sizeof(active_id), "%s", R.active_job_id);
    if (R.sync) pb_pal_sync_unlock(R.sync);

    unsigned slots_mask = probe_online_slots_mask();
    int n = snprintf(body, sizeof(body),
                     "{\"enabled\":%s,\"status\":\"%s\",\"reference\":\"%s\","
                     "\"relayUrl\":\"%s\",\"pubkeyP256\":\"%s\","
                     "\"activeJob\":\"%s\",\"queued\":%u,\"slotsMask\":%u}",
                     enabled ? "true" : "false", st, R.reference,
                     relay_url, R.pubkey_spki_b64,
                     active_id, q_cnt, slots_mask);
    if (n < 0 || (size_t)n >= sizeof(body)) n = 0;
    airprint_http_send_ex(h, "200 OK", "application/json",
                          "Cache-Control: no-store\r\n", body, (size_t)n);
    return true;
}

// ============================================================================
// Built-in Default PAL for Padavan Linux (OpenSSL + libcurl + NVRAM + pthread)
// Excluded automatically when compiling for ESP-IDF (ESP_PLATFORM) or custom PAL.
#if !defined(ESP_PLATFORM) && !defined(PB_REMOTE_EXTERNAL_PAL)

#include "nvram_linux.h"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CLOUD_TOKEN_NVRAM "oneprint_cloud_v1"
#define REMOTE_KEY_NVRAM  "oneprint_remote_ec_v1"

struct pb_pal_wake {
    int pipe_fds[2];
};

struct pb_pal_tls {
    int fd;
    SSL_CTX *ctx;
    SSL *ssl;
};

struct pb_pal_http {
    CURL *curl;
    char url[384];
    uint8_t *dst;
    size_t got, cap;
};

struct pb_pal_sync {
    pthread_mutex_t mu;
    pthread_cond_t cv;
};

struct pb_pal_thread {
    pthread_t tid;
    void (*fn)(void *);
    void *arg;
};

static void linux_to_hex(char *out, const uint8_t *in, size_t n)
{
    static const char h[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = h[in[i] >> 4];
        out[i * 2 + 1] = h[in[i] & 0x0f];
    }
    out[n * 2] = 0;
}

static bool linux_from_hex(uint8_t *out, const char *in, size_t nbytes)
{
    for (size_t i = 0; i < nbytes; i++) {
        int a = hex_nibble(in[i * 2]), b = hex_nibble(in[i * 2 + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (uint8_t)((a << 4) | b);
    }
    return true;
}

void *pb_pal_calloc_large(size_t nmemb, size_t size) { return calloc(nmemb, size); }
void *pb_pal_realloc_large(void *ptr, size_t size) { return realloc(ptr, size); }
void pb_pal_free(void *ptr) { free(ptr); }
void pb_pal_zeroize(void *buf, size_t len)
{
    if (buf && len) OPENSSL_cleanse(buf, len);
}

bool pb_pal_clock_valid(void)
{
    time_t now = time(NULL);
    return now > 0 && (uint64_t)now >= PB_PAL_MIN_VALID_CLOCK;
}

void pb_pal_sleep_ms(uint32_t ms)
{
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)((ms % 1000u) * 1000000L),
    };
    (void)nanosleep(&ts, NULL);
}

bool pb_pal_random(uint8_t *out, size_t len)
{
    return out && RAND_bytes(out, (int)len) == 1;
}

bool pb_pal_ws_compute_accept(const uint8_t nonce16[16],
                              char ws_key_out[32], char expected_accept_out[32])
{
    uint8_t sha1_out[20];
    char accept_in[128];
    EVP_EncodeBlock((unsigned char *)ws_key_out, nonce16, 16);
    snprintf(accept_in, sizeof(accept_in), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", ws_key_out);
    SHA1((const unsigned char *)accept_in, strlen(accept_in), sha1_out);
    EVP_EncodeBlock((unsigned char *)expected_accept_out, sha1_out, sizeof(sha1_out));
    return true;
}

bool pb_pal_load_identity(char bearer_out[65], char ref_out[28],
                          char spki_b64_out[136], pb_pal_key_t **key_out)
{
    const char *cloud_cfg = nvram_safe_get(CLOUD_TOKEN_NVRAM);
    if (!cloud_cfg || strlen(cloud_cfg) != 66 || cloud_cfg[0] != '2' || cloud_cfg[1] != ':')
        return false;
    for (size_t i = 2; i < 66; i++)
        if (hex_nibble(cloud_cfg[i]) < 0) return false;
    memcpy(bearer_out, cloud_cfg + 2, 64);
    bearer_out[64] = 0;

    uint8_t digest[32];
    char key_hash[65], reg_in[96], id_hex[25];
    SHA256((const uint8_t *)bearer_out, 64, digest);
    linux_to_hex(key_hash, digest, 32);
    snprintf(reg_in, sizeof(reg_in), "OnePrint registration v1:%s", key_hash);
    SHA256((const uint8_t *)reg_in, strlen(reg_in), digest);
    linux_to_hex(id_hex, digest, 12);
    snprintf(ref_out, 28, "op-%s", id_hex);
    OPENSSL_cleanse(key_hash, sizeof(key_hash));
    OPENSSL_cleanse(reg_in, sizeof(reg_in));
    OPENSSL_cleanse(digest, sizeof(digest));

    const char *stored = nvram_safe_get(REMOTE_KEY_NVRAM);
    EVP_PKEY *pkey = NULL;
    if (stored && strncmp(stored, "1:", 2) == 0) {
        size_t hlen = strlen(stored + 2);
        uint8_t der[192];
        if ((hlen & 1) == 0 && hlen / 2 <= sizeof(der) && linux_from_hex(der, stored + 2, hlen / 2)) {
            const unsigned char *p = der;
            pkey = d2i_PrivateKey(EVP_PKEY_EC, NULL, &p, (long)(hlen / 2));
        }
        OPENSSL_cleanse(der, sizeof(der));
    }
    if (!pkey) {
        EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
        if (!kctx ||
            EVP_PKEY_keygen_init(kctx) != 1 ||
            EVP_PKEY_CTX_set_ec_paramgen_curve_nid(kctx, NID_X9_62_prime256v1) != 1 ||
            EVP_PKEY_keygen(kctx, &pkey) != 1) {
            EVP_PKEY_CTX_free(kctx);
            return false;
        }
        EVP_PKEY_CTX_free(kctx);

        uint8_t der[192];
        unsigned char *outp = der;
        int dlen = i2d_PrivateKey(pkey, &outp);
        if (dlen <= 0 || (size_t)dlen > sizeof(der)) {
            EVP_PKEY_free(pkey);
            return false;
        }
        char nv_val[3 + sizeof(der) * 2];
        nv_val[0] = '1';
        nv_val[1] = ':';
        linux_to_hex(nv_val + 2, der, (size_t)dlen);
        OPENSSL_cleanse(der, sizeof(der));
        if (nvram_set(REMOTE_KEY_NVRAM, nv_val) != 0 || nvram_commit() != 0) {
            OPENSSL_cleanse(nv_val, sizeof(nv_val));
            EVP_PKEY_free(pkey);
            return false;
        }
        OPENSSL_cleanse(nv_val, sizeof(nv_val));
    }

    uint8_t spki[128];
    unsigned char *sp = spki;
    int slen = i2d_PUBKEY(pkey, &sp);
    if (slen != 91) {
        EVP_PKEY_free(pkey);
        return false;
    }
    EVP_EncodeBlock((unsigned char *)spki_b64_out, spki, slen);
    *key_out = (pb_pal_key_t *)pkey;
    return true;
}

void pb_pal_free_key(pb_pal_key_t *key)
{
    if (key) EVP_PKEY_free((EVP_PKEY *)key);
}

bool pb_pal_ecdh_p256(const pb_pal_key_t *device_key,
                      const uint8_t peer_uncompressed[65],
                      uint8_t shared_out[32])
{
    if (!device_key || !peer_uncompressed || !shared_out) return false;
    uint8_t spki[sizeof(pb_p256_spki_prefix) + 65];
    memcpy(spki, pb_p256_spki_prefix, sizeof(pb_p256_spki_prefix));
    memcpy(spki + sizeof(pb_p256_spki_prefix), peer_uncompressed, 65);
    const unsigned char *p = spki;
    EVP_PKEY *peer = d2i_PUBKEY(NULL, &p, sizeof(spki));
    if (!peer) return false;

    EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new((EVP_PKEY *)(uintptr_t)device_key, NULL);
    size_t shared_len = 32;
    bool ok = pctx &&
              EVP_PKEY_derive_init(pctx) == 1 &&
              EVP_PKEY_derive_set_peer(pctx, peer) == 1 &&
              EVP_PKEY_derive(pctx, shared_out, &shared_len) == 1 &&
              shared_len == 32;
    EVP_PKEY_CTX_free(pctx);
    EVP_PKEY_free(peer);
    return ok;
}

bool pb_pal_hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t mac_out[32])
{
    unsigned int out_len = 0;
    return HMAC(EVP_sha256(), key, (int)key_len, data, data_len, mac_out, &out_len) != NULL &&
           out_len == 32;
}

bool pb_pal_aes128_gcm_decrypt(const uint8_t cek[16], const uint8_t nonce[12],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *ct, size_t ct_len,
                               const uint8_t tag[16], uint8_t *plain_out)
{
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    int outl = 0, finl = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_gcm(), NULL, NULL, NULL) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, NULL) == 1 &&
              EVP_DecryptInit_ex(ctx, NULL, NULL, cek, nonce) == 1 &&
              EVP_DecryptUpdate(ctx, NULL, &outl, aad, (int)aad_len) == 1 &&
              EVP_DecryptUpdate(ctx, plain_out, &outl, ct, (int)ct_len) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, PB_REMOTE_GCM_TAG,
                                  (void *)(uintptr_t)tag) == 1 &&
              EVP_DecryptFinal_ex(ctx, plain_out + outl, &finl) == 1 &&
              (size_t)(outl + finl) == ct_len;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

pb_pal_wake_t *pb_pal_wake_create(void)
{
    pb_pal_wake_t *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    if (pipe(w->pipe_fds) != 0) {
        free(w);
        return NULL;
    }
    fcntl(w->pipe_fds[0], F_SETFL, O_NONBLOCK);
    fcntl(w->pipe_fds[1], F_SETFL, O_NONBLOCK);
    return w;
}

void pb_pal_wake_signal(pb_pal_wake_t *w)
{
    if (w && w->pipe_fds[1] >= 0) {
        uint8_t b = 1;
        ssize_t r = write(w->pipe_fds[1], &b, 1);
        (void)r;
    }
}

void pb_pal_wake_destroy(pb_pal_wake_t *w)
{
    if (!w) return;
    if (w->pipe_fds[0] >= 0) close(w->pipe_fds[0]);
    if (w->pipe_fds[1] >= 0) close(w->pipe_fds[1]);
    free(w);
}

pb_pal_tls_t *pb_pal_tls_connect(const char *host, const char *port,
                                 const char *ca_file, uint32_t timeout_ms)
{
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM}, *res = NULL;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res)
        return NULL;

    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
#ifdef TCP_USER_TIMEOUT
        unsigned uto = 15000u;
        setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &uto, sizeof(uto));
#endif
        struct timeval tv = {
            .tv_sec = (time_t)(timeout_ms / 1000u),
            .tv_usec = (suseconds_t)((timeout_ms % 1000u) * 1000u),
        };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) return NULL;

    pb_pal_tls_t *t = calloc(1, sizeof(*t));
    if (!t) {
        close(fd);
        return NULL;
    }
    t->fd = fd;
    t->ctx = SSL_CTX_new(TLS_client_method());
    if (!t->ctx ||
        SSL_CTX_set_min_proto_version(t->ctx, TLS1_2_VERSION) != 1 ||
        SSL_CTX_load_verify_locations(t->ctx, ca_file, NULL) != 1) {
        pb_pal_tls_close(t);
        return NULL;
    }
    t->ssl = SSL_new(t->ctx);
    if (!t->ssl) {
        pb_pal_tls_close(t);
        return NULL;
    }
    SSL_set_verify(t->ssl, SSL_VERIFY_PEER, NULL);
    X509_VERIFY_PARAM_set1_host(SSL_get0_param(t->ssl), host, 0);
    SSL_set_tlsext_host_name(t->ssl, host);
    SSL_set_fd(t->ssl, fd);
    if (SSL_connect(t->ssl) != 1) {
        pb_pal_tls_close(t);
        return NULL;
    }
    return t;
}

int pb_pal_tls_write_all(pb_pal_tls_t *t, const void *buf, size_t len)
{
    if (!t || !t->ssl) return -1;
    const uint8_t *p = buf;
    size_t off = 0;
    while (off < len) {
        int n = SSL_write(t->ssl, p + off, (int)(len - off));
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

int pb_pal_tls_read_some(pb_pal_tls_t *t, void *buf, size_t len)
{
    if (!t || !t->ssl) return PB_PAL_IO_ERR;
    int n = SSL_read(t->ssl, buf, (int)len);
    if (n > 0) return n;
    int err = SSL_get_error(t->ssl, n);
    if (err == SSL_ERROR_WANT_READ ||
        (err == SSL_ERROR_SYSCALL && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)))
        return PB_PAL_IO_AGAIN;
    return PB_PAL_IO_ERR;
}

bool pb_pal_tls_set_read_timeout(pb_pal_tls_t *t, uint32_t timeout_ms)
{
    if (!t || t->fd < 0) return false;
    struct timeval tv = {
        .tv_sec = (time_t)(timeout_ms / 1000u),
        .tv_usec = (suseconds_t)((timeout_ms % 1000u) * 1000u),
    };
    return setsockopt(t->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0;
}

int pb_pal_tls_wait(pb_pal_tls_t *t, pb_pal_wake_t *wake,
                    uint32_t timeout_ms, bool *readable_out)
{
    if (!t || !t->ssl || !readable_out) return -1;
    if (SSL_pending(t->ssl) > 0) {
        *readable_out = true;
        return 0;
    }
    struct pollfd pfds[2] = {
        {.fd = t->fd, .events = POLLIN},
        {.fd = wake ? wake->pipe_fds[0] : -1, .events = POLLIN},
    };
    int pr = poll(pfds, wake ? 2 : 1, (int)timeout_ms);
    if (pr < 0 && errno != EINTR) return -1;
    if (wake && (pfds[1].revents & POLLIN)) {
        uint8_t drain[32];
        ssize_t r = read(wake->pipe_fds[0], drain, sizeof(drain));
        (void)r;
    }
    *readable_out = ((pfds[0].revents & POLLIN) != 0) || (SSL_pending(t->ssl) > 0);
    return 0;
}

void pb_pal_tls_close(pb_pal_tls_t *t)
{
    if (!t) return;
    if (t->ssl) {
        SSL_shutdown(t->ssl);
        SSL_free(t->ssl);
    }
    if (t->fd >= 0) close(t->fd);
    if (t->ctx) SSL_CTX_free(t->ctx);
    free(t);
}

static size_t linux_range_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    pb_pal_http_t *h = userdata;
    if (!size || nmemb > (h->cap - h->got) / size)
        return 0;
    size_t n = size * nmemb;
    memcpy(h->dst + h->got, ptr, n);
    h->got += n;
    return n;
}

pb_pal_http_t *pb_pal_http_open(const char *url, const char *ca_file,
                                uint32_t connect_timeout_ms, uint32_t io_timeout_ms)
{
    pb_pal_http_t *h = calloc(1, sizeof(*h));
    if (!h) return NULL;
    h->curl = curl_easy_init();
    if (!h->curl) {
        free(h);
        return NULL;
    }
    snprintf(h->url, sizeof(h->url), "%s", url);

#if LIBCURL_VERSION_NUM >= 0x075500
    (void)curl_easy_setopt(h->curl, CURLOPT_PROTOCOLS_STR, "https");
#else
    (void)curl_easy_setopt(h->curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
    (void)curl_easy_setopt(h->curl, CURLOPT_FOLLOWLOCATION, 0L);
    (void)curl_easy_setopt(h->curl, CURLOPT_PROXY, "");
    (void)curl_easy_setopt(h->curl, CURLOPT_CAINFO, ca_file);
    (void)curl_easy_setopt(h->curl, CURLOPT_SSL_VERIFYPEER, 1L);
    (void)curl_easy_setopt(h->curl, CURLOPT_SSL_VERIFYHOST, 2L);
    (void)curl_easy_setopt(h->curl, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    (void)curl_easy_setopt(h->curl, CURLOPT_NOSIGNAL, 1L);
    (void)curl_easy_setopt(h->curl, CURLOPT_CONNECTTIMEOUT_MS, (long)connect_timeout_ms);
    (void)curl_easy_setopt(h->curl, CURLOPT_TIMEOUT_MS, (long)io_timeout_ms);
    return h;
}

bool pb_pal_http_fetch_range(pb_pal_http_t *h, uint64_t start, uint64_t end,
                             uint8_t *dst, size_t expected_len)
{
    if (!h || !h->curl || !dst) return false;
    char range_hdr[64];
    snprintf(range_hdr, sizeof(range_hdr), "%llu-%llu",
             (unsigned long long)start, (unsigned long long)end);
    h->dst = dst;
    h->got = 0;
    h->cap = expected_len;
    long http_code = 0;
    if (curl_easy_setopt(h->curl, CURLOPT_URL, h->url) != CURLE_OK ||
        curl_easy_setopt(h->curl, CURLOPT_RANGE, range_hdr) != CURLE_OK ||
        curl_easy_setopt(h->curl, CURLOPT_WRITEFUNCTION, linux_range_write_cb) != CURLE_OK ||
        curl_easy_setopt(h->curl, CURLOPT_WRITEDATA, h) != CURLE_OK)
        return false;
    CURLcode rc = curl_easy_perform(h->curl);
    (void)curl_easy_getinfo(h->curl, CURLINFO_RESPONSE_CODE, &http_code);
    return rc == CURLE_OK &&
           (http_code == 206 || (start == 0 && http_code == 200)) &&
           h->got == expected_len;
}

void pb_pal_http_close(pb_pal_http_t *h)
{
    if (!h) return;
    if (h->curl) curl_easy_cleanup(h->curl);
    free(h);
}

struct linux_post_resp {
    char *buf;
    size_t len, cap;
};

static size_t linux_post_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    struct linux_post_resp *b = userdata;
    if (!size || nmemb > (b->cap - b->len - 1) / size)
        return 0;
    size_t n = size * nmemb;
    memcpy(b->buf + b->len, ptr, n);
    b->len += n;
    b->buf[b->len] = 0;
    return n;
}

int pb_pal_https_post_json(const char *url, const char *ca_file,
                           const char *bearer_token, const char *json_body,
                           char *resp_out, size_t resp_cap, size_t *resp_len_out)
{
    if (!url || !bearer_token || !json_body || !resp_out || resp_cap < 2) return -1;
    resp_out[0] = 0;
    char auth_hdr[128];
    snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", bearer_token);

    CURL *c = curl_easy_init();
    struct curl_slist *hdrs = curl_slist_append(NULL, "Content-Type: application/json");
    hdrs = hdrs ? curl_slist_append(hdrs, auth_hdr) : NULL;
    struct linux_post_resp resp = {.buf = resp_out, .len = 0, .cap = resp_cap};
    long code = -1;

    if (c && hdrs) {
#if LIBCURL_VERSION_NUM >= 0x075500
        (void)curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
#else
        (void)curl_easy_setopt(c, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
        (void)curl_easy_setopt(c, CURLOPT_URL, url);
        (void)curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
        (void)curl_easy_setopt(c, CURLOPT_PROXY, "");
        (void)curl_easy_setopt(c, CURLOPT_CAINFO, ca_file);
        (void)curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
        (void)curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
        (void)curl_easy_setopt(c, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
        (void)curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        (void)curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
        (void)curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, 12000L);
        (void)curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
        (void)curl_easy_setopt(c, CURLOPT_POSTFIELDS, json_body);
        (void)curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, linux_post_write_cb);
        (void)curl_easy_setopt(c, CURLOPT_WRITEDATA, &resp);
        if (curl_easy_perform(c) == CURLE_OK)
            (void)curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    }
    if (c) curl_easy_cleanup(c);
    if (hdrs) curl_slist_free_all(hdrs);
    OPENSSL_cleanse(auth_hdr, sizeof(auth_hdr));
    if (resp_len_out) *resp_len_out = resp.len;
    return (int)code;
}

pb_pal_sync_t *pb_pal_sync_create(void)
{
    pb_pal_sync_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    return s;
}

void pb_pal_sync_lock(pb_pal_sync_t *s) { if (s) pthread_mutex_lock(&s->mu); }
void pb_pal_sync_unlock(pb_pal_sync_t *s) { if (s) pthread_mutex_unlock(&s->mu); }

void pb_pal_sync_wait(pb_pal_sync_t *s, uint32_t timeout_ms)
{
    if (!s) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(timeout_ms / 1000u);
    ts.tv_nsec += (long)((timeout_ms % 1000u) * 1000000L);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    (void)pthread_cond_timedwait(&s->cv, &s->mu, &ts);
}

void pb_pal_sync_notify_all(pb_pal_sync_t *s)
{
    if (s) pthread_cond_broadcast(&s->cv);
}

void pb_pal_sync_destroy(pb_pal_sync_t *s)
{
    if (!s) return;
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->mu);
    free(s);
}

static void *linux_thread_entry(void *ctx)
{
    pb_pal_thread_t *th = ctx;
    th->fn(th->arg);
    return NULL;
}

pb_pal_thread_t *pb_pal_thread_start(const char *name, pb_pal_thread_role_t role,
                                     void (*fn)(void *), void *arg)
{
    (void)name;
    (void)role;
    pb_pal_thread_t *th = calloc(1, sizeof(*th));
    if (!th) return NULL;
    th->fn = fn;
    th->arg = arg;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    int rc = pthread_create(&th->tid, &attr, linux_thread_entry, th);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(th);
        return NULL;
    }
    return th;
}

void pb_pal_thread_join(pb_pal_thread_t *th)
{
    if (!th) return;
    pthread_join(th->tid, NULL);
    free(th);
}

#endif // !ESP_PLATFORM && !PB_REMOTE_EXTERNAL_PAL
#endif // PB_REMOTE
