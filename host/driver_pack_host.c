// Host unit & integration tests for components/printers/driver_pack.c (OPD1).
// Tests all 6 parameterized engines, byte-identical parity with built-in codecs,
// 6-color CcMmYK ESC/P2 plane emission, 2D alias resampling, all rule flags,
// scope precedence, hot-swap, and malformed binary rejection.
#include "driver_pack.h"
#include "opd_engines.h"
#include "printer_driver.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Minimal test OPD1 binary builder
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t buf[OPD_MAX_BLOB_SIZE];
    size_t len;
} wbuf_t;

static void w_u8(wbuf_t *b, uint8_t v) { assert(b->len + 1 <= sizeof(b->buf)); b->buf[b->len++] = v; }
static void w_u16(wbuf_t *b, uint16_t v) { w_u8(b, (uint8_t)v); w_u8(b, (uint8_t)(v >> 8)); }
static void w_u32(wbuf_t *b, uint32_t v) {
    w_u16(b, (uint16_t)v);
    w_u16(b, (uint16_t)(v >> 16));
}
static void w_bytes(wbuf_t *b, const void *p, size_t n) {
    assert(b->len + n <= sizeof(b->buf));
    memcpy(b->buf + b->len, p, n);
    b->len += n;
}
static void w_str(wbuf_t *b, const char *s) {
    size_t n = strlen(s);
    assert(n <= 255);
    w_u8(b, (uint8_t)n);
    w_bytes(b, s, n);
    w_u8(b, 0);
}
static void w_begin(wbuf_t *b, uint32_t ver, uint8_t ndrv, uint8_t nrule) {
    b->len = 0;
    w_bytes(b, "OPD1", 4);
    w_u32(b, ver);
    w_u8(b, ndrv);
    w_u8(b, nrule);
    w_u16(b, 0);
    w_u32(b, 0); // patched in w_finish
}
static void w_finish(wbuf_t *b) {
    uint32_t body_len = (uint32_t)b->len;
    b->buf[12] = (uint8_t)body_len;
    b->buf[13] = (uint8_t)(body_len >> 8);
    b->buf[14] = (uint8_t)(body_len >> 16);
    b->buf[15] = (uint8_t)(body_len >> 24);
    uint8_t sig[OPD_SIGNATURE_SIZE] = {0};
    w_bytes(b, sig, sizeof(sig));
}

static void w_drv_hdr(wbuf_t *b, const char *id, const char *mm, const char *mfg, const char *mdl,
                      uint16_t vid, uint16_t pid, uint8_t eng, uint8_t flags, uint8_t pmask,
                      const uint16_t *res, uint8_t nres,
                      uint16_t ml, uint16_t mr, uint16_t mt, uint16_t mb) {
    w_str(b, id);
    w_str(b, mm);
    w_str(b, mfg);
    w_str(b, mdl);
    w_u16(b, vid);
    w_u16(b, pid);
    w_u8(b, eng);
    w_u8(b, flags);
    w_u8(b, pmask);
    w_u8(b, nres);
    for (uint8_t i = 0; i < nres; i++) w_u16(b, res[i]);
    w_u16(b, ml); w_u16(b, mr); w_u16(b, mt); w_u16(b, mb);
}

static void w_rule(wbuf_t *b, uint16_t vid, uint16_t pid, uint16_t flags,
                   const char *target, const char *mfg, const char *mdl,
                   const char *c_all, const char *c_any, const char *c_none,
                   const uint8_t *ident32) {
    w_u16(b, vid);
    w_u16(b, pid);
    w_u16(b, flags);
    w_str(b, target);
    w_str(b, mfg);
    w_str(b, mdl);
    w_str(b, c_all);
    w_str(b, c_any);
    w_str(b, c_none);
    if (flags & OPD_RULE_HAS_IDENTITY) {
        assert(ident32 != NULL);
        w_bytes(b, ident32, 32);
    }
}

// ---------------------------------------------------------------------------
// Capture sink & deterministic raster helper
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t *data;
    size_t len, cap;
} cap_t;

static int cap_write(void *ctx, const uint8_t *p, size_t n) {
    cap_t *c = ctx;
    if (c->len + n > c->cap) {
        size_t nc = c->cap ? c->cap * 2 : 65536;
        while (nc < c->len + n) nc *= 2;
        uint8_t *nb = realloc(c->data, nc);
        if (!nb) return -1;
        c->data = nb;
        c->cap = nc;
    }
    memcpy(c->data + c->len, p, n);
    c->len += n;
    return 0;
}

static void cap_free(cap_t *c) { free(c->data); c->data = NULL; c->len = c->cap = 0; }

static void render_small_page(const printer_driver_t *d, int dpi, int paper, int bpp, cap_t *out) {
    printer_io_t io = {.write = cap_write, .ctx = out};
    int w = (dpi == 300) ? 2480 : 4960;
    int h = 400; // compact height for fast host verification
    uint8_t *row = malloc((size_t)w * (size_t)bpp);
    assert(row != NULL);
    void *j = d->job_begin(d, &io, dpi, paper);
    assert(j != NULL);
    assert(d->page_begin(j, w, h, bpp) == 0);
    for (int y = 0; y < h; y++) {
        const uint8_t *px = NULL;
        if (y >= 120 && y < 220) {
            memset(row, 0xff, (size_t)w * (size_t)bpp);
            for (int x = 300; x < 700; x++) {
                if (bpp == 1) {
                    row[x] = (uint8_t)((x + y) & 0xff);
                } else {
                    row[x * 3 + 0] = (uint8_t)(x < 450 ? 180 : 0);
                    row[x * 3 + 1] = (uint8_t)(x >= 450 && x < 580 ? 180 : 255);
                    row[x * 3 + 2] = 255;
                }
            }
            px = row;
        }
        assert(d->page_line(j, y, px) == 0);
    }
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);
    free(row);
}

// Check if byte sequence contains `ESC i <color>` plane header
static bool has_esc_i_color(const cap_t *c, uint8_t color) {
    for (size_t i = 0; i + 3 < c->len; i++) {
        if (c->data[i] == 0x1b && c->data[i + 1] == 'i' && c->data[i + 2] == color)
            return true;
    }
    return false;
}

static bool has_subseq(const cap_t *c, const char *needle) {
    size_t nl = strlen(needle);
    if (nl > c->len) return false;
    for (size_t i = 0; i + nl <= c->len; i++) {
        if (memcmp(c->data + i, needle, nl) == 0)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Test 1: All 6 engines + byte-identical parity with built-in codecs
// ---------------------------------------------------------------------------
static void test_all_engines(void) {
    static wbuf_t pack;
    w_begin(&pack, 1, 8, 0);

    // 0. OPD_ENG_ALIAS (direct + x_shift)
    {
        const uint16_t res[] = {300, 600};
        w_drv_hdr(&pack, "opd-alias-direct", "Alias Direct", "HP", "Laser", 0, 0,
                  OPD_ENG_ALIAS, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER, res, 2, 423, 423, 423, 423);
        wbuf_t pm = {0};
        w_str(&pm, "generic-pcl5e");
        w_u16(&pm, 0);
        w_u16(&pm, 50);
        w_u8(&pack, (uint8_t)pm.len);
        w_bytes(&pack, pm.buf, pm.len);
    }
    // 1. OPD_ENG_ALIAS (2D resampler: 300 dpi input -> 600 dpi-only ricoh-ddst)
    {
        const uint16_t res[] = {300, 600};
        w_drv_hdr(&pack, "opd-alias-300to600", "Alias Resample", "RICOH", "SP 112", 0, 0,
                  OPD_ENG_ALIAS, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER, res, 2, 423, 423, 423, 423);
        wbuf_t pm = {0};
        w_str(&pm, "ricoh-ddst");
        w_u16(&pm, 600);
        w_u16(&pm, 0);
        w_u8(&pack, (uint8_t)pm.len);
        w_bytes(&pack, pm.buf, pm.len);
    }
    // 2. OPD_ENG_HBP_DELTA (matching brother-hbp2260 family_2014)
    {
        const uint16_t res[] = {300, 600};
        w_drv_hdr(&pack, "opd-hbp-delta", "Lenovo M7605D HBP", "Lenovo", "M7605D", 0x17ef, 0x561c,
                  OPD_ENG_HBP_DELTA, OPD_DRV_DUPLEX_ROTATED, OPD_PAPER_A4 | OPD_PAPER_LETTER,
                  res, 2, 407, 377, 424, 424);
        w_u8(&pack, 12);
        w_u8(&pack, 0); w_u8(&pack, 0);
        w_u16(&pack, 96);
        w_u16(&pack, 4776); w_u16(&pack, 4912);
        w_u16(&pack, 6816); w_u16(&pack, 6400);
    }
    // 3. OPD_ENG_HBP_JBIG1 (300->600 scaling + fixed 4776x6816 BIH)
    {
        const uint16_t res[] = {300, 600};
        w_drv_hdr(&pack, "opd-hbp-jbig1", "Lenovo M7605D JBIG1", "Lenovo", "M7605D", 0x17ef, 0x561c,
                  OPD_ENG_HBP_JBIG1, OPD_DRV_DUPLEX_ROTATED, OPD_PAPER_A4 | OPD_PAPER_LETTER,
                  res, 2, 407, 377, 424, 424);
        w_u8(&pack, 18);
        w_u16(&pack, 64); w_u8(&pack, 1); w_u8(&pack, 1);
        w_u16(&pack, 128); w_u16(&pack, 96); w_u16(&pack, 100);
        w_u16(&pack, 4776); w_u16(&pack, 4912);
        w_u16(&pack, 6816); w_u16(&pack, 6400);
    }
    // 4. OPD_ENG_ESCP2 (4-color default parity)
    {
        const uint16_t res[] = {300, 360, 600, 720};
        w_drv_hdr(&pack, "opd-escp2-4c", "Epson 4C", "EPSON", "L360", 0x04b8, 0x08d2,
                  OPD_ENG_ESCP2, OPD_DRV_COLOR, OPD_PAPER_A4 | OPD_PAPER_LETTER | OPD_PAPER_4X6,
                  res, 4, 300, 300, 300, 300);
        w_u8(&pack, 7);
        w_u8(&pack, 4); w_u8(&pack, 1); w_u8(&pack, 0); w_u8(&pack, 0); w_u8(&pack, 1); w_u16(&pack, 300);
    }
    // 5. OPD_ENG_ESCP2 (6-color CcMmYK for L800)
    {
        const uint16_t res[] = {300, 360, 600, 720};
        w_drv_hdr(&pack, "opd-escp2-6c", "Epson L800 6C", "EPSON", "L800", 0x04b8, 0x002a,
                  OPD_ENG_ESCP2, OPD_DRV_COLOR, OPD_PAPER_A4 | OPD_PAPER_LETTER | OPD_PAPER_4X6,
                  res, 4, 300, 300, 300, 300);
        w_u8(&pack, 7);
        w_u8(&pack, 6); w_u8(&pack, 1); w_u8(&pack, 0); w_u8(&pack, 0); w_u8(&pack, 1); w_u16(&pack, 300);
    }
    // 6. OPD_ENG_ESCP2 (1-color mono)
    {
        const uint16_t res[] = {300, 360};
        w_drv_hdr(&pack, "opd-escp2-1c", "Epson Mono", "EPSON", "M105", 0x04b8, 0,
                  OPD_ENG_ESCP2, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER,
                  res, 2, 300, 300, 300, 300);
        w_u8(&pack, 7);
        w_u8(&pack, 1); w_u8(&pack, 1); w_u8(&pack, 0); w_u8(&pack, 1); w_u8(&pack, 1); w_u16(&pack, 300);
    }
    // 7. OPD_ENG_QPDL (parity with samsung-m2020)
    {
        const uint16_t res[] = {600};
        w_drv_hdr(&pack, "opd-qpdl-m2020", "Samsung M2020 OPD", "Samsung", "M2020", 0, 0,
                  OPD_ENG_QPDL, OPD_DRV_DUPLEX_NORMAL, OPD_PAPER_A4 | OPD_PAPER_LETTER,
                  res, 1, 474, 474, 445, 445);
        w_u8(&pack, 9);
        w_u8(&pack, 3); w_u8(&pack, 1); w_u8(&pack, 0x11); w_u8(&pack, 112); w_u8(&pack, 105);
        w_u16(&pack, 608); w_u16(&pack, 640);
    }
    w_finish(&pack);

    assert(opd_set_active_pack(OPD_SCOPE_FLEET, pack.buf, pack.len));
    assert(opd_active_version(OPD_SCOPE_FLEET) == 1);

    // Verify printer_driver_find() resolves pack drivers and opd_is_pack_driver() distinguishes them.
    const printer_driver_t *d_delta = printer_driver_find("opd-hbp-delta");
    const printer_driver_t *b_delta = printer_driver_find("brother-hbp2260");
    assert(d_delta && b_delta && opd_is_pack_driver(d_delta) && !opd_is_pack_driver(b_delta));

    // Parity 1: HBP_DELTA == brother-hbp2260 byte-for-byte
    cap_t c1 = {0}, c2 = {0};
    render_small_page(d_delta, 300, 0, 1, &c1);
    render_small_page(b_delta, 300, 0, 1, &c2);
    assert(c1.len > 100 && c1.len == c2.len && memcmp(c1.data, c2.data, c1.len) == 0);
    cap_free(&c1); cap_free(&c2);

    // Parity 2: ESCP2 4-color == epson-escp2 byte-for-byte
    const printer_driver_t *d_e4 = printer_driver_find("opd-escp2-4c");
    const printer_driver_t *b_e4 = printer_driver_find("epson-escp2");
    assert(d_e4 && b_e4);
    render_small_page(d_e4, 300, 0, 3, &c1);
    render_small_page(b_e4, 300, 0, 3, &c2);
    assert(c1.len > 100 && c1.len == c2.len && memcmp(c1.data, c2.data, c1.len) == 0);
    cap_free(&c1); cap_free(&c2);

    // 6-color CcMmYK emits Light Magenta (0x11) and Light Cyan (0x12) on pastel RGB!
    const printer_driver_t *d_e6 = printer_driver_find("opd-escp2-6c");
    assert(d_e6);
    render_small_page(d_e6, 300, 0, 3, &c1);
    assert(c1.len > 100);
    assert(has_esc_i_color(&c1, 0x11)); // Light Magenta
    assert(has_esc_i_color(&c1, 0x12)); // Light Cyan
    assert(has_esc_i_color(&c1, 0x02)); // Dark Cyan (where r=0,g=255,b=255)
    cap_free(&c1);

    // 1-color mono ESC/P2 emits only K (0x00) and no M/C/Y
    const printer_driver_t *d_e1 = printer_driver_find("opd-escp2-1c");
    assert(d_e1);
    render_small_page(d_e1, 300, 0, 3, &c1);
    assert(has_esc_i_color(&c1, 0x00));
    assert(!has_esc_i_color(&c1, 0x01) && !has_esc_i_color(&c1, 0x02) && !has_esc_i_color(&c1, 0x04));
    cap_free(&c1);

    // Parity 3: QPDL == samsung-m2020 byte-for-byte
    const printer_driver_t *d_q = printer_driver_find("opd-qpdl-m2020");
    const printer_driver_t *b_q = printer_driver_find("samsung-m2020");
    assert(d_q && b_q);
    render_small_page(d_q, 600, 0, 1, &c1);
    render_small_page(b_q, 600, 0, 1, &c2);
    assert(c1.len > 100 && c1.len == c2.len && memcmp(c1.data, c2.data, c1.len) == 0);
    cap_free(&c1); cap_free(&c2);

    // HBP_JBIG1: 300 dpi input produces PJL ENTER LANGUAGE = HBP + ESC*b1030m + 4776x6816 BIH
    const printer_driver_t *d_jb = printer_driver_find("opd-hbp-jbig1");
    assert(d_jb);
    render_small_page(d_jb, 300, 0, 1, &c1);
    assert(c1.len > 200);
    assert(has_subseq(&c1, "@PJL ENTER LANGUAGE = HBP\n"));
    assert(has_subseq(&c1, "\033*b1030m\033*b20W"));
    // Verify BIH XD=4776 (0x12a8) and YD=6816 (0x1aa0) right after "\033*b20W"
    bool found_bih = false;
    const char *m = "\033*b1030m\033*b20W";
    size_t ml = strlen(m);
    for (size_t i = 0; i + ml + 20 <= c1.len; i++) {
        if (memcmp(c1.data + i, m, ml) == 0) {
            const uint8_t *bih = c1.data + i + ml;
            uint32_t xd = ((uint32_t)bih[4] << 24) | ((uint32_t)bih[5] << 16) | ((uint32_t)bih[6] << 8) | bih[7];
            uint32_t yd = ((uint32_t)bih[8] << 24) | ((uint32_t)bih[9] << 16) | ((uint32_t)bih[10] << 8) | bih[11];
            assert(xd == 4776 && yd == 6816);
            found_bih = true;
            break;
        }
    }
    assert(found_bih);
    cap_free(&c1);

    // ALIAS 2D resampler (300 dpi input -> 600 dpi ricoh-ddst)
    const printer_driver_t *d_al = printer_driver_find("opd-alias-300to600");
    assert(d_al);
    render_small_page(d_al, 300, 0, 1, &c1);
    assert(c1.len > 200 && has_subseq(&c1, "@PJL SET COMPRESS=JBIG"));
    cap_free(&c1);

    // GDI_JBIG parity with xerox-hbpl2 in DEVICE scope
    static wbuf_t dev_pack;
    w_begin(&dev_pack, 2, 1, 0);
    {
        const uint16_t res[] = {600};
        w_drv_hdr(&dev_pack, "opd-hbpl2", "Xerox HBPL2 OPD", "FUJI XEROX", "P205", 0, 0,
                  OPD_ENG_GDI_JBIG, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER, res, 1, 305, 305, 423, 423);
        w_u8(&dev_pack, 3);
        w_u8(&dev_pack, OPD_GDI_HBPL2); w_u8(&dev_pack, 72); w_u8(&dev_pack, 100);
    }
    w_finish(&dev_pack);
    assert(opd_set_active_pack(OPD_SCOPE_DEVICE, dev_pack.buf, dev_pack.len));
    const printer_driver_t *d_gdi = printer_driver_find("opd-hbpl2");
    const printer_driver_t *b_gdi = printer_driver_find("xerox-hbpl2");
    assert(d_gdi && b_gdi);
    render_small_page(d_gdi, 600, 0, 1, &c1);
    render_small_page(b_gdi, 600, 0, 1, &c2);
    assert(c1.len > 100 && c1.len == c2.len && memcmp(c1.data, c2.data, c1.len) == 0);
    cap_free(&c1); cap_free(&c2);

    // opd_list_active_drivers() returns DEVICE drivers before FLEET, deduplicated
    const printer_driver_t *listed[24];
    size_t nlisted = opd_list_active_drivers(listed, 24);
    assert(nlisted == 9);
    assert(!strcmp(listed[0]->id, "opd-hbpl2"));

    // New engines: OPD_ENG_ZJSTREAM (classic parity, Pro parity, 1200 dpi HD + OPD_DRV_SCANNER)
    // and OPD_ENG_PANTUM_PL (600 dpi parity + 300->600 scaling)
    static wbuf_t ext_pack;
    w_begin(&ext_pack, 3, 3, 0);
    {
        const uint16_t res[] = {300, 600, 1200};
        w_drv_hdr(&ext_pack, "opd-zj-classic", "HP Custom 1020 MFP", "Hewlett-Packard", "LaserJet 1020 MFP",
                  0x03f0, 0x2b17, OPD_ENG_ZJSTREAM, OPD_DRV_SCANNER, OPD_PAPER_A4 | OPD_PAPER_LETTER,
                  res, 3, 423, 423, 423, 423);
        w_u8(&ext_pack, 6);
        w_u8(&ext_pack, 0); w_u8(&ext_pack, 1); w_u16(&ext_pack, 96); w_u16(&ext_pack, 128);
    }
    {
        const uint16_t res[] = {600};
        w_drv_hdr(&ext_pack, "opd-zj-pro", "HP Custom Pro", "Hewlett-Packard", "LaserJet Pro",
                  0x03f0, 0x002a, OPD_ENG_ZJSTREAM, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER,
                  res, 1, 423, 423, 423, 423);
        w_u8(&ext_pack, 6);
        w_u8(&ext_pack, 1); w_u8(&ext_pack, 0); w_u16(&ext_pack, 96); w_u16(&ext_pack, 128);
    }
    {
        const uint16_t res[] = {300, 600};
        w_drv_hdr(&ext_pack, "opd-pantum-pl", "Pantum Custom PL", "Pantum", "P2506W",
                  0, 0, OPD_ENG_PANTUM_PL, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER,
                  res, 2, 474, 474, 500, 500);
        w_u8(&ext_pack, 17);
        w_u8(&ext_pack, 2);
        w_u16(&ext_pack, 112); w_u16(&ext_pack, 118);
        w_u16(&ext_pack, 118); w_u16(&ext_pack, 118);
        w_u16(&ext_pack, 4736); w_u16(&ext_pack, 4864);
        w_u16(&ext_pack, 6780); w_u16(&ext_pack, 6364);
    }
    w_finish(&ext_pack);
    assert(opd_set_active_pack(OPD_SCOPE_DEVICE, ext_pack.buf, ext_pack.len));
    assert(opd_list_active_drivers(listed, 24) == 11);

    // OPD_DRV_SCANNER unlocks printer_usb_scan_model()
    const printer_driver_t *d_zjc = printer_driver_find("opd-zj-classic");
    const printer_driver_t *b_zjc = printer_driver_find("hp-zjstream");
    assert(d_zjc && b_zjc && d_zjc->scanner);
    const char *scan_mdl = printer_usb_scan_model(d_zjc, 0x03f0, 0x2b17, "", NULL);
    assert(scan_mdl && !strcmp(scan_mdl, "HP Custom 1020 MFP"));

    // ZjStream classic 600 dpi byte-for-byte parity with hp-zjstream
    render_small_page(d_zjc, 600, 0, 1, &c1);
    render_small_page(b_zjc, 600, 0, 1, &c2);
    assert(c1.len > 100 && c1.len == c2.len && memcmp(c1.data, c2.data, c1.len) == 0);
    cap_free(&c1); cap_free(&c2);

    // ZjStream Pro 600 dpi byte-for-byte parity with hp-zjstream-pro
    const printer_driver_t *d_zjp = printer_driver_find("opd-zj-pro");
    const printer_driver_t *b_zjp = printer_driver_find("hp-zjstream-pro");
    assert(d_zjp && b_zjp && !d_zjp->scanner);
    render_small_page(d_zjp, 600, 0, 1, &c1);
    render_small_page(b_zjp, 600, 0, 1, &c2);
    assert(c1.len > 100 && c1.len == c2.len && memcmp(c1.data, c2.data, c1.len) == 0);
    cap_free(&c1); cap_free(&c2);

    // Pantum PL 600 dpi byte-for-byte parity with pantum-pl
    const printer_driver_t *d_pl = printer_driver_find("opd-pantum-pl");
    const printer_driver_t *b_pl = printer_driver_find("pantum-pl");
    assert(d_pl && b_pl);
    render_small_page(d_pl, 600, 0, 1, &c1);
    render_small_page(b_pl, 600, 0, 1, &c2);
    assert(c1.len > 100 && c1.len == c2.len && memcmp(c1.data, c2.data, c1.len) == 0);
    cap_free(&c1); cap_free(&c2);

    // Pantum PL 300 dpi -> 600 dpi 2x scaling
    render_small_page(d_pl, 300, 0, 1, &c1);
    assert(c1.len > 100 && has_subseq(&c1, "@PJL ENTER LANGUAGE=PL\r\n"));
    cap_free(&c1);

    opd_clear_active_pack(OPD_SCOPE_DEVICE);
    opd_clear_active_pack(OPD_SCOPE_FLEET);
}

// ---------------------------------------------------------------------------
// Test 2: Rule matching flags, token boundaries, blocking, and precedence
// ---------------------------------------------------------------------------
static void test_rules_and_precedence(void) {
    static const uint8_t pin_sha[32] = {
        0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x00,
        0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,0x10,
    };
    static wbuf_t fleet;
    w_begin(&fleet, 5, 0, 6);
    // Rule 0: gap-fill only (no OVERRIDE_BUILTIN) for L800 with MDL_SUBSTR + CMD_ANY
    w_rule(&fleet, 0x04b8, 0, OPD_RULE_MDL_SUBSTR, "epson-escp2", "EPSON", "L800", "", "ESCPL2", "", NULL);
    // Rule 1: OVERRIDE_BUILTIN + HP_MFG_ALIAS + CMD_ALL + CMD_NONE
    w_rule(&fleet, 0x03f0, 0x1234, OPD_RULE_OVERRIDE_BUILTIN | OPD_RULE_HP_MFG_ALIAS,
           "generic-pclxl", "HP", "LaserJet 999", "PJL,PCLXL", "", "PS", NULL);
    // Rule 2: Explicit "none" blocklist with OVERRIDE_BUILTIN
    w_rule(&fleet, 0x04a9, 0x266e, OPD_RULE_OVERRIDE_BUILTIN | OPD_RULE_ALLOW_EMPTY_CMD,
           "none", "", "", "", "", "", NULL);
    // Rule 3: Identity SHA-256 pinned rule
    w_rule(&fleet, 0, 0, OPD_RULE_HAS_IDENTITY | OPD_RULE_OVERRIDE_BUILTIN,
           "generic-ps", "", "", "", "", "", pin_sha);
    // Rule 4: MDL_PREFIX + CMD_NONE checking token boundary ("PS" != "EPSON" / "PCLMS")
    w_rule(&fleet, 0x17ef, 0x561c, OPD_RULE_MDL_PREFIX,
           "brother-hbp2260", "Lenovo", "M7605", "PJL,HBP", "", "PS,PCLXL", NULL);
    // Rule 5: usb_product fallback when device_id has no MDL:
    w_rule(&fleet, 0x1234, 0x5678, OPD_RULE_ALLOW_EMPTY_CMD,
           "generic-pcl5e", "", "Acme Printer", "", "", "", NULL);
    w_finish(&fleet);
    assert(opd_set_active_pack(OPD_SCOPE_FLEET, fleet.buf, fleet.len));

    const printer_driver_t *out = NULL;
    const printer_driver_t *base_pcl = printer_driver_find("generic-pcl5e");
    assert(base_pcl != NULL);

    // 1. MDL_SUBSTR matches "EPSON L800 Series", rejects "EPSON L8000" (digit boundary!)
    assert(opd_match_scope(OPD_SCOPE_FLEET, 0x04b8, 0x002a, "MFG:EPSON;MDL:EPSON L800 Series;CMD:ESCPL2,BDC;", NULL, NULL, NULL, &out));
    assert(out && !strcmp(out->id, "epson-escp2"));
    assert(!opd_match_scope(OPD_SCOPE_FLEET, 0x04b8, 0x002a, "MFG:EPSON;MDL:EPSON L8000;CMD:ESCPL2;", NULL, NULL, NULL, &out));
    // Without OVERRIDE_BUILTIN, does not override non-NULL base
    assert(!opd_match_scope(OPD_SCOPE_FLEET, 0x04b8, 0x002a, "MFG:EPSON;MDL:EPSON L800 Series;CMD:ESCPL2;", NULL, NULL, base_pcl, &out));

    // 2. HP_MFG_ALIAS ("Hewlett-Packard" matches "HP") + OVERRIDE_BUILTIN + CMD_NONE ("PS" blocks it)
    assert(opd_match_scope(OPD_SCOPE_FLEET, 0x03f0, 0x1234, "MFG:Hewlett-Packard;MDL:HP LaserJet 999 series;CMD:PJL,PCLXL,PCLMS;", NULL, NULL, base_pcl, &out));
    assert(out && !strcmp(out->id, "generic-pclxl"));
    // Exact token "PS" in CMD_NONE rejects it, while "PCLMS" did NOT falsely trigger "PS"!
    assert(!opd_match_scope(OPD_SCOPE_FLEET, 0x03f0, 0x1234, "MFG:Hewlett-Packard;MDL:HP LaserJet 999;CMD:PJL,PCLXL,PS;", NULL, NULL, base_pcl, &out));

    // 3. "none" target blocks built-in match
    out = base_pcl;
    assert(opd_match_scope(OPD_SCOPE_FLEET, 0x04a9, 0x266e, "MFG:Canon;MDL:LBP5200;", NULL, NULL, base_pcl, &out));
    assert(out == NULL);

    // 4. Identity SHA-256 pin matches only with exact 32-byte digest
    uint8_t wrong_sha[32] = {0};
    assert(!opd_match_scope(OPD_SCOPE_FLEET, 0x9999, 0x8888, "", NULL, wrong_sha, base_pcl, &out));
    assert(opd_match_scope(OPD_SCOPE_FLEET, 0x9999, 0x8888, "", NULL, pin_sha, base_pcl, &out));
    assert(out && !strcmp(out->id, "generic-ps"));

    // 5. MDL_PREFIX + CMD_ALL ("PJL,HBP")
    assert(opd_match_scope(OPD_SCOPE_FLEET, 0x17ef, 0x561c, "MFG:Lenovo;MDL:M7605D;CMD:PJL,HBP,PCLMS;", NULL, NULL, NULL, &out));
    assert(out && !strcmp(out->id, "brother-hbp2260"));

    // 6. usb_product fallback when device_id has no MDL:
    assert(opd_match_scope(OPD_SCOPE_FLEET, 0x1234, 0x5678, "MFG:Acme;", "Acme Printer", NULL, NULL, &out));
    assert(out && !strcmp(out->id, "generic-pcl5e"));

    opd_clear_active_pack(OPD_SCOPE_FLEET);
}

// ---------------------------------------------------------------------------
// Test 3: Negative / fuzzing validation checks
// ---------------------------------------------------------------------------
static void test_malformed_packs(void) {
    opd_pack_info_t info;
    uint8_t tiny[16] = {'O','P','D','1',1,0,0,0,0,0,0,0,16,0,0,0};
    assert(!opd_pack_validate(tiny, sizeof(tiny), &info));

    // Built-in ID collision rejected
    static wbuf_t bad;
    w_begin(&bad, 1, 1, 0);
    const uint16_t res[] = {600};
    w_drv_hdr(&bad, "ricoh-ddst", "Collision", "RICOH", "SP 112", 0, 0,
              OPD_ENG_GDI_JBIG, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER, res, 1, 0, 0, 0, 0);
    w_u8(&bad, 3); w_u8(&bad, 0); w_u8(&bad, 0); w_u8(&bad, 0);
    w_finish(&bad);
    assert(!opd_pack_validate(bad.buf, bad.len, &info));

    // Non-existent rule target rejected
    w_begin(&bad, 1, 0, 1);
    w_rule(&bad, 0x1234, 0x5678, 0, "does-not-exist", "", "", "", "", "", NULL);
    w_finish(&bad);
    assert(!opd_pack_validate(bad.buf, bad.len, &info));

    // Missing trailing NUL in wire string rejected
    w_begin(&bad, 1, 0, 1);
    w_rule(&bad, 0x1234, 0x5678, 0, "generic-ps", "", "", "", "", "", NULL);
    w_finish(&bad);
    assert(opd_pack_validate(bad.buf, bad.len, &info));
    // Corrupt the NUL terminator right after "generic-ps" (offset 16 + 6 + 1 + 10 = 33)
    bad.buf[33] = 'X';
    assert(!opd_pack_validate(bad.buf, bad.len, &info));

    // Out-of-range wake (>128) for HBP_DELTA rejected
    w_begin(&bad, 1, 1, 0);
    w_drv_hdr(&bad, "opd-bad-wake", "Bad Wake", "Brother", "X", 0, 0,
              OPD_ENG_HBP_DELTA, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER, res, 1, 0, 0, 0, 0);
    w_u8(&bad, 12);
    w_u8(&bad, 200); w_u8(&bad, 0); w_u16(&bad, 96);
    w_u16(&bad, 4776); w_u16(&bad, 4912); w_u16(&bad, 6816); w_u16(&bad, 6400);
    w_finish(&bad);
    assert(!opd_pack_validate(bad.buf, bad.len, &info));

    // Unknown engine rejected
    w_begin(&bad, 1, 1, 0);
    w_drv_hdr(&bad, "opd-bad-eng", "Bad Eng", "X", "Y", 0, 0,
              99, 0, OPD_PAPER_A4 | OPD_PAPER_LETTER, res, 1, 0, 0, 0, 0);
    w_u8(&bad, 0);
    w_finish(&bad);
    assert(!opd_pack_validate(bad.buf, bad.len, &info));
}

// ---------------------------------------------------------------------------
// CLI mode: --verify-pack <path.bin> (verifies Python-compiled fleet-v1.json)
// ---------------------------------------------------------------------------
static int verify_external_pack(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return 1; }
    static uint8_t blob[OPD_MAX_BLOB_SIZE];
    size_t n = fread(blob, 1, sizeof(blob), f);
    fclose(f);
    opd_pack_info_t info;
    if (!opd_pack_validate(blob, n, &info)) {
        fprintf(stderr, "opd_pack_validate failed for %s (%zu bytes)\n", path, n);
        return 1;
    }
    if (!opd_set_active_pack(OPD_SCOPE_FLEET, blob, n)) {
        fprintf(stderr, "opd_set_active_pack failed\n");
        return 1;
    }
    // Verify fleet-v1.json matches EPSON L800 -> opd-epson-l800-6c and Lenovo M7605D -> opd-lenovo-m76xx-delta
    const printer_driver_t *d = NULL;
    assert(opd_match_scope(OPD_SCOPE_FLEET, 0x04b8, 0x002a,
                           "MFG:EPSON;CMD:ESCPL2,BDC,D4,D4PX;MDL:EPSON L800 Series;",
                           NULL, NULL, printer_driver_find("epson-escp2"), &d));
    assert(d && !strcmp(d->id, "opd-epson-l800-6c"));
    cap_t cap = {0};
    render_small_page(d, 300, 0, 3, &cap);
    assert(has_esc_i_color(&cap, 0x11) && has_esc_i_color(&cap, 0x12));
    cap_free(&cap);

    assert(opd_match_scope(OPD_SCOPE_FLEET, 0x17ef, 0x561c,
                           "MFG:Lenovo;MDL:M7605D;CMD:PJL,HBP;",
                           NULL, NULL, NULL, &d));
    assert(d && !strcmp(d->id, "opd-lenovo-m76xx-delta"));
    render_small_page(d, 300, 0, 1, &cap);
    assert(cap.len > 100);
    cap_free(&cap);

    opd_clear_active_pack(OPD_SCOPE_FLEET);
    printf("driver_pack_host: verified %s (v%u, %u drivers, %u rules, %zu bytes)\n",
           path, (unsigned)info.version, (unsigned)info.driver_count, (unsigned)info.rule_count, n);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--verify-pack"))
        return verify_external_pack(argv[2]);
    test_all_engines();
    test_rules_and_precedence();
    test_malformed_packs();
    puts("driver_pack_host: all OPD1 engine, parity, matching, and fuzz tests passed");
    return 0;
}
