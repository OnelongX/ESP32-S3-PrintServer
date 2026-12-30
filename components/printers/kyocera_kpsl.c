// Clean-room Kyocera KPSL host-based laser printer driver ("kyocera-kpsl"):
// Supports Kyocera FS-1040, FS-1041, FS-1060DN, FS-1061DN, FS-1020MFP, FS-1025MFP,
// FS-1120MFP, FS-1125MFP, FS-1220MFP, FS-1320MFP, and FS-1325MFP (VID 0x0482).
// Protocol: LSPK + ESC$0J/D/C/S/G/P + 256-line 3-line JBIG1 bands (ORDER=0, OPTIONS=0,
// L0=256, MX=0, MY=0, 20-byte BIH stripped, 32-byte padded ESC$0B with ESC$0R raw fallback)
// + deferred ESC$0F EndPage(0/1) + ESC$0E + ESC$0T.
#include "printer_driver.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define KPSL_BAND_LINES 256

static const printer_paper_t kpsl_papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
    {"Legal", "na_legal_8.5x14in", 21590, 35560},
    {"B5", "jis_b5_182x257mm", 18200, 25700},
    {"A5", "iso_a5_148x210mm", 14800, 21000},
};

typedef struct {
    uint16_t enum_code;
    uint16_t metric_w; // 0.1 mm units matching floor(10 * pt * 0.352777778)
    uint16_t metric_h;
    int print_w600;
    int print_h600;
} kpsl_paper_spec_t;

static const kpsl_paper_spec_t kpsl_specs[] = {
    { 8, 2099, 2970, 4758, 6850}, // A4 (595x842 pt, ImageableArea 12 10 583 832)
    { 6, 2159, 2794, 4900, 6400}, // Letter (612x792 pt, ImageableArea 12 8 600 776)
    { 7, 2159, 3556, 4900, 8266}, // Legal (612x1008 pt, ImageableArea 12 8 600 1000)
    { 9, 1820, 2571, 3950, 5908}, // B5 JIS (516x729 pt, ImageableArea 21 10 495 719)
    {13, 1485, 2099, 3308, 4791}, // A5 (421x595 pt, ImageableArea 12 10 409 585)
};

// Official 16x16 Kyocera KPSL halftone threshold matrix (DeviceBestDither).
static const uint8_t kpsl_dither16[16][16] = {
    {0x91, 0xB9, 0xB1, 0x89, 0x6B, 0x43, 0x4B, 0x73, 0x93, 0xBB, 0xB3, 0x8B, 0x69, 0x41, 0x49, 0x71},
    {0xC1, 0xF1, 0xE9, 0xA1, 0x3B, 0x0B, 0x13, 0x5B, 0xC3, 0xF3, 0xEB, 0xA3, 0x39, 0x09, 0x11, 0x59},
    {0xC9, 0xF9, 0xE1, 0xA9, 0x33, 0x03, 0x1B, 0x53, 0xCB, 0xFB, 0xE3, 0xAB, 0x31, 0x01, 0x19, 0x51},
    {0x99, 0xD9, 0xD1, 0x81, 0x63, 0x23, 0x2B, 0x7B, 0x9B, 0xDB, 0xD3, 0x83, 0x61, 0x21, 0x29, 0x79},
    {0x6C, 0x44, 0x4C, 0x74, 0x94, 0xBC, 0xB4, 0x8C, 0x6E, 0x46, 0x4E, 0x76, 0x96, 0xBE, 0xB6, 0x8E},
    {0x3C, 0x0C, 0x14, 0x5C, 0xC4, 0xF4, 0xEC, 0xA4, 0x3E, 0x0E, 0x16, 0x5E, 0xC6, 0xF6, 0xEE, 0xA6},
    {0x34, 0x04, 0x1C, 0x54, 0xCC, 0xFC, 0xE4, 0xAC, 0x36, 0x06, 0x1E, 0x56, 0xCE, 0xFE, 0xE6, 0xAE},
    {0x64, 0x24, 0x2C, 0x7C, 0x9C, 0xDC, 0xD4, 0x84, 0x66, 0x26, 0x2E, 0x7E, 0x9E, 0xDE, 0xD6, 0x86},
    {0x92, 0xBA, 0xB2, 0x8A, 0x68, 0x40, 0x48, 0x70, 0x90, 0xB8, 0xB0, 0x88, 0x6A, 0x42, 0x4A, 0x72},
    {0xC2, 0xF2, 0xEA, 0xA2, 0x38, 0x08, 0x10, 0x58, 0xC0, 0xF0, 0xE8, 0xA0, 0x3A, 0x0A, 0x12, 0x5A},
    {0xCA, 0xFA, 0xE2, 0xAA, 0x30, 0x00, 0x18, 0x50, 0xC8, 0xF8, 0xE0, 0xA8, 0x32, 0x02, 0x1A, 0x52},
    {0x9A, 0xDA, 0xD2, 0x82, 0x60, 0x20, 0x28, 0x78, 0x98, 0xD8, 0xD0, 0x80, 0x62, 0x22, 0x2A, 0x7A},
    {0x6F, 0x47, 0x4F, 0x77, 0x97, 0xBF, 0xB7, 0x8F, 0x6D, 0x45, 0x4D, 0x75, 0x95, 0xBD, 0xB5, 0x8D},
    {0x3F, 0x0F, 0x17, 0x5F, 0xC7, 0xF7, 0xEF, 0xA7, 0x3D, 0x0D, 0x15, 0x5D, 0xC5, 0xF5, 0xED, 0xA5},
    {0x37, 0x07, 0x1F, 0x57, 0xCF, 0xFE, 0xE7, 0xAF, 0x35, 0x05, 0x1D, 0x55, 0xCD, 0xFD, 0xE5, 0xAD},
    {0x67, 0x27, 0x2F, 0x7F, 0x9F, 0xDF, 0xD7, 0x87, 0x65, 0x25, 0x2D, 0x7D, 0x9D, 0xDD, 0xD5, 0x85},
};

typedef struct {
    uint16_t qe;
    uint8_t nlps;
    uint8_t nmps;
    uint8_t sw;
} kpsl_qm_state_t;

static const kpsl_qm_state_t kpsl_qm_tab[113] = {
    {0x5a1d,  1,  1, 1}, {0x2586, 14,  2, 0}, {0x1114, 16,  3, 0}, {0x080b, 18,  4, 0},
    {0x03d8, 20,  5, 0}, {0x01da, 23,  6, 0}, {0x00e5, 25,  7, 0}, {0x006f, 28,  8, 0},
    {0x0036, 30,  9, 0}, {0x001a, 33, 10, 0}, {0x000d, 35, 11, 0}, {0x0006,  9, 12, 0},
    {0x0003, 10, 13, 0}, {0x0001, 12, 13, 0}, {0x5a7f, 15, 15, 1}, {0x3f25, 36, 16, 0},
    {0x2cf2, 38, 17, 0}, {0x207c, 39, 18, 0}, {0x17b9, 40, 19, 0}, {0x1182, 42, 20, 0},
    {0x0cef, 43, 21, 0}, {0x09a1, 45, 22, 0}, {0x072f, 46, 23, 0}, {0x055c, 48, 24, 0},
    {0x0406, 49, 25, 0}, {0x0303, 51, 26, 0}, {0x0240, 52, 27, 0}, {0x01b1, 54, 28, 0},
    {0x0144, 56, 29, 0}, {0x00f5, 57, 30, 0}, {0x00b7, 59, 31, 0}, {0x008a, 60, 32, 0},
    {0x0068, 62, 33, 0}, {0x004e, 63, 34, 0}, {0x003b, 32, 35, 0}, {0x002c, 33,  9, 0},
    {0x5ae1, 37, 37, 1}, {0x484c, 64, 38, 0}, {0x3a0d, 65, 39, 0}, {0x2ef1, 67, 40, 0},
    {0x261f, 68, 41, 0}, {0x1f33, 69, 42, 0}, {0x19a8, 70, 43, 0}, {0x1518, 72, 44, 0},
    {0x1177, 73, 45, 0}, {0x0e74, 74, 46, 0}, {0x0bfb, 75, 47, 0}, {0x09f8, 77, 48, 0},
    {0x0861, 78, 49, 0}, {0x0706, 79, 50, 0}, {0x05cd, 48, 51, 0}, {0x04de, 50, 52, 0},
    {0x040f, 50, 53, 0}, {0x0363, 51, 54, 0}, {0x02d4, 52, 55, 0}, {0x025c, 53, 56, 0},
    {0x01f8, 54, 57, 0}, {0x01a4, 55, 58, 0}, {0x0160, 56, 59, 0}, {0x0125, 57, 60, 0},
    {0x00f6, 58, 61, 0}, {0x00cb, 59, 62, 0}, {0x00ab, 61, 63, 0}, {0x008f, 61, 32, 0},
    {0x5b12, 65, 65, 1}, {0x4d04, 80, 66, 0}, {0x412c, 81, 67, 0}, {0x37d8, 82, 68, 0},
    {0x2fe8, 83, 69, 0}, {0x293c, 84, 70, 0}, {0x2379, 86, 71, 0}, {0x1edf, 87, 72, 0},
    {0x1aa9, 87, 73, 0}, {0x174e, 72, 74, 0}, {0x1424, 72, 75, 0}, {0x119c, 74, 76, 0},
    {0x0f6b, 74, 77, 0}, {0x0d51, 75, 78, 0}, {0x0bb6, 77, 79, 0}, {0x0a40, 77, 48, 0},
    {0x5832, 80, 81, 1}, {0x4d1c, 88, 82, 0}, {0x438e, 89, 83, 0}, {0x3bdd, 90, 84, 0},
    {0x34ee, 91, 85, 0}, {0x2eae, 92, 86, 0}, {0x299a, 93, 87, 0}, {0x2516, 86, 71, 0},
    {0x5570, 88, 89, 1}, {0x4ca9, 95, 90, 0}, {0x44d9, 96, 91, 0}, {0x3e22, 97, 92, 0},
    {0x3824, 99, 93, 0}, {0x32b4, 99, 94, 0}, {0x2e17, 93, 86, 0}, {0x56a8, 95, 96, 1},
    {0x4f46, 101, 97, 0}, {0x47e5, 102, 98, 0}, {0x41cf, 103, 99, 0}, {0x3c3d, 104, 100, 0},
    {0x375e, 99, 93, 0}, {0x5231, 105, 102, 0}, {0x4c0f, 106, 103, 0}, {0x4639, 107, 104, 0},
    {0x415e, 103, 99, 0}, {0x5627, 105, 106, 1}, {0x50e7, 108, 107, 0}, {0x4b85, 109, 103, 0},
    {0x5597, 110, 109, 0}, {0x504f, 111, 107, 0}, {0x5a10, 110, 111, 1}, {0x5522, 112, 109, 0},
    {0x59eb, 112, 111, 1},
};

typedef struct {
    bool overflow;
    uint32_t qm_c, qm_a, qm_sc;
    int qm_ct, qm_buf;
    uint8_t st[1024];
    uint8_t *out;
    size_t len, cap;
} kpsl_jbig3_t;

static inline void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static inline void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void kpsl_jbig_put(kpsl_jbig3_t *e, uint8_t b)
{
    if (e->overflow)
        return;
    if (e->len >= e->cap) {
        e->overflow = true;
        return;
    }
    e->out[e->len++] = b;
}

static void kpsl_qm_byte_out(kpsl_jbig3_t *e)
{
    uint32_t temp = e->qm_c >> 19;
    if (temp > 0xffu) {
        if (e->qm_buf >= 0) {
            uint8_t b = (uint8_t)(e->qm_buf + 1);
            kpsl_jbig_put(e, b);
            if (b == 0xff)
                kpsl_jbig_put(e, 0x00);
        }
        for (; e->qm_sc; e->qm_sc--)
            kpsl_jbig_put(e, 0x00);
        e->qm_buf = (int)(temp & 0xffu);
    } else if (temp == 0xffu) {
        e->qm_sc++;
    } else {
        if (e->qm_buf >= 0)
            kpsl_jbig_put(e, (uint8_t)e->qm_buf);
        for (; e->qm_sc; e->qm_sc--) {
            kpsl_jbig_put(e, 0xff);
            kpsl_jbig_put(e, 0x00);
        }
        e->qm_buf = (int)temp;
    }
    e->qm_c &= 0x7ffffu;
    e->qm_ct = 8;
}

static void kpsl_qm_encode(kpsl_jbig3_t *e, int cx, int pix)
{
    uint8_t entry = e->st[cx];
    uint8_t ss = entry & 0x7fu;
    uint8_t mps = (uint8_t)(entry >> 7);
    uint32_t qe = kpsl_qm_tab[ss].qe;

    if (pix != mps) {
        e->qm_a -= qe;
        if (e->qm_a >= qe) {
            e->qm_c += e->qm_a;
            e->qm_a = qe;
        }
        mps ^= kpsl_qm_tab[ss].sw;
        e->st[cx] = (uint8_t)((mps << 7) | kpsl_qm_tab[ss].nlps);
    } else {
        e->qm_a -= qe;
        if (e->qm_a & 0xffff8000u)
            return;
        if (e->qm_a < qe) {
            e->qm_c += e->qm_a;
            e->qm_a = qe;
        }
        e->st[cx] = (uint8_t)((mps << 7) | kpsl_qm_tab[ss].nmps);
    }

    do {
        e->qm_a <<= 1;
        e->qm_c <<= 1;
        if (--e->qm_ct == 0)
            kpsl_qm_byte_out(e);
    } while ((e->qm_a & 0x8000u) == 0);
}

// Encodes one KPSL band (num_ver <= 256 lines, width_bytes * 8 pixels/line) using
// ITU-T T.82 3-line template (ORDER=0, OPTIONS=0, L0=256, MX=0, MY=0), BIH stripped.
// Returns compressed BID+SDNORM length, or (size_t)-1 if output exceeds out_cap (triggers ESC$0R).
static size_t kpsl_encode_band_3line(const uint8_t *planes, int width_bytes, int num_ver,
                                     uint8_t *out, size_t out_cap)
{
    kpsl_jbig3_t e;
    memset(&e, 0, sizeof(e));
    e.qm_a = 0x10000u;
    e.qm_ct = 11;
    e.qm_buf = -1;
    e.out = out;
    e.cap = out_cap;

    for (int i = 0; i < num_ver && !e.overflow; i++) {
        const uint8_t *hp = planes + (size_t)i * (size_t)width_bytes;
        const uint8_t *p1 = (i > 0) ? (hp - width_bytes) : NULL;
        const uint8_t *p2 = (i > 1) ? (hp - 2 * width_bytes) : NULL;
        uint32_t h1 = 0;
        uint32_t h2 = p1 ? ((uint32_t)p1[0] << 8) : 0;
        uint32_t h3 = p2 ? ((uint32_t)p2[0] << 8) : 0;

        for (int b = 0; b < width_bytes; b++) {
            h1 |= hp[b];
            if (b + 1 < width_bytes) {
                if (p1)
                    h2 |= p1[b + 1];
                if (p2)
                    h3 |= p2[b + 1];
            }
            for (int bit = 0; bit < 8; bit++) {
                h1 <<= 1;
                h2 <<= 1;
                h3 <<= 1;
                int cx = (int)(((h3 >> 8) & 0x380u) |
                               ((h2 >> 12) & 0x07cu) |
                               ((h1 >> 9) & 0x003u));
                kpsl_qm_encode(&e, cx, (int)((h1 >> 8) & 1u));
            }
        }
    }

    uint32_t temp = (e.qm_c + e.qm_a - 1u) & 0xffff0000u;
    e.qm_c = (temp < e.qm_c) ? (temp + 0x8000u) : temp;
    e.qm_c <<= e.qm_ct;
    kpsl_qm_byte_out(&e);
    e.qm_c <<= e.qm_ct;
    kpsl_qm_byte_out(&e);
    if (e.qm_buf >= 0 && e.qm_buf != 0xff)
        kpsl_jbig_put(&e, (uint8_t)e.qm_buf);
    for (; e.qm_sc; e.qm_sc--) {
        kpsl_jbig_put(&e, 0xff);
        kpsl_jbig_put(&e, 0x00);
    }
    kpsl_jbig_put(&e, 0xff);
    kpsl_jbig_put(&e, 0x02); // SDNORM (FF 02)

    return e.overflow ? (size_t)-1 : e.len;
}

typedef struct {
    printer_io_t io;
    int dpi, paper;
    bool failed, job_started, page_pending_end;
    int pages;

    int print_w, print_h;
    int width_bytes;
    int src_w, src_h, src_bpp;
    int cur_y;
    int band_rows;

    uint8_t *band_1bpp; // 256 * width_bytes
    uint8_t *comp_buf;  // 256 * width_bytes + 64
} kpsl_job_t;

static int kpsl_write(kpsl_job_t *j, const void *data, size_t len)
{
    if (j->failed)
        return -1;
    if (len == 0)
        return 0;
    if (j->io.write(j->io.ctx, (const uint8_t *)data, len) < 0) {
        j->failed = true;
        return -1;
    }
    return 0;
}

static int kpsl_write_cmd_hdr(kpsl_job_t *j, char cmd_letter, uint32_t word_count)
{
    uint8_t hdr[12] = {0x1b, '$', '0', (uint8_t)cmd_letter, 0, 0, 0, 0, '@', '@', '@', '@'};
    put_le32(hdr + 4, word_count);
    return kpsl_write(j, hdr, sizeof(hdr));
}

static void kpsl_ascii_utf16le(uint8_t *dst, size_t max_chars, const char *src)
{
    memset(dst, 0, max_chars * 2);
    for (size_t i = 0; i < max_chars && src[i]; i++)
        dst[i * 2] = (uint8_t)src[i];
}

static int kpsl_emit_job_start(kpsl_job_t *j)
{
    // 1. "LSPK" + ESC$0J + int(13) + "@@@@0100" + UTF-16LE user[16] + timestamp[14] + u16(0)
    uint8_t jhdr[4 + 16 + 32 + 14 + 2];
    memset(jhdr, 0, sizeof(jhdr));
    memcpy(jhdr, "LSPK\x1b$0J", 8);
    put_le32(jhdr + 8, 13);
    memcpy(jhdr + 12, "@@@@0100", 8);
    kpsl_ascii_utf16le(jhdr + 20, 16, "oneprint");

    char ts[16] = "20200101000000";
#ifdef ESP_PLATFORM
    time_t now = time(NULL);
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
    localtime_r(&now, &tmv);
    strftime(ts, sizeof(ts), "%Y%m%d%H%M%S", &tmv);
#endif
    memcpy(jhdr + 52, ts, 14);
    if (kpsl_write(j, jhdr, sizeof(jhdr)) < 0)
        return -1;

    // 2. ESC$0D (Document title: 16 words = 64 bytes UTF-16LE)
    uint8_t title_utf16[64];
    kpsl_ascii_utf16le(title_utf16, 32, "OnePrint");
    if (kpsl_write_cmd_hdr(j, 'D', 16) < 0 || kpsl_write(j, title_utf16, sizeof(title_utf16)) < 0)
        return -1;

    // 3. ESC$0C (Copies = 1, Collate = 0; AirPrint raster already expands collated copies)
    uint8_t c_pay[4];
    put_le16(c_pay, 1);
    put_le16(c_pay + 2, 0);
    if (kpsl_write_cmd_hdr(j, 'C', 1) < 0 || kpsl_write(j, c_pay, sizeof(c_pay)) < 0)
        return -1;

    // 4. ESC$0S (MediaPosition=0, Duplex: 0=simplex, 1=long-edge, 2=short-edge, Feeding=0, EngineSpeed=0)
    uint8_t s_pay[8];
    uint16_t dup = (uint16_t)(j->io.sides == 1 ? 1 : j->io.sides == 2 ? 2 : 0);
    put_le16(s_pay + 0, 0);
    put_le16(s_pay + 2, dup);
    put_le16(s_pay + 4, 0);
    put_le16(s_pay + 6, 0);
    if (kpsl_write_cmd_hdr(j, 'S', 2) < 0 || kpsl_write(j, s_pay, sizeof(s_pay)) < 0)
        return -1;

    // 5. ESC$0G (Resolution: w_res, h_res, 1, 1, 32, 256)
    uint8_t g_pay[12];
    put_le16(g_pay + 0, (uint16_t)j->dpi);
    put_le16(g_pay + 2, (uint16_t)j->dpi);
    put_le16(g_pay + 4, 1);
    put_le16(g_pay + 6, 1);
    put_le16(g_pay + 8, 32);
    put_le16(g_pay + 10, 256);
    if (kpsl_write_cmd_hdr(j, 'G', 3) < 0 || kpsl_write(j, g_pay, sizeof(g_pay)) < 0)
        return -1;

    j->job_started = true;
    return 0;
}

static int kpsl_emit_end_page(kpsl_job_t *j, uint32_t section_end)
{
    uint8_t f_pay[4];
    put_le32(f_pay, section_end);
    return (kpsl_write_cmd_hdr(j, 'F', 1) < 0 || kpsl_write(j, f_pay, sizeof(f_pay)) < 0) ? -1 : 0;
}

static int kpsl_flush_band(kpsl_job_t *j, int last_y_index)
{
    if (j->band_rows <= 0)
        return 0;
    const int num_ver = j->band_rows;
    const size_t plane_size = (size_t)num_ver * (size_t)j->width_bytes;
    const int32_t y_param = (last_y_index >= 255) ? (last_y_index - 255) : 0;

    size_t clen = kpsl_encode_band_3line(j->band_1bpp, j->width_bytes, num_ver,
                                         j->comp_buf, plane_size);
    size_t padded = (clen != (size_t)-1) ? ((clen + 31u) & ~31u) : (plane_size + 32u);

    if (clen != (size_t)-1 && padded <= plane_size) {
        if (padded > clen)
            memset(j->comp_buf + clen, 0, padded - clen);
        uint8_t bhdr[52];
        put_le32(bhdr + 0, 1u << 16);
        put_le32(bhdr + 4, (uint32_t)j->print_w);
        put_le32(bhdr + 8, (uint32_t)j->width_bytes);
        put_le32(bhdr + 12, (uint32_t)num_ver);
        put_le32(bhdr + 16, KPSL_BAND_LINES);
        put_le32(bhdr + 20, 1u << 8);
        put_le32(bhdr + 24, 0);
        put_le32(bhdr + 28, (uint32_t)clen);
        put_le32(bhdr + 32, (uint32_t)padded);
        put_le32(bhdr + 36, 0);
        put_le32(bhdr + 40, (uint32_t)y_param);
        put_le32(bhdr + 44, 0);
        put_le32(bhdr + 48, 1);
        if (kpsl_write_cmd_hdr(j, 'B', (uint32_t)(padded / 4u + 13u)) < 0 ||
            kpsl_write(j, bhdr, sizeof(bhdr)) < 0 ||
            kpsl_write(j, j->comp_buf, padded) < 0)
            return -1;
    } else {
        uint8_t rhdr[40];
        put_le32(rhdr + 0, (uint32_t)j->print_w);
        put_le32(rhdr + 4, (uint32_t)j->width_bytes);
        put_le32(rhdr + 8, (uint32_t)num_ver);
        put_le32(rhdr + 12, KPSL_BAND_LINES);
        put_le32(rhdr + 16, (uint32_t)plane_size);
        put_le32(rhdr + 20, (uint32_t)plane_size);
        put_le32(rhdr + 24, 0);
        put_le32(rhdr + 28, (uint32_t)y_param);
        put_le32(rhdr + 32, 0);
        put_le32(rhdr + 36, 1);
        if (kpsl_write_cmd_hdr(j, 'R', (uint32_t)(plane_size / 4u + 10u)) < 0 ||
            kpsl_write(j, rhdr, sizeof(rhdr)) < 0 ||
            kpsl_write(j, j->band_1bpp, plane_size) < 0)
            return -1;
    }

    j->band_rows = 0;
    memset(j->band_1bpp, 0, (size_t)KPSL_BAND_LINES * (size_t)j->width_bytes);
    return 0;
}

static void *kpsl_job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!d || !io || !io->write || !printer_driver_has_dpi(d, dpi))
        return NULL;
    if (paper < 0 || paper >= d->npapers)
        paper = 0;

    kpsl_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;

    const kpsl_paper_spec_t *sp = &kpsl_specs[paper];
    j->print_w = (dpi == 300) ? (sp->print_w600 / 2) : sp->print_w600;
    j->print_h = (dpi == 300) ? (sp->print_h600 / 2) : sp->print_h600;
    uint32_t words = ((uint32_t)j->print_w + 31u) >> 5;
    j->width_bytes = (int)((words * 4u + 31u) & ~31u);

    size_t max_plane = (size_t)KPSL_BAND_LINES * (size_t)j->width_bytes;
    j->band_1bpp = calloc(max_plane, 1);
    j->comp_buf = malloc(max_plane + 64u);
    if (!j->band_1bpp || !j->comp_buf) {
        free(j->band_1bpp);
        free(j->comp_buf);
        free(j);
        return NULL;
    }
    return j;
}

static int kpsl_page_begin(void *job, int src_w, int src_h, int bytes_pp)
{
    kpsl_job_t *j = (kpsl_job_t *)job;
    if (!j || j->failed || src_w <= 0 || src_h <= 0 || (bytes_pp != 1 && bytes_pp != 3))
        return -1;
    if (!j->job_started && kpsl_emit_job_start(j) < 0)
        return -1;
    if (j->page_pending_end) {
        if (kpsl_emit_end_page(j, 0) < 0)
            return -1;
        j->page_pending_end = false;
    }

    j->src_w = src_w;
    j->src_h = src_h;
    j->src_bpp = bytes_pp;
    j->cur_y = 0;
    j->band_rows = 0;
    memset(j->band_1bpp, 0, (size_t)KPSL_BAND_LINES * (size_t)j->width_bytes);

    // ESC$0P (StartPage: orientation1=0, orientation2=0, metricW, metricH, pageSizeEnum, mediaType=0)
    const kpsl_paper_spec_t *sp = &kpsl_specs[j->paper];
    uint8_t p_pay[12];
    put_le16(p_pay + 0, 0);
    put_le16(p_pay + 2, 0);
    put_le16(p_pay + 4, sp->metric_w);
    put_le16(p_pay + 6, sp->metric_h);
    put_le16(p_pay + 8, sp->enum_code);
    put_le16(p_pay + 10, 0);
    return (kpsl_write_cmd_hdr(j, 'P', 3) < 0 || kpsl_write(j, p_pay, sizeof(p_pay)) < 0) ? -1 : 0;
}

static int kpsl_page_line(void *job, int y, const uint8_t *px)
{
    (void)y;
    kpsl_job_t *j = (kpsl_job_t *)job;
    if (!j || j->failed)
        return -1;
    if (j->io.stopped && j->io.stopped(j->io.ctx)) {
        j->failed = true;
        return -1;
    }
    if (j->cur_y >= j->print_h)
        return 0;

    uint8_t *dst = j->band_1bpp + (size_t)j->band_rows * (size_t)j->width_bytes;
    const uint8_t *drow = kpsl_dither16[j->band_rows & 15];
    if (px) {
        int lim = j->src_w < j->print_w ? j->src_w : j->print_w;
        for (int x = 0; x < lim; x++) {
            uint8_t g;
            if (j->src_bpp == 1) {
                g = px[x];
            } else {
                const uint8_t *p = px + x * 3;
                g = (uint8_t)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
            }
            // CUPS_CSPACE_K polarity: k = 255 - g; threshold = 255 - DeviceBestDither[y%16][x%16].
            // k + (255 - d) >= 256  <=>  (255 - g) > d.
            uint8_t k = (uint8_t)(255u - g);
            uint8_t thr_inv = (uint8_t)(255u - drow[x & 15]);
            if (((unsigned)k + (unsigned)thr_inv) & 0x100u)
                dst[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
        }
    }

    int line_idx = j->cur_y++;
    j->band_rows++;
    if (j->band_rows == KPSL_BAND_LINES || j->cur_y == j->print_h) {
        if (kpsl_flush_band(j, line_idx) < 0)
            return -1;
    }
    return 0;
}

static int kpsl_page_end(void *job)
{
    kpsl_job_t *j = (kpsl_job_t *)job;
    if (!j || j->failed)
        return -1;
    while (j->cur_y < j->print_h) {
        if (kpsl_page_line(job, j->cur_y, NULL) < 0)
            return -1;
    }
    j->page_pending_end = true;
    j->pages++;
    return 0;
}

static int kpsl_job_end(void *job)
{
    kpsl_job_t *j = (kpsl_job_t *)job;
    if (!j)
        return -1;
    int rc = j->failed ? -1 : 0;
    if (rc == 0 && j->page_pending_end) {
        j->page_pending_end = false;
        if (kpsl_emit_end_page(j, 1) < 0 ||
            kpsl_write_cmd_hdr(j, 'E', 0) < 0 ||
            kpsl_write_cmd_hdr(j, 'T', 0) < 0)
            rc = -1;
    }
    free(j->band_1bpp);
    free(j->comp_buf);
    free(j);
    return rc;
}

static int kpsl_test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    int use_dpi = printer_driver_has_dpi(d, dpi) ? dpi : 600;
    void *job = kpsl_job_begin(d, io, use_dpi, 0);
    if (!job)
        return -1;
    const int w = (use_dpi == 300) ? (kpsl_specs[0].print_w600 / 2) : kpsl_specs[0].print_w600;
    const int h = (use_dpi == 300) ? (kpsl_specs[0].print_h600 / 2) : kpsl_specs[0].print_h600;
    uint8_t *row = malloc((size_t)w);
    if (!row) {
        kpsl_job_end(job);
        return -1;
    }
    int rc = kpsl_page_begin(job, w, h, 1);
    int border = use_dpi / 2;
    int thick = use_dpi / 30;
    for (int y = 0; rc == 0 && y < h; y++) {
        memset(row, 255, (size_t)w);
        if (y >= border && y < h - border) {
            if (y < border + thick || y >= h - border - thick)
                memset(row + border, 0, (size_t)(w - 2 * border));
            else {
                memset(row + border, 0, (size_t)thick);
                memset(row + w - border - thick, 0, (size_t)thick);
            }
        }
        rc = kpsl_page_line(job, y, row);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (rc == 0)
        rc = kpsl_page_end(job);
    free(row);
    int end_rc = kpsl_job_end(job);
    return (rc < 0 || end_rc < 0) ? -1 : 0;
}

const printer_driver_t kyocera_kpsl_driver = {
    .id = "kyocera-kpsl",
    .make_model = "Kyocera FS-1040 / FS-1060DN / FS-1020MFP / FS-1120MFP (KPSL)",
    .usb_mfg = "Kyocera",
    .usb_mdl = "FS-1040",
    .usb_vid = 0x0482,
    .usb_pid = 0x0493,
    .color = false,
    .scanner = false,
    .duplex = DUPLEX_ROTATED,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = kpsl_papers,
    .npapers = (int)(sizeof(kpsl_papers) / sizeof(kpsl_papers[0])),
    .margin_left = 423,
    .margin_right = 423,
    .margin_top = 353,
    .margin_bottom = 353,
    .job_begin = kpsl_job_begin,
    .page_begin = kpsl_page_begin,
    .page_line = kpsl_page_line,
    .page_end = kpsl_page_end,
    .job_end = kpsl_job_end,
    .test_page = kpsl_test_page,
};
