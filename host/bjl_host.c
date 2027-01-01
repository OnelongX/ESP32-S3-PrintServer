// Host-side harness for components/canon_bjl (built with plain cc, no IDF).
//
//   bjl_host testpage <300|600> out.prn     render the firmware's test page job
//   bjl_host encode [--model MG2900] <300|600> <a4|letter> out.prn page1.raw [page2.raw ...]
//                                           encode raw planes (per line: C,M,Y,K
//                                           line_bytes each), one file per page,
//                                           for a model of canon_bjl.h (default MG2400)
//   bjl_host selftest                       PackBits / framing unit tests, and the
//                                           printer drivers' test pages against testpage
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "canon_bjl.h"
#include "printer_driver.h"
#include "testpage.h"

static int file_sink(void *user, const uint8_t *data, size_t len)
{
    return fwrite(data, 1, len, (FILE *)user) == len ? 0 : -1;
}

static int cmd_probe(const char *id, const char *path)
{
    const printer_driver_t *d = printer_driver_find(id);
    if (!d || !d->probe) return 1;
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
    printer_io_t io = {.write = file_sink, .ctx = f};
    int rc = d->probe(d, &io);
    return fclose(f) || rc ? 1 : 0;
}

static bjl_mode_id_t parse_mode(const char *s)
{
    return atoi(s) == 600 ? BJL_MODE_600DPI : BJL_MODE_300DPI;
}

typedef struct {
    FILE *f;
    uint32_t crc;
} out_t;

static int crc_sink(void *user, const uint8_t *data, size_t len)
{
    *(uint32_t *)user = bjl_crc32(*(uint32_t *)user, data, len);
    return 0;
}

static int crc_write(void *ctx, const uint8_t *data, size_t len)
{
    return crc_sink(ctx, data, len);
}

static int file_crc_sink(void *user, const uint8_t *data, size_t len)
{
    out_t *o = user;
    o->crc = bjl_crc32(o->crc, data, len);
    return fwrite(data, 1, len, o->f) == len ? 0 : -1;
}

// Same call sequence and page content as the firmware's dry run, so the CRC
// printed here must match the one the ESP32 logs.
static int cmd_testpage(bjl_mode_id_t mode, const char *out_path)
{
    out_t o = {fopen(out_path, "wb"), 0};
    if (!o.f)
        return 1;
    bjl_job_t job;
    testpage_t tp;
    if (bjl_job_init(&job, BJL_MODEL_MG2400, mode, BJL_PAPER_A4, file_crc_sink, &o))
        return 1;
    char info1[64];
    testpage_format_mode(&job, info1, sizeof(info1));
    if (testpage_init(&tp, &job, info1, TESTPAGE_DRYRUN_INFO))
        return 1;

    clock_t t0 = clock();
    bjl_emit_start_job(&job);
    bjl_emit_mode_shift(&job);
    bjl_page_begin(&job);
    for (int y = 0; y < job.height; y++)
        bjl_page_add_line(&job, testpage_render_line(&tp, y));
    bjl_page_end(&job);
    int err = bjl_emit_end_job(&job);
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("testpage %s: %dx%d dots, %u bytes, crc32 %08x, err=%d, %.2fs host cpu\n", job.mode->name,
           job.width, job.height, (unsigned)job.bytes_out, (unsigned)o.crc, err, secs);
    testpage_free(&tp);
    bjl_job_free(&job);
    fclose(o.f);
    return err != 0;
}

static int cmd_hp154_testpage(const char *out_path)
{
    const printer_driver_t *drv = printer_driver_match(0x03f0, 0xae2a, "MFG:HP;CMD:PCLXL;");
    if (!drv || !drv->color || strcmp(drv->id, "hp-color-laserjet-m153-m154"))
        return 1;
    out_t out = {fopen(out_path, "wb"), 0};
    if (!out.f)
        return 1;
    const printer_io_t io = {.ctx = &out, .write = file_crc_sink};
    int rc = drv->test_page(drv, &io, 600, NULL);
    if (fclose(out.f))
        rc = -1;
    if (!rc)
        printf("HP M154 600 dpi color test page CRC %08x\n", (unsigned)out.crc);
    return rc != 0;
}

// Exact raster bars used by the emulated IPP job, plus a native-only
// Letter RGB fixture (literal-heavy to exercise strip buffer growth).
static int cmd_hp126_sample(const char *path, bool letter)
{
    const printer_driver_t *d = printer_driver_match(0x03f0, 0x222a, "CMD:PCLMS;");
    if (!d || strcmp(d->id, "hp-laserjet-m125-m126"))
        return 1;
    FILE *fp = fopen(path, "wb");
    if (!fp)
        return 1;
    const printer_io_t io = {.write = file_sink, .ctx = fp};
    const int w = letter ? 5100 : 4961, h = letter ? 6600 : 7016;
    uint8_t *line = malloc((size_t)w * 3);
    void *j = line ? d->job_begin(d, &io, 600, letter) : NULL;
    int rc = j ? 0 : -1;
    for (int page = 0; page < (letter ? 1 : 2) && !rc; page++) {
        rc = d->page_begin(j, w, h, letter ? 3 : 1);
        if (letter) {
            for (int x = 0; x < w; x++) {
                line[3 * x] = (uint8_t)x;
                line[3 * x + 1] = (uint8_t)(x / 2 + 85);
                line[3 * x + 2] = (uint8_t)(x * 7 + 31);
            }
        } else {
            memset(line, 255, (size_t)w);
            memset(line + (page ? 1000 : 200), 0, 320);
        }
        for (int y = 0; y < h && !rc; y++)
            rc = d->page_line(j, y, y >= 246 && y < 386 ? line : NULL);
        if (!rc)
            rc = d->page_end(j);
    }
    if (j && d->job_end(j))
        rc = -1;
    free(line);
    if (fclose(fp))
        rc = -1;
    return rc != 0;
}

static int cmd_encode(bjl_model_id_t model, bjl_mode_id_t mode, bjl_paper_id_t paper, const char *out_path,
                      int npages, char **pages)
{
    FILE *out = fopen(out_path, "wb");
    if (!out)
        return 1;
    bjl_job_t job;
    if (bjl_job_init(&job, model, mode, paper, file_sink, out))
        return 1;
    uint8_t *buf[4];
    for (int c = 0; c < 4; c++)
        buf[c] = malloc(job.line_bytes[c]);
    bjl_emit_start_job(&job);
    bjl_emit_mode_shift(&job);
    for (int pg = 0; pg < npages; pg++) {
        FILE *in = fopen(pages[pg], "rb");
        if (!in)
            return 1;
        bjl_page_begin(&job);
        int lines = 0;
        for (;;) {
            int ok = 1;
            for (int c = 0; c < 4 && ok; c++)
                ok = fread(buf[c], 1, job.line_bytes[c], in) == (size_t)job.line_bytes[c];
            if (!ok)
                break;
            bjl_page_add_line(&job, (const uint8_t *const *)buf);
            lines++;
        }
        bjl_page_end(&job);
        fclose(in);
        printf("page %d: %d lines\n", pg + 1, lines);
    }
    int err = bjl_emit_end_job(&job);
    printf("encoded %d page(s) -> %u bytes, err=%d\n", npages, (unsigned)job.bytes_out, err);
    for (int c = 0; c < 4; c++)
        free(buf[c]);
    bjl_job_free(&job);
    fclose(out);
    return err != 0;
}

// --- self tests ------------------------------------------------------------

static size_t unpack(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t i = 0, o = 0;
    while (i < n) {
        int8_t c = (int8_t)in[i++];
        if (c >= 0) {
            memcpy(out + o, in + i, c + 1);
            o += c + 1;
            i += c + 1;
        } else if (c != -128) {
            memset(out + o, in[i++], 1 - c);
            o += 1 - c;
        }
    }
    return o;
}

static int failures;
#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static void roundtrip(const uint8_t *data, size_t len, const char *what)
{
    uint8_t *enc = malloc(BJL_PACKBITS_MAX(len)), *dec = malloc(len + 1);
    size_t n = bjl_packbits(data, len, enc);
    CHECK(n <= BJL_PACKBITS_MAX(len), "%s: encoded size %zu exceeds bound", what, n);
    for (size_t i = 0; i < n;) {        // 0x80 must never appear as a control byte
        int8_t c = (int8_t)enc[i];
        CHECK(c != -128, "%s: 0x80 control byte at %zu", what, i);
        i += c >= 0 ? (size_t)c + 2 : 2;
    }
    size_t m = unpack(enc, n, dec);
    CHECK(m == len && memcmp(dec, data, len) == 0, "%s: roundtrip mismatch (len %zu -> %zu)", what, len, m);
    free(enc);
    free(dec);
}

typedef struct {
    uint8_t *buf;
    size_t len, cap;
} mem_t;

static int mem_sink(void *user, const uint8_t *data, size_t len)
{
    mem_t *m = user;
    if (m->len + len > m->cap) {
        m->cap = (m->len + len) * 2;
        m->buf = realloc(m->buf, m->cap);
    }
    memcpy(m->buf + m->len, data, len);
    m->len += len;
    return 0;
}

static int fail_sink(void *user, const uint8_t *data, size_t len)
{
    (void)data;
    int *budget = user;
    *budget -= (int)len;
    return *budget < 0 ? -5 : 0;
}

static void hp126_failure_test(void)
{
    const printer_driver_t *d = printer_driver_find("hp-laserjet-m125-m126");
    CHECK(d && d->test_page, "HP M125/M126 test page support");
    if (!d || !d->test_page)
        return;
    int budget = 16384;
    const printer_io_t fail = {.write = fail_sink, .ctx = &budget};
    CHECK(d->job_begin(d, &fail, 300, 0) == NULL && budget == 16384,
          "HP M125/M126: no bytes on unsupported resolution");
    CHECK(d->test_page(d, &fail, 600, NULL) < 0 && budget < 0,
          "HP M125/M126: mid-page write error aborts the job");
    mem_t out = {0};
    const printer_io_t good = {.write = mem_sink, .ctx = &out};
    CHECK(d->test_page(d, &good, 600, NULL) == 0 && out.len > 100 &&
          !memcmp(out.buf, "%PDF-1.7\n%PCLm 1.0\n", 19) && !memcmp(out.buf + out.len - 6, "%%EOF\n", 6),
          "HP M125/M126: next test page finishes after a write error");
    free(out.buf);
}

static uint32_t read_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// Verify the IVEC framing against the write boundaries of the driver. In
// particular, EndJob must never be written inside an incomplete SendData.
typedef struct {
    unsigned starts, pages, sent, ends, syncs, packets;
    size_t remaining;
    bool stop, stop_inside, fail_inside, bad;
    bool more[2];
} ivec_sink_t;

static int ivec_write(void *ctx, const uint8_t *p, size_t n)
{
    ivec_sink_t *t = ctx;
    if (t->remaining) {
        t->packets++;
        if (t->fail_inside) return -1;
        if (n > t->remaining || (n >= 5 && !memcmp(p, "<?xml", 5))) { t->bad = true; return -1; }
        if (t->packets == 1) {
            const bool head = n >= 1800 && !memcmp(p, "RaS2", 4) &&
                read_be32(p + 4 + 372) == 4800 && read_be32(p + 4 + 376) == 6826;
            if (!head) t->bad = true;
        }
        t->remaining -= n;
        if (!t->remaining) t->sent++;
        if (t->stop_inside) t->stop = true;
        return 0;
    }
    char xml[1024];
    if (n < 5 || n >= sizeof xml || memcmp(p, "<?xml", 5)) { t->bad = true; return -1; }
    memcpy(xml,p,n); xml[n]=0;
    if (strstr(xml,"<ivec:operation>StartJob<")) t->starts++;
    if (strstr(xml,"<ivec:operation>EndJob<")) t->ends++;
    if (strstr(xml,"<ivec:operation>VendorCmd<")) {
        if (t->pages >= 2) { t->bad = true; return -1; }
        t->more[t->pages++] = strstr(xml,"<vcn:nextpage>ON<") != NULL;
    }
    static const char size_tag[]="<ivec:datasize>";
    const char *size = strstr(xml,size_tag);
    if (size) {
        char *end;
        t->remaining = strtoul(size + sizeof size_tag - 1,&end,10);
        t->packets = 0;
        if (t->remaining < 1800 || strncmp(end,"</ivec:datasize>",16)) { t->bad = true; return -1; }
    }
    return 0;
}

static bool ivec_stopped(void *ctx) { return ((ivec_sink_t *)ctx)->stop; }
static int ivec_sync(void *ctx, const char *what)
{
    ivec_sink_t *t = ctx;
    t->syncs++;
    return what || t->remaining || t->bad ? -1 : 0;
}

static int ivec_fill(const printer_driver_t *d, void *job, bool noisy)
{
    uint8_t rgb[4880 * 3];
    for (int y = 0; y < (noisy ? 800 : 1); y++) {
        if (noisy) for (int x = 0; x < (int)sizeof rgb; x++) rgb[x] = (uint8_t)(x + y);
        if (d->page_line(job,y,noisy ? rgb : NULL)) return -1;
    }
    return d->page_end(job);
}

static void g3810_failure_test(void)
{
    const printer_driver_t *d = printer_driver_find("canon-g3010-ivec");
    CHECK(d != NULL, "G3810: driver present");
    if (!d) return;
    ivec_sink_t t;
    const printer_io_t io = {.write=ivec_write, .sync=ivec_sync, .stopped=ivec_stopped, .ctx=&t};
    for (int variant = 0; variant < 6; variant++) {
        t = (ivec_sink_t){0};
        void *j = d->job_begin(d,&io,600,0);
        CHECK(j,"G3810: allocate job %d",variant);
        if (!j) return;
        // No alternating pixels can use repeats, and every row differs:
        // this exceeds the native 7 MiB page cap, without a huge fixture.
        const bool noisy = variant == 0;
        int rc = d->page_begin(j,4880,noisy ? 800 : 1,3);
        if (!rc) rc = ivec_fill(d,j,noisy);
        CHECK((rc < 0) == noisy,"G3810: expected first-page result (%d)",variant);
        CHECK(t.starts == 0,"G3810: page not sent before its boundary");
        if (variant == 1) t.stop = true;
        if (variant == 2) t.stop_inside = true;
        if (variant == 3) t.fail_inside = true;
        if (variant >= 4 && !rc) {
            const bool next_noisy = variant == 4;
            rc = d->page_begin(j,4880,next_noisy ? 800 : 1,3);
            if (!rc) rc = ivec_fill(d,j,next_noisy);
            CHECK((rc < 0) == next_noisy,"G3810: expected next-page result (%d)",variant);
        }
        const int end = d->job_end(j);
        CHECK(!t.bad,"G3810: IVEC/PWG framing valid (%d)",variant);
        if (variant <= 1) {
            CHECK(!end && !t.starts && !t.pages && !t.ends && !t.syncs,
                  "G3810: overflow or cancel before first SendData emits nothing");
        } else if (variant <= 3) {
            CHECK(end < 0 && t.starts == 1 && t.pages == 1 && !t.more[0] && t.remaining && !t.ends && !t.syncs,
                  "G3810: interrupted binary payload requires transport recovery, not trailing XML");
        } else {
            unsigned completed = variant == 4 ? 1 : 2;
            CHECK(!end && !t.remaining && t.starts == 1 && t.pages == completed && t.sent == completed &&
                  t.more[0] && (completed == 1 || !t.more[1]) && t.ends == 1 && t.syncs == 1,
                  "G3810: finish prior page on overflow; next clean two-page job completes");
        }
    }
}

// Inject the USB identity at the portable matcher, then capture the selected
// driver's built-in synthetic test page. No USB enumeration or printer I/O.
static bool zj_page_resolution(const mem_t *m, uint32_t resolution)
{
    size_t pos = 0;
    while (pos + 4 <= m->len && memcmp(m->buf + pos, "JZJZ", 4))
        pos++;
    if (pos + 4 > m->len)
        return false;
    pos += 4;
    while (pos + 16 <= m->len) {
        const uint8_t *p = m->buf + pos;
        uint32_t len = read_be32(p), type = read_be32(p + 4), items = read_be32(p + 8);
        if (len < 16 || len > m->len - pos || p[14] != 0x5a || p[15] != 0x5a)
            return false;
        if (type == 2) {
            unsigned axes = 0;
            for (uint32_t i = 0; i < items && i < (len - 16) / 12; i++) {
                const uint8_t *item = p + 16 + i * 12;
                if (read_be32(item) == 12 && item[4] == 0 && item[6] == 1 &&
                    read_be32(item + 8) == resolution) {
                    if (item[5] == 8)
                        axes |= 1;
                    if (item[5] == 9)
                        axes |= 2;
                }
            }
            return axes == 3;
        }
        pos += len;
    }
    return false;
}

static void hp1020_usb_identity_test(void)
{
    const char *product = "HP LaserJet 1020";
    const printer_driver_t *d = printer_driver_match_usb(0x03f0, 0x2b17, "", product);
    const char *id = "MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:PCL;FWVER:1;";
    CHECK(d && !strcmp(d->id, "hp-zjstream"), "HP 1020: select classic ZjStream by USB VID/PID");
    CHECK(d && printer_driver_match_usb(0x03f0, 0x2b17, id, product) == d,
          "HP 1020: conflicting CMD field must not select generic PCL");
    const printer_driver_t *pro = printer_driver_match_usb(0x03f0, 0x002a, "", "HP LaserJet Professional P1102");
    CHECK(pro && !strcmp(pro->id, "hp-zjstream-pro"), "HP P1102: separate Pro driver");
    // An unknown PID, or a probe without any USB identity, must not unlock the
    // classic family through the product string, the model name or CMD:ACL.
    CHECK(!printer_driver_match_usb(0x03f0, 0x9999, "", product),
          "HP 1020: product string alone never selects ZjStream");
    CHECK(!printer_driver_match_usb(0x03f0, 0x9999, "MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;", product),
          "HP 1020: model name and CMD:ACL never select ZjStream");
    CHECK(printer_driver_match(0, 0, "MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;") == d,
          "HP 1020: a probe without USB identity keeps the model-name path");
    if (!d || !d->test_page) {
        CHECK(false, "HP 1020: missing test page generator");
        return;
    }
    mem_t mem = {0};
    printer_io_t io = {.write = mem_sink, .ctx = &mem};
    CHECK(d->test_page(d, &io, 600, "USB identity test") == 0, "HP 1020: encode test page");
    size_t pos = 0;
    while (pos + 4 <= mem.len && memcmp(mem.buf + pos, "JZJZ", 4))
        pos++;
    CHECK(pos + 4 <= mem.len, "HP 1020: ZjStream signature");
    static const uint32_t chunks[] = {0, 2, 4, 5, 6, 3, 1}; // document, page, BIH, BID, end JBIG/page/doc
    pos += 4;
    size_t stage = 0, jbig_bytes = 0;
    while (pos + 16 <= mem.len && stage < sizeof(chunks) / sizeof(chunks[0])) {
        const uint8_t *p = mem.buf + pos;
        uint32_t len = read_be32(p), type = read_be32(p + 4), items = read_be32(p + 8);
        if (len < 16 || len > mem.len - pos || p[14] != 0x5a || p[15] != 0x5a)
            break;
        if (type == 5 && (stage == 3 || stage == 4)) {
            jbig_bytes += len - 16;
            stage = 4;
        } else if (type != chunks[stage]) {
            break;
        } else {
            if (type == 0)
                CHECK(items == 3, "HP 1020: classic (not Pro) start-document header");
            if (type == 2) {
                unsigned axes = 0;
                for (uint32_t i = 0; i < items && i < (len - 16) / 12; i++) {
                    const uint8_t *item = p + 16 + i * 12;
                    if (read_be32(item) == 12 && item[4] == 0 && item[6] == 1 && read_be32(item + 8) == 600) {
                        if (item[5] == 8) axes |= 1;
                        if (item[5] == 9) axes |= 2;
                    }
                }
                CHECK(axes == 3, "HP 1020: ZjStream page declares 600 x 600 dpi");
            }
            if (type == 4)
                CHECK(len == 36, "HP 1020: JBIG header size");
            stage++;
        }
        pos += len;
    }
    CHECK(stage == sizeof(chunks) / sizeof(chunks[0]) && jbig_bytes > 0,
          "HP 1020: complete ZjStream job with JBIG raster data");
    CHECK(bjl_crc32(0, mem.buf, mem.len) == 0x130f172aU,
          "HP 1020: 600 dpi native test page CRC");
    free(mem.buf);

    CHECK(d->nresolutions == 3 && d->resolutions[0] == 300 && d->resolutions[1] == 600 &&
              d->resolutions[2] == 1200 && printer_driver_default_dpi(d) == 600,
          "HP 1020: accepts 300/600/1200 dpi input and keeps 600 dpi as the default");
    char urf[160];
    printer_driver_urf(d, printer_driver_duplex(d, NULL), urf, sizeof urf);
    CHECK(strstr(urf, "RS300-600-1200") != NULL, "HP 1020: advertises 300/600/1200 raster resolutions");
    const printer_driver_t *d1018 = printer_driver_match_usb(0x03f0, 0x4117, "", "HP LaserJet 1018");
    CHECK(d1018 && !strcmp(d1018->id, "hp-zjstream-1018") && d1018->nresolutions == 2 &&
              d1018->resolutions[0] == 300 && d1018->resolutions[1] == 600,
          "HP 1018: stays on 300/600 dpi 1-bpp ZjStream profile");
    mem_t mem300 = {0};
    io.ctx = &mem300;
    CHECK(d->test_page(d, &io, 300, "HP1020 300dpi input") == 0,
          "HP 1020: encode 300 dpi input test page");
    CHECK(zj_page_resolution(&mem300, 600),
          "HP 1020: 300 dpi input emits a 600 x 600 dpi page header");
    CHECK(bjl_crc32(0, mem300.buf, mem300.len) == 0x5401f27eU,
          "HP 1020: 300 dpi upscaled test page CRC");
    free(mem300.buf);

    mem_t mem1200 = {0};
    io.ctx = &mem1200;
    CHECK(d->test_page(d, &io, 1200, "HP1020 1200dpi HD") == 0,
          "HP 1020: encode 1200 dpi HD input test page");
    CHECK(zj_page_resolution(&mem1200, 600),
          "HP 1020: 1200 dpi HD input emits 600x600 engine clock with bpp=2");
    free(mem1200.buf);
}

// Drivers ported from the oneprint/lite reference carry their own invariants in
// drivers_host.c: table shape, and that the *-ref / *-jbig1 profiles never auto-match.
// The identity and BJL test-page checks below describe the pre-existing profiles only,
// so skip the ported ones here instead of asserting the wrong contract for them.
static bool lite_ported(const char *id)
{
    static const char *const ids[] = {
        "canon-capt-v1", "canon-carps", "canon-lbp6030", "canon-ufrii-jbig", "canon-ufrii-jbig600",
        "epson-escp2", "ricoh-ddst", "xerox-hbpl2", "xerox-hbpl2-color", "hp-clj2600",
        "km-lavaflow", "km-opl", "hp-cp1025-color", "hp-qpdl3-jbig1", "hp-laserjet-tank-260x",
        "kyocera-kpsl", "oki-hiperc", "pantum-pl",
        "samsung-m2070-ref", "samsung-ml2160-ref", "samsung-scx3400-ref", "brother-dcp7080-jbig1",
        "samsung-qpdl1", "samsung-qpdl3", "samsung-m2020", "samsung-scx4000", "samsung-qpdl5",
        "brother-dcp-l2548dw", "hp-deskjet-2700",
        "generic-ipp-usb", "generic-urf-ippusb", "epson-l3110-urf", "epson-l3150-urf",
        "epson-l3250-urf", "epson-l4168-urf", "epson-l4268-urf", "hp-m126a-urf", "hp-m15w",
    };
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; i++)
        if (!strcmp(id, ids[i]))
            return true;
    return false;
}

static int cmd_selftest(void)
{
    uint8_t buf[2000];
    // edge cases
    for (size_t len = 1; len <= 6; len++) {
        memset(buf, 0xAA, len);
        roundtrip(buf, len, "all-same short");
        for (size_t i = 0; i < len; i++)
            buf[i] = (uint8_t)i;
        roundtrip(buf, len, "all-different short");
    }
    memset(buf, 0, sizeof(buf));
    roundtrip(buf, 300, "zeros 300");
    roundtrip(buf, 129, "zeros 129");
    roundtrip(buf, 257, "zeros 257");
    for (size_t i = 0; i < sizeof(buf); i++)
        buf[i] = (uint8_t)(i * 7 + 3);
    roundtrip(buf, 1198, "literal 1198");
    roundtrip(buf, 128, "literal 128");
    roundtrip(buf, 129, "literal 129");
    // known encoding: Gutenprint leaves a 2-byte tail as repeat runs
    const uint8_t t1[] = {1, 2, 3, 4};
    uint8_t e[16];
    size_t n = bjl_packbits(t1, 4, e);
    const uint8_t x1[] = {0x01, 1, 2, 0x00, 3, 0x00, 4};
    CHECK(n == sizeof(x1) && !memcmp(e, x1, n), "tail encoding differs from stp_pack_tiff");
    const uint8_t t2[] = {5, 5, 5, 5, 9};
    n = bjl_packbits(t2, 5, e);
    const uint8_t x2[] = {0xFD, 5, 0x00, 9};
    CHECK(n == sizeof(x2) && !memcmp(e, x2, n), "run encoding differs");
    // random fuzz with run structure
    srand(1234);
    for (int it = 0; it < 20000; it++) {
        size_t len = 1 + rand() % 1500;
        for (size_t i = 0; i < len;) {
            size_t run = 1 + rand() % (rand() % 4 == 0 ? 300 : 3);
            uint8_t v = (uint8_t)(rand() % 4 == 0 ? 0 : rand());
            for (size_t k = 0; k < run && i < len; k++)
                buf[i++] = v;
        }
        roundtrip(buf, len, "fuzz");
    }

    // CRC-32 check value
    CHECK(bjl_crc32(0, (const uint8_t *)"123456789", 9) == 0xCBF43926u, "crc32 check value");
    CHECK(bjl_crc32(bjl_crc32(0, (const uint8_t *)"1234", 4), (const uint8_t *)"56789", 5) == 0xCBF43926u,
          "crc32 incremental");

    // framing: block count and blank padding for both modes
    for (int m = 0; m < BJL_MODE_COUNT; m++) {
        mem_t mem = {0};
        bjl_job_t job;
        CHECK(bjl_job_init(&job, BJL_MODEL_MG2400, m, BJL_PAPER_A4, mem_sink, &mem) == 0, "init");
        bjl_page_begin(&job);
        for (int y = 0; y < 13; y++)            // partial: 1 full block + 5 lines
            bjl_page_add_line(&job, NULL);
        CHECK(bjl_page_end(&job) == 0, "page end");
        int blocks = 0;
        for (size_t i = 0; i + 2 < mem.len; i++)
            if (mem.buf[i] == 0x1b && mem.buf[i + 1] == '(' && mem.buf[i + 2] == 'F')
                blocks++;
        int expect = (job.height + 7) / 8 * 4;
        CHECK(blocks == expect, "mode %d: %d F blocks, expected %d", m, blocks, expect);
        CHECK(mem.buf[mem.len - 7] == 0x0c, "form feed before ESC (b 0");
        CHECK(bjl_page_add_line(&job, NULL) != 0, "add_line after page end must fail");
        bjl_job_free(&job);
        free(mem.buf);
    }

    // G1000-family reference: seven KCMY ink slots (24-byte ESC (t),
    // while raster blocks still follow ESC (L's CMYK order. No ESC (T.
    bjl_model_id_t tank_model = bjl_find_model("G1000");
    CHECK(tank_model != BJL_MODEL_COUNT, "G1000 ink-tank stream variant exists");
    if (tank_model != BJL_MODEL_COUNT) {
        for (int mode = 0; mode < BJL_MODE_COUNT; mode++) {
            mem_t mem = {0};
            bjl_job_t job;
            CHECK(bjl_job_init(&job, tank_model, mode, BJL_PAPER_A4, mem_sink, &mem) == 0, "tank init");
            for (int page = 0; page < 2; page++) {
                size_t start = mem.len;
                CHECK(bjl_page_begin(&job) == 0, "tank page begin");
                int found_t = 0, found_T = 0, found_L = 0;
                for (size_t i = start; i + 5 <= mem.len; i++) {
                    if (mem.buf[i] != 0x1b || mem.buf[i + 1] != '(')
                        continue;
                    unsigned len = mem.buf[i + 3] | (mem.buf[i + 4] << 8);
                    if (mem.buf[i + 2] == 't') {
                        uint8_t want[] = {0x80, 0x00, 0x01, 1, 0, 2, 1, 0, 2, 1, 0, 2, 1, 0, 2,
                                          0, 0, 0, 0, 0, 0, 0, 0, 0};
                        if (mode == BJL_MODE_600DPI) {
                            want[1] = 0x80;
                            want[6] = want[9] = 2;   // C/M are 2-bit, not K/Y
                            want[8] = want[11] = 3;
                        }
                        CHECK(len == sizeof(want) && i + 5 + len <= mem.len &&
                              !memcmp(mem.buf + i + 5, want, sizeof(want)), "tank ESC (t: KCMY, 7 slots");
                        found_t++;
                    }
                    found_T += mem.buf[i + 2] == 'T';
                    if (mem.buf[i + 2] == 'L') {
                        CHECK(len == 4 && i + 9 <= mem.len && !memcmp(mem.buf + i + 5, "CMYK", 4),
                              "tank raster stays CMYK");
                        found_L++;
                    }
                    i += 4 + len;
                }
                CHECK(found_t == 1 && found_T == 0 && found_L == 1, "tank setup has no cartridge selection");
                CHECK(bjl_page_end(&job) == 0, "tank page end");
            }
            bjl_job_free(&job);
            free(mem.buf);
        }
    }

    // sink errors must stop the stream and stay sticky
    {
        int budget = 800;     // XML wrapper is 680 bytes, page header ~190
        bjl_job_t job;
        bjl_job_init(&job, BJL_MODEL_MG2400, BJL_MODE_300DPI, BJL_PAPER_A4, fail_sink, &budget);
        bjl_emit_start_job(&job);
        bjl_emit_mode_shift(&job);
        int r = bjl_page_begin(&job);
        CHECK(r == -5, "sink error not propagated (r=%d)", r);
        CHECK(bjl_page_add_line(&job, NULL) == -5, "error not sticky");
        CHECK(job.bytes_out <= 800, "bytes counted after error");
        bjl_job_free(&job);
    }

    // each Canon driver's test page (what the firmware's button prints) is
    // the stream of the test page job above for its model, byte for byte
    CHECK(printer_driver_find("canon-mg2500"), "canon-mg2500 driver");
    CHECK(printer_drivers[0] == printer_driver_find("canon-mg2500"), "legacy default driver is unchanged");
    for (int k = 0; printer_drivers[k]; k++) {
        const printer_driver_t *d = printer_drivers[k];
        if (strncmp(d->id, "canon-", 6) || !strncmp(d->id, "canon-capt", 10) || !strcmp(d->id, "canon-g3010-ivec") ||
            lite_ported(d->id))
            continue;    // other printer languages (incl. Canon CAPT laser) have their own encoder tests
        CHECK(d->test_page && d->model, "%s: test page", d->id);
        for (int i = 0; d->test_page && d->model && i < d->nresolutions; i++) {
            int dpi = d->resolutions[i];
            uint32_t want = 0, got = 0;
            bjl_job_t job;
            testpage_t tp;
            char info1[64];
            bjl_job_init(&job, *(const bjl_model_id_t *)d->model, parse_mode(dpi == 600 ? "600" : "300"),
                         BJL_PAPER_A4, crc_sink, &want);
            testpage_format_mode(&job, info1, sizeof(info1));
            testpage_init(&tp, &job, info1, TESTPAGE_DRYRUN_INFO);
            bjl_emit_start_job(&job);
            bjl_emit_mode_shift(&job);
            bjl_page_begin(&job);
            for (int y = 0; y < job.height; y++)
                bjl_page_add_line(&job, testpage_render_line(&tp, y));
            bjl_page_end(&job);
            bjl_emit_end_job(&job);
            testpage_free(&tp);
            bjl_job_free(&job);
            printer_io_t io = {.write = crc_write, .ctx = &got};
            CHECK(d->test_page(d, &io, dpi, TESTPAGE_DRYRUN_INFO) == 0, "%s: test page %d dpi", d->id, dpi);
            CHECK(got == want, "%s: test page %d dpi: crc32 %08x, expected %08x", d->id, dpi, (unsigned)got,
                  (unsigned)want);
        }
    }

    // the firmware's choice of driver for the attached printer
    {
        static const struct {
            uint16_t vid, pid;
            const char *device_id, *want;
        } cases[] = {
            {0x04a9, 0x176d, "MFG:Canon;CMD:BJL,BJRaster3,BSCCe,IVEC,IVECPLI;MDL:MG2500 series;CLS:PRINTER;",
             "canon-mg2500"},
            {0x04a9, 0x176d, "", "canon-mg2500"},
            {0x04a9, 0x183c, "", "canon-g1010"}, // observed G1810 USB identity
            {0x04a9, 0, "MFG:Canon;MDL:G1010 series;CMD:BJL,BJRaster3,IVEC;", "canon-g1010"},
            {0x04a9, 0, "MFG:Canon;MDL:PIXMA G1810;", "canon-g1010"},
            {0x03f0, 0, "MFG:Canon;MDL:PIXMA G1810;", NULL},
            {0x03f0, 0, "MFG:Canon;MDL:G1010 series;", NULL},
            {0x04a9, 0, "MFG:Canon;MDL:G1810 XL;CMD:BJL,BJRaster3,IVEC;", NULL},
            {0x04a9, 0, "MFG:Canon;MDL:G2010 series;CMD:BJL,BJRaster3,IVEC;", NULL},
            {0x04a9, 0, "MFG:Canon;MDL:PIXMA MG2580S;", "canon-mg2500"},
            {0x03f0, 0, "MFG:Canon;MDL:PIXMA MG2580S;", NULL},
            {0x04a9, 0x1746, "", "canon-mp280"},                              // by USB id
            {0x04a9, 0x1234, "MFG:Canon;MDL:iP2700 series;", "canon-ip2700"},  // by model name
            {0x04a9, 0x1234, "MANUFACTURER:Canon;MODEL:iP2800 series;", "canon-ip2800"},
            {0x04a9, 0x1234, "MFG:Canon;MDL:P200;", "canon-p200"},            // " series" optional
            {0x04a9, 0x1234, "MFG:Canon; MDL:mg2900 Series;", "canon-mg2900"},
            {0x04a9, 0x1234, "MFG:Canon;MDL:MG3600 series;", NULL},           // not supported
            {0x03f0, 0x1234, "MFG:HP;MDL:iP2700 series;", NULL},              // another maker
            {0x04a9, 0x1234, "MFG:Canon;MDL:iP2700 series XL;", NULL},
            {0x04a9, 0x1234, "", NULL},
            {0x04f9, 0x024d, "", "brother-mfc7360"},
            {0x04f9, 0x024e, "", NULL},
            {0x04f9, 0x0270, "", "brother-mfc7360"},
            {0x04f9, 0x0271, "", "brother-mfc7470d"},
            {0x04f9, 0, "MFG:Brother;MDL:MFC-7470D;", "brother-mfc7470d"},
            {0x03f0, 0, "MFG:Brother;MDL:MFC-7470D;", NULL},
            {0x04f9, 0, "MFG:Brother;CMD:PJL,HBP;MDL:MFC-7360N;", "brother-mfc7360"},
            {0x04f9, 0, "MFG:Brother;MDL:MFC-7360;", "brother-mfc7360"},
            {0x04f9, 0, "MFG:Brother;MDL:MFC-7365DN;", "brother-hl2240"},
            {0x03f0, 0, "MFG:Brother;MDL:MFC-7360;", NULL},
            // IEEE 1284 CMD: / COMMAND SET: automatic fallback
            {0x04f9, 0x0056, "MFG:Brother;CMD:PJL,HBP;MDL:HL-1208;", "generic-brlaser"},
            {0x04f9, 0x0273, "MFG:Brother;CMD:PJL,HBP,HL;MDL:DCP-7055;", "brother-hl2240"},
            // The two HBP page set-ups (2010 / 2014) and the rest of the brlaser table.
            {0x04f9, 0, "MFG:Brother;CMD:PJL,XL2HB;MDL:DCP-1510 series;", "generic-brlaser"},
            {0x04f9, 0, "MFG:Brother;CMD:PJL,XL2HB;MDL:DCP-1600 series;", "generic-brlaser"},
            {0x04f9, 0, "MFG:Brother;CMD:PJL,XL2HB;MDL:MFC-1810 series;", "generic-brlaser"},
            {0x04f9, 0, "MFG:Brother;CMD:PJL;MDL:HL-1430 series;", "generic-brlaser"},
            {0x04f9, 0, "MFG:Brother;MDL:DCP-7055;", "brother-hl2240"},
            {0x04f9, 0, "MFG:Brother;CMD:PJL,PCL,PCLXL;MDL:DCP-7070DW;", "brother-hl2240"},
            {0x04f9, 0, "MFG:Brother;CMD:PJL,PCL,PCLXL,POSTSCRIPT;MDL:HL-5250DN series;", "generic-brlaser"},
            {0x04f9, 0, "MFG:Brother;CMD:PJL,HBP;MDL:DCP-7080D;", "brother-hbp2260"},
            {0x04f9, 0, "MFG:FX;CMD:PJL,PCL,PCLXL,URF;MDL:DocuPrint P265 dw;", "generic-brlaser"},
            {0x04f9, 0, "MFG:Lenovo;CMD:PJL,PCL,PCLXL;MDL:LJ2650DN;", "generic-brlaser"},
            {0x04f9, 0, "MFG:Other;CMD:PJL,HBP;MDL:DCP-7055;", NULL},
            {0x04f9, 0, "MFG:Brother;CMD:PJL,HBP;MDL:HL-1208;", "generic-brlaser"},
            // Older Gutenprint Brother model=6 (LaserJet 4/5/6 PCL) entries.
            {0x04f9, 0, "MFG:Brother;MDL:HL-1450;", "generic-pcl6"},
            {0x04f9, 0, "MFG:Brother;MDL:Brother HL-1450 series;", "generic-pcl6"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-1440 series;CMD:PCL4,PJL;", "generic-pcl6"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-1240 series;CMD:PCL4,PJL;", "generic-pcl2"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-1030 series;CMD:PCL4,PJL;", "generic-pcl2"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-1040;", "generic-pcl2"},
            {0x04f9, 0, "MFG:Brother;MDL:MFC-6550MC;CMD:PCL4,PJL;", "generic-pcl2"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-10V;", "generic-pcl3"},
            {0x04f9, 0, "MFG:Brother;MDL:MFC-8300;", "generic-pcl3"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-720;", "brother-hl7x0"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-730 series;", "brother-hl7x0"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-5340D;", "generic-pcl6"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-5340D series;CMD:PJL,PCL,PCLXL;", "generic-pclxl"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-4040CN;", "generic-pcl-color"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-4040CN;CMD:PCL5,PCLXL,POSTSCRIPT;", "generic-pcl-color"},
            {0x04f9, 0, "MFG:Brother;MDL:HL-2400CeN;", "generic-pcl-color"},
            {0x04f9, 0, "MFG:Other;MDL:HL-4040CN;", NULL},
            {0x04f9, 0, "MFG:Brother;MDL:HL-1050 series;CMD:PCL5,PJL,PCLXL;", "generic-pclxl"},
            {0x04f9, 0, "MFG:Other;MDL:HL-1450;", NULL},
            {0x03f0, 0x1111, "MFG:HP;CMD:PJL,MLC,BIDI-ECP,PCLXL,PCL,PDF,POSTSCRIPT;MDL:LaserJet Pro M402;",
             "generic-pclxl"},
            {0x03f0, 0x222a, "", "hp-laserjet-m125-m126"},
            {0x03f0, 0x222a, "MFG:Hewlett-Packard;MDL:HP LaserJet Pro MFP M126a;CMD:PJL,PCLMS;", "hp-laserjet-m125-m126"},
            {0x03f0, 0x222a, "MFG:HP;MDL:LaserJet Pro MFP M125nw;CMD:HBPL1;", "hp-laserjet-m125-m126"},
            {0x03f0, 0x222a, "MFG:HP;MDL:LaserJet Pro MFP M126ax;CMD:PCLMS;", "generic-pclm"},
            {0x03f0, 0x222a, "MFG:Other;MDL:LaserJet Pro MFP M126a;CMD:PCLMS;", "generic-pclm"},
            {0x03f0, 0x222a, "MDL:LaserJet Pro MFP M126a;CMD:PCLXL;", "generic-pclxl"},
            {0x03f0, 0x232a, "MDL:LaserJet Pro MFP M126a;CMD:PCLMS;", "generic-pclm"},
            {0x04a9, 0x222a, "MFG:HP;MDL:LaserJet Pro MFP M126a;CMD:PCLMS;", "generic-pclm"},
            // Customer USB PID and HPLIP's shared M153/M154 identity.
            {0x03f0, 0xae2a, "", "hp-color-laserjet-m153-m154"},
            {0x03f0, 0xae2a, "MFG:HP;MDL:HP ColorLaserJet M153-M154;CMD:PJL,PCLXL,PCL,PCLMS;", "hp-color-laserjet-m153-m154"},
            {0x03f0, 0xae2a, "MFG:Hewlett-Packard;MDL:Color LaserJet Pro M154a;CMD:PCL 6;", "hp-color-laserjet-m153-m154"},
            {0x03f0, 0, "MFG:HP;MDL:HP Color LaserJet Pro M154a;CMD:PCLXL;", "hp-color-laserjet-m153-m154"},
            {0x03f0, 0xae2a, "MFG:HP;MDL:LaserJet Pro M402;CMD:PCLXL;", "generic-pclxl"},
            {0x03f0, 0xae2a, "MFG:Other;CMD:PCLXL;", "generic-pclxl"},
            {0x03f0, 0xae2a, "MFG:HP;MDL:Color LaserJet Pro M154a;CMD:PJL,PCLMS;", "generic-pclm"},
            {0x03f0, 0xae2a, "MFG:HP;CMD:Not PCLXL;", NULL},
            {0x03f0, 0xae2a, "MFG:HP;MDL:Color LaserJet Pro M154ax;CMD:PCLXL;", "generic-pclxl-color"},
            {0x1234, 0xae2a, "MFG:HP;MDL:Color LaserJet Pro M154a;CMD:PCLXL;", "generic-pclxl-color"},
            {0x0482, 0x0600, "MANUFACTURER:Kyocera;COMMAND SET:PCL 6,PostScript 3;MODEL:ECOSYS P2040dn;",
             "generic-pclxl"},
            {0x23ab, 0x0001, "MFG:Pantum;CMD:PJL,PCLXL,PCL5E;MDL:P2500W;", "generic-pclxl"},
            {0x04f9, 0x0300, "MFG:Brother;CMD:PJL,BR-SCRIPT3,PCL5E;MDL:HL-L2365DW;", "generic-ps"},
            {0x0924, 0x4200, "MFG:Xerox;CMD:POSTSCRIPT,PCL5;MDL:Phaser 3260;", "generic-ps"},
            {0x03f0, 0x2222, "MFG:HP;CMD:PJL,PCL5E,XPS;MDL:LaserJet 1320;", "generic-pcl5e"},
            {0x03f0, 0x3333, "MANUFACTURER:HP;COMMAND SET:PCL;MODEL:LaserJet 2100;", "generic-pcl5e"},
            {0x03f0, 0x3334, "MFG:HP;CMD:PJL,PCLM;MDL:LaserJet M111w;", "generic-pclm"},
            {0x0482, 0x3335, "MFG:TSC;CMD:TSPL2;MDL:TTP-244 Pro;", "thermal-tspl"},
            {0x0a5f, 0x3337, "MFG:Zebra;CMD:ZPL;MDL:ZD421-203dpi;", "thermal-zpl"},
            {0x04b8, 0x3336, "MFG:Gprinter;CMD:ESC/POS;MDL:GP-L80250;", "thermal-escpos-80"},
            {0x04b8, 0x1100, "MFG:EPSON;CMD:ESCPL2,BDC,D4,ESCPR1;MDL:L3150 Series;", "epson-escpr"},
            {0x04e8, 0x3297, "MFG:Samsung;CMD:SPL;MDL:ML-1915;", "samsung-ml1915"},
            {0x04e8, 0x3297, "MFG:Samsung;CMD:SPL;MDL:ML-1910 series;", "samsung-ml191x-252x"},
            {0x04e8, 0x3297, "MFG:Samsung;CMD:SPL;MDL:ML-2525;", "samsung-ml191x-252x"},
            {0x1234, 0x3297, "MFG:Samsung;MDL:ML-1915;", NULL},
            {0x04e8, 0x3297, "MFG:Other;MDL:ML-1915;", NULL},
            {0x04e8, 0x3297, "", "samsung-ml191x-252x"},
            {0x04e8, 0x3297, "MFG:Samsung;CMD:SPL;", "samsung-ml191x-252x"},
            {0x04e8, 0x3297, "MFG:Samsung;MDL:ML-191x 252x Series;CMD:SPL;", "samsung-ml191x-252x"},
            {0x04e8, 0x3297, "MFG:Samsung;MDL:ML-191x Series;CMD:GDI;", "samsung-ml191x-252x"},
            {0x04e8, 0x3297, "MFG:Samsung;MDL:ML-252x Series;CMD:QPDL;", "samsung-ml191x-252x"},
            {0x04e8, 0x3297, "MFG:Samsung;MDL:ML-191x/ML-252x Series;CMD:SPL;", "samsung-ml191x-252x"},
            {0x04e8, 0x3297, "MFG:Samsung;MDL:ML-1660;CMD:SPL;", "samsung-ml191x-252x"},
            {0x04e8, 0x3297, "MFG:Samsung;CMD:PCL6;", "generic-pclxl"},
            {0x04e8, 0x3297, "MFG:Other;", NULL},
            {0x03f0, 0x3297, "MFG:HP;MDL:Laser MFP 130;CMD:SPL;", "generic-spl2"},
            // SPL-C / SPLC is the color family, not the monochrome generic-spl2
            // path. The observed HP Color Laser MFP 178/179 identity stays
            // unmatched so the IPP-over-USB fallback can use URF/PWG.
            {0x03f0, 0xeb2a, "MFG:HP;MDL:HP Color Laser MFP 178 179;CMD:SPLC,URF,FWV,PIC,RDS,AMPV,PWGRaster,EXT,JPEG;", NULL},
            {0x04e8, 0x9991, "MFG:Samsung;CMD:SPLC,FWV;MDL:CLP-310;", NULL},
            {0x03f0, 0xeb2a, "MFG:HP;MDL:HP Color Laser MFP 178 179;CMD:SPLC,PCLXL;", "generic-pclxl-color"},
            {0x04e8, 0x3292, "MFG:Samsung;CMD:SPL,FWV;MDL:ML-1660;", "samsung-ml191x-252x"},
            {0x04e8, 0x3301, "MFG:Samsung;CMD:GDI;MDL:ML-2160;", "samsung-ml191x-252x"},
            // The wider QPDL v3 family shares the ML-191x / ML-252x encoder.
            {0x04e8, 0x9991, "MFG:Samsung;CMD:SPL;MDL:ML-2525W Series;", "samsung-ml191x-252x"},
            {0x04e8, 0x9992, "MFG:Samsung;CMD:SPL;MDL:ML-2580;", "samsung-ml191x-252x"},
            {0x04e8, 0x9993, "MFG:Samsung;CMD:SPL;MDL:ML-3050;", "samsung-ml191x-252x"},
            {0x04e8, 0x9994, "MFG:Samsung;CMD:SPL;MDL:ML-3310ND;", "samsung-ml191x-252x"},
            {0x04e8, 0x9995, "MFG:Samsung;CMD:SPL;MDL:SCX-3200;", "samsung-ml191x-252x"},
            {0x04e8, 0x9996, "MFG:Samsung;CMD:SPL;MDL:SCX-3400;", "samsung-ml191x-252x"},
            {0x04e8, 0x9997, "MFG:Samsung;CMD:SPL;MDL:SCX-4600;", "samsung-ml191x-252x"},
            {0x04e8, 0x9998, "MFG:Samsung;CMD:SPL;MDL:SCX-4623F;", "samsung-ml191x-252x"},
            {0x04e8, 0x9999, "MFG:Samsung;CMD:SPL;MDL:SCX-5530FN;", "samsung-ml191x-252x"},
            // QPDL v2 siblings must stay on generic-spl2.
            {0x04e8, 0x3297, "MFG:Samsung;CMD:SPL;MDL:ML-1640;", "generic-spl2"},
            {0x04e8, 0x3297, "MFG:Samsung;CMD:SPL;MDL:ML-2010;", "generic-spl2"},
            // Xerox QPDL v3 rebadges use the same encoder; like-brand names
            // with another protocol keep the protocol-based choice.
            {0x0924, 0x9991, "MFG:Xerox;CMD:SPL;MDL:Phaser 3140;", "xerox-phaser-3140"},
            {0x0924, 0x9992, "MFG:Xerox;CMD:QPDL;MDL:Phaser 3155 Series;", "xerox-phaser-3140"},
            {0x0924, 0x4200, "MFG:Xerox;CMD:POSTSCRIPT,PCL5;MDL:Phaser 3140;", "generic-ps"},
            {0x03f0, 0x9991, "MFG:Xerox;CMD:SPL;MDL:Phaser 3140;", "generic-spl2"},
            // Dell B1160 / B1163 / B1165 are ML-2160 / SCX-3400 rebadges.
            {0x413c, 0x523c, "MFG:Dell;CMD:SPL;MDL:B1165nfw Mono MFP;", "dell-b1163"},
            {0x413c, 0x523d, "MFG:Dell;CMD:SPL;MDL:B1163w Mono MFP;", "dell-b1163"},
            {0x413c, 0x9991, "MFG:Dell;CMD:SPL;MDL:B1160 Mono Laser Printer;", "dell-b1163"},
            {0x413c, 0x9992, "MFG:Dell;CMD:PCL6;MDL:B1163 Mono MFP;", "generic-pclxl"},
            {0x0924, 0x4201, "MFG:Xerox;CMD:QPDL;MDL:Phaser 3020;", "generic-spl2"},
            {0x04e8, 0x3441, "MFG:Samsung;CMD:PCL6,SPL,FWV;MDL:SL-M2870;", "generic-pclxl"},
            {0x03f0, 0x2b17, "", "hp-zjstream"},
            {0x03f0, 0x2b17, "MFG:Hewlett-Packard;MDL:HP LaserJet 1020 Plus;CMD:ZJS;", "hp-zjstream"},
            {0x03f0, 0x4117, "MFG:Hewlett-Packard;MDL:HP LaserJet 1018;", "hp-zjstream-1018"},
            {0x03f0, 0x1317, "", "hp-zjstream-1018"},
            {0x03f0, 0x2c17, "", "hp-zjstream-1018"},
            {0x03f0, 0x2d17, "", "hp-zjstream-1018"},
            {0x03f0, 0x2d17, "MFG:Hewlett-Packard;MDL:HP LaserJet 1022n;CMD:ZJS;", "hp-zjstream-1018"},
            {0x03f0, 0x3017, "", "hp-zjstream-1018"},
            {0x03f0, 0x3017, "MFG:Hewlett-Packard;MDL:HP LaserJet 1022nw;CMD:ZJS;", "hp-zjstream-1018"},
            {0x03f0, 0x5817, "", "hp-zjstream-1018"},
            // The classic ZjStream family is USB-identity bound: an unknown PID
            // must not be unlocked by a model name or an ACL command set.
            {0x03f0, 0x9999, "MFG:Hewlett-Packard;CMD:ACL;MDL:HP LaserJet 1020;", NULL},
            {0x03f0, 0x9999, "MFG:Hewlett-Packard;MDL:HP LaserJet 1022;", NULL},
            {0x03f0, 0x002a, "", "hp-zjstream-pro"},
            {0x03f0, 0x102a, "MFG:Hewlett-Packard;MDL:HP LaserJet Professional P1102w;", "hp-zjstream-pro"},
            {0x03f0, 0x042a, "", "hp-zjstream-pro"},
            // The Pro family is USB-identity bound too: an unknown PID must not
            // be unlocked by a model name.
            {0x03f0, 0x9999, "MFG:Hewlett-Packard;MDL:HP LaserJet Professional P1566;", NULL},
            {0x03f0, 0x9999, "MFG:Hewlett-Packard;MDL:HP LaserJet Professional P1606dn;", NULL},
            {0x03f0, 0x9999, "MFG:Hewlett-Packard;MDL:HP LaserJet Professional M1136 MFP;", NULL},
            {0x04a9, 0x2676, "", "canon-capt"},
            {0x04a9, 0x266a, "", "canon-capt-lbp3000"},
            {0x04a9, 0x26da, "", "canon-capt-v3"},
            {0x04a9, 0x26db, "", "canon-capt-v3"},
            {0x04a9, 0x271a, "", "canon-capt-lbp6000"},
            {0x04a9, 0x9999, "MFG:Canon;CMD:CAPT;MDL:LBP2900;", "canon-capt"},
            {0x04a9, 0x9998, "MFG:Canon;MDL:LBP3000;", "canon-capt-lbp3000"},
            {0x04a9, 0x9997, "MFG:Canon;CMD:CAPT;MDL:LBP3010;", "canon-capt-v3"},
            {0x04a9, 0x9996, "MFG:Canon;MDL:LBP3018;", "canon-capt-v3"},
            {0x04a9, 0x9995, "MFG:Canon;MDL:LBP6018;", "canon-capt-lbp6000"},
            {0x04a9, 0x9994, "MFG:Canon;CMD:CAPT;MDL:LBP9999;", "canon-capt"},
            {0x03f0, 0x9993, "MFG:HP;CMD:CAPT;MDL:Other;", NULL},
            {0x03f0, 0x8c4a, "MFG:HP;CMD:SPL,QPDL;MDL:HP Laser 107w;", "hp-qpdl3-jbig1"},
            {0x03f0, 0xf32a, "MFG:HP;CMD:SPL,QPDL;MDL:HP Laser MFP 136w;", "hp-qpdl3-jbig1"},
            // A shared HP PID without an explicit model keeps the reviewed
            // Samsung-derived fallback and must not claim the HP profile.
            {0x03f0, 0x8c4a, "MFG:HP;CMD:SPL,QPDL;MDL:HP Laser 108w;", "samsung-m2020"},
            {0x03f0, 0x1853, "MFG:HP;MDL:DeskJet 2700 series;CMD:IPP;", "hp-deskjet-2700"},
            {0x03f0, 0x1853, "MFG:HP;MDL:DeskJet 2700 series;CMD:PCL3GUI,PJL,JPEG,PCLM,AppleRaster,PWGRaster,DW-PCL;CID:HPDeskjet_P976D;", "hp-deskjet-2700"},
            {0x03f0, 0x1853, "MFG:HP;MDL:HP DeskJet 2722;", "hp-deskjet-2700"},
            {0x03f0, 0x1853, "MFG:HP;MDL:LaserJet 1020;", NULL},
            {0x03f0, 0x1853, "MFG:Canon;MDL:DeskJet 2722;", NULL},
            {0x03f0, 0x1234, "MFG:HP;MDL:HP DeskJet 2722 All-in-One Printer;CMD:PCL3GUI,PWGRaster;", "hp-deskjet-2700"},
            {0x03f0, 0x1234, "MFG:HP;MDL:DeskJet 2722;CMD:PCL3GUI;", NULL},
            {0x03f0, 0x1234, "MFG:HP;MDL:DeskJet 27220;CMD:PWGRaster;", NULL},
            {0x04a9, 0x1234, "MFG:HP;MDL:DeskJet 2722;CMD:PWGRaster;", NULL},
            {0x03f0, 0x8f2a, "MFG:HP;MDL:HP LaserJet M15w;CMD:IPP;", "hp-m15w"},
            {0x03f0, 0x3d17, "", "hp-xqx"},
            {0x03f0, 0x3e17, "", "hp-xqx"},
            {0x03f0, 0x4817, "", "hp-xqx"},
            {0x03f0, 0x4917, "", "hp-xqx"},
            {0x03f0, 0x3f17, "", "hp-xqx"},
            {0x03f0, 0x3b17, "", "hp-xqx"},
            {0x03f0, 0x052a, "", "hp-xqx"},
            // XQX needs cold-boot firmware OnePrint cannot deliver, so an
            // unknown PID must not be unlocked by CMD:XQX or a model name.
            {0x03f0, 0x9992, "MFG:Hewlett-Packard;CMD:XQX;MDL:HP LaserJet P1006;", NULL},
            // IEEE 1284 formatting variations must not hide known capabilities.
            {0x04a9, 0x9990, "\t mFg \t: Canon \t; mDl : iP2700 series \r;", "canon-ip2700"},
            {0x04f9, 0x9990, " manufacturer : Brother ; model : MFC-7360 ;", "brother-mfc7360"},
            {0x0924, 0x9990, "mfg:Xerox;command set : Adobe PostScript 3 ;model:Phaser 4510B;", "generic-ps"},
            {0x0924, 0x9990, "MFG:Xerox;CMD:Adobe Level 3 PostScript;MDL:Phaser 8200B;", "generic-ps"},
            {0x0482, 0x9990, "MFG:Kyocera;CMD:PostScript Emulation;MDL:FS-1020D;", "generic-ps"},
            {0x043d, 0x9990, "MFG:Lexmark;CMD:PCL 6 Emulation;MDL:E120n;", "generic-pclxl"},
            {0x043d, 0x9990, "MFG:Lexmark;CMD:PCL 5 Emulation;MDL:Optra E321;", "generic-pcl5e"},
            // A model alone cannot override another vendor's USB identity.
            {0x03f0, 0x9990, "MDL:iP2700 series;", NULL},
            {0x03f0, 0x9990, "MFG:Canon;MDL:iP2700 series;", NULL},
            // Reject field-key prefixes, ambiguous partial names and protocol lookalikes.
            {0x0924, 0x9990, "MFG:Xerox;COMMAND SET EXTRA:Adobe PostScript 3;", NULL},
            {0x0924, 0x9990, "MFG:Xerox;CMD:Not Adobe PostScript 3;", NULL},
            {0x0924, 0x9990, "MFG:Xerox;CMD:Adobe PostScript 3 XYZ;", NULL},
            {0x0924, 0x9990, "MFG:Xerox;CMD:PostScript Le;", NULL},
            {0x043d, 0x9990, "MFG:Lexmark;CMD:PCL 6 Emulation XYZ;", NULL},
            {0x04b8, 0x003b, "", NULL},
            // DeskJet 2130 is an explicit PCL3GUI inkjet profile. It must
            // select the tested colour host-raster encoder, while unrelated
            // PCL3GUI identities remain unmatched below.
            {0x03f0, 0x4444, "MFG:HP;CMD:LDL,MLC,PML,PCL3GUI;MDL:DeskJet 2130;", "hp-deskjet1110"},
            {0x03f0, 0x4446, "MFG:HP;CMD:PCL3GUI,PJL;MDL:DeskJet 2135;", "hp-deskjet1110"},
            {0x03f0, 0x2654, "MFG:HP;MDL:DeskJet 1200 series;CMD:PCL3GUI,PJL,Automatic,DW-PCL,DESKJET,DYN;", "hp-deskjet1110"},
            {0x03f0, 0x2655, "MFG:HP;MDL:DeskJet Ink Advantage 1200 series;CMD:PCL3GUI,PJL;", "hp-deskjet1110"},
            // Legacy PCL5 DeskJet 1200C and non-PCL3GUI lookalikes must never match hp-deskjet1110.
            {0x03f0, 0x0104, "MFG:HP;MDL:DeskJet 1200C;CMD:MLC,PCL,PJL;", "generic-pcl5e"},
            // Never falsely map an unrelated inkjet PCL3GUI identity.
            {0x03f0, 0x4447, "MFG:HP;CMD:PCL3GUI;MDL:DeskJet 930C;", NULL},
            {0x03f0, 0x4445, "MFG:HP;CMD:PCL3,DYN;MDL:DeskJet 930C;", NULL},
            {0x04f9, 0x5555, "MFG:Brother;CMD:XPS;MDL:Some XPS Printer;", NULL},
            {0x04b8, 0x0800, "MFG:EPSON;CMD:ESCPL2,BDC,D4;MDL:L3110 Series;", NULL},
            // Fleet compatibility & mismatch regression cases
            {0x03f0, 0x112a, "MFG:Hewlett-Packard;MDL:HP LaserJet CP 1025;CMD:ZJS,URF,PCLm,PJL,ACL,HTTP;", "hp-cp1025-color"},
            {0, 0, "MFG:Hewlett-Packard;MDL:HP LaserJet CP 1025;CMD:ZJS,URF,PCLm;", "hp-cp1025-color"},
            {0x03f0, 0x0c17, "", "generic-pclxl"},
            {0x03f0, 0x9999, "", NULL},
            {0x03f0, 0x0c17, "MFG:Hewlett-Packard;MDL:hp LaserJet 1010;CMD:PJL,MLC,BIDI-ECP,DW-PCL;", "generic-pclxl"},
            {0, 0, "MFG:Hewlett-Packard;MDL:hp LaserJet 1010;CMD:PJL,MLC,BIDI-ECP,DW-PCL;", "generic-pclxl"},
            {0x03f0, 0x4448, "MFG:HP;MDL:DeskJet 930C;CMD:PCL3GUI,DW-PCL;", NULL},
            {0x17ef, 0x5423, "MFG:Lenovo;MDL:LJ2205;CMD:PJL,HBP;", "generic-brlaser"},
            {0x17ef, 0x561e, "MFG:Lenovo;MDL:M7655DHF;CMD:PJL,HBP;", NULL},
            {0x17ef, 0x560a, "MFG:Lenovo;MDL:M7650DF;CMD:PJL,PCL,PCLXL,HBP;", "generic-pclxl"},
            {0x17ef, 0x5629, "MFG:Lenovo;MDL:M7206;CMD:PJL,XL2HB;", NULL},
            {0x04b8, 0x006a, "MFG:EPSON;MDL:LQ-730KII;CMD:ESCPL2K,PRPXL24,OKI5530SC,BDC,D4;", "epson-lq630k"},
            {0x04b8, 0x006a, "", NULL},
            {0x04b8, 0x006a, "MFG:EPSON;MDL:LQ-730KII;CMD:ESCPR;", NULL},
            {0x04b8, 0x08d2, "MFG:EPSON;MDL:L360 Series;CMD:ESCPL2,BDC,D4,D4PX;", "epson-escp2"},
            {0x04a9, 0x2774, "MFG:Canon;MDL:MF4700 Series XPS;CMD:LIPSLX,CPCA;", "canon-ufrii-jbig600"},
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            const printer_driver_t *d = printer_driver_match(cases[i].vid, cases[i].pid, cases[i].device_id);
            const char *got = d ? d->id : NULL;
            CHECK(cases[i].want ? got && !strcmp(got, cases[i].want) : !got, "match %04x:%04x \"%s\": %s, expected %s",
                  cases[i].vid, cases[i].pid, cases[i].device_id, got ? got : "none",
                  cases[i].want ? cases[i].want : "none");
        }
        // CMD storage is bounded. A value too long to fit must not be matched by its prefix.
        char long_id[512];
        snprintf(long_id, sizeof(long_id), "MFG:Xerox;CMD:POSTSCRIPT%0300d;", 0);
        CHECK(!printer_driver_match(0x0924, 0x9990, long_id), "truncated command values are never capabilities");
        const printer_driver_t *hp154 = printer_driver_find("hp-color-laserjet-m153-m154");
        CHECK(hp154 && hp154->color && !hp154->scanner && printer_driver_has_dpi(hp154, 600),
              "M154 uses a color, print-only profile with 600 dpi");
        const printer_driver_t *hp126 = printer_driver_find("hp-laserjet-m125-m126");
        CHECK(hp126 && !hp126->color && !hp126->scanner && hp126->nresolutions == 1 &&
              printer_driver_has_dpi(hp126, 600), "HP M125/M126: known 600 dpi monochrome, no scan backend");
        CHECK(hp126 && printer_driver_match_usb(0x03f0, 0x222a, "CMD:PCLMS;", "HP LaserJet Pro MFP M126a") == hp126,
              "HP M125/M126: match from USB product");
        CHECK(printer_driver_match_usb(0x03f0, 0x222a, "CMD:PCLMS;", "HP LaserJet Pro MFP M127fn") ==
              printer_driver_find("generic-pclm"), "HP M125/M126: reject contradictory product");
        CHECK(hp154 && printer_driver_match_usb(0x03f0, 0xae2a, NULL, "HP Color LaserJet Pro M154a") == hp154,
              "M154 USB product fallback");
        CHECK(printer_driver_match_usb(0x03f0, 0xae2a, "CMD:PCLXL;", "HP LaserJet Pro M402") == printer_driver_find("generic-pclxl"),
              "conflicting USB product cannot be forced to M154 color by PID");
        CHECK(printer_driver_match_usb(0x03f0, 0xae2a, "MFG:HP;MDL:LaserJet Pro M402;CMD:PCLXL;", "HP Color LaserJet Pro M154a") == printer_driver_find("generic-pclxl"),
              "conflicting IEEE model overrides USB product");
        const printer_driver_t *family = printer_driver_find("samsung-ml191x-252x");
        CHECK(family && !family->scanner && printer_driver_match_usb(0x04e8, 0x3297, "", "Samsung ML-191x Series") == family,
              "Samsung family USB product fallback");
        CHECK(printer_driver_match_usb(0x04e8, 0x3297, "MDL:ML-1640;CMD:SPL;", "Samsung ML-191x Series") == printer_driver_find("generic-spl2"),
              "explicit conflicting model takes priority over family USB product");
        CHECK(!printer_driver_match_usb(0x03f0, 0x3297, "", "Samsung ML-191x Series"), "foreign VID is never Samsung family");
        const printer_driver_t *b = printer_driver_find("brother-mfc7360");
        CHECK(b && printer_driver_match_usb(0x04f9, 0, "", "Brother MFC-7360") == b, "Brother USB product fallback");
        CHECK(!printer_driver_match_usb(0x03f0, 0, "", "Brother MFC-7360"), "foreign VID is never a Brother");
    CHECK(!printer_driver_match_usb(0x04f9, 0, "MFG:Brother;CMD:HBP;MDL:DCP-T226;", "Brother DCP-T226"),
          "Brother T226 never inherits the laser encoder");
        CHECK(printer_driver_match_usb(0x04f9, 0, "MDL:MFC-7365DN;", "Brother MFC-7360") ==
                  printer_driver_find("brother-hl2240"),
              "conflicting USB product does not override the HBP model");
        const printer_driver_t *c = printer_driver_find("canon-mg2500");
        CHECK(c && c->scanner && c->color && printer_driver_match_usb(0x04a9, 0, "", "Canon PIXMA MG2580S") == c,
              "MG2580S falls back to the Canon MG2500 print + scan profile");
        CHECK(!printer_driver_match_usb(0x04a9, 0, "MDL:MG3600 series;", "Canon PIXMA MG2580S"), "conflicting Canon identity");
        CHECK(!printer_driver_match_usb(0x03f0, 0, "", "Canon PIXMA MG2580S"), "foreign VID is never MG2580S");
        const char *g3010_id = "MFG:Canon;MDL:G3010 series;CMD:IVEC;";
        const char *g3010 = printer_usb_scan_model(NULL, 0x04a9, 0x183b, g3010_id, "Canon G3810");
        CHECK(g3010 && !strcmp(g3010, "Canon G3010 series"), "G3810 matches the G3010 scanner separately");
        CHECK(g3010 && printer_usb_scan_model(NULL, 0x04a9, 0x183b, NULL, NULL), "G3010 PID fallback");
        CHECK(printer_usb_scan_model(NULL, 0x04a9, 0x183b, "", "Canon PIXMA G3810"), "G3810 USB product");
        const printer_driver_t *ivec = printer_driver_find("canon-g3010-ivec");
        CHECK(ivec && printer_driver_match_usb(0x04a9, 0x183b, g3010_id, "Canon G3810") == ivec, "G3810 IVEC");
        CHECK(ivec && printer_driver_match_usb(0x04a9, 0x183b, "MFG:Canon;MDL:G3010;CMD:BJL,BJRaster3,IVEC;", NULL) == ivec,
              "G3010 uses IVEC PWG, not old BJ raster");
        CHECK(!printer_driver_match_usb(0x04a9, 0x183b, "MDL:G2010;CMD:IVEC;", "Canon G3810"), "G3810 model conflict");
        CHECK(!printer_driver_match_usb(0x04a9, 0x183b, "CMD:PCL;", "Canon G3810"), "G3810 language conflict");
        CHECK(!printer_usb_scan_model(NULL, 0x04a9, 0x183b, "MDL:G2010 series;", "Canon G3810"), "conflicting G3010 model");
        CHECK(!printer_usb_scan_model(NULL, 0x04a9, 0x183b, "MFG:HP;", "Canon G3810"), "conflicting G3010 manufacturer");
        CHECK(!printer_usb_scan_model(NULL, 0x04a9, 0x183b, "", "Canon G3010X"), "no G3010 prefix guess");
        CHECK(!printer_usb_scan_model(NULL, 0x04a9, 0x183a, g3010_id, "Canon G3810"), "no G2010 PID alias");
        CHECK(!printer_usb_scan_model(NULL, 0x03f0, 0x183b, g3010_id, "Canon G3810"), "no foreign VID alias");
        CHECK(c && printer_usb_scan_model(c, 0x04a9, 0x176d, NULL, NULL) == c->make_model, "existing MG scanner profile");
        const printer_driver_t *tank = printer_driver_find("canon-g1010");
        CHECK(tank && strstr(tank->make_model, "experimental"), "tank candidate is labeled experimental");
        CHECK(tank && tank->color && !tank->scanner, "G1810 is a color, print-only ink-tank printer");
        CHECK(tank && printer_driver_match_usb(0x04a9, 0, "", "Canon PIXMA G1810") == tank,
              "G1810 USB product fallback");
        CHECK(!printer_driver_match_usb(0x04a9, 0, "MDL:G2010 series;", "Canon PIXMA G1810"),
              "conflicting tank identity is not overridden by USB product");
        if (tank) {
            airprint_status_t st = {0};
            tank->status(NULL, NULL, "CIR:CL=020,BK=050;", &st);
            CHECK(st.nsupplies == 0, "G1810 must not advertise two cartridge levels as tank measurements");
        }
        const printer_driver_t *ps = printer_driver_find("brother-mfc7470d");
        CHECK(ps && ps->scanner && !ps->color && printer_driver_match_usb(0x04f9, 0, "", "Brother MFC-7470D") == ps,
              "7470D USB product fallback selects BR-Script print only");
        // Verify each profile against its required identity evidence.
        for (int k = 0; printer_drivers[k]; k++) {
            const printer_driver_t *d = printer_drivers[k];
            if (lite_ported(d->id))
                continue;    // ported from oneprint/lite: covered by drivers_host.c
            if (!strcmp(d->id, "epson-l1110-escpr")) {
                CHECK(printer_driver_match(0x04b8,0x00a8,"MFG:EPSON;MDL:L1110 Series;CMD:ESCPL2,ESCPR1;")==d,
                      "L1110 native ESC/P-R");
                CHECK(!printer_driver_match(0x04b8,0x00a8,"MFG:EPSON;MDL:L1110 Series;CMD:ESCPL2K;"),
                      "L1110 requires ESC/P-R");
                continue;
            }
            if (!strcmp(d->id, "aiyin-t300")) {
                CHECK(printer_driver_match(0x353d,0x121a,"MFG:AiYin ;MDL:T300;CMD:TSP;")==d, "T300 TSPL");
                CHECK(!printer_driver_match(0,0,"MFG:AiYin;MDL:T300;CMD:TSP;"), "TSP needs USB identity");
                continue;
            }
            if (!strcmp(d->id, "brother-hbp2260")) {
                CHECK(printer_driver_match(0x04f9,0,"MDL:DCP-7080;CMD:PJL,HBP;")==d, "7080 HBP");
                CHECK(!printer_driver_match(0x04f9,0,"MDL:DCP-7080;CMD:GDI;"), "7080 GDI alone");
                CHECK(printer_driver_match(0x04f9,0x0330,"MFG:Brother;MDL:DCP-7080D;CMD:PJL,HBP;")==d,
                      "7080 shared PID");
                continue;
            }
            if (!strcmp(d->id, "brother-hl2240")) {
                CHECK(printer_driver_match(0x04f9,0,"MFG:Brother;CMD:PJL,HBP;MDL:HL-2240D series;")==d, "2240 HBP");
                CHECK(printer_driver_match(0x04f9,0x0045,"MFG:Brother;CMD:PJL,HBP;MDL:HL-2240;")==d,
                      "2240 shared PID");
                CHECK(!printer_driver_match(0x04f9,0x0045,"MFG:Brother;CMD:GDI;MDL:HL-2240;"),
                      "2240 PID still needs HBP");
                continue;
            }
            if (!strcmp(d->id, "brother-mfc7380")) {
                CHECK(printer_driver_match(0x04f9, 0x036b, "MFG:Brother;MDL:MFC-7380;CMD:PJL,HBP;") == d, "7380 HBP");
                CHECK(!printer_driver_match(0x04f9, 0x036b, "MDL:MFC-7380;CMD:GDI;"), "GDI alone");
                CHECK(!printer_driver_match(0x04f9, 0x036b, "CMD:HBP2;"), "no HBP prefix");
                CHECK(!printer_driver_match(0x04f9, 0x036b, "MDL:MFC-7360;CMD:HBP;"), "conflicting identity");
                CHECK(!printer_driver_match(0x04f9, 0x036b, ""), "missing command set");
                continue;
            }
            if (!strcmp(d->id, "epson-lq630k")) {
                CHECK(printer_driver_match(0x04b8, 0x003e,
                      "MFG:EPSON;MDL:LQ-630K;CMD:ESCPL2K,PRPXL24,OKI5530SC,BDC,D4;") == d, "LQ-630K");
                CHECK(printer_driver_match_usb(0x04b8, 0x003e, "CMD:ESCPL2K;", "EPSON LQ-630K") == d, "USB product");
                CHECK(!printer_driver_match(0x04b8, 0x003e, ""), "no PID-only match");
                CHECK(!printer_driver_match(0x04b8, 0x003e, "MDL:LQ-630K;CMD:ESCPL2KX;"), "no prefix");
                CHECK(!printer_driver_match(0x04b8, 0x003e, "MDL:LQ-630K;CMD:ESCPR;"), "conflicting inkjet");
                CHECK(!printer_driver_match(0x04b8, 0x003e, "MDL:LQ-630KII;CMD:ESCPL2K;"), "other model");
                CHECK(!printer_driver_match(0x1234, 0x003e, "MDL:LQ-630K;CMD:ESCPL2K;"), "other vendor");
                continue;
            }
            if (!strcmp(d->id, "generic-brlaser")) {
                CHECK(printer_driver_match(0x04f9, 0,
                      "MFG:Brother;CMD:PJL,XL2HB;MDL:DCP-1510 series;") == d, "brlaser XL2HB");
                CHECK(printer_driver_match(0x04f9, 0, "MFG:Brother;CMD:PJL;MDL:HL-1430 series;") == d,
                      "brlaser PJL-only model");
                CHECK(printer_driver_match(0x04f9, 0,
                      "MFG:FX;CMD:PJL,PCL,PCLXL,URF;MDL:DocuPrint P265 dw;") == d, "brlaser FX rebadge");
                CHECK(printer_driver_match(0x04f9, 0,
                      "MFG:Lenovo;CMD:PJL,PCL,PCLXL;MDL:LJ2650DN;") == d, "brlaser Lenovo rebadge");
                CHECK(printer_driver_match(0x03f0, 0, "MFG:HP;CMD:PJL,PCL,PCLXL;MDL:HL-5250DN;") ==
                          printer_driver_find("generic-pclxl"),
                      "foreign vendor keeps the protocol fallback");
                continue;
            }
            char id[96];
            snprintf(id, sizeof(id), "MFG:%s;MDL:%s;", d->usb_mfg, d->usb_mdl);
            if (!strcmp(d->id, "hp-zjstream")) {
                // USB-identity bound: a model name alone must never unlock it.
                // Only a caller with no USB identity at all may match by name.
                CHECK(printer_driver_match(0, 0, id) == d,
                      "hp-zjstream: model name matches without USB identity");
                CHECK(!printer_driver_match(0x03f0, 0x9999, id), "hp-zjstream: unknown PID never matches");
                CHECK(!printer_driver_match(0x03f0, 0, id), "hp-zjstream: a VID without PID never matches");
            } else {
                CHECK(printer_driver_match(0, 0, id) == d, "%s: match by \"%s\"", d->id, id);
            }
            if (d->usb_vid && d != ivec)
                CHECK(printer_driver_match(d->usb_vid, d->usb_pid, "") == d, "%s: match by USB id", d->id);
        }
    }

    // Gutenprint-derived legacy PCL profiles: exercise their output paths.
    {
        static const char *const legacy_ids[] = {"generic-pcl2", "generic-pcl3"};
        for (size_t i = 0; i < sizeof legacy_ids / sizeof legacy_ids[0]; i++) {
            const printer_driver_t *d = printer_driver_find(legacy_ids[i]);
            CHECK(d && d->test_page, "%s: test page", legacy_ids[i]);
            if (!d || !d->test_page)
                continue;
            uint32_t got = 0;
            printer_io_t io = {.write = crc_write, .ctx = &got};
            CHECK(d->test_page(d, &io, 300, "REF") == 0, "%s: 300 dpi test page", legacy_ids[i]);
            CHECK(got != 0, "%s: legacy stream content", legacy_ids[i]);
            CHECK(d->test_page(d, &io, 600, "REF") < 0, "%s: 600 dpi rejection", legacy_ids[i]);
        }
        const printer_driver_t *pcl6 = printer_driver_find("generic-pcl6");
        CHECK(pcl6 && pcl6->test_page, "generic-pcl6: test page");
        if (pcl6 && pcl6->test_page) {
            uint32_t got = 0;
            printer_io_t io = {.write = crc_write, .ctx = &got};
            CHECK(pcl6->test_page(pcl6, &io, 300, "REF") == 0, "generic-pcl6: 300 dpi test page");
            CHECK(got != 0, "generic-pcl6: 300 dpi stream content");
            got = 0;
            CHECK(pcl6->test_page(pcl6, &io, 600, "REF") == 0, "generic-pcl6: 600 dpi test page");
            CHECK(got != 0, "generic-pcl6: 600 dpi stream content");
        }
        const printer_driver_t *hl7x0 = printer_driver_find("brother-hl7x0");
        CHECK(hl7x0 && hl7x0->test_page, "brother-hl7x0: test page");
        if (hl7x0 && hl7x0->test_page) {
            uint32_t got = 0;
            printer_io_t io = {.write = crc_write, .ctx = &got};
            CHECK(hl7x0->test_page(hl7x0, &io, 300, "REF") == 0, "brother-hl7x0: 300 dpi test page");
            CHECK(got != 0, "brother-hl7x0: 300 dpi stream content");
            got = 0;
            CHECK(hl7x0->test_page(hl7x0, &io, 600, "REF") == 0, "brother-hl7x0: 600 dpi test page");
            CHECK(got != 0, "brother-hl7x0: 600 dpi stream content");
            CHECK(hl7x0->test_page(hl7x0, &io, 150, "REF") < 0, "brother-hl7x0: 150 dpi rejection");
        }
        const printer_driver_t *pcolor = printer_driver_find("generic-pcl-color");
        CHECK(pcolor && pcolor->test_page && pcolor->color, "generic-pcl-color: test page");
        if (pcolor && pcolor->test_page) {
            uint32_t got = 0;
            printer_io_t io = {.write = crc_write, .ctx = &got};
            CHECK(pcolor->test_page(pcolor, &io, 300, "REF") == 0, "generic-pcl-color: 300 dpi test page");
            CHECK(got != 0, "generic-pcl-color: 300 dpi stream content");
            got = 0;
            CHECK(pcolor->test_page(pcolor, &io, 600, "REF") == 0, "generic-pcl-color: 600 dpi test page");
            CHECK(got != 0, "generic-pcl-color: 600 dpi stream content");
        }
    }

    hp1020_usb_identity_test();
    hp126_failure_test();
    g3810_failure_test();

    printf("selftest: %s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures != 0;
}

static bool parse_usb_id(const char *text, uint16_t *value)
{
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        text += 2;
    size_t len = strlen(text);
    if (!len || len > 4)
        return false;
    for (size_t i = 0; i < len; i++)
        if (!isxdigit((unsigned char)text[i]))
            return false;
    *value = (uint16_t)strtoul(text, NULL, 16);
    return true;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "match")) {
        uint16_t vid, pid;
        if ((argc != 5 && argc != 6) || !parse_usb_id(argv[2], &vid) || !parse_usb_id(argv[3], &pid)) {
            fprintf(stderr, "usage: %s match <vid-hex> <pid-hex> <device-id> [usb-product]\n", argv[0]);
            return 2;
        }
        const printer_driver_t *d = printer_driver_match_usb(vid, pid, argv[4], argc == 6 ? argv[5] : NULL);
        puts(d ? d->id : "none");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "lq630k-testpage")) {
        const printer_driver_t *d = printer_driver_match(0x04b8, 0x003e,
            "MFG:EPSON;MDL:LQ-630K;CMD:ESCPL2K,PRPXL24,OKI5530SC,BDC,D4;");
        if (!d || !d->test_page || strcmp(d->id, "epson-lq630k")) return 1;
        FILE *fp = fopen(argv[2], "wb");
        if (!fp) return 1;
        printer_io_t io = {.write = file_sink, .ctx = fp};
        int rc = d->test_page(d, &io, 180, NULL);
        return fclose(fp) || rc ? 1 : 0;
    }
    if (argc == 4 && !strcmp(argv[1], "driver-probe"))
        return cmd_probe(argv[2], argv[3]);
    if (argc >= 4 && !strcmp(argv[1], "testpage"))
        return cmd_testpage(parse_mode(argv[2]), argv[3]);
    if (argc >= 2 && !strcmp(argv[1], "encode")) {
        bjl_model_id_t model = BJL_MODEL_MG2400;
        if (argc >= 4 && !strcmp(argv[2], "--model")) {
            model = bjl_find_model(argv[3]);
            if (model == BJL_MODEL_COUNT) {
                fprintf(stderr, "unknown model %s\n", argv[3]);
                return 2;
            }
            argc -= 2;
            argv += 2;
        }
        if (argc >= 6)
            return cmd_encode(model, parse_mode(argv[2]), !strcmp(argv[3], "letter") ? BJL_PAPER_LETTER : BJL_PAPER_A4,
                              argv[4], argc - 5, argv + 5);
    }
    if (argc == 4 && !strcmp(argv[1], "hp126-sample") && (!strcmp(argv[2], "a4") || !strcmp(argv[2], "letter")))
        return cmd_hp126_sample(argv[3], !strcmp(argv[2], "letter"));
    if (argc == 3 && !strcmp(argv[1], "hp154-testpage"))
        return cmd_hp154_testpage(argv[2]);
    if (argc >= 2 && !strcmp(argv[1], "selftest"))
        return cmd_selftest();
    fprintf(stderr,
            "usage: %s testpage <300|600> out.prn | encode [--model MG2400] <300|600> <a4|letter> out.prn page.raw... "
            "| driver-probe <id> <out.prn> | hp126-sample <a4|letter> <out.prn> | hp154-testpage <out.prn> | selftest | match <vid-hex> <pid-hex> <device-id> [usb-product]\n",
            argv[0]);
    return 2;
}
