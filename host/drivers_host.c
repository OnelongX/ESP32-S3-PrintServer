// Invariants every registered printer driver must satisfy, plus the guarantee
// that the bench-reference encoders (*-ref / *-jbig1) are never auto-selected.
// Run after any change to printers.c or to a driver struct.
#include "printer_driver.h"
#include "../src/remote_print.h"
#include <stdlib.h>

#include <stdio.h>
#include <string.h>

// Colour laser encoders pin the PSRAM figures their colour checks see (host tests only).
void oki_hiperc_test_psram(size_t free_bytes, size_t largest_block);
void hp_cp1025_test_psram(size_t free_bytes, size_t largest_block);
void gdi_jbig_test_psram(size_t free_bytes, size_t largest_block);

static int failures;

static void fail(const printer_driver_t *d, const char *what)
{
    printf("FAIL %s: %s\n", d && d->id ? d->id : "(null driver)", what);
    failures++;
}

static bool is_reference_encoder(const printer_driver_t *d)
{
    // HP Laser 107 / MFP 136 now have an exact, protocol-gated production
    // match. Other bench-only JBIG1 profiles remain excluded from automatic
    // selection through the -jbig1 suffix.
    return d->id && (strstr(d->id, "-ref") ||
                     (strstr(d->id, "-jbig1") && strcmp(d->id, "hp-qpdl3-jbig1")));
}

static void device_id_of(const printer_driver_t *d, char *out, size_t n)
{
    snprintf(out, n, "MFG:%s;MDL:%s;CMD:;", d->usb_mfg ? d->usb_mfg : "", d->usb_mdl ? d->usb_mdl : "");
}

typedef struct {
    uint8_t buf[8192];
    size_t len;
    char note[64];
} sink_t;

static int sink_write(void *ctx, const uint8_t *data, size_t n)
{
    sink_t *s = ctx;
    if (s->len + n <= sizeof(s->buf)) {
        memcpy(s->buf + s->len, data, n);
        s->len += n;
    }
    return (int)n;
}

static void sink_note(void *ctx, const char *what, int cmd, int status)
{
    sink_t *s = ctx;
    (void)cmd;
    (void)status;
    snprintf(s->note, sizeof(s->note), "%s", what ? what : "");
}

// oki-hiperc keeps advertising colour at 300 and 600 dpi. A colour page that
// does not fit in the PSRAM the board can still hand out is refused before any
// page data is produced, monochrome is unaffected, and the refusal is not
// reported as a printer link failure.
static void check_oki_hiperc(void)
{
    const printer_driver_t *d = printer_driver_find("oki-hiperc");
    if (!d) {
        printf("FAIL oki-hiperc: not registered\n");
        failures++;
        return;
    }
    if (!d->color || !printer_driver_has_dpi(d, 300) || !printer_driver_has_dpi(d, 600))
        fail(d, "advertisement changed: colour at 300 and 600 dpi stays advertised");

    sink_t s;
    printer_io_t io = {.write = sink_write, .note = sink_note, .ctx = &s};

    oki_hiperc_test_psram(0, 0);     // native default: no limit
    memset(&s, 0, sizeof(s));
    void *job = d->job_begin(d, &io, 600, 0);
    if (!job) {
        fail(d, "600 dpi job_begin failed");
        return;
    }
    if (d->page_begin(job, 4960, 7016, 3))
        fail(d, "colour 600 dpi refused without a memory limit");
    if (d->job_end(job))
        fail(d, "job_end after an accepted colour page");

    oki_hiperc_test_psram(1u << 20, 1u << 20);     // 1 MiB of PSRAM left
    memset(&s, 0, sizeof(s));
    job = d->job_begin(d, &io, 600, 0);
    if (!job) {
        fail(d, "600 dpi job_begin failed");
        return;
    }
    const size_t header = s.len;
    if (!d->page_begin(job, 4960, 7016, 3))
        fail(d, "colour 600 dpi accepted with 1 MiB of PSRAM");
    else if (strcmp(s.note, "color-out-of-memory"))
        fail(d, "a refused colour page did not report color-out-of-memory");
    else if (s.len != header)
        fail(d, "a refused colour page still wrote page data");
    if (d->job_end(job))
        fail(d, "a refused job looked like a printer link failure");

    memset(&s, 0, sizeof(s));
    job = d->job_begin(d, &io, 600, 0);
    if (!job) {
        fail(d, "600 dpi job_begin failed");
        return;
    }
    if (d->page_begin(job, 4960, 7016, 1))
        fail(d, "monochrome 600 dpi refused by the colour memory gate");
    if (d->job_end(job))
        fail(d, "job_end after a monochrome page");

    oki_hiperc_test_psram(0, 0);
}

static void check_jbig_color_psram(void)
{
    static const char *const ids[] = {
        "hp-cp1025-color", "xerox-hbpl2-color", "km-lavaflow", "km-opl", "hp-clj2600"
    };
    sink_t s;
    printer_io_t io = {.write = sink_write, .note = sink_note, .ctx = &s};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        const printer_driver_t *d = printer_driver_find(ids[i]);
        if (!d) {
            printf("FAIL %s: not registered\n", ids[i]);
            failures++;
            continue;
        }
        hp_cp1025_test_psram(6u << 20, 4u << 20);
        gdi_jbig_test_psram(6u << 20, 4u << 20);
        memset(&s, 0, sizeof(s));
        void *job = d->job_begin(d, &io, 600, 0);
        if (!job || d->page_begin(job, 4960, 7016, 3) || d->job_end(job))
            fail(d, "colour 600 dpi refused on normal 8 MB PSRAM headroom");

        hp_cp1025_test_psram(256u * 1024u, 256u * 1024u);
        gdi_jbig_test_psram(256u * 1024u, 256u * 1024u);
        memset(&s, 0, sizeof(s));
        job = d->job_begin(d, &io, 600, 0);
        if (!job) {
            fail(d, "600 dpi job_begin failed");
            continue;
        }
        const size_t header = s.len;
        if (!d->page_begin(job, 4960, 7016, 3))
            fail(d, "colour 600 dpi accepted under starved PSRAM");
        else if (strcmp(s.note, "color-out-of-memory"))
            fail(d, "refused colour page did not report color-out-of-memory");
        else if (s.len != header)
            fail(d, "refused colour page wrote page data before aborting");
        if (d->job_end(job))
            fail(d, "refused colour job reported link failure");

        memset(&s, 0, sizeof(s));
        job = d->job_begin(d, &io, 600, 0);
        if (!job || d->page_begin(job, 4960, 7016, 1) || d->job_end(job))
            fail(d, "monochrome 600 dpi refused by colour PSRAM gate");
    }
    hp_cp1025_test_psram(0, 0);
    gdi_jbig_test_psram(0, 0);

    const printer_driver_t *cp = printer_driver_find("hp-cp1025-color");
    memset(&s, 0, sizeof(s));
    if (cp && cp->test_page(cp, &io, 600, NULL))
        fail(cp, "test_page streaming ZJT_JBIG_BID failed");
}

// PCL-XL page attributes: a one-sided page carries SimplexPageMode (0x34) and
// no duplex attribute, a two-sided page carries DuplexPageMode (0x35, 1 = long
// edge, 0 = short edge) plus the side it lands on (0x36: front, then back).
// The driver buffers a whole page before it flushes, so the stream is checked
// after the job has ended.
typedef struct {
    uint8_t *buf;
    size_t len, cap;
} big_sink_t;

static uint8_t pclxl_stream[1 << 20];

static int big_write(void *ctx, const uint8_t *data, size_t n)
{
    big_sink_t *s = ctx;
    if (s->len + n <= s->cap) {
        memcpy(s->buf + s->len, data, n);
        s->len += n;
    }
    return (int)n;
}

static int find_seq(const uint8_t *buf, size_t len, const uint8_t *seq, size_t n)
{
    for (size_t i = 0; i + n <= len; i++)
        if (!memcmp(buf + i, seq, n))
            return (int)i;
    return -1;
}

static void check_pclxl_duplex(void)
{
    const printer_driver_t *d = printer_driver_find("generic-pclxl");
    if (!d) {
        printf("FAIL generic-pclxl: not registered\n");
        failures++;
        return;
    }
    const uint8_t simplex[4] = {0xc0, 0x00, 0xf8, 0x34};
    const uint8_t duplex_long[4] = {0xc0, 0x01, 0xf8, 0x35};
    const uint8_t duplex_short[4] = {0xc0, 0x00, 0xf8, 0x35};
    const uint8_t front[4] = {0xc0, 0x00, 0xf8, 0x36};
    const uint8_t back[4] = {0xc0, 0x01, 0xf8, 0x36};
    const uint8_t row_tag[2] = {0xf8, 0x6d}; // ATTR_START_LINE: the first raster row
    big_sink_t s = {.buf = pclxl_stream, .cap = sizeof(pclxl_stream)};
    printer_io_t io = {.write = big_write, .ctx = &s};

    // One page, one side: SimplexPageMode and no duplex attribute at all.
    s.len = 0;
    io.sides = 0;
    void *job = d->job_begin(d, &io, 150, 0);
    if (!job) {
        fail(d, "one-sided job_begin failed");
        return;
    }
    if (d->page_begin(job, 1240, 1754, 1) || d->page_end(job) || d->job_end(job))
        fail(d, "one-sided page failed");
    int row = find_seq(s.buf, s.len, row_tag, sizeof(row_tag));
    size_t hdr = row < 0 ? s.len : (size_t)row;
    if (find_seq(s.buf, hdr, simplex, sizeof(simplex)) < 0)
        fail(d, "a one-sided page carries no SimplexPageMode (0x34)");
    if (find_seq(s.buf, hdr, duplex_long, sizeof(duplex_long)) >= 0 ||
        find_seq(s.buf, hdr, duplex_short, sizeof(duplex_short)) >= 0 ||
        find_seq(s.buf, hdr, front, sizeof(front)) >= 0 ||
        find_seq(s.buf, hdr, back, sizeof(back)) >= 0)
        fail(d, "a one-sided page header carried a duplex page attribute");

    // Two pages, long edge: DuplexPageMode 1, front side first, back side after.
    s.len = 0;
    io.sides = 1;
    job = d->job_begin(d, &io, 150, 0);
    if (!job) {
        fail(d, "two-sided job_begin failed");
        return;
    }
    if (d->page_begin(job, 1240, 1754, 1) || d->page_end(job))
        fail(d, "first two-sided page failed");
    if (d->page_begin(job, 1240, 1754, 1) || d->page_end(job) || d->job_end(job))
        fail(d, "second two-sided page failed");
    row = find_seq(s.buf, s.len, row_tag, sizeof(row_tag));
    hdr = row < 0 ? s.len : (size_t)row;
    if (find_seq(s.buf, hdr, duplex_long, sizeof(duplex_long)) < 0)
        fail(d, "a two-sided page carries no DuplexPageMode (0x35 = long edge)");
    if (find_seq(s.buf, hdr, simplex, sizeof(simplex)) >= 0)
        fail(d, "a two-sided page also carried SimplexPageMode");
    int front_at = find_seq(s.buf, s.len, front, sizeof(front));
    int back_at = find_seq(s.buf, s.len, back, sizeof(back));
    if (front_at < 0 || (size_t)front_at >= hdr)
        fail(d, "the first page of a two-sided job is not the front side");
    if (back_at < 0)
        fail(d, "the second page of a two-sided job is not the back side");
    else if (front_at >= 0 && back_at < front_at)
        fail(d, "the back side was sent before the front side");

    // Short edge binding: DuplexPageMode 0.
    s.len = 0;
    io.sides = 2;
    job = d->job_begin(d, &io, 150, 0);
    if (!job) {
        fail(d, "short-edge job_begin failed");
        return;
    }
    if (d->page_begin(job, 1240, 1754, 1) || d->page_end(job) || d->job_end(job))
        fail(d, "short-edge page failed");
    row = find_seq(s.buf, s.len, row_tag, sizeof(row_tag));
    hdr = row < 0 ? s.len : (size_t)row;
    if (find_seq(s.buf, hdr, duplex_short, sizeof(duplex_short)) < 0)
        fail(d, "a short-edge job did not send DuplexPageMode 0");
    if (find_seq(s.buf, hdr, duplex_long, sizeof(duplex_long)) >= 0)
        fail(d, "a short-edge job sent the long-edge binding");
}

typedef struct {
    big_sink_t tx;
    uint8_t rx[256];
    size_t off, len;
    int exchanges, mode;
} ipp_fixture_t;

static size_t ipp_put_attr(uint8_t *b, size_t n, uint8_t tag, const char *name, const char *val)
{
    size_t nl = strlen(name), vl = strlen(val);
    b[n++] = tag;
    b[n++] = (uint8_t)(nl >> 8);
    b[n++] = (uint8_t)nl;
    memcpy(b + n, name, nl);
    n += nl;
    b[n++] = (uint8_t)(vl >> 8);
    b[n++] = (uint8_t)vl;
    memcpy(b + n, val, vl);
    return n + vl;
}

static int ipp_reply(void *ctx, const char *what)
{
    ipp_fixture_t *f = ctx;
    const uint8_t ok[] = {2,0,0,0,0,0,0,1,3};
    memcpy(f->rx, ok, sizeof ok);
    f->len = sizeof ok;
    f->off = 0;
    if (++f->exchanges == 1) {
        size_t n = 8;
        f->rx[n++] = 4;
        if (f->mode == 6) {
            // HP LaserJet MFP M28-M31 / M30a: 300-dpi W8 monochrome URF + PWG.
            n = ipp_put_attr(f->rx, n, 0x49, "document-format-supported", "application/PCLm");
            n = ipp_put_attr(f->rx, n, 0x49, "", "image/urf");
            n = ipp_put_attr(f->rx, n, 0x49, "", "image/pwg-raster");
            n = ipp_put_attr(f->rx, n, 0x44, "urf-supported", "V1.4");
            n = ipp_put_attr(f->rx, n, 0x44, "", "W8");
            n = ipp_put_attr(f->rx, n, 0x44, "", "RS300");
            f->rx[n++] = 3;
            f->len = n;
        } else {
            const char *fmt = f->mode == 1 ? "image/urf" : f->mode == 2 ? "application/pdf" : "image/pwg-raster";
            n = ipp_put_attr(f->rx, n, 0x49, "document-format-supported", fmt);
            f->rx[n++] = 3;
            f->len = f->mode == 3 ? n-1 : n;
            if (f->mode == 4) f->rx[7] = 2;
        }
    } else if (f->mode == 5) {
        f->rx[2] = 5;
        f->rx[3] = 7;
    }
    return what && !strcmp(what,"IPP") ? 0 : -1;
}

static int ipp_read(void *ctx, uint8_t *buf, size_t cap, uint32_t ms)
{
    ipp_fixture_t *f = ctx;
    size_t n = f->len - f->off;
    if (n > 7) n = 7;
    if (n > cap) n = cap;
    memcpy(buf,f->rx+f->off,n);
    f->off += n;
    return (int)n;
}

// Decode a complete 360 dpi A4 printable area independently of the encoder.
// The gradient and coloured edges expose missed rows, channel swaps and clipping.
static uint8_t l1110_pattern(int x, int y, int channel)
{
    return (uint8_t)((x / 144 + 31 * y + 63 * channel) % 251);
}

static bool l1110_pixels(const uint8_t *buf, size_t len, int dpi, int bpp)
{
    int first = find_seq(buf, len, (const uint8_t *)"dsnd", 4);
    if (first < 6) return false;
    size_t pos = (size_t)first - 6;
    for (int y = 0; y < 4125; y++) {
        if (len - pos < 17) return false;
        const uint8_t *h = buf + pos;
        size_t size = h[15] * 256u + h[16];
        if (memcmp(h, "\x1b" "d", 2) || memcmp(h + 6, "dsnd", 4) ||
            h[2] + 256u * h[3] != size + 7 || h[4] || h[5] || h[10] || h[11] ||
            h[12] * 256 + h[13] != y || h[14] != 1 || size > len - pos - 17)
            return false;
        pos += 17;
        size_t end = pos + size;
        int x = 0;
        while (pos < end) {
            int ctrl = buf[pos++];
            int count = ctrl < 128 ? ctrl + 1 : 257 - ctrl;
            size_t bytes = ctrl < 128 ? 3u * count : 3u;
            if (ctrl == 128 || bytes > end - pos || x + count > 2892) return false;
            for (int i = 0; i < count; i++, x++) {
                const uint8_t *pixel = buf + pos + (ctrl < 128 ? 3 * i : 0);
                for (int c = 0; c < 3; c++) {
                    if (pixel[c] != l1110_pattern((x + 42) * dpi / 360, (y + 42) * dpi / 360,
                                                   bpp == 1 ? 0 : c))
                        return false;
                }
            }
            pos += bytes;
        }
        if (x != 2892) return false;
    }
    return len - pos >= 10 && !memcmp(buf + pos + 6, "endp", 4);
}

static void check_l1110_raster(int dpi, int bpp)
{
    const printer_driver_t *d = printer_driver_find("epson-l1110-escpr");
    big_sink_t s = {.buf = pclxl_stream, .cap = sizeof pclxl_stream};
    printer_io_t io = {.ctx = &s, .write = big_write};
    int w = dpi == 300 ? 2480 : 2976, h = dpi == 300 ? 3508 : 4209;
    uint8_t line[2976 * 3];
    void *job = d ? d->job_begin(d, &io, dpi, 0) : NULL;
    if (!job) {
        fail(d, "L1110 A4 job");
        return;
    }
    int rc = d->page_begin(job, w, h, bpp);
    for (int y = 0; y < h && !rc; y++) {
        for (int x = 0; x < w; x++)
            for (int c = 0; c < bpp; c++)
                line[bpp * x + c] = l1110_pattern(x, y, c);
        rc = d->page_line(job, y, line);
    }
    if (!rc) rc = d->page_end(job);
    if (d->job_end(job) || rc || !l1110_pixels(s.buf, s.len, dpi, bpp))
        fail(d, "L1110 A4 raster geometry or pixel values");
}

static void check_field_streams(void)
{
    const printer_driver_t *ipp = printer_driver_find("generic-ipp-usb");
    if (!ipp || !ipp->usb_ipp || !printer_g3030_ipp(0x04a9,0x1105,"MFG:Canon;MDL:G3030 series;CMD:IVEC;") ||
        printer_g3030_ipp(0x04a9,0x183a,"MFG:Canon;MDL:G3030 series;CMD:IVEC;") ||
        printer_g3030_ipp(0x04a9,0x1105,"MFG:Canon;MDL:G3010 series;CMD:IVEC;")) {
        fail(ipp,"G3030 IPP identity");
        return;
    }
    if (!printer_hp_m28_m31_ipp(0x03f0, 0xbf2a,
            "MFG:HP;CMD:PJL,PML,PWG_RASTER,URP;MDL:HP LaserJet MFP M28-M31;CLS:PRINTER;DES:HP LaserJet MFP M30a;CID:HPLJPCLMSMV1;",
            "HP LaserJet MFP M28-M31") ||
        !printer_hp_m28_m31_ipp(0x03f0, 0xbf2a,
            "MFG:Hewlett-Packard;MDL:HP LaserJet MFP M30a;CMD:PJL,PML,PWG_RASTER,URP;", NULL) ||
        !printer_hp_m28_m31_ipp(0x03f0, 0xbf2a,
            "MFG:HP;MDL:HP LaserJet Pro MFP M28w;CMD:PJL,URF,PCLM;", NULL) ||
        !printer_hp_m28_m31_ipp(0x03f0, 0xbf2a, "", "HP LaserJet MFP M30a") ||
        printer_hp_m28_m31_ipp(0x03f0, 0x222a,
            "MFG:HP;CMD:PJL,PML,PWG_RASTER,URP;MDL:HP LaserJet MFP M28-M31;", NULL) ||
        printer_hp_m28_m31_ipp(0x04a9, 0xbf2a,
            "MFG:HP;CMD:PJL,PML,PWG_RASTER,URP;MDL:HP LaserJet MFP M28-M31;", NULL) ||
        printer_hp_m28_m31_ipp(0x03f0, 0xbf2a,
            "MFG:Canon;CMD:PJL,PML,PWG_RASTER,URP;MDL:HP LaserJet MFP M28-M31;", NULL) ||
        printer_hp_m28_m31_ipp(0x03f0, 0xbf2a,
            "MFG:HP;CMD:PJL,PML,PWG_RASTER,URP;MDL:HP LaserJet 1020;", "HP LaserJet MFP M30a") ||
        printer_hp_m28_m31_ipp(0x03f0, 0xbf2a,
            "MFG:HP;CMD:PJL,PML,ACL;MDL:HP LaserJet MFP M28-M31;", "HP LaserJet MFP M30a") ||
        printer_hp_m28_m31_ipp(0x03f0, 0xbf2a, "", "")) {
        fail(ipp, "HP LaserJet MFP M28-M31 / M30a IPP identity");
        return;
    }
    for (int mode=0; mode<6; mode++) {
        ipp_fixture_t f = {.tx={.buf=pclxl_stream,.cap=sizeof pclxl_stream}, .mode=mode};
        printer_io_t io = {.ctx=&f,.write=big_write,.read=ipp_read,.sync=ipp_reply};
        int result = ipp->test_page(ipp,&io,300,NULL);
        const char *magic = mode == 1 ? "UNIRAST" : "RaS2";
        if ((result == 0) != (mode < 2) || f.exchanges != ((mode<2 || mode==5) ? 2 : 1) ||
            (mode<2 && find_seq(f.tx.buf,f.tx.len,(const uint8_t *)magic,strlen(magic)) < 0))
            fail(ipp,"IPP capability/print exchange");
    }
    {
        // 600-dpi RGB source page against M30a's RS300 + W8 capability reply:
        // generic-ipp-usb must downscale to 300 dpi (2480 x 16 -> 1240 x 8) and 8-bit W8.
        ipp_fixture_t f = {.tx={.buf=pclxl_stream,.cap=sizeof pclxl_stream}, .mode=6};
        printer_io_t io = {.ctx=&f,.write=big_write,.read=ipp_read,.sync=ipp_reply};
        uint8_t rgb_row[2480 * 3];
        memset(rgb_row, 64, sizeof rgb_row);
        void *job = ipp->job_begin(ipp, &io, 600, 0);
        int rc = job ? ipp->page_begin(job, 2480, 16, 3) : -1;
        for (int y = 0; y < 16 && !rc; y++)
            rc = ipp->page_line(job, y, rgb_row);
        if (!rc) rc = ipp->page_end(job);
        if (!job || rc || ipp->job_end(job) || f.exchanges != 2) {
            fail(ipp, "M30a 600->300 dpi RGB->W8 stream exchange");
        } else {
            int urf_at = find_seq(f.tx.buf, f.tx.len, (const uint8_t *)"UNIRAST\0\0\0\0\0", 12);
            const uint8_t *ph = urf_at >= 0 && (size_t)urf_at + 44 <= f.tx.len ? f.tx.buf + urf_at + 12 : NULL;
            if (!ph || ph[0] != 8 || ph[1] != 0 ||
                (ph[14] * 256 + ph[15]) != 1240 || (ph[18] * 256 + ph[19]) != 8 ||
                (ph[22] * 256 + ph[23]) != 300)
                fail(ipp, "M30a UNIRAST W8 300-dpi page header");
        }
    }
    static const struct { const char *id, *seq, *end; } cases[] = {
        {"aiyin-t300","BITMAP 0,288,148,32,0,","PRINT 1,1\r\n"},
        {"epson-l1110-escpr","setj","endj"},
        {"canon-ufrii-jbig600","\xcd\xca\x10","\xcd\xca\x10"}
    };
    for (size_t i=0;i<sizeof cases/sizeof cases[0];i++) {
        const printer_driver_t *d = printer_driver_find(cases[i].id);
        big_sink_t sink = {.buf=pclxl_stream,.cap=sizeof pclxl_stream};
        printer_io_t io = {.ctx=&sink,.write=big_write};
        if (!d || d->test_page(d,&io,300,NULL) || !sink.len || sink.len>=sink.cap) {
            fail(d,"field test page");
            continue;
        }
        const uint8_t epson[] = {'s','e','t','j',0,0,0x0b,0xa0,0,0,0x10,0x71,0,42,0,42,0,0,0x0b,0x4c,0,0,0x10,0x1d,0,0};
        if ((i==1 ? find_seq(sink.buf,sink.len,epson,sizeof epson) :
             find_seq(sink.buf,sink.len,(const uint8_t *)cases[i].seq,strlen(cases[i].seq))) < 0 ||
            find_seq(sink.buf,sink.len,(const uint8_t *)cases[i].end,strlen(cases[i].end)) < 0)
            fail(d,"field stream envelope");
        if (i==0 && (memcmp(sink.buf,"SIZE 100 mm, 150 mm",19) || printer_driver_has_dpi(d,203)))
            fail(d,"T300 media");
        if (i==2) {
            size_t at=0;
            int op=0, packets=0;
            while (at+20<=sink.len && !memcmp(sink.buf+at,"\xcd\xca\x10",3)) {
                op=sink.buf[at+4]*256+sink.buf[at+5];
                if (op==0x1a) packets++;
                at+=20+sink.buf[at+8]*256+sink.buf[at+9];
            }
            if (at!=sink.len || op!=0x13 || !packets) fail(d,"MF4700 CPCA packet boundaries");
        }
    }
}

static void check_field_matches(void)
{
    static const struct {
        uint16_t vid, pid;
        const char *id, *product, *driver;
    } cases[] = {
        {0x04a9, 0x2774, "MFG:Canon;MDL:MF4700 Series;CMD:LIPSLX,CPCA;", NULL, "canon-ufrii-jbig600"},
        {0x04a9, 0x2774, "MFG:Canon;MDL:MF4700 Series;CMD:CPCA;", NULL, NULL},
        {0x04a9, 0x2774, "MFG:Canon;MDL:MF4700 Series;CMD:LIPSLX,CPCA2;", NULL, NULL},
        {0x04a9, 0x1105, "MFG:Canon;MDL:G3030 series;CMD:IVEC;", NULL, NULL},
        {0x03f0, 0xbf2a, "MFG:HP;CMD:PJL,PML,PWG_RASTER,URP;MDL:HP LaserJet MFP M28-M31;CLS:PRINTER;DES:HP LaserJet MFP M30a;", "HP LaserJet MFP M28-M31", NULL},
        {0x353d, 0x121a, "MFG:AiYin ;MDL:T300;CMD:TSP;", NULL, "aiyin-t300"},
        {0x353d, 0x121a, "MFG:AiYin;MDL:T200;CMD:TSP;", NULL, NULL},
        {0x353d, 0x121a, "MFG:Other;MDL:T300;CMD:TSP;", NULL, NULL},
        {0x353d, 0x121b, "MFG:AiYin;MDL:T300;CMD:TSP;", NULL, NULL},
        {0x04b8, 0x00a8, "MFG:EPSON;MDL:L1110 Series;CMD:ESCPL2,BDC,D4,D4PX,ESCPR1,END4;", NULL, "epson-l1110-escpr"},
        {0x04b8, 0x00a8, "MFG:EPSON;MDL:L1110 Series;CMD:ESCPR10;", NULL, NULL},
        {0x04f9, 0x02fc, "MFG:Brother;MDL:DCP-J100;CMD:HBP,BRPJL;", NULL, NULL},
        {0x04f9, 0x02fc, "CMD:HBP,BRPJL;", NULL, NULL},
        {0x04f9, 0, "CMD:HBP;", "Brother MFC-J200", NULL},
        {0, 0, "MFG:Brother;MDL:DCP-J100;CMD:HBP;", NULL, NULL},
        {0x04f9, 0x006d, "MFG:Brother;MDL:HL-2260D;CMD:PJL,HBP;", NULL, "brother-hbp2260"},
        {0x04f9, 0x0368, "MFG:Brother;MDL:DCP-7080;CMD:PJL,HBP;", NULL, "brother-hbp2260"},
        {0x04f9, 0x0271, "MFG:Brother;MDL:MFC-7470D;CMD:PJL,PCL,PCLXL;", NULL, "brother-mfc7470d"},
        {0x04f9, 0x024d, "MFG:Brother;MDL:MFC-7360;CMD:PJL,HBP;", NULL, "brother-mfc7360"},
        {0x04b8, 0x0038, "MFG:EPSON;MDL:L300 Series;CMD:ESCPL2,BDC,D4,D4PX;", NULL, "epson-escp2"},
        {0x04b8, 0x007b, "MFG:EPSON;MDL:L310 Series;CMD:ESCPL2,BDC,D4,D4PX,END4;", NULL, "epson-escp2"},
        {0x17ef, 0x561c, "MFG:Lenovo;MDL:M7605D;CMD:PJL,HBP;", NULL, NULL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const printer_driver_t *d = printer_driver_match_usb(cases[i].vid, cases[i].pid, cases[i].id, cases[i].product);
        if (cases[i].driver ? (!d || strcmp(d->id, cases[i].driver)) : d != NULL)
            fail(d, cases[i].id);
    }
}

static void check_reference_matches(void)
{
    const printer_driver_t *pcl5 = printer_driver_find("generic-pcl5e");
    const printer_driver_t *pclxl = printer_driver_find("generic-pclxl");
    const printer_driver_t *ps = printer_driver_find("generic-ps");
    if (!pcl5 || pcl5->npapers < 3 || strcmp(pcl5->papers[2].pwg, "iso_a3_297x420mm"))
        fail(pcl5, "PCL5e A3 paper is not advertised");
    if (!pclxl || pclxl->npapers < 3 || strcmp(pclxl->papers[2].pwg, "iso_a3_297x420mm"))
        fail(pclxl, "PCL-XL A3 paper is not advertised");
    if (!ps || ps->npapers < 3 || strcmp(ps->papers[2].pwg, "iso_a3_297x420mm"))
        fail(ps, "PostScript A3 paper is not advertised");

    const printer_driver_t *d = printer_driver_match_usb(0x03f0, 0x6417, "", "HP LaserJet 5200");
    if (d != pclxl)
        fail(pclxl, "HP LaserJet 5200 did not select PCL-XL");
    d = printer_driver_match_usb(0x04b8, 0x0081, "", "EPSON L805 Series");
    if (!d || strcmp(d->id, "epson-escpr"))
        fail(d, "Epson L805 did not select ESC/P-R");
    d = printer_driver_match_usb(0x04e8, 0x9991,
        "MFG:Samsung;CMD:SPLC,FWV;MDL:CLP-310;", "CLP-310");
    if (d)
        fail(d, "SPLC/SPL-C must not select the legacy color QPDL encoder without IPP capabilities");
}


typedef struct { size_t sent; bool fail, stop; } remote_test_t;
static bool rp_stop(void *ctx) { return ((remote_test_t *)ctx)->stop; }
static int rp_write(void *ctx, const uint8_t *p, size_t n)
{
    remote_test_t *s = ctx;
    if (s->fail || !p) return -1;
    s->sent += n;
    return (int)n;
}

static void check_remote_print(void)
{
    uint8_t row[RP_WIDTH], *bits = calloc(3, RP_PAGE);
    if (!bits) { fail(NULL, "remote allocation"); return; }
    memset(bits + 310 * 600, 255, 310 * 24);
    const char *ids[] = {"brother-mfc7470d", "brother-mfc7360"};
    if (rp_valid_size(0) || rp_valid_size(RP_PAGE-1) || rp_valid_size(4*RP_PAGE) ||
        rp_supported(printer_driver_find("generic-ps"))) fail(NULL, "remote input guards");
    for (int i=0; i<2; i++) {
        const printer_driver_t *d = printer_driver_find(ids[i]);
        remote_test_t s = {0};
        printer_io_t io = {.ctx=&s,.write=rp_write};
        if (rp_render(d,&io,bits,3*RP_PAGE,row,rp_stop) || s.sent < 100)
            fail(d,"remote three-page output");
        s.stop = true;
        s.sent = 0;
        if (!rp_render(d,&io,bits,RP_PAGE,row,rp_stop) || s.sent) fail(d,"remote cancel");
        s.stop = false;
        s.fail = true;
        if (!rp_render(d,&io,bits,RP_PAGE,row,rp_stop)) fail(d,"remote USB write failure");
    }
    free(bits);
    // 600 dpi OPR1 PackBits stream check on 600-dpi local drivers.
    uint8_t *row600 = malloc(RP600_WIDTH);
    size_t blank_runs = ((size_t)RP600_ROW_BYTES * RP600_HEIGHT + 127) / 128;
    uint8_t *opr = malloc(RP600_HDR_BYTES + blank_runs * 2);
    if (!row600 || !opr) { free(row600); free(opr); fail(NULL, "remote 600 allocation"); return; }
    memcpy(opr, "OPR1", 4);
    opr[4] = RP600_WIDTH & 255; opr[5] = (RP600_WIDTH >> 8) & 255; opr[6] = 0; opr[7] = 0;
    opr[8] = RP600_HEIGHT & 255; opr[9] = (RP600_HEIGHT >> 8) & 255; opr[10] = 0; opr[11] = 0;
    opr[12] = 600 & 255; opr[13] = (600 >> 8) & 255; opr[14] = 1; opr[15] = 0;
    size_t pos = RP600_HDR_BYTES, rem = (size_t)RP600_ROW_BYTES * RP600_HEIGHT;
    while (rem > 0) {
        size_t r = rem > 128 ? 128 : rem;
        opr[pos++] = (uint8_t)(257 - r);
        opr[pos++] = 0;
        rem -= r;
    }
    for (int i = 0; i < 2; i++) {
        const printer_driver_t *d = printer_driver_find(ids[i]);
        remote_test_t s = {0};
        printer_io_t io = {.ctx = &s, .write = rp_write};
        if (!rp_has_600(d) || rp_render_mono600(d, &io, opr, pos, row600, rp_stop) || s.sent < 100)
            fail(d, "remote 600 dpi PackBits output");
    }
    free(opr);
    free(row600);
}

int main(void)
{
    check_remote_print();
    int n = 0;
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        n++;
        if (!d->id || !*d->id)
            fail(d, "no id");
        if (!d->make_model || !*d->make_model)
            fail(d, "no make_model");
        if (d->nresolutions < 1 || d->nresolutions > PRINTER_MAX_RESOLUTIONS)
            fail(d, "nresolutions out of range");
        for (int k = 1; k < d->nresolutions && k < PRINTER_MAX_RESOLUTIONS; k++)
            if (d->resolutions[k] <= d->resolutions[k - 1])
                fail(d, "resolutions not strictly ascending");
        if (d->npapers < 1 || !d->papers)
            fail(d, "no papers");
        else if (!d->papers[0].name || !d->papers[0].pwg)
            fail(d, "default paper has no name/pwg");
        if (!d->job_begin || !d->page_begin || !d->page_line || !d->page_end || !d->job_end)
            fail(d, "missing job callback");
        if (d->duplex != DUPLEX_NONE && d->duplex != DUPLEX_NORMAL && d->duplex != DUPLEX_ROTATED)
            fail(d, "duplex out of range");
        if (d->margin_left < 0 || d->margin_right < 0 || d->margin_top < 0 || d->margin_bottom < 0)
            fail(d, "negative margin");
        if (d->id && printer_driver_find(d->id) != d)
            fail(d, "printer_driver_find does not return this driver");
        for (int j = 0; j < i; j++)
            if (printer_drivers[j]->id && d->id && !strcmp(printer_drivers[j]->id, d->id))
                fail(d, "duplicate id");
        if (d->nresolutions > 0 && d->npapers > 0 && !printer_driver_has_dpi(d, d->resolutions[d->nresolutions - 1]))
            fail(d, "default dpi not in resolutions");

        char device_id[256], urf[160];
        device_id_of(d, device_id, sizeof(device_id));
        printer_driver_urf(d, printer_driver_duplex(d, device_id), urf, sizeof(urf));
        if (!strstr(urf, "V1.4") || !strstr(urf, "RS"))
            fail(d, "URF string");
    }

    // A bench-reference encoder reproduces a bench emulator, not the vendor
    // format: no automatic path may return one, not even for its own VID:PID
    // or its own IEEE-1284 identity.
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        if (!is_reference_encoder(d))
            continue;
        char device_id[256];
        device_id_of(d, device_id, sizeof(device_id));
        if (printer_driver_match_usb(d->usb_vid, d->usb_pid, device_id, d->usb_mdl) == d)
            fail(d, "auto-selected by VID:PID + device-id");
        if (printer_driver_match_usb(0, 0, device_id, NULL) == d)
            fail(d, "auto-selected by device-id alone");
        if (printer_driver_match_usb(d->usb_vid, d->usb_pid, NULL, d->usb_mdl) == d)
            fail(d, "auto-selected by VID:PID + product string");
    }

    // The match kind of an exact VID:PID hit is reported as such.
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        if (!d->usb_vid || !d->usb_pid || is_reference_encoder(d))
            continue;
        if (strcmp(printer_driver_match_kind(d, d->usb_vid, d->usb_pid, NULL, NULL), "usb-id"))
            fail(d, "match_kind is not usb-id for its own VID:PID");
        break;
    }

    check_oki_hiperc();
    check_jbig_color_psram();
    check_pclxl_duplex();
    check_field_matches();
    check_field_streams();
    check_l1110_raster(300, 3);
    check_l1110_raster(300, 1);
    check_l1110_raster(360, 3);
    check_reference_matches();

    printf("%d drivers, %d failures\n", n, failures);
    return failures ? 1 : 0;
}
