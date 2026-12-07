// Host tests of the scanner code: the pixma protocol against the emulated
// scanner, and the JPEG encoder (decoded and compared by tools/check_jpeg.py).
//
//   ./scan_host selftest
//   ./scan_host jpeg <dpi> <w> <h> <quality> out.jpg out.ppm   test page area, encoder only
//   ./scan_host scan <dpi> <a4|letter> out.jpg out.ppm         full pipeline: protocol + encoder
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fake_scanner.h"
#include "../src/usb_scan_wait.h"
#include "jpeg_enc.h"
#include "pixma_scan.h"

static int s_fail;

#define CHECK(cond, ...)                                                                                 \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                  \
            printf(__VA_ARGS__);                                                                         \
            printf("\n");                                                                                \
            s_fail++;                                                                                    \
        }                                                                                                \
    } while (0)

// --- line sink that checks the pixels against the test page

typedef struct {
    int dpi, x, y, w;
    int lines, mismatches;
    int stop_after;             // > 0: ask to stop after this many lines
    FILE *ppm;
    jpeg_enc_t *jpeg;
} sink_t;

static int check_line(void *user, int y, const uint8_t *rgb)
{
    sink_t *s = user;
    if (y != s->lines)
        s->mismatches++;
    for (int i = 0; i < s->w; i++) {
        uint8_t ref[3];
        fake_scanner_pixel(s->dpi, s->x + i, s->y + y, ref);
        if (memcmp(ref, rgb + 3 * i, 3) != 0) {
            s->mismatches++;
            break;
        }
    }
    s->lines++;
    if (s->ppm)
        fwrite(rgb, 3, (size_t)s->w, s->ppm);
    if (s->jpeg && jpeg_enc_add_line(s->jpeg, rgb) < 0)
        return 1;
    return s->stop_after && s->lines >= s->stop_after;
}

static int run(fake_scanner_t *f, pixma_params_t p, sink_t *s, volatile bool *cancel)
{
    s->dpi = p.dpi;
    s->x = p.x;
    s->y = p.y;
    s->w = p.w;
    s->lines = s->mismatches = 0;
    pixma_io_t io = fake_scanner_io(f);
    return pixma_scan(&io, &p, check_line, s, cancel);
}

static void expect_closed(fake_scanner_t *f, const char *what)
{
    CHECK(f->resp_pos == f->resp_len, "%s: final reply left unread", what);
    CHECK(!f->job_open && !f->session_open, "%s: scanner left with job %d session %d", what, f->job_open,
          f->session_open);
    CHECK(f->errors == 0, "%s: %d protocol violations, first: %s", what, f->errors, f->error);
}

// --- JPEG output to a file

static int file_write(void *user, const uint8_t *data, size_t len)
{
    return fwrite(data, 1, len, user) == len ? 0 : -1;
}

typedef struct {
    uint8_t *data;
    size_t len, cap;
} mem_t;

static int mem_write(void *user, const uint8_t *data, size_t len)
{
    mem_t *m = user;
    if (m->len + len > m->cap) {
        m->cap = (m->len + len) * 2;
        m->data = realloc(m->data, m->cap);
    }
    memcpy(m->data + m->len, data, len);
    m->len += len;
    return 0;
}

// ---------------------------------------------------------------------------

// A controller which accepts the first job command but never completes
// bulk OUT, or never returns its reply. No real clock or USB hardware.
typedef struct {
    scan_wait_t pending;
    int writes, polls, submits, mode;
    volatile bool cancel;
    const char *stage;
    bool failed;
} lost_cb_t;

static void remember_stage(void *ctx, const char *name)
{
    lost_cb_t *v = ctx;
    if (name && !v->failed) v->stage = name;
    if (!name) v->failed = true;
}
static int lose_write(void *ctx, const uint8_t *data, size_t n, int ms)
{
    lost_cb_t *v = ctx;
    v->writes++;
    if (v->mode != 0) return (int)n;
    scan_wait_submitted(&v->pending, 0x07, n);
    return PIXMA_ETIMEDOUT;
}
static int lose_read(void *ctx, uint8_t *buf, size_t n, int ms)
{
    lost_cb_t *v = ctx;
    scan_wait_action_t act = scan_wait_next(&v->pending, 0x88, n);
    if (act == SCAN_WAIT_CONFLICT) return PIXMA_EIO;
    if (act == SCAN_WAIT_SUBMIT) {
        scan_wait_submitted(&v->pending, 0x88, n);
        ++v->submits;
    }
    ++v->polls;
    if (v->mode == 2) v->cancel = true;
    return PIXMA_ETIMEDOUT;
}
static void test_missing_callback(void)
{
    pixma_params_t p = {.dpi=150, .w=32, .h=8};
    sink_t sink = {0};
    for (int mode=0; mode<3; mode++) {
        lost_cb_t v = {.mode=mode};
        pixma_io_t io = {.ctx=&v, .write=lose_write, .read=lose_read, .phase=remember_stage};
        int rc = pixma_scan(&io, &p, check_line, &sink, &v.cancel);
        CHECK(rc == (mode==2 ? PIXMA_ECANCELED : PIXMA_ETIMEDOUT), "missing callback: result %d",rc);
        CHECK(v.failed && v.stage && !strcmp(v.stage,"StartJob") && !sink.lines, "wrong failure stage/lines");
        CHECK(v.writes==1 && v.submits==(mode!=0) && v.polls==(mode==0 ? 0 : mode==2 ? 1 : 8), "replay or unbounded wait");
        CHECK(scan_wait_next(&v.pending,0x07,300)==SCAN_WAIT_CONFLICT, "OUT over outstanding URB");
        CHECK(scan_wait_next(&v.pending,0x88,512)==SCAN_WAIT_CONFLICT, "different read over outstanding URB");
        scan_wait_complete(&v.pending); // late completion or disconnect callback
        CHECK(scan_wait_next(&v.pending,0x88,512)==SCAN_WAIT_SUBMIT, "completed URB not released");
    }
}

// Wrap the protocol emulator with the same wait-by-length rule as the
// ESP32. Cancel while either the first read or the short final read is live.
typedef struct {
    fake_scanner_t dev;
    pixma_io_t io;
    scan_wait_t pending;
    volatile bool cancel;
    bool in_image, block, quarantined, inject, injected, invalid_header;
    unsigned image_reads, forbidden_io, matched_polls;
    unsigned fault_at;
    uint64_t wait_ms;
} scan_cleanup_t;

static int cleanup_write(void *ctx, const uint8_t *data, size_t n, int ms)
{
    scan_cleanup_t *c = ctx;
    if (c->pending.ep || c->quarantined) {
        c->forbidden_io++;
        return PIXMA_EIO;
    }
    c->in_image = n == 16 && data[0] == 0xd4 && data[1] == 0x20;
    return c->io.write(c->io.ctx, data, n, ms);
}

static int cleanup_read(void *ctx, uint8_t *data, size_t n, int ms)
{
    scan_cleanup_t *c = ctx;
    scan_wait_action_t act = scan_wait_next(&c->pending, 0x88, n);
    if (act == SCAN_WAIT_CONFLICT || c->quarantined ||
        (c->in_image && c->dev.resp_pos == c->dev.resp_len)) {
        c->forbidden_io++;
        return PIXMA_EIO;
    }
    if (c->in_image && act == SCAN_WAIT_SUBMIT && ++c->image_reads == c->fault_at && c->inject) {
        scan_wait_submitted(&c->pending, 0x88, n);
        c->cancel = c->injected = true;
        c->inject = false;
        return PIXMA_ETIMEDOUT;
    }
    if (act == SCAN_WAIT_SAME_IN) {
        c->matched_polls++;
        if (c->block) {
            c->wait_ms += (uint64_t)ms;
            return PIXMA_ETIMEDOUT;
        }
        scan_wait_complete(&c->pending);
    }
    int r = c->io.read(c->io.ctx, data, n, ms);
    if (c->in_image && c->invalid_header && c->image_reads == 1 && r == PIXMA_READ_CHUNK)
        memset(data + 12, 0xff, 4); // invalid image length with a full IN and an unread tail
    return r;
}

static uint64_t cleanup_now(void *ctx)
{
    scan_cleanup_t *c = ctx;
    return c->dev.simulated_ms + c->wait_ms;
}

static void cleanup_sleep(void *ctx, int ms)
{
    scan_cleanup_t *c = ctx;
    c->io.sleep_ms(c->io.ctx, ms);
}

static void cleanup_unsynced(void *ctx)
{
    ((scan_cleanup_t *)ctx)->quarantined = true;
}

static void test_image_cleanup(void)
{
    pixma_params_t p = {.dpi=150, .w=500, .h=50};
    for (unsigned mode = 0; mode < 5; mode++) {
        scan_cleanup_t c = {.fault_at=mode == 0 ? 1 : 2, .inject=mode < 3, .block=mode == 2,
                            .invalid_header=mode == 4};
        int init = fake_scanner_init(&c.dev, 0);
        CHECK(init == 0, "scan cleanup fixture allocation failed");
        if (init != 0) continue;
        c.io = fake_scanner_io(&c.dev);
        pixma_io_t io = {.ctx=&c, .write=cleanup_write, .read=cleanup_read,
                         .sleep_ms=cleanup_sleep, .now_ms=cleanup_now, .unsynced=cleanup_unsynced};
        sink_t sink = {.dpi=p.dpi, .w=p.w, .stop_after=mode == 3 ? 6 : 0};
        int r = pixma_scan(&io, &p, check_line, &sink, &c.cancel);
        CHECK(r == (mode == 4 ? PIXMA_EPROTO : PIXMA_ECANCELED) && !c.forbidden_io && !c.dev.errors,
              "cleanup mode %u: rc %d, %u invalid I/O, %d protocol errors", mode, r, c.forbidden_io, c.dev.errors);
        CHECK(c.injected == (mode < 3), "cleanup mode %u did not inject expected fault", mode);
        if (mode == 2) {
            CHECK(c.pending.ep && c.quarantined && c.wait_ms == 2000 && c.matched_polls == 2,
                  "unresolved read was not bounded and quarantined");
        } else if (mode == 4) {
            CHECK(!c.pending.ep && c.quarantined && c.image_reads == 1 && c.dev.resp_pos < c.dev.resp_len,
                  "invalid full header did not quarantine the undelimited reply");
        } else {
            CHECK(!c.pending.ep && !c.quarantined && c.matched_polls == (mode < 2 ? 1u : 0u),
                  "cleanup mode %u: did not poll the exact outstanding read", mode);
            expect_closed(&c.dev, "image cleanup");
            c.cancel = false;
            sink.stop_after = 0;
            sink.lines = 0;
            r = pixma_scan(&io, &p, check_line, &sink, &c.cancel);
            CHECK(r == PIXMA_OK && sink.lines == p.h && !sink.mismatches && !c.forbidden_io,
                  "next scan after cleanup mode %u: %s, %d lines", mode, pixma_strerror(r), sink.lines);
            expect_closed(&c.dev, "next scan after image cleanup");
        }
        fake_scanner_free(&c.dev);
    }
    printf("image cleanup: cancellation, exact late completion, stalled and malformed replies, next scan\n");
}

static void test_protocol(void)
{
    fake_scanner_t f;
    fake_scanner_init(&f, 0);
    sink_t s = {0};

    // whole A4 width at low resolutions, an inner area at 600 dpi
    const pixma_params_t areas[] = {
        {.dpi = 75, .w = 620, .h = 877, .calibrate = true},
        {.dpi = 150, .w = 1240, .h = 1754, .calibrate = true},
        {.dpi = 300, .w = 2480, .h = 3508, .calibrate = true},
        {.dpi = 600, .x = 1000, .y = 2000, .w = 700, .h = 300, .calibrate = true},
        {.dpi = 300, .x = 45, .y = 30, .w = 333, .h = 77},       // x not a multiple of 32
        {.dpi = 150, .x = 1270, .w = 6, .h = 10},                 // right edge, 6 px wide
    };
    int scans = 0;
    for (size_t i = 0; i < sizeof(areas) / sizeof(areas[0]); i++) {
        pixma_params_t p = areas[i];
        int r = run(&f, p, &s, NULL);
        CHECK(r == PIXMA_OK, "scan %zu: %s", i, pixma_strerror(r));
        CHECK(s.lines == p.h, "scan %zu: %d of %d lines", i, s.lines, p.h);
        CHECK(s.mismatches == 0, "scan %zu: %d lines differ from the test page", i, s.mismatches);
        CHECK(f.x == p.x - p.x % 32 && f.wx % 32 == 0 && f.wx >= p.w + p.x % 32, "scan %zu: x %d wx %d", i, f.x, f.wx);
        expect_closed(&f, "scan");
        CHECK(f.ready_polls == (p.calibrate ? 8 : 1), "scan %zu: calibration flag not seen", i);
        CHECK(f.scans == ++scans, "scan %zu: scanner counted %d complete scans", i, f.scans);
        printf("scan %d dpi %dx%d at (%d,%d): ok\n", p.dpi, p.w, p.h, p.x, p.y);
    }

    pixma_params_t small = {.dpi = 150, .x = 100, .y = 100, .w = 500, .h = 300};

    f.busy_starts = 2;      // start session answered "busy" twice
    int r = run(&f, small, &s, NULL);
    CHECK(r == PIXMA_OK && s.lines == small.h, "busy retry: %s, %d lines", pixma_strerror(r), s.lines);
    expect_closed(&f, "busy retry");
    printf("busy scanner, retried: ok\n");

    // Seed 1 puts 10,655 image bytes in the first reply, so stopping
    // during its first transfer leaves a tail on the bulk endpoint.
    f.rng = 1;
    s.stop_after = 1;
    r = run(&f, small, &s, NULL);
    s.stop_after = 0;
    CHECK(r == PIXMA_ECANCELED && s.lines == 1, "stop in multi-transfer reply: %s after %d lines",
          pixma_strerror(r), s.lines);
    expect_closed(&f, "stop with unread image data");

    s.stop_after = 50;      // the consumer stops the scan
    r = run(&f, small, &s, NULL);
    s.stop_after = 0;
    CHECK(r == PIXMA_ECANCELED && s.lines == 50, "stop: %s after %d lines", pixma_strerror(r), s.lines);
    expect_closed(&f, "stop");
    printf("stopped after 50 lines: session closed\n");

    volatile bool cancel = true;    // canceled before it started
    r = run(&f, small, &s, &cancel);
    CHECK(r == PIXMA_ECANCELED && s.lines == 0, "cancel: %s after %d lines", pixma_strerror(r), s.lines);
    expect_closed(&f, "cancel");
    printf("canceled before opening session: job closed\n");

    f.fail_at_block = 4;    // the scanner fails a block
    r = run(&f, small, &s, NULL);
    f.fail_at_block = 0;
    CHECK(r == PIXMA_ECANCELED, "failed block: %s", pixma_strerror(r));
    expect_closed(&f, "failed block");
    printf("scanner error mid-image: %s after %d lines, session closed\n", pixma_strerror(r), s.lines);

    r = run(&f, small, &s, NULL);   // and the next scan works
    CHECK(r == PIXMA_OK && s.lines == small.h && s.mismatches == 0, "after errors: %s", pixma_strerror(r));
    expect_closed(&f, "after errors");

    f.ready_on_interrupt = true;
    r = run(&f, small, &s, NULL);
    CHECK(r == PIXMA_OK && s.lines == small.h && f.status_refreshes == 1,
          "interrupt readiness: %s, %d lines, %u refreshes", pixma_strerror(r), s.lines, f.status_refreshes);
    expect_closed(&f, "interrupt readiness");
    f.suppress_interrupt = true;
    uint64_t start = f.simulated_ms;
    r = run(&f, small, &s, NULL);
    CHECK(r == PIXMA_ETIMEDOUT && s.lines == 0 && f.status_refreshes == 0 && f.simulated_ms - start == 120100,
          "missing calibration interrupt: %s after %d lines, %llu ms", pixma_strerror(r), s.lines,
          (unsigned long long)(f.simulated_ms - start));
    expect_closed(&f, "calibration timeout");
    f.suppress_interrupt = false;
    f.ready_on_interrupt = false;
    printf("calibration interrupt status refresh and missing-event timeout: ok\n");

    f.short_ready_reply = true;
    r = run(&f, small, &s, NULL);
    CHECK(r == PIXMA_EPROTO && s.lines == 0, "header-only status: %s after %d lines", pixma_strerror(r), s.lines);
    expect_closed(&f, "header-only status");
    f.short_ready_reply = false;

    f.empty_image = true;
    start = f.simulated_ms;
    r = run(&f, small, &s, NULL);
    CHECK(r == PIXMA_ETIMEDOUT && s.lines == 0 && f.simulated_ms - start == 31000,
          "empty image: %s after %d lines, %llu ms", pixma_strerror(r), s.lines,
          (unsigned long long)(f.simulated_ms - start));
    expect_closed(&f, "empty image");
    f.empty_image = false;

    f.zero_image_tail = true;
    r = run(&f, small, &s, NULL);
    CHECK(r == PIXMA_EPROTO && s.lines > 0 && s.lines < small.h,
          "zero-length image tail: %s after %d lines", pixma_strerror(r), s.lines);
    expect_closed(&f, "zero-length image tail");
    f.zero_image_tail = false;
    printf("short status, empty image and zero-length payload: released the session\n");

    r = run(&f, small, &s, NULL);
    CHECK(r == PIXMA_OK && s.lines == small.h && s.mismatches == 0, "after timeout/recovery: %s", pixma_strerror(r));
    expect_closed(&f, "after timeout/recovery");

    pixma_params_t bad[] = {
        {.dpi = 200, .w = 10, .h = 10},
        {.dpi = 150, .x = 1270, .w = 20, .h = 10},     // beyond the right edge (1276 px)
        {.dpi = 150, .w = 0, .h = 10},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(run(&f, bad[i], &s, NULL) == PIXMA_EINVAL, "bad parameters %zu accepted", i);
    CHECK(f.errors == 0, "protocol violations: %s", f.error);
    fake_scanner_free(&f);
}

static void test_jpeg(void)
{
    // odd sizes, padding, early finish: must produce SOI ... EOI
    const int sizes[][2] = {{1, 1}, {7, 5}, {16, 16}, {17, 33}, {100, 1}, {1, 100}};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        int w = sizes[i][0], h = sizes[i][1];
        mem_t m = {0};
        jpeg_enc_t *e = jpeg_enc_create(w, h, 85, 300, mem_write, &m);
        CHECK(e, "jpeg %dx%d: create failed", w, h);
        if (!e)
            continue;
        uint8_t *line = malloc((size_t)w * 3);
        for (int y = 0; y < h / 2; y++) {   // half the lines, the rest is padding
            for (int x = 0; x < w; x++)
                fake_scanner_pixel(75, x * 7, y * 9, line + 3 * x);
            jpeg_enc_add_line(e, line);
        }
        CHECK(jpeg_enc_finish(e) == 0 && jpeg_enc_lines(e) == h, "jpeg %dx%d: finish", w, h);
        CHECK(m.len > 4 && m.data[0] == 0xff && m.data[1] == 0xd8 && m.data[m.len - 2] == 0xff &&
                  m.data[m.len - 1] == 0xd9 && jpeg_enc_bytes(e) == m.len,
              "jpeg %dx%d: not a complete JPEG", w, h);
        jpeg_enc_free(e);
        free(line);
        free(m.data);
    }
    CHECK(!jpeg_enc_create(0, 10, 85, 0, mem_write, NULL), "jpeg: zero width accepted");

    // 1-channel baseline grayscale JPEG: smaller size, SOF0 Nf=1, SOI..EOI
    {
        int w = 67, h = 49;
        mem_t gray_out = {0}, color_out = {0};
        jpeg_enc_t *eg = jpeg_enc_create_ex(w, h, 85, 150, true, mem_write, &gray_out);
        jpeg_enc_t *ec = jpeg_enc_create(w, h, 85, 150, mem_write, &color_out);
        CHECK(eg && ec, "jpeg gray/color create failed");
        if (eg && ec) {
            uint8_t *line = malloc((size_t)w * 3);
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++)
                    fake_scanner_pixel(150, x * 3, y * 3, line + 3 * x);
                jpeg_enc_add_line(eg, line);
                jpeg_enc_add_line(ec, line);
            }
            CHECK(jpeg_enc_finish(eg) == 0 && jpeg_enc_finish(ec) == 0, "jpeg gray/color finish failed");
            CHECK(gray_out.len > 20 && gray_out.data[0] == 0xff && gray_out.data[1] == 0xd8 &&
                      gray_out.data[gray_out.len - 2] == 0xff && gray_out.data[gray_out.len - 1] == 0xd9,
                  "jpeg gray missing SOI/EOI");
            CHECK(gray_out.len < color_out.len, "jpeg gray (%zu) should be smaller than color (%zu)",
                  gray_out.len, color_out.len);
            bool found_sof0 = false;
            for (size_t k = 2; k + 9 < gray_out.len; k++) {
                if (gray_out.data[k] == 0xff && gray_out.data[k + 1] == 0xc0) {
                    found_sof0 = gray_out.data[k + 9] == 1;
                    break;
                }
            }
            CHECK(found_sof0, "jpeg gray missing SOF0 with 1 component");
            free(line);
        }
        jpeg_enc_free(eg);
        jpeg_enc_free(ec);
        free(gray_out.data);
        free(color_out.data);
    }
    printf("jpeg odd sizes & grayscale: ok\n");
}

static FILE *open_ppm(const char *path, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (f)
        fprintf(f, "P6\n%d %d\n255\n", w, h);
    return f;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "selftest")) {
        test_missing_callback();
        test_image_cleanup();
        test_protocol();
        test_jpeg();
        printf(s_fail ? "%d FAILED\n" : "scanner selftest: all passed\n", s_fail);
        return s_fail != 0;
    }
    if (argc == 8 && !strcmp(argv[1], "jpeg")) {
        int dpi = atoi(argv[2]), w = atoi(argv[3]), h = atoi(argv[4]), q = atoi(argv[5]);
        FILE *out = fopen(argv[6], "wb"), *ppm = open_ppm(argv[7], w, h);
        jpeg_enc_t *e = out && ppm ? jpeg_enc_create(w, h, q, dpi, file_write, out) : NULL;
        if (!e)
            return 1;
        uint8_t *line = malloc((size_t)w * 3);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++)
                fake_scanner_pixel(dpi, x, y, line + 3 * x);
            fwrite(line, 3, (size_t)w, ppm);
            jpeg_enc_add_line(e, line);
        }
        int r = jpeg_enc_finish(e);
        printf("jpeg %dx%d q%d: %llu bytes\n", w, h, q, (unsigned long long)jpeg_enc_bytes(e));
        jpeg_enc_free(e);
        free(line);
        fclose(out);
        fclose(ppm);
        return r != 0;
    }
    if (argc == 6 && !strcmp(argv[1], "scan")) {
        int dpi = atoi(argv[2]);
        bool letter = !strcmp(argv[3], "letter");
        int w = (letter ? 5100 : 4961) * dpi / 600, h = (letter ? 6600 : 7016) * dpi / 600;
        FILE *out = fopen(argv[4], "wb");
        sink_t s = {.ppm = open_ppm(argv[5], w, h)};
        s.jpeg = out && s.ppm ? jpeg_enc_create(w, h, 85, dpi, file_write, out) : NULL;
        if (!s.jpeg)
            return 1;
        fake_scanner_t f;
        fake_scanner_init(&f, 0);
        pixma_params_t p = {.dpi = dpi, .w = w, .h = h, .calibrate = true};
        int r = run(&f, p, &s, NULL);
        int fr = jpeg_enc_finish(s.jpeg);
        printf("scan %d dpi %s %dx%d: %s, %d lines, %llu bytes of JPEG, %d protocol violations\n", dpi, argv[3], w, h,
               pixma_strerror(r), s.lines, (unsigned long long)jpeg_enc_bytes(s.jpeg), f.errors);
        jpeg_enc_free(s.jpeg);
        fake_scanner_free(&f);
        fclose(out);
        fclose(s.ppm);
        return r != 0 || fr != 0 || f.errors || s.mismatches;
    }
    fprintf(stderr, "usage: %s selftest | jpeg <dpi> <w> <h> <q> out.jpg out.ppm | scan <dpi> <a4|letter> out.jpg out.ppm\n",
            argv[0]);
    return 2;
}
