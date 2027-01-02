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

// Epson ESC/P-R 1.8.10, L1110 A4: REMOTE1 exit, mode switch and first command.
// Keep the wire bytes independent of the encoder's C string escaping.
static bool l1110_header(const uint8_t *buf, size_t len)
{
    static const uint8_t expected[] = {
        0x1b, 0, 0, 0, 0x1b, 0x28, 0x52, 6, 0, 0, 0x45, 0x53, 0x43, 0x50, 0x52,
        0x1b, 'q', 9, 0, 0, 0, 's', 'e', 't', 'q'
    };
    return find_seq(buf, len, expected, sizeof expected) >= 0;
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
    if (!l1110_header(s.buf, s.len))
        fail(d, "L1110 invalid ESC/P-R mode switch before setq");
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
static bool never_stop(void *ctx) { (void)ctx; return false; }
static int rp_write(void *ctx, const uint8_t *p, size_t n)
{
    remote_test_t *s = ctx;
    if (s->fail || !p) return -1;
    s->sent += n;
    return (int)n;
}

// Compact FIPS 180-4 SHA-256 for host-side sha256-32k-v1 block-chain tests.
typedef struct {
    uint32_t s[8];
    uint64_t bits;
    uint8_t buf[64];
    size_t len;
} tsha256_t;

static inline uint32_t tsha_rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void tsha_block(tsha256_t *c, const uint8_t b[64])
{
    static const uint32_t k[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u,
    };
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)b[i*4] << 24) | ((uint32_t)b[i*4+1] << 16) |
               ((uint32_t)b[i*4+2] << 8) | b[i*4+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = tsha_rotr(w[i-15], 7) ^ tsha_rotr(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = tsha_rotr(w[i-2], 17) ^ tsha_rotr(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=c->s[0], bb=c->s[1], cc=c->s[2], d=c->s[3], e=c->s[4], f=c->s[5], g=c->s[6], h=c->s[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = tsha_rotr(e, 6) ^ tsha_rotr(e, 11) ^ tsha_rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = tsha_rotr(a, 2) ^ tsha_rotr(a, 13) ^ tsha_rotr(a, 22);
        uint32_t maj = (a & bb) ^ (a & cc) ^ (bb & cc);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1; d = cc; cc = bb; bb = a; a = t1 + t2;
    }
    c->s[0]+=a; c->s[1]+=bb; c->s[2]+=cc; c->s[3]+=d;
    c->s[4]+=e; c->s[5]+=f; c->s[6]+=g; c->s[7]+=h;
}

static void tsha_init(tsha256_t *c)
{
    static const uint32_t iv[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u,
    };
    memcpy(c->s, iv, sizeof iv);
    c->bits = 0;
    c->len = 0;
}

static void tsha_update(tsha256_t *c, const uint8_t *p, size_t n)
{
    c->bits += (uint64_t)n * 8u;
    while (n > 0) {
        if (!c->len && n >= 64) { tsha_block(c, p); p += 64; n -= 64; continue; }
        size_t take = 64 - c->len;
        if (take > n) take = n;
        memcpy(c->buf + c->len, p, take);
        c->len += take; p += take; n -= take;
        if (c->len == 64) { tsha_block(c, c->buf); c->len = 0; }
    }
}

static void tsha_final(tsha256_t *c, uint8_t out[32])
{
    uint64_t bits = c->bits;
    uint8_t pad = 0x80;
    tsha_update(c, &pad, 1);
    uint8_t z = 0;
    while (c->len != 56) tsha_update(c, &z, 1);
    uint8_t be[8];
    for (int i = 0; i < 8; i++) be[i] = (uint8_t)(bits >> (56 - i * 8));
    tsha_update(c, be, 8);
    for (int i = 0; i < 8; i++) {
        out[i*4]   = (uint8_t)(c->s[i] >> 24);
        out[i*4+1] = (uint8_t)(c->s[i] >> 16);
        out[i*4+2] = (uint8_t)(c->s[i] >> 8);
        out[i*4+3] = (uint8_t)(c->s[i]);
    }
}

static bool tsha_oneshot(const void *data, size_t len, uint8_t out[32])
{
    tsha256_t c;
    tsha_init(&c);
    tsha_update(&c, (const uint8_t *)data, len);
    tsha_final(&c, out);
    return true;
}

typedef struct {
    const uint8_t *wire;
    size_t wire_len, pos;
    tsha256_t total;
} tblock_src_t;

static int tblock_read_wire(void *ctx, uint8_t *dst, size_t len)
{
    tblock_src_t *s = ctx;
    size_t rem = s->wire_len - s->pos;
    if (!rem) return 0;
    if (len > rem) len = rem;
    memcpy(dst, s->wire + s->pos, len);
    s->pos += len;
    return (int)len;
}
static bool tblock_complete(void *ctx) { tblock_src_t *s = ctx; return s->pos == s->wire_len; }
static bool tblock_total_update(void *ctx, const uint8_t *data, size_t len)
{
    tsha_update(&((tblock_src_t *)ctx)->total, data, len);
    return true;
}
static bool tblock_total_finish(void *ctx, uint8_t out[32])
{
    tsha_final(&((tblock_src_t *)ctx)->total, out);
    return true;
}

static void check_remote_blocks(void)
{
    // Build a >70 KiB (3-block) 24-bit sRGB URF stream using literal pixel packets.
    const int w = 600, h = 60, dpi = 300;
    size_t cap = 128u * 1024u;
    uint8_t *plain = malloc(cap);
    uint8_t *spool = malloc(RP_BLOCK_WIRE_MAX);
    if (!plain || !spool) { free(plain); free(spool); fail(NULL, "block test alloc"); return; }
    size_t len = 0;
    memcpy(plain, "UNIRAST\0\0\0\0\1", 12); len = 12;
    uint8_t ph[32] = {0};
    ph[0] = 24; ph[1] = 1; ph[3] = 4;
    ph[14] = (w >> 8) & 255; ph[15] = w & 255;
    ph[18] = (h >> 8) & 255; ph[19] = h & 255;
    ph[22] = (dpi >> 8) & 255; ph[23] = dpi & 255;
    memcpy(plain + len, ph, 32); len += 32;
    for (int y = 0; y < h; y++) {
        plain[len++] = 0; // rep = 0 (1 line)
        int x = 0;
        while (x < w) {
            int cnt = w - x;
            if (cnt > 128) cnt = 128;
            plain[len++] = (uint8_t)(257 - cnt); // literal packet
            for (int k = 0; k < cnt; k++) {
                plain[len++] = (uint8_t)((x + k) & 255);
                plain[len++] = (uint8_t)((y * 4) & 255);
                plain[len++] = (uint8_t)(255 - ((x + k) & 255));
            }
            x += cnt;
        }
    }
    if (len <= 2u * RP_BLOCK_DATA_MAX) {
        free(plain); free(spool); fail(NULL, "block test payload < 3 blocks"); return;
    }

    // Build reverse-chained sha256-32k-v1 wire buffer.
    size_t nblocks = (len + RP_BLOCK_DATA_MAX - 1u) / RP_BLOCK_DATA_MAX;
    size_t wire_len = rp_framed_wire_size(len);
    uint8_t *wire = malloc(wire_len);
    if (!wire) { free(plain); free(spool); fail(NULL, "block wire alloc"); return; }
    uint8_t link[32] = {0}, root[32], total_hash[32];
    tsha_oneshot(plain, len, total_hash);
    for (size_t i = nblocks; i-- > 0; ) {
        size_t off = i * RP_BLOCK_DATA_MAX;
        size_t cnt = len - off > RP_BLOCK_DATA_MAX ? RP_BLOCK_DATA_MAX : len - off;
        uint8_t *blk = wire + i * (RP_BLOCK_DATA_MAX + 32u);
        memcpy(blk, link, 32);
        memcpy(blk + 32, plain + off, cnt);
        tsha_oneshot(blk, cnt + 32u, link);
    }
    memcpy(root, link, 32);

    const printer_driver_t *d = printer_driver_find("canon-mg2500");
    // 1. Valid 3-block chain succeeds.
    {
        tblock_src_t src = {.wire = wire, .wire_len = wire_len};
        tsha_init(&src.total);
        rp_block_reader_t br = {
            .ctx = &src, .read_wire = tblock_read_wire, .is_complete = tblock_complete,
            .sha256 = tsha_oneshot, .total_update = tblock_total_update,
            .total_finish = tblock_total_finish,
        };
        remote_test_t s = {0};
        printer_io_t io = {.ctx = &s, .write = rp_write};
        if (!rp_block_init(&br, spool, len, root, total_hash) ||
            !rp_raster_magic_ok("color", spool + 32, br.cur_len) ||
            rp_render_raster(d, &io, rp_block_read, &br, true, rp_stop) || s.sent < 100)
            fail(d, "valid 3-block sha256-32k-v1 color URF");
    }
    // 2. Tampered Block 0 root hash fails rp_block_init.
    {
        uint8_t bad_root[32]; memcpy(bad_root, root, 32); bad_root[0] ^= 1;
        tblock_src_t src = {.wire = wire, .wire_len = wire_len};
        tsha_init(&src.total);
        rp_block_reader_t br = {
            .ctx = &src, .read_wire = tblock_read_wire, .is_complete = tblock_complete,
            .sha256 = tsha_oneshot, .total_update = tblock_total_update,
            .total_finish = tblock_total_finish,
        };
        if (rp_block_init(&br, spool, len, bad_root, total_hash))
            fail(d, "tampered block 0 root must fail rp_block_init");
    }
    // 3. Tampered Block 1 payload fails rp_render_raster.
    {
        wire[(RP_BLOCK_DATA_MAX + 32u) + 40] ^= 0x55;
        tblock_src_t src = {.wire = wire, .wire_len = wire_len};
        tsha_init(&src.total);
        rp_block_reader_t br = {
            .ctx = &src, .read_wire = tblock_read_wire, .is_complete = tblock_complete,
            .sha256 = tsha_oneshot, .total_update = tblock_total_update,
            .total_finish = tblock_total_finish,
        };
        remote_test_t s = {0};
        printer_io_t io = {.ctx = &s, .write = rp_write};
        if (!rp_block_init(&br, spool, len, root, total_hash) ||
            !rp_render_raster(d, &io, rp_block_read, &br, true, rp_stop))
            fail(d, "tampered block 1 must fail rp_render_raster");
        wire[(RP_BLOCK_DATA_MAX + 32u) + 40] ^= 0x55;
    }
    // 4. Wrong cumulative total SHA-256 fails rp_render_raster.
    {
        uint8_t bad_total[32]; memcpy(bad_total, total_hash, 32); bad_total[31] ^= 1;
        tblock_src_t src = {.wire = wire, .wire_len = wire_len};
        tsha_init(&src.total);
        rp_block_reader_t br = {
            .ctx = &src, .read_wire = tblock_read_wire, .is_complete = tblock_complete,
            .sha256 = tsha_oneshot, .total_update = tblock_total_update,
            .total_finish = tblock_total_finish,
        };
        remote_test_t s = {0};
        printer_io_t io = {.ctx = &s, .write = rp_write};
        if (!rp_block_init(&br, spool, len, root, bad_total) ||
            !rp_render_raster(d, &io, rp_block_read, &br, true, rp_stop))
            fail(d, "wrong cumulative total sha256 must fail");
    }
    // 5. Non-zero tail link in last block (re-chained to a valid root) must fail.
    {
        uint8_t link2[32] = {0};
        link2[0] = 0x42; // non-zero tail link
        uint8_t *wire2 = malloc(wire_len);
        if (wire2) {
            for (size_t i = nblocks; i-- > 0; ) {
                size_t off = i * RP_BLOCK_DATA_MAX;
                size_t cnt = len - off > RP_BLOCK_DATA_MAX ? RP_BLOCK_DATA_MAX : len - off;
                uint8_t *blk = wire2 + i * (RP_BLOCK_DATA_MAX + 32u);
                memcpy(blk, link2, 32);
                memcpy(blk + 32, plain + off, cnt);
                tsha_oneshot(blk, cnt + 32u, link2);
            }
            tblock_src_t src = {.wire = wire2, .wire_len = wire_len};
            tsha_init(&src.total);
            rp_block_reader_t br = {
                .ctx = &src, .read_wire = tblock_read_wire, .is_complete = tblock_complete,
                .sha256 = tsha_oneshot, .total_update = tblock_total_update,
                .total_finish = tblock_total_finish,
            };
            remote_test_t s = {0};
            printer_io_t io = {.ctx = &s, .write = rp_write};
            if (!rp_block_init(&br, spool, len, link2, total_hash) ||
                !rp_render_raster(d, &io, rp_block_read, &br, true, rp_stop))
                fail(d, "non-zero tail link must fail");
            free(wire2);
        }
    }
    free(wire);
    free(plain);
    free(spool);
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

    // Expanded driver support & color capability checks.
    static const char *color_ids[] = {
        "canon-mg2500", "canon-g3010-ivec", "epson-l1110-escpr", "hp-deskjet1110",
        "hp-cp1025-color", "hp-deskjet-2700", "generic-ipp-pwg", "generic-ipp-usb", "oki-hiperc",
    };
    for (size_t i = 0; i < sizeof color_ids / sizeof color_ids[0]; i++) {
        const printer_driver_t *d = printer_driver_find(color_ids[i]);
        if (!d || !rp_supported(d) || !rp_color_supported(d))
            fail(d, "expected remote color support");
    }
    static const char *mono_ids[] = {"brother-mfc7470d", "brother-mfc7360", "hp-m15w"};
    for (size_t i = 0; i < sizeof mono_ids / sizeof mono_ids[0]; i++) {
        const printer_driver_t *d = printer_driver_find(mono_ids[i]);
        if (!d || !rp_supported(d) || rp_color_supported(d))
            fail(d, "expected remote mono-only support");
    }
    static const char *excluded_ids[] = {
        "generic-ps", "thermal-tspl", "aiyin-t300", "epson-lq630k",
        "canon-capt-lbp3000", "samsung-m2070-ref", "generic-urf-ippusb",
    };
    for (size_t i = 0; i < sizeof excluded_ids / sizeof excluded_ids[0]; i++) {
        const printer_driver_t *d = printer_driver_find(excluded_ids[i]);
        if (!d || rp_supported(d))
            fail(d, "driver must not be remote-supported");
    }
    {
        const printer_driver_t *oki = printer_driver_find("oki-hiperc");
        char urf_caps[160];
        rp_urf_caps(oki, urf_caps, sizeof urf_caps);
        if (!strstr(urf_caps, "SRGB24") || !strstr(urf_caps, "RS300") || strstr(urf_caps, "600"))
            fail(oki, "oki-hiperc remote URF caps must cap at RS300");
    }

    // 300-dpi 1-bit rp_render 2x upscale onto 600-dpi-only driver (canon-g3010-ivec).
    {
        const printer_driver_t *g3010 = printer_driver_find("canon-g3010-ivec");
        uint8_t *mono1 = calloc(1, RP_PAGE), row1[RP_WIDTH];
        if (!mono1) { fail(g3010, "alloc mono1"); return; }
        memset(mono1 + 310 * 100, 0xaa, 310 * 16);
        remote_test_t s = {0};
        printer_io_t io = {.ctx = &s, .write = rp_write};
        if (rp_render(g3010, &io, mono1, RP_PAGE, row1, rp_stop) || s.sent < 100)
            fail(g3010, "300->600 dpi upscale in rp_render");
        free(mono1);
    }

    // Build a compact 2-page 300-dpi 24-bit sRGB URF stream.
    uint8_t urf2[4096];
    size_t urf2_len = 0;
    memcpy(urf2, "UNIRAST\0\0\0\0\2", 12);
    urf2_len = 12;
    for (int pg = 0; pg < 2; pg++) {
        uint8_t ph[32] = {0};
        ph[0] = 24; ph[1] = 1; ph[3] = 4;
        ph[14] = (2480 >> 8) & 255; ph[15] = 2480 & 255;
        ph[18] = (3508 >> 8) & 255; ph[19] = 3508 & 255;
        ph[22] = (300 >> 8) & 255;  ph[23] = 300 & 255;
        memcpy(urf2 + urf2_len, ph, 32); urf2_len += 32;
        // Start below the unprintable top margin so the test exercises dsnd.
        urf2[urf2_len++] = 63; urf2[urf2_len++] = 128;
        // 32 colored stripe lines (rep=31): 128 pixels of (0xe0,0x30,0x20), rest white.
        urf2[urf2_len++] = 31;
        urf2[urf2_len++] = 127;
        urf2[urf2_len++] = pg ? 0x20 : 0xe0;
        urf2[urf2_len++] = 0x30;
        urf2[urf2_len++] = pg ? 0xe0 : 0x20;
        urf2[urf2_len++] = 128;
        int rem_y = 3508 - 64 - 32;
        while (rem_y > 0) {
            int run = rem_y > 256 ? 256 : rem_y;
            urf2[urf2_len++] = (uint8_t)(run - 1);
            urf2[urf2_len++] = 128;
            rem_y -= run;
        }
    }

    // Build a 1-page 300-dpi 24-bit sRGB PWG Raster stream.
    uint8_t pwg1[2048];
    memset(pwg1, 0, sizeof pwg1);
    memcpy(pwg1, "RaS2PwgRaster", 13);
    size_t pwg1_len = 4 + 1796;
    uint8_t *pwh = pwg1 + 4;
    pwh[278] = (300 >> 8) & 255; pwh[279] = 300 & 255;
    pwh[282] = (300 >> 8) & 255; pwh[283] = 300 & 255;
    pwh[374] = (2480 >> 8) & 255; pwh[375] = 2480 & 255;
    pwh[378] = (3508 >> 8) & 255; pwh[379] = 3508 & 255;
    pwh[387] = 8; pwh[391] = 24;
    uint32_t bpl = 2480u * 3u;
    pwh[394] = (uint8_t)(bpl >> 8); pwh[395] = (uint8_t)(bpl & 255);
    pwh[403] = 19; pwh[423] = 3;
    pwg1[pwg1_len++] = 63; pwg1[pwg1_len++] = 128;
    pwg1[pwg1_len++] = 15;
    pwg1[pwg1_len++] = 63; pwg1[pwg1_len++] = 0x10; pwg1[pwg1_len++] = 0x90; pwg1[pwg1_len++] = 0xd0;
    pwg1[pwg1_len++] = 128;
    for (int rem_y = 3508 - 64 - 16; rem_y > 0; ) {
        int run = rem_y > 256 ? 256 : rem_y;
        pwg1[pwg1_len++] = (uint8_t)(run - 1);
        pwg1[pwg1_len++] = 128;
        rem_y -= run;
    }

    static const char *raster_color_ids[] = {"canon-mg2500", "epson-l1110-escpr"};
    for (size_t i = 0; i < sizeof raster_color_ids / sizeof raster_color_ids[0]; i++) {
        const printer_driver_t *d = printer_driver_find(raster_color_ids[i]);
        big_sink_t s = {.buf = pclxl_stream, .cap = sizeof pclxl_stream};
        printer_io_t io = {.ctx = &s, .write = big_write};
        for (int pwg = 0; pwg <= 1; pwg++) {
            s.len = 0;
            if (rp_render_raster_mem(d, &io, pwg ? pwg1 : urf2, pwg ? pwg1_len : urf2_len,
                                     pwg ? "pwg" : "color", never_stop) || s.len < 100)
                fail(d, pwg ? "remote color PWG output" : "remote 2-page color URF output");
            if (!strcmp(d->id, "epson-l1110-escpr") &&
                (!l1110_header(s.buf, s.len) || find_seq(s.buf, s.len, (const uint8_t *)"dsnd", 4) < 0))
                fail(d, pwg ? "L1110 PWG mode switch or data" : "L1110 URF mode switch or data");
        }
    }

    // hp-deskjet1110 advertises {600} dpi only: rejects 300-dpi URF, renders 600-dpi color URF/PWG.
    {
        const printer_driver_t *dj = printer_driver_find("hp-deskjet1110");
        remote_test_t s = {0};
        printer_io_t io = {.ctx = &s, .write = rp_write};
        if (!rp_render_raster_mem(dj, &io, urf2, urf2_len, "color", rp_stop) || s.sent)
            fail(dj, "600-dpi-only driver must reject 300-dpi URF");
        uint8_t urf600[512];
        size_t u6_len = 0;
        memcpy(urf600, "UNIRAST\0\0\0\0\1", 12); u6_len = 12;
        uint8_t ph6[32] = {0};
        ph6[0] = 24; ph6[1] = 1; ph6[3] = 4;
        ph6[14] = (4960 >> 8) & 255; ph6[15] = 4960 & 255;
        ph6[18] = (7016 >> 8) & 255; ph6[19] = 7016 & 255;
        ph6[22] = (600 >> 8) & 255;  ph6[23] = 600 & 255;
        memcpy(urf600 + u6_len, ph6, 32); u6_len += 32;
        urf600[u6_len++] = 15;
        urf600[u6_len++] = 63; urf600[u6_len++] = 0xd0; urf600[u6_len++] = 0x20; urf600[u6_len++] = 0x40;
        urf600[u6_len++] = 128;
        for (int rem_y = 7016 - 16; rem_y > 0; ) {
            int run = rem_y > 256 ? 256 : rem_y;
            urf600[u6_len++] = (uint8_t)(run - 1);
            urf600[u6_len++] = 128;
            rem_y -= run;
        }
        s.sent = 0;
        if (rp_render_raster_mem(dj, &io, urf600, u6_len, "color", rp_stop) || s.sent < 100)
            fail(dj, "remote 600-dpi color URF output");
    }

    // 24-bit sRGB URF on monochrome driver: auto-grayscale on "urf", rejected on "color".
    {
        const printer_driver_t *mono = printer_driver_find("brother-mfc7470d");
        remote_test_t s = {0};
        printer_io_t io = {.ctx = &s, .write = rp_write};
        if (rp_render_raster_mem(mono, &io, urf2, urf2_len, "urf", rp_stop) || s.sent < 100)
            fail(mono, "remote 24-bit URF auto-grayscale");
        s.sent = 0;
        if (!rp_render_raster_mem(mono, &io, urf2, urf2_len, "color", rp_stop) || s.sent)
            fail(mono, "mono driver must reject color-required job");
    }

    // Multi-block (>70 KiB, 3-block) sha256-32k-v1 streaming verification.
    check_remote_blocks();

    // Defensive NULL guard on printer_driver_has_dpi.
    if (printer_driver_has_dpi(NULL, 300) || printer_driver_has_dpi(NULL, 600))
        fail(NULL, "printer_driver_has_dpi(NULL) must return false");

    // HP DeskJet 1110/1200 Mode10 sentinel edge case:
    // rightmost white (#FFFFFF -> 0x00FFFFFE) over pure blue (#0000FF -> 0x000000FE)
    // and horizontally adjacent pure blue -> white must never read/write OOB.
    {
        const printer_driver_t *dj = printer_driver_find("hp-deskjet1110");
        const int w = 4960, h = 4;
        uint8_t *r0 = malloc((size_t)w * 3u), *r1 = malloc((size_t)w * 3u);
        if (dj && r0 && r1) {
            memset(r0, 0xff, (size_t)w * 3u);
            memset(r1, 0xff, (size_t)w * 3u);
            // Printable region ends at x = HP1110_LEFT (70) + 4822 - 1 = 4891.
            const int last_x = 70 + 4822 - 1;
            r0[last_x * 3 + 0] = 0x00; r0[last_x * 3 + 1] = 0x00; r0[last_x * 3 + 2] = 0xff;
            r1[(last_x - 1) * 3 + 0] = 0x00; r1[(last_x - 1) * 3 + 1] = 0x00; r1[(last_x - 1) * 3 + 2] = 0xff;
            remote_test_t s = {0};
            printer_io_t io = {.ctx = &s, .write = rp_write};
            void *job = dj->job_begin(dj, &io, 600, 0);
            int rc = job ? dj->page_begin(job, w, h, 3) : -1;
            if (!rc) rc = dj->page_line(job, 0, r0);
            if (!rc) rc = dj->page_line(job, 1, r1);
            if (!rc) rc = dj->page_line(job, 2, r0);
            if (!rc) rc = dj->page_line(job, 3, r1);
            if (!rc) rc = dj->page_end(job);
            int end = job ? dj->job_end(job) : -1;
            if (rc || end || s.sent < 64)
                fail(dj, "hp-deskjet1110 Mode10 sentinel blue/white edge case");
        }
        free(r0);
        free(r1);
    }

    // Samsung QPDL color v5 (heap j->ink + j->p[i].enc) smoke check.
    {
        const printer_driver_t *sc = printer_driver_find("samsung-qpdl-color5");
        if (sc) {
            uint8_t urf600[512];
            size_t u6_len = 0;
            memcpy(urf600, "UNIRAST\0\0\0\0\1", 12); u6_len = 12;
            uint8_t ph6[32] = {0};
            ph6[0] = 24; ph6[1] = 1; ph6[3] = 4;
            ph6[14] = (4960 >> 8) & 255; ph6[15] = 4960 & 255;
            ph6[18] = (256 >> 8) & 255;  ph6[19] = 256 & 255;
            ph6[22] = (600 >> 8) & 255;  ph6[23] = 600 & 255;
            memcpy(urf600 + u6_len, ph6, 32); u6_len += 32;
            urf600[u6_len++] = 15;
            urf600[u6_len++] = 63; urf600[u6_len++] = 0x10; urf600[u6_len++] = 0x80; urf600[u6_len++] = 0xe0;
            urf600[u6_len++] = 128;
            urf600[u6_len++] = 239;
            urf600[u6_len++] = 128;
            remote_test_t s = {0};
            printer_io_t io = {.ctx = &s, .write = rp_write};
            if (rp_render_raster_mem(sc, &io, urf600, u6_len, "color", rp_stop) || s.sent < 100)
                fail(sc, "samsung-qpdl-color5 heap ink/jbig1 color URF");
        }
    }
}

typedef struct {
    size_t bytes, posts, ends, syncs;
    bool stop;
    uint8_t tail[5];
    uint8_t head[512];
    size_t head_len;
} urf_stream_t;

static int urf_stream_write(void *ctx, const uint8_t *data, size_t n)
{
    urf_stream_t *u = ctx;
    for (size_t i = 0; i < n; i++) {
        if (u->head_len < sizeof(u->head)) u->head[u->head_len++] = data[i];
        memmove(u->tail, u->tail + 1, 4);
        u->tail[4] = data[i];
        u->bytes++;
        if (u->bytes >= 5 && !memcmp(u->tail, "0\r\n\r\n", 5)) u->ends++;
    }
    if (n >= 5 && !memcmp(data, "POST ", 5)) u->posts++;
    return 0;
}

static int urf_stream_sync(void *ctx, const char *what)
{
    urf_stream_t *u = ctx;
    if (!what || strcmp(what, "UNIRAST")) return -1;
    u->syncs++;
    return 0;
}

static bool urf_stream_stop(void *ctx)
{
    return ((urf_stream_t *)ctx)->stop;
}

static void check_urf_ippusb_streaming(void)
{
    // 1. epson-l3110-urf (.usb_ipp = false): 2-page 600 dpi color streams during page_line().
    const printer_driver_t *ep = printer_driver_find("epson-l3110-urf");
    if (!ep) {
        fail(NULL, "epson-l3110-urf missing");
    } else {
        urf_stream_t u = {0};
        printer_io_t io = {.ctx = &u, .write = urf_stream_write, .sync = urf_stream_sync, .stopped = urf_stream_stop};
        void *job = ep->job_begin(ep, &io, 600, 0);
        uint8_t row[256 * 3];
        for (int i = 0; i < (int)sizeof(row); i++) row[i] = (uint8_t)((i * 37 + 11) & 255);
        bool streamed_mid_page = false;
        if (!job) {
            fail(ep, "job_begin failed");
        } else {
            for (int pg = 0; pg < 2; pg++) {
                size_t before = u.bytes;
                if (ep->page_begin(job, 256, 32, 3)) { fail(ep, "page_begin"); break; }
                for (int y = 0; y < 32; y++) {
                    if (ep->page_line(job, y, row)) { fail(ep, "page_line"); break; }
                    if (u.bytes > before + 4096) streamed_mid_page = true;
                }
                if (ep->page_end(job)) { fail(ep, "page_end"); break; }
            }
            if (ep->job_end(job)) fail(ep, "job_end");
            if (!streamed_mid_page || u.posts != 2 || u.ends != 2 || u.syncs != 2)
                fail(ep, "expected streaming per-page HTTP chunked UNIRAST");
        }

        // Mid-page cancel must stop immediately without calling sync.
        memset(&u, 0, sizeof(u));
        job = ep->job_begin(ep, &io, 300, 0);
        if (!job || ep->page_begin(job, 256, 16, 3)) {
            fail(ep, "cancel setup");
        } else {
            u.stop = true;
            if (ep->page_line(job, 0, row) >= 0) fail(ep, "cancel did not abort page_line");
            if (ep->job_end(job) >= 0 || u.syncs != 0) fail(ep, "cancel called sync or succeeded");
        }
    }

    // 2. hp-m15w (.usb_ipp = true): 2-page 600 dpi mono streams as one UNIRAST page_count=0 job.
    const printer_driver_t *m15 = printer_driver_find("hp-m15w");
    if (!m15) {
        fail(NULL, "hp-m15w missing");
    } else {
        urf_stream_t u = {0};
        printer_io_t io = {.ctx = &u, .write = urf_stream_write, .sync = urf_stream_sync, .stopped = urf_stream_stop};
        void *job = m15->job_begin(m15, &io, 600, 0);
        uint8_t row[256];
        for (int i = 0; i < (int)sizeof(row); i++) row[i] = (uint8_t)((i * 53 + 7) & 255);
        bool streamed_mid_page = false;
        if (!job) {
            fail(m15, "job_begin failed");
        } else {
            for (int pg = 0; pg < 2; pg++) {
                if (m15->page_begin(job, 256, 32, 1)) { fail(m15, "page_begin"); break; }
                for (int y = 0; y < 32; y++) {
                    if (m15->page_line(job, y, row)) { fail(m15, "page_line"); break; }
                    if (u.bytes > 4096) streamed_mid_page = true;
                }
                if (m15->page_end(job)) { fail(m15, "page_end"); break; }
            }
            if (m15->job_end(job)) fail(m15, "job_end");
            int urf_at = find_seq(u.head, u.head_len, (const uint8_t *)"UNIRAST\0\0\0\0\0", 12);
            if (!streamed_mid_page || u.posts != 1 || u.ends != 1 || u.syncs != 1 || urf_at < 0)
                fail(m15, "expected single streaming UNIRAST page_count=0 request");
        }

        // Mid-page cancel on hp-m15w must abort immediately without sync.
        memset(&u, 0, sizeof(u));
        job = m15->job_begin(m15, &io, 600, 0);
        if (!job || m15->page_begin(job, 256, 16, 1)) {
            fail(m15, "cancel setup");
        } else {
            u.stop = true;
            if (m15->page_line(job, 0, row) >= 0) fail(m15, "cancel did not abort page_line");
            if (m15->job_end(job) >= 0 || u.syncs != 0) fail(m15, "cancel called sync or succeeded");
        }
    }
}

static void check_epson_escp2(void)
{
    const printer_driver_t *d = printer_driver_find("epson-escp2");
    if (!d) {
        fail(NULL, "epson-escp2 missing");
        return;
    }
    if (printer_driver_match_usb(0x04b8, 0x08d1,
            "MFG:EPSON;MDL:L360 Series;CMD:ESCPL2,BDC,D4,D4PX,END4;", "USB2.0 MFP(Hi-Speed)") != d)
        fail(d, "04b8:08d1 L360 Series did not match epson-escp2");
    if (printer_driver_match_usb(0x04b8, 0x08d1, "", "USB2.0 MFP(Hi-Speed)") != d)
        fail(d, "04b8:08d1 without GET_DEVICE_ID did not match epson-escp2");
    if (printer_driver_match_usb(0x04b8, 0x08d2, "", "USB2.0 MFP(Hi-Speed)") != d)
        fail(d, "04b8:08d2 L365 without GET_DEVICE_ID did not match epson-escp2");
    if (printer_driver_match_usb(0x04b8, 0x0099,
            "MFG:EPSON;MDL:L380 Series;CMD:ESCPL2,BDC,D4,D4PX;", NULL) != d)
        fail(d, "Epson L380 ESCPL2 did not match epson-escp2");
    const printer_driver_t *escpr = printer_driver_match_usb(0x04b8, 0x0099,
            "MFG:EPSON;MDL:L380 Series;CMD:ESCPL2,BDC,D4,D4PX,ESCPR1;", NULL);
    if (!escpr || strcmp(escpr->id, "epson-escpr"))
        fail(escpr, "Epson ESCPR1 model must still prefer epson-escpr");

    if (!printer_driver_has_dpi(d, 300) || !printer_driver_has_dpi(d, 360) ||
        !printer_driver_has_dpi(d, 600) || !printer_driver_has_dpi(d, 720) ||
        printer_driver_default_dpi(d) != 600)
        fail(d, "epson-escp2 resolutions must advertise {300,360,600,720} with default 600");
    char urf[96];
    printer_driver_urf(d, 0, urf, sizeof(urf));
    if (!strstr(urf, "RS300-360-600-720") || !strstr(urf, "SRGB24"))
        fail(d, "epson-escp2 URF string missing RS300-360-600-720 / SRGB24");

    // Verify 300->360, 360, 600->720, and 720 dpi streaming jobs produce valid
    // ESC/P2 headers (ESC (U unit divisor 4 at 300/360, 2 at 600/720) and ESC i planes.
    static const int dpis[] = {300, 360, 600, 720};
    for (size_t i = 0; i < sizeof(dpis) / sizeof(dpis[0]); i++) {
        int dpi = dpis[i];
        uint8_t expect_unit = (dpi == 300 || dpi == 360) ? 4 : 2;
        for (int bpp = 1; bpp <= 3; bpp += 2) {
            sink_t s;
            memset(&s, 0, sizeof(s));
            printer_io_t io = {.write = sink_write, .ctx = &s};
            void *job = d->job_begin(d, &io, dpi, 0);
            if (!job) { fail(d, "escp2 job_begin failed"); continue; }
            int w = 400, h = 120;
            uint8_t row[400 * 3];
            memset(row, 0xff, sizeof(row));
            for (int x = 100; x < 300; x++) {
                if (bpp == 3) { row[x * 3] = 0x20; row[x * 3 + 1] = 0x80; row[x * 3 + 2] = 0xe0; }
                else row[x] = 0x40;
            }
            if (d->page_begin(job, w, h, bpp)) { fail(d, "escp2 page_begin failed"); d->job_end(job); continue; }
            int rc = 0;
            for (int y = 0; y < h && !rc; y++)
                rc = d->page_line(job, y, (y >= 40 && y < 100) ? row : NULL);
            if (rc || d->page_end(job) || d->job_end(job))
                fail(d, "escp2 page/job failed");
            uint8_t unit_seq[8] = {0x1b, '(', 'U', 5, 0, expect_unit, expect_unit, expect_unit};
            const uint8_t esc_i[2] = {0x1b, 'i'};
            if (find_seq(s.buf, s.len, (const uint8_t *)"@EJL 1284.4", 11) < 0 ||
                find_seq(s.buf, s.len, unit_seq, sizeof(unit_seq)) < 0 ||
                find_seq(s.buf, s.len, esc_i, sizeof(esc_i)) < 0 ||
                s.len < 3 || s.buf[s.len - 3] != 0x0c)
                fail(d, "escp2 output missing EJL, ESC (U unit, ESC i plane or FF");
        }
    }

    // Remote print monochrome (300 dpi) and color URF (300 & 600 dpi) must succeed.
    if (!rp_supported(d) || !rp_color_supported(d))
        fail(d, "epson-escp2 must be eligible for remote mono and color print");
    uint8_t *bits = calloc(1, RP_PAGE);
    uint8_t *row = malloc(RP_WIDTH);
    if (bits && row) {
        memset(bits + 500 * (RP_WIDTH / 8) + 40, 0xaa, 64);
        remote_test_t rt = {0};
        printer_io_t io = {.ctx = &rt, .write = rp_write};
        if (rp_render(d, &io, bits, RP_PAGE, row, rp_stop) || rt.sent < 100)
            fail(d, "epson-escp2 remote 300 dpi mono render failed");
    }
    free(bits);
    free(row);

    static const uint16_t rdpis[] = {300, 600};
    for (size_t i = 0; i < 2; i++) {
        uint8_t urf_doc[512];
        size_t ulen = 0;
        memcpy(urf_doc, "UNIRAST\0\0\0\0\1", 12); ulen = 12;
        uint8_t ph[32] = {0};
        uint16_t w = rdpis[i] == 300 ? 2480 : 4960;
        ph[0] = 24; ph[1] = 1; ph[3] = 4;
        ph[14] = (uint8_t)(w >> 8); ph[15] = (uint8_t)(w & 255);
        ph[18] = 1; ph[19] = 0; // height 256
        ph[22] = (uint8_t)(rdpis[i] >> 8); ph[23] = (uint8_t)(rdpis[i] & 255);
        memcpy(urf_doc + ulen, ph, 32); ulen += 32;
        urf_doc[ulen++] = 63; // 64 white lines
        urf_doc[ulen++] = 128;
        urf_doc[ulen++] = 15; // 16 colored lines
        urf_doc[ulen++] = 63; urf_doc[ulen++] = 0x10; urf_doc[ulen++] = 0x80; urf_doc[ulen++] = 0xe0;
        urf_doc[ulen++] = 128;
        urf_doc[ulen++] = 175; // remaining 176 white lines
        urf_doc[ulen++] = 128;
        remote_test_t rt = {0};
        printer_io_t io = {.ctx = &rt, .write = rp_write};
        if (rp_render_raster_mem(d, &io, urf_doc, ulen, "color", rp_stop) || rt.sent < 100)
            fail(d, "epson-escp2 remote color URF render failed");
    }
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
    check_epson_escp2();
    check_reference_matches();
    check_urf_ippusb_streaming();

    printf("%d drivers, %d failures\n", n, failures);
    return failures ? 1 : 0;
}
