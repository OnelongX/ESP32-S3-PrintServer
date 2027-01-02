#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "ipp.h"
#include "printer_driver.h"
#include "printer_target.h"
#include "raster.h"
#include "scan_target.h"

typedef struct {
    uint8_t *data;
    size_t len, cap;
} mem_buf_t;

static int mem_write(void *ctx, const uint8_t *data, size_t len)
{
    mem_buf_t *b = ctx;
    if (b->len + len > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 65536;
        while (ncap < b->len + len)
            ncap *= 2;
        uint8_t *nb = realloc(b->data, ncap);
        assert(nb != NULL);
        b->data = nb;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return 0;
}

static bool has_bytes(const mem_buf_t *b, const void *needle, size_t nlen)
{
    if (b->len < nlen)
        return false;
    for (size_t i = 0; i <= b->len - nlen; i++) {
        if (memcmp(b->data + i, needle, nlen) == 0)
            return true;
    }
    return false;
}

static void test_validation(void)
{
    printer_target_config_t cfg;
    char err[96];

    printer_target_defaults(&cfg);
    assert(cfg.mode == PRINTER_TARGET_USB);
    assert(cfg.port == 9100);
    assert(strcmp(cfg.driver_id, "generic-pcl5e") == 0);
    assert(printer_target_validate(&cfg, false, err, sizeof(err)));

    cfg.mode = PRINTER_TARGET_NET;
    assert(!printer_target_validate(&cfg, false, err, sizeof(err)));

    snprintf(cfg.host, sizeof(cfg.host), "192.168.1.50");
    assert(printer_target_validate(&cfg, false, err, sizeof(err)));

    snprintf(cfg.host, sizeof(cfg.host), "hp-laserjet.local");
    assert(printer_target_validate(&cfg, false, err, sizeof(err)));

    const char *bad_hosts[] = {
        "http://192.168.1.50",
        "192.168.1.50:9100",
        "-bad.local",
        "bad-.local",
        "bad.-local",
        "bad..local",
        "0.0.0.0",
        "255.255.255.255",
        "224.0.0.1",
        "127.0.0.1",
        "localhost",
        "LOCALHOST.localdomain",
    };
    for (size_t i = 0; i < sizeof(bad_hosts) / sizeof(bad_hosts[0]); i++) {
        snprintf(cfg.host, sizeof(cfg.host), "%s", bad_hosts[i]);
        assert(!printer_target_validate(&cfg, false, err, sizeof(err)));
    }

    snprintf(cfg.host, sizeof(cfg.host), "127.0.0.1");
    assert(printer_target_validate(&cfg, true, err, sizeof(err)));

    cfg.port = 0;
    assert(!printer_target_validate(&cfg, true, err, sizeof(err)));
    cfg.port = 9100;

    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "no-such-driver");
    assert(!printer_target_validate(&cfg, true, err, sizeof(err)));

    printer_target_defaults(&cfg);
    cfg.mode = PRINTER_TARGET_NET;
    memset(cfg.host, 'a', sizeof(cfg.host) - 1);
    cfg.host[sizeof(cfg.host) - 1] = 0; // 63 chars: valid boundary
    assert(printer_target_validate(&cfg, false, err, sizeof(err)));
    cfg.host[62] = 0;
    // Also reject a full 64+ char truncated/oversized host candidate inside net_printer_probe
    assert(net_printer_probe("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 9100, 100, err, sizeof(err)) < 0);
    assert(strcmp(err, "invalid host") == 0);

    char urf[64];
    const printer_driver_t *ps = printer_driver_find("generic-ps");
    assert(ps != NULL);
    printer_driver_urf(ps, printer_driver_duplex(ps, NULL), urf, sizeof(urf));
    assert(strcmp(urf, "V1.4,CP1,W8,SRGB24,RS150-300-600,MT1,PQ3-4-5") == 0);
    puts("PASS target validation and discrete URF resolutions");
}

static void test_pcl5e_driver(void)
{
    const printer_driver_t *d = printer_driver_find("generic-pcl5e");
    assert(d != NULL && !d->color && !d->scanner);

    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    void *j = d->job_begin(d, &io, 300, 0);
    assert(j != NULL);
    assert(d->page_begin(j, 400, 40, 1) == 0);
    uint8_t row[400];
    memset(row, 0, sizeof(row));
    for (int y = 0; y < 40; y++) {
        // Leave top rows blank to trigger vertical relative skip (\033*b...Y).
        assert(d->page_line(j, y, y < 18 ? NULL : row) == 0);
    }
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);

    assert(has_bytes(&out, "@PJL ENTER LANGUAGE = PCL", 25));
    assert(has_bytes(&out, "\033*p0x", 5));
    assert(has_bytes(&out, "\033*r0F", 5));
    assert(has_bytes(&out, "\033*b2M", 5));
    assert(has_bytes(&out, "\033*rC\f", 5));
    assert(has_bytes(&out, "@PJL EOJ", 8));
    free(out.data);
    puts("PASS generic-pcl5e stream format");
}

static void test_ps_driver(void)
{
    const printer_driver_t *d = printer_driver_find("generic-ps");
    assert(d != NULL && d->color && !d->scanner);

    // Grayscale pass
    mem_buf_t gray = {0};
    printer_io_t gio = {.write = mem_write, .ctx = &gray};
    void *gj = d->job_begin(d, &gio, 150, 0);
    assert(gj != NULL);
    assert(d->page_begin(gj, 120, 120, 1) == 0);
    uint8_t grow[120];
    memset(grow, 0x40, sizeof(grow));
    for (int y = 0; y < 120; y++)
        assert(d->page_line(gj, y, y & 1 ? NULL : grow) == 0);
    assert(d->page_end(gj) == 0);
    assert(d->job_end(gj) == 0);
    assert(has_bytes(&gray, "@PJL ENTER LANGUAGE = POSTSCRIPT", 32));
    assert(has_bytes(&gray, "/DeviceGray", 11));
    assert(has_bytes(&gray, "80>\nend\ngrestore\nshowpage\n", 26));
    assert(has_bytes(&gray, "%%EOF\n", 6));
    free(gray.data);

    // RGB color pass
    mem_buf_t rgb = {0};
    printer_io_t rio = {.write = mem_write, .ctx = &rgb};
    void *rj = d->job_begin(d, &rio, 150, 1);
    assert(rj != NULL);
    assert(d->page_begin(rj, 120, 120, 3) == 0);
    uint8_t rrow[120 * 3];
    for (int x = 0; x < 120; x++) {
        rrow[x * 3 + 0] = 200;
        rrow[x * 3 + 1] = 20;
        rrow[x * 3 + 2] = 40;
    }
    for (int y = 0; y < 120; y++)
        assert(d->page_line(rj, y, rrow) == 0);
    assert(d->page_end(rj) == 0);
    assert(d->job_end(rj) == 0);
    assert(has_bytes(&rgb, "/DeviceRGB", 10));
    assert(has_bytes(&rgb, "Decode [0 1 0 1 0 1]", 19));
    assert(has_bytes(&rgb, "showpage\n", 9));
    free(rgb.data);
    puts("PASS generic-ps Grayscale & RGB formats");
}

typedef struct {
    int listen_fd;
    mem_buf_t rx[8];
    size_t probe_bytes;
} server_ctx_t;

static void read_conn(int fd, mem_buf_t *dst)
{
    uint8_t buf[4096];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        mem_write(dst, buf, (size_t)n);
    }
    close(fd);
}

static void *mock_9100_server(void *arg)
{
    server_ctx_t *s = arg;
    // Conn 0: probe (must close immediately with 0 bytes).
    int c0 = accept(s->listen_fd, NULL, NULL);
    assert(c0 >= 0);
    mem_buf_t pbuf = {0};
    read_conn(c0, &pbuf);
    s->probe_bytes = pbuf.len;
    free(pbuf.data);

    // Conn 1..8: actual print jobs.
    for (int i = 0; i < 8; i++) {
        int c = accept(s->listen_fd, NULL, NULL);
        assert(c >= 0);
        read_conn(c, &s->rx[i]);
    }
    return NULL;
}

static uint16_t rd_u16be(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | (uint16_t)p[1];
}

static uint32_t rd_u32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t decode_pclxl_rle(const uint8_t *src, size_t slen, uint8_t *dst, size_t dcap)
{
    size_t i = 0, o = 0;
    while (i < slen) {
        uint8_t c = src[i++];
        assert(c != 0x80);
        if (c < 128) {
            size_t n = (size_t)c + 1u;
            assert(i + n <= slen && o + n <= dcap);
            memcpy(dst + o, src + i, n);
            i += n;
            o += n;
        } else {
            size_t n = 257u - c;
            assert(i < slen && o + n <= dcap);
            memset(dst + o, src[i++], n);
            o += n;
        }
    }
    return o;
}

static void verify_pclxl_stream(const mem_buf_t *b, int dpi, int paper_w_hmm, int paper_h_hmm,
                                uint8_t want_cs, int out_bpp, const uint8_t *check_row_px, int check_y)
{
    static const char hdr_prefix[] = "@PJL ENTER LANGUAGE = PCLXL\r\n) HP-PCL XL;2;0;";
    assert(has_bytes(b, hdr_prefix, sizeof(hdr_prefix) - 1));
    assert(has_bytes(b, "@PJL EOJ NAME=\"ESP32 Print Bridge\"\r\n\033%-12345X", 45));

    const uint8_t *p = b->data;
    const uint8_t *end = b->data + b->len;
    const char *nl = NULL;
    for (size_t i = 0; i < b->len; i++) {
        if (i + 10 < b->len && memcmp(p + i, ") HP-PCL XL;", 12) == 0) {
            nl = memchr(p + i, '\n', b->len - i);
            break;
        }
    }
    assert(nl != NULL);
    p = (const uint8_t *)nl + 1;

    int margin = 12 * dpi / 72;
    int width = (paper_w_hmm * dpi + 1270) / 2540 - 2 * margin;
    int height = (paper_h_hmm * dpi + 1270) / 2540 - 2 * margin;
    size_t raw_bytes = (size_t)width * (size_t)out_bpp;
    size_t padded_bytes = (raw_bytes + 3u) & ~3u;

    bool seen_begin_sess = false, seen_open_ds = false, seen_begin_page = false;
    bool seen_cs = false, seen_cursor = false, seen_begin_img = false;
    bool seen_end_img = false, seen_end_page = false, seen_close_ds = false, seen_end_sess = false;
    bool saw_rle = false, saw_raw = false;
    int row_idx = 0;

    uint16_t uvals[256];
    uint16_t xvals[256], yvals[256];
    memset(uvals, 0, sizeof(uvals));
    memset(xvals, 0, sizeof(xvals));
    memset(yvals, 0, sizeof(yvals));

    uint8_t *decoded = malloc(padded_bytes);
    assert(decoded != NULL);

    while (p < end && *p != 0x1b) {
        uint8_t tag = *p++;
        if (tag == 0xc0) {
            assert(p + 3 <= end && p[1] == 0xf8);
            uvals[p[2]] = p[0];
            p += 3;
        } else if (tag == 0xc1) {
            assert(p + 4 <= end && p[2] == 0xf8);
            uvals[p[3]] = rd_u16le(p);
            p += 4;
        } else if (tag == 0xd1) {
            assert(p + 6 <= end && p[4] == 0xf8);
            xvals[p[5]] = rd_u16le(p);
            yvals[p[5]] = rd_u16le(p + 2);
            p += 6;
        } else if (tag == 0x41) {
            assert(xvals[0x89] == (uint16_t)dpi && yvals[0x89] == (uint16_t)dpi);
            seen_begin_sess = true;
        } else if (tag == 0x48) {
            assert(uvals[0x88] == 0 && uvals[0x82] == 1);
            seen_open_ds = true;
        } else if (tag == 0x43) {
            seen_begin_page = true;
        } else if (tag == 0x6a) {
            assert(uvals[0x03] == want_cs);
            seen_cs = true;
        } else if (tag == 0x6b) {
            assert(xvals[0x4c] == 0 && yvals[0x4c] == 0);
            seen_cursor = true;
        } else if (tag == 0xb0) {
            assert(uvals[0x64] == 0 && uvals[0x62] == 2);
            assert(uvals[0x6c] == (uint16_t)width && uvals[0x6b] == (uint16_t)height);
            assert(xvals[0x67] == (uint16_t)width && yvals[0x67] == (uint16_t)height);
            seen_begin_img = true;
        } else if (tag == 0xb1) {
            assert(uvals[0x6d] == (uint16_t)row_idx && uvals[0x63] == 1);
            uint8_t mode = (uint8_t)uvals[0x65];
            assert(mode == 0 || mode == 1);
            assert(p + 5 <= end && p[0] == 0xfa);
            uint32_t plen = rd_u32le(p + 1);
            p += 5;
            assert(p + plen <= end);
            if (mode == 1) {
                size_t got = decode_pclxl_rle(p, plen, decoded, padded_bytes);
                assert(got == padded_bytes);
                saw_rle = true;
            } else {
                assert(plen == padded_bytes);
                memcpy(decoded, p, padded_bytes);
                saw_raw = true;
            }
            for (size_t z = raw_bytes; z < padded_bytes; z++)
                assert(decoded[z] == 0x00);
            if (check_row_px && row_idx == check_y - margin) {
                assert(memcmp(decoded, check_row_px, raw_bytes) == 0);
            }
            p += plen;
            row_idx++;
        } else if (tag == 0xb2) {
            seen_end_img = true;
        } else if (tag == 0x44) {
            seen_end_page = true;
        } else if (tag == 0x49) {
            seen_close_ds = true;
        } else if (tag == 0x42) {
            seen_end_sess = true;
        } else {
            assert(!"unexpected PCL-XL tag");
        }
    }
    free(decoded);
    assert(row_idx == height);
    assert(seen_begin_sess && seen_open_ds && seen_begin_page && seen_cs && seen_cursor && seen_begin_img);
    assert(seen_end_img && seen_end_page && seen_close_ds && seen_end_sess);
    assert(saw_rle && saw_raw);
}

static void test_pclxl_driver(void)
{
    const printer_driver_t *mono = printer_driver_find("generic-pclxl");
    const printer_driver_t *color = printer_driver_find("generic-pclxl-color");
    assert(mono != NULL && !mono->color && !mono->scanner);
    assert(color != NULL && color->color && !color->scanner);

    // 1. Monochrome PCL-XL fed with 3-bpp RGB rows must emit eGray(1) + luminance + padding.
    mem_buf_t out_mono = {0};
    printer_io_t io_mono = {.write = mem_write, .ctx = &out_mono};
    void *mj = mono->job_begin(mono, &io_mono, 150, 0); // A4 at 150 dpi => margin=25, width=1190, padded=1192
    assert(mj != NULL);
    int w = 1240, h = 200; // Shorter than page height to also exercise page_end white padding
    assert(mono->page_begin(mj, w, h, 3) == 0);
    uint8_t *rgb_row = malloc((size_t)w * 3);
    assert(rgb_row != NULL);
    int width_150 = (21000 * 150 + 1270) / 2540 - 2 * (12 * 150 / 72);
    uint8_t *want_gray = malloc((size_t)width_150);
    assert(want_gray != NULL);
    for (int x = 0; x < w; x++) {
        uint8_t r = (uint8_t)((x & 1) ? 200 : 20);
        uint8_t g = (uint8_t)((x & 1) ? 10 : 210);
        uint8_t b = 40;
        rgb_row[x * 3 + 0] = r;
        rgb_row[x * 3 + 1] = g;
        rgb_row[x * 3 + 2] = b;
        if (x >= 25 && x - 25 < width_150)
            want_gray[x - 25] = (uint8_t)((77u * r + 150u * g + 29u * b + 128u) >> 8);
    }
    for (int y = 0; y < h; y++) {
        // Row y=40 uses incompressible alternating pixels to force eNoCompression; others NULL (eRLECompression).
        assert(mono->page_line(mj, y, y == 40 ? rgb_row : NULL) == 0);
    }
    assert(mono->page_end(mj) == 0);
    assert(mono->job_end(mj) == 0);
    verify_pclxl_stream(&out_mono, 150, 21000, 29700, 1, 1, want_gray, 40);
    free(want_gray);
    free(rgb_row);
    free(out_mono.data);

    // 2. Color PCL-XL fed with 3-bpp RGB rows must emit eRGB(2) and Letter media size.
    mem_buf_t out_col = {0};
    printer_io_t io_col = {.write = mem_write, .ctx = &out_col};
    void *cj = color->job_begin(color, &io_col, 150, 1); // Letter at 150 dpi => margin=25, width=1225
    assert(cj != NULL);
    int lw = 1275;
    assert(color->page_begin(cj, lw, 100, 3) == 0);
    uint8_t *col_row = malloc((size_t)lw * 3);
    assert(col_row != NULL);
    for (int x = 0; x < lw; x++) {
        col_row[x * 3 + 0] = (uint8_t)(x & 1 ? 180 : 10);
        col_row[x * 3 + 1] = (uint8_t)(x & 2 ? 200 : 30);
        col_row[x * 3 + 2] = (uint8_t)(x & 4 ? 220 : 50);
    }
    for (int y = 0; y < 100; y++)
        assert(color->page_line(cj, y, y == 35 ? col_row : NULL) == 0);
    assert(color->page_end(cj) == 0);
    assert(color->job_end(cj) == 0);
    verify_pclxl_stream(&out_col, 150, 21590, 27940, 2, 3, col_row + 25 * 3, 35);
    free(col_row);
    free(out_col.data);
    puts("PASS generic-pclxl & generic-pclxl-color binary stream verification");
}

static void test_brlaser_driver(void)
{
    const printer_driver_t *d = printer_driver_find("generic-brlaser");
    assert(d != NULL && !d->color && !d->scanner);
    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    assert(d->test_page(d, &io, 300, "REF") == 0);
    assert(has_bytes(&out, "\033*b1030m", 8));
    assert(has_bytes(&out, "1030M\f", 6));
    assert(has_bytes(&out, "@PJL EOJ", 8));
    free(out.data);
    puts("PASS generic-brlaser stream format");
}

static void verify_pclm_pdf(const mem_buf_t *b, int want_pages, const char *cs0, const char *cs1)
{
    assert(b->len > 64);
    assert(memcmp(b->data, "%PDF-1.7\n%PCLm 1.0\n", 19) == 0);
    assert(has_bytes(b, cs0, strlen(cs0)));
    if (cs1)
        assert(has_bytes(b, cs1, strlen(cs1)));
    assert(b->len >= 6 && memcmp(b->data + b->len - 6, "%%EOF\n", 6) == 0);

    // Locate startxref and verify every xref entry matches its exact `<id> 0 obj` byte offset.
    const char *text = (const char *)b->data;
    const char *sx = NULL;
    for (size_t i = b->len > 128 ? b->len - 128 : 0; i + 10 < b->len; i++) {
        if (memcmp(text + i, "startxref\n", 10) == 0)
            sx = text + i;
    }
    assert(sx != NULL);
    unsigned long long xref_pos = strtoull(sx + 10, NULL, 10);
    assert(xref_pos < b->len && memcmp(text + xref_pos, "xref\n0 ", 7) == 0);
    unsigned nobj = (unsigned)strtoul(text + xref_pos + 7, NULL, 10);
    assert(nobj >= 6);
    const char *line = strchr(text + xref_pos + 7, '\n') + 1;
    assert(memcmp(line, "0000000000 65535 f \n", 20) == 0);
    line += 20;
    for (unsigned id = 1; id < nobj; id++) {
        assert(line[10] == ' ' && memcmp(line + 11, "00000 n \n", 9) == 0);
        unsigned long long off = strtoull(line, NULL, 10);
        char want_hdr[32];
        int wl = snprintf(want_hdr, sizeof(want_hdr), "%u 0 obj\n", id);
        assert(off + (size_t)wl <= b->len);
        assert(memcmp(text + off, want_hdr, (size_t)wl) == 0);
        line += 20;
    }

    // Verify Page count & every JPEG strip stream begins with 0xFFD8 and ends with 0xFFD9.
    char want_cnt[32];
    snprintf(want_cnt, sizeof(want_cnt), "/Count %d >>", want_pages);
    assert(has_bytes(b, want_cnt, strlen(want_cnt)));
    int jpeg_strips = 0;
    for (size_t i = 0; i + 16 < b->len; i++) {
        if (memcmp(b->data + i, "/Filter /DCTDecode /Length ", 27) == 0) {
            size_t jlen = (size_t)strtoull((const char *)b->data + i + 27, NULL, 10);
            const uint8_t *st = memchr(b->data + i + 27, '\n', 64);
            assert(st != NULL && memcmp(st + 1, "stream\n", 7) == 0);
            const uint8_t *jpg = st + 8;
            assert(jpg + jlen + 10 <= b->data + b->len);
            assert(jlen >= 4 && jpg[0] == 0xff && jpg[1] == 0xd8);
            assert(jpg[jlen - 2] == 0xff && jpg[jlen - 1] == 0xd9);
            assert(memcmp(jpg + jlen, "\nendstream\n", 11) == 0);
            jpeg_strips++;
        }
    }
    assert(jpeg_strips > 0);
}

static void test_pclm_driver(void)
{
    const printer_driver_t *d = printer_driver_find("generic-pclm");
    assert(d != NULL && d->color && !d->scanner);

    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    void *j = d->job_begin(d, &io, 150, 0); // A4 @ 150 dpi
    assert(j != NULL);

    // Page 1: RGB (bpp=3), partial height (forces remaining strips white-padded at page_end)
    int w = 1240;
    assert(d->page_begin(j, w, 60, 3) == 0);
    uint8_t *rgb = malloc((size_t)w * 3u);
    assert(rgb != NULL);
    for (int x = 0; x < w; x++) {
        rgb[x * 3 + 0] = (uint8_t)(x % 251);
        rgb[x * 3 + 1] = 64;
        rgb[x * 3 + 2] = (uint8_t)(255 - (x % 251));
    }
    for (int y = 0; y < 60; y++)
        assert(d->page_line(j, y, y >= 25 && y < 50 ? rgb : NULL) == 0);
    assert(d->page_end(j) == 0);
    free(rgb);

    // Page 2: Grayscale (bpp=1), exercises gray -> RGB identity feed into jpeg_enc_create_ex(gray=true)
    assert(d->page_begin(j, w, 60, 1) == 0);
    uint8_t *gray = malloc((size_t)w);
    assert(gray != NULL);
    for (int x = 0; x < w; x++)
        gray[x] = (uint8_t)(x & 1 ? 40 : 210);
    for (int y = 0; y < 60; y++)
        assert(d->page_line(j, y, y >= 25 && y < 45 ? gray : NULL) == 0);
    assert(d->page_end(j) == 0);
    free(gray);

    assert(d->job_end(j) == 0);
    verify_pclm_pdf(&out, 2, "/ColorSpace /DeviceRGB", "/ColorSpace /DeviceGray");

    // Save 2-page sample PCLm to host/out/sample.pclm (or out/sample.pclm) so Python PIL can decode JPEG strips
    FILE *fp = fopen("host/out/sample.pclm", "wb");
    if (!fp)
        fp = fopen("out/sample.pclm", "wb");
    if (fp) {
        fwrite(out.data, 1, out.len, fp);
        fclose(fp);
    }
    free(out.data);
    puts("PASS generic-pclm PDF 1.7 / JPEG strip verification");
}

static void test_thermal_escpos_driver(void)
{
    const printer_driver_t *d80 = printer_driver_find("thermal-escpos-80");
    const printer_driver_t *d58 = printer_driver_find("thermal-escpos-58");
    assert(d80 != NULL && !d80->color && !d80->scanner);
    assert(d58 != NULL && !d58->color && !d58->scanner);

    // 80mm receipt: middle black line at y=20, followed by 100 trailing blank rows that MUST be trimmed.
    mem_buf_t out80 = {0};
    printer_io_t io80 = {.write = mem_write, .ctx = &out80};
    void *j80 = d80->job_begin(d80, &io80, 203, 0);
    assert(j80 != NULL);
    assert(d80->page_begin(j80, 576, 140, 1) == 0);
    uint8_t row80[576];
    memset(row80, 0, sizeof(row80)); // solid black line
    for (int y = 0; y < 140; y++)
        assert(d80->page_line(j80, y, y == 25 ? row80 : NULL) == 0);
    assert(d80->page_end(j80) == 0);
    assert(d80->job_end(j80) == 0);

    // Expect ESC @, GS v 0 (stride=72 = 0x48 0x00), inked byte 0xff, no trailing 100-row blank bands, feed+cut.
    assert(out80.len > 16);
    assert(out80.data[0] == 0x1b && out80.data[1] == 0x40);
    const uint8_t gs_v0_80[6] = {0x1d, 0x76, 0x30, 0x00, 0x48, 0x00};
    assert(has_bytes(&out80, gs_v0_80, sizeof(gs_v0_80)));
    const uint8_t cut_seq[7] = {0x1b, 0x64, 0x04, 0x1d, 0x56, 0x42, 0x00};
    assert(memcmp(out80.data + out80.len - sizeof(cut_seq), cut_seq, sizeof(cut_seq)) == 0);
    // Count emitted raster rows: 25 - margin_y(16) + 1 = 10 rows (< 30, proving trailing ~114 blank rows were trimmed).
    size_t total_rows80 = 0;
    for (size_t p = 2; p + 8 <= out80.len - sizeof(cut_seq);) {
        assert(memcmp(out80.data + p, gs_v0_80, 6) == 0);
        uint16_t rows = rd_u16le(out80.data + p + 6);
        total_rows80 += rows;
        p += 8 + (size_t)rows * 72u;
        if (p == out80.len - sizeof(cut_seq))
            break;
    }
    assert(total_rows80 == 10);
    free(out80.data);

    // 58mm test page: verify stride=48 (0x30 0x00)
    mem_buf_t out58 = {0};
    printer_io_t io58 = {.write = mem_write, .ctx = &out58};
    assert(d58->test_page(d58, &io58, 203, "REF") == 0);
    const uint8_t gs_v0_58[6] = {0x1d, 0x76, 0x30, 0x00, 0x30, 0x00};
    assert(has_bytes(&out58, gs_v0_58, sizeof(gs_v0_58)));
    free(out58.data);
    puts("PASS thermal-escpos-80 & thermal-escpos-58 stream verification");
}

static void test_thermal_tspl_driver(void)
{
    const printer_driver_t *d = printer_driver_find("thermal-tspl");
    assert(d != NULL && !d->color && !d->scanner && d->npapers == 4);

    // Paper 3 = 50x30mm at 203 dpi: dots(5000,203)=400, margin=16, width=368, stride=46.
    // Feed src_w=383 (copy_w=367) so bit 367 stays unprinted white (0x01 in TSPL polarity).
    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    void *j = d->job_begin(d, &io, 203, 3);
    assert(j != NULL);
    assert(d->page_begin(j, 383, 239, 1) == 0);
    uint8_t row[383];
    memset(row, 0, sizeof(row)); // solid black row across source width
    for (int y = 0; y < 239; y++) {
        // Leave y < 80 and y >= 81 blank; only band containing y=80 should emit BITMAP!
        assert(d->page_line(j, y, y == 80 ? row : NULL) == 0);
    }
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);

    assert(has_bytes(&out, "SIZE 50 mm, 30 mm\r\nGAP 2 mm, 0 mm\r\nDIRECTION 1\r\nCLS\r\n", 51));
    assert(has_bytes(&out, "BITMAP 0,64,46,32,0,", 20)); // margin_y=16 => dy=64, 32-row band starting at 64
    assert(out.len >= 11 && memcmp(out.data + out.len - 11, "PRINT 1,1\r\n", 11) == 0);

    // Verify BITMAP polarity: black row (dy=64, row 0 of band) has 0x00 for full bytes, 0x01 for last byte (trailing pad bit = 1 white),
    // and white row (row 1 of band) is all 0xff!
    const char *bm = NULL;
    for (size_t i = 0; i + 20 < out.len; i++) {
        if (memcmp(out.data + i, "BITMAP 0,64,46,32,0,", 20) == 0) {
            bm = (const char *)out.data + i + 20;
            break;
        }
    }
    assert(bm != NULL);
    const uint8_t *px = (const uint8_t *)bm;
    for (int b = 0; b < 45; b++)
        assert(px[b] == 0x00); // TSPL black = 0
    assert(px[45] == 0x01);     // 7 black bits + 1 white padding bit (LSB = 1)
    for (int b = 0; b < 46; b++)
        assert(px[46 + b] == 0xff); // white row = all 1s
    free(out.data);

    // Default 4x6 test page
    mem_buf_t tp = {0};
    printer_io_t tio = {.write = mem_write, .ctx = &tp};
    assert(d->test_page(d, &tio, 203, "REF") == 0);
    assert(has_bytes(&tp, "SIZE 102 mm, 152 mm\r\n", 21));
    assert(has_bytes(&tp, "PRINT 1,1\r\n", 11));
    free(tp.data);
    puts("PASS thermal-tspl polarity, banding, and paper sizes");
}

static void test_thermal_zpl_driver(void)
{
    const printer_driver_t *d = printer_driver_find("thermal-zpl");
    assert(d != NULL && !d->color && !d->scanner && d->npapers == 4);

    // Paper 3 = 50x30mm at 203 dpi: width=368, stride=46. Feed src_w=383 (copy_w=367) => last bit stays 0 (white in ZPL).
    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    void *j = d->job_begin(d, &io, 203, 3);
    assert(j != NULL);
    assert(d->page_begin(j, 383, 239, 1) == 0);
    uint8_t row[383];
    memset(row, 0, sizeof(row)); // solid black row
    for (int y = 0; y < 239; y++)
        assert(d->page_line(j, y, y == 80 ? row : NULL) == 0);
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);

    assert(has_bytes(&out, "^XA\n^PW368\n^LL208\n^LH0,0\n", 24));
    assert(has_bytes(&out, "^FO0,64^GFB,1472,1472,46,", 25));
    assert(out.len >= 4 && memcmp(out.data + out.len - 4, "^XZ\n", 4) == 0);

    const uint8_t *gf = NULL;
    for (size_t i = 0; i + 25 < out.len; i++) {
        if (memcmp(out.data + i, "^FO0,64^GFB,1472,1472,46,", 25) == 0) {
            gf = out.data + i + 25;
            break;
        }
    }
    assert(gf != NULL);
    for (int b = 0; b < 45; b++)
        assert(gf[b] == 0xff); // ZPL black = 1
    assert(gf[45] == 0xfe);     // 7 black bits + 1 white padding bit (LSB = 0)
    for (int b = 0; b < 46; b++)
        assert(gf[46 + b] == 0x00); // white row = all 0s
    assert(memcmp(gf + 1472, "^FS\n", 4) == 0);
    free(out.data);
    puts("PASS thermal-zpl polarity, ^GFB banding, and envelope");
}

static size_t ber_put_len(uint8_t *dst, size_t len)
{
    if (len < 0x80) {
        dst[0] = (uint8_t)len;
        return 1;
    }
    if (len <= 0xff) {
        dst[0] = 0x81;
        dst[1] = (uint8_t)len;
        return 2;
    }
    dst[0] = 0x82;
    dst[1] = (uint8_t)(len >> 8);
    dst[2] = (uint8_t)len;
    return 3;
}

static size_t build_snmp_resp(uint8_t req_id, uint8_t err_status, const uint8_t *oid, size_t oid_len,
                              uint8_t vtag, const uint8_t *val, size_t vlen, uint8_t *out)
{
    uint8_t body[512];
    size_t blen = 0;
    uint8_t lbuf[3];
    size_t lsz;

    // Build inner VarBindList backwards/sequentially via small stack buffers
    uint8_t vb[384];
    size_t vk = 0;
    vb[vk++] = 0x06;
    vb[vk++] = (uint8_t)oid_len;
    memcpy(vb + vk, oid, oid_len);
    vk += oid_len;
    vb[vk++] = vtag;
    lsz = ber_put_len(lbuf, vlen);
    memcpy(vb + vk, lbuf, lsz);
    vk += lsz;
    if (vlen)
        memcpy(vb + vk, val, vlen);
    vk += vlen;

    uint8_t vbl[420];
    size_t vlk = 0;
    vbl[vlk++] = 0x30;
    lsz = ber_put_len(lbuf, vk);
    memcpy(vbl + vlk, lbuf, lsz);
    vlk += lsz;
    memcpy(vbl + vlk, vb, vk);
    vlk += vk;

    uint8_t pdu[460];
    size_t pk = 0;
    pdu[pk++] = 0x02; pdu[pk++] = 0x01; pdu[pk++] = req_id;
    pdu[pk++] = 0x02; pdu[pk++] = 0x01; pdu[pk++] = err_status;
    pdu[pk++] = 0x02; pdu[pk++] = 0x01; pdu[pk++] = err_status ? 1 : 0;
    pdu[pk++] = 0x30;
    lsz = ber_put_len(lbuf, vlk);
    memcpy(pdu + pk, lbuf, lsz);
    pk += lsz;
    memcpy(pdu + pk, vbl, vlk);
    pk += vlk;

    // Message content: version + community + GetResponse PDU
    body[blen++] = 0x02; body[blen++] = 0x01; body[blen++] = 0x00;
    body[blen++] = 0x04; body[blen++] = 0x06;
    memcpy(body + blen, "public", 6);
    blen += 6;
    body[blen++] = 0xa2;
    lsz = ber_put_len(lbuf, pk);
    memcpy(body + blen, lbuf, lsz);
    blen += lsz;
    memcpy(body + blen, pdu, pk);
    blen += pk;

    size_t k = 0;
    out[k++] = 0x30;
    lsz = ber_put_len(lbuf, blen);
    memcpy(out + k, lbuf, lsz);
    k += lsz;
    memcpy(out + k, body, blen);
    k += blen;
    return k;
}

typedef struct {
    int udp_fd;
    int profile; // 0 = Zebra Device ID, 1 = HP prtInterpreterLangFamily
} snmp_srv_t;

static void *mock_snmp_server(void *arg)
{
    snmp_srv_t *s = arg;
    for (int i = 0; i < 7; i++) {
        uint8_t req[256];
        struct sockaddr_storage peer;
        socklen_t plen = sizeof(peer);
        ssize_t n = recvfrom(s->udp_fd, req, sizeof(req), 0, (struct sockaddr *)&peer, &plen);
        if (n <= 0)
            break;
        // Request has single-byte BER lengths: [0]=0x30 [1]=mlen [2..4]=ver [5..12]=comm [13]=0xa0 [14]=plen [15..17]=reqid ...
        assert(n >= 27 && req[13] == 0xa0 && req[24] == 0x30 && req[26] == 0x30 && req[28] == 0x06);
        uint8_t rid = req[17];
        uint8_t olen = req[29];
        assert(30u + olen <= (size_t)n);
        const uint8_t *oid = req + 30;

        uint8_t resp[512];
        size_t rlen = 0;
        if (s->profile == 0) {
            if (rid == 1) {
                const char *id = "MANUFACTURER:Zebra Technologies;COMMAND SET:ZPL,XML;MODEL:ZTC ZD421-203dpi ZPL;";
                rlen = build_snmp_resp(rid, 0, oid, olen, 0x04, (const uint8_t *)id, strlen(id), resp);
            } else if (rid == 2) {
                const char *hr = "Zebra ZD421";
                rlen = build_snmp_resp(rid, 0, oid, olen, 0x04, (const uint8_t *)hr, strlen(hr), resp);
            } else {
                rlen = build_snmp_resp(rid, 2, oid, olen, 0x05, NULL, 0, resp);
            }
        } else {
            if (rid == 3) {
                const char *sys = "HP LaserJet Pro M402dn";
                rlen = build_snmp_resp(rid, 0, oid, olen, 0x04, (const uint8_t *)sys, strlen(sys), resp);
            } else if (rid == 4) {
                uint8_t pcl = 3; // langPCL
                rlen = build_snmp_resp(rid, 0, oid, olen, 0x02, &pcl, 1, resp);
            } else if (rid == 5) {
                uint8_t pxl = 47; // langPCLXL
                rlen = build_snmp_resp(rid, 0, oid, olen, 0x02, &pxl, 1, resp);
            } else {
                rlen = build_snmp_resp(rid, 2, oid, olen, 0x05, NULL, 0, resp);
            }
        }
        sendto(s->udp_fd, resp, rlen, 0, (struct sockaddr *)&peer, plen);
    }
    return NULL;
}

static void test_snmp_detect(void)
{
    printer_target_config_t cfg;
    printer_target_defaults(&cfg);
    static const printer_target_hooks_t hooks = {.allow_loopback = true};
    printer_target_init(&cfg, &hooks);

    for (int prof = 0; prof < 2; prof++) {
        int ufd = socket(AF_INET, SOCK_DGRAM, 0);
        assert(ufd >= 0);
        struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
        assert(bind(ufd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
        socklen_t alen = sizeof(addr);
        assert(getsockname(ufd, (struct sockaddr *)&addr, &alen) == 0);
        uint16_t uport = ntohs(addr.sin_port);

        snmp_srv_t srv = {.udp_fd = ufd, .profile = prof};
        pthread_t th;
        assert(pthread_create(&th, NULL, mock_snmp_server, &srv) == 0);

        struct timespec t0, t1;
        assert(clock_gettime(CLOCK_MONOTONIC, &t0) == 0);
        net_printer_identity_t id;
        assert(net_printer_detect_snmp("127.0.0.1", uport, 1000, &id) == 0);
        assert(clock_gettime(CLOCK_MONOTONIC, &t1) == 0);
        long long elapsed_ms = ((long long)t1.tv_sec - (long long)t0.tv_sec) * 1000LL +
                               ((long long)t1.tv_nsec - (long long)t0.tv_nsec) / 1000000LL;
        // Loopback server returns noSuchName for unanswered OIDs; seen_mask must still finish fast.
        assert(elapsed_ms < 400);
        pthread_join(th, NULL);
        close(ufd);

        if (prof == 0) {
            assert(strcmp(id.model, "Zebra ZD421") == 0);
            assert(strcmp(id.driver_id, "thermal-zpl") == 0);
            assert(strstr(id.device_id, "COMMAND SET:ZPL") != NULL);
        } else {
            assert(strcmp(id.model, "HP LaserJet Pro M402dn") == 0);
            assert(strcmp(id.driver_id, "generic-pclxl") == 0);
        }
    }
    puts("PASS loopback SNMP v1 auto-detection (DeviceID + Printer-MIB)");
}

typedef struct {
    const uint8_t *data;
    size_t len, pos;
} buf_reader_t;

static int buf_read_cb(void *ctx, uint8_t *dst, size_t n)
{
    buf_reader_t *r = ctx;
    size_t left = r->len - r->pos;
    if (!left)
        return 0;
    size_t take = left < n ? left : n;
    memcpy(dst, r->data + r->pos, take);
    r->pos += take;
    return (int)take;
}

typedef struct {
    int pages;
    const uint8_t *rgb_want;
    const uint8_t *rgb_edge_want;
    size_t rgb_bytes;
    const uint8_t *gray_want;
    size_t gray_bytes;
} pwg_check_t;

static int pwg_chk_begin(void *user, const raster_page_t *pg)
{
    pwg_check_t *c = user;
    c->pages++;
    assert(pg->dpi == 150);
    assert(pg->width == 1240 && pg->height == 1754);
    assert(pg->bytes_pp == (pg->page == 1 ? 3 : 1));
    return 0;
}

static int pwg_chk_line(void *user, int y, const uint8_t *px)
{
    pwg_check_t *c = user;
    if (c->pages == 1) {
        if (y >= 10 && y < 22) {
            assert(px != NULL && memcmp(px, c->rgb_want, c->rgb_bytes) == 0);
        } else if (y >= 25 && y < 28) {
            assert(px != NULL && memcmp(px, c->rgb_edge_want, c->rgb_bytes) == 0);
        } else {
            assert(px == NULL);
        }
    } else if (c->pages == 2) {
        if (y >= 5 && y < 12) {
            assert(px != NULL && memcmp(px, c->gray_want, c->gray_bytes) == 0);
        } else {
            assert(px == NULL);
        }
    }
    return 0;
}

static void test_ipp_pwg_driver(void)
{
    const printer_driver_t *d = printer_driver_find("generic-ipp-pwg");
    assert(d != NULL && d->color && !d->scanner);

    mem_buf_t wire = {0};
    printer_io_t io = {.write = mem_write, .ctx = &wire};
    void *j = d->job_begin(d, &io, 150, 0); // A4 @ 150 dpi => 1240 x 1754
    assert(j != NULL);

    // Page 1: RGB24 covering repeated runs, single literal pixels, multi-literals, consecutive identical rows,
    // trailing white, and edge-to-edge non-white pixels (x=0 & x=width-1 with white interior)
    assert(d->page_begin(j, 1240, 40, 3) == 0);
    uint8_t *rgb = malloc(1240 * 3u);
    uint8_t *rgb_edge = malloc(1240 * 3u);
    assert(rgb != NULL && rgb_edge != NULL);
    for (int x = 0; x < 1240; x++) {
        uint8_t r = 255, g = 255, b = 255;
        if (x < 30) { r = 10; g = 20; b = 30; }          // repeated run (30)
        else if (x == 30) { r = 99; g = 1; b = 2; }       // single literal between two runs
        else if (x < 60) { r = 40; g = 50; b = 60; }      // repeated run (29)
        else if (x < 100) { r = (uint8_t)x; g = 128; b = (uint8_t)(255 - x); } // distinct literal run (40)
        rgb[x * 3 + 0] = r; rgb[x * 3 + 1] = g; rgb[x * 3 + 2] = b;
    }
    memset(rgb_edge, 0xff, 1240 * 3u);
    rgb_edge[0] = 5; rgb_edge[1] = 6; rgb_edge[2] = 7;
    rgb_edge[1239 * 3 + 0] = 8; rgb_edge[1239 * 3 + 1] = 9; rgb_edge[1239 * 3 + 2] = 10;
    for (int y = 0; y < 40; y++) {
        const uint8_t *row = (y >= 10 && y < 22) ? rgb : (y >= 25 && y < 28) ? rgb_edge : NULL;
        assert(d->page_line(j, y, row) == 0);
    }
    assert(d->page_end(j) == 0);

    // Page 2: Gray8 with partial source height
    assert(d->page_begin(j, 1240, 20, 1) == 0);
    uint8_t *gray = malloc(1240);
    assert(gray != NULL);
    memset(gray, 0xff, 1240);
    for (int x = 0; x < 120; x++)
        gray[x] = (x < 20) ? 0x11 : (x == 20) ? 0x22 : (x < 40) ? 0x33 : (uint8_t)(x + 40);
    for (int y = 0; y < 20; y++)
        assert(d->page_line(j, y, (y >= 5 && y < 12) ? gray : NULL) == 0);
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);

    // 1. Parse HTTP/1.1 header + de-chunk body
    const char *hdr_end = NULL;
    for (size_t i = 0; i + 4 <= wire.len; i++) {
        if (memcmp(wire.data + i, "\r\n\r\n", 4) == 0) {
            hdr_end = (const char *)wire.data + i;
            break;
        }
    }
    assert(hdr_end != NULL);
    assert(has_bytes(&wire, "POST /ipp/print HTTP/1.1\r\n", 26));
    assert(has_bytes(&wire, "Host: localhost\r\n", 17));
    assert(has_bytes(&wire, "Content-Type: application/ipp\r\n", 31));
    assert(has_bytes(&wire, "Transfer-Encoding: chunked\r\n", 28));

    mem_buf_t body = {0};
    const uint8_t *cp = (const uint8_t *)(hdr_end + 4);
    const uint8_t *wend = wire.data + wire.len;
    bool saw_zero = false;
    while (cp < wend) {
        const uint8_t *crlf = NULL;
        for (const uint8_t *q = cp; q + 1 < wend; q++) {
            if (q[0] == '\r' && q[1] == '\n') { crlf = q; break; }
        }
        assert(crlf != NULL);
        char hex[24];
        size_t hl = (size_t)(crlf - cp);
        assert(hl > 0 && hl < sizeof(hex));
        memcpy(hex, cp, hl);
        hex[hl] = 0;
        size_t clen = (size_t)strtoull(hex, NULL, 16);
        cp = crlf + 2;
        if (clen == 0) {
            assert(cp + 2 == wend && cp[0] == '\r' && cp[1] == '\n');
            saw_zero = true;
            break;
        }
        assert(cp + clen + 2 <= wend);
        mem_write(&body, cp, clen);
        cp += clen;
        assert(cp[0] == '\r' && cp[1] == '\n');
        cp += 2;
    }
    assert(saw_zero);

    // 2. Parse IPP 2.0 Print-Job request via ipp_request_read()
    buf_reader_t br = {.data = body.data, .len = body.len, .pos = 0};
    ipp_request_t req;
    assert(ipp_request_read(&req, buf_read_cb, &br) == 0);
    assert(req.major == 2 && req.minor == 0 && req.op == IPP_OP_PRINT_JOB);
    char val[128];
    assert(strcmp(ipp_attr_str(ipp_find(&req, IPP_TAG_OPERATION, "document-format"), val, sizeof(val)),
                  "image/pwg-raster") == 0);
    assert(strcmp(ipp_attr_str(ipp_find(&req, IPP_TAG_OPERATION, "printer-uri"), val, sizeof(val)),
                  "ipp://localhost/ipp/print") == 0);
    assert(strcmp(ipp_attr_str(ipp_find(&req, IPP_TAG_JOB, "media"), val, sizeof(val)),
                  "iso_a4_210x297mm") == 0);
    ipp_request_free(&req);

    // 3. Decode remaining PWG Raster payload via raster_decode() and verify pixel equality
    pwg_check_t chk = {
        .rgb_want = rgb,
        .rgb_edge_want = rgb_edge,
        .rgb_bytes = 1240 * 3u,
        .gray_want = gray,
        .gray_bytes = 1240,
    };
    raster_cb_t rcb = {.page_begin = pwg_chk_begin, .line = pwg_chk_line};
    int npages = raster_decode(buf_read_cb, &br, &rcb, &chk);
    assert(npages == 2 && chk.pages == 2);

    free(rgb);
    free(rgb_edge);
    free(gray);
    free(body.data);
    free(wire.data);
    puts("PASS generic-ipp-pwg HTTP chunked + IPP 2.0 + PWG Raster round-trip");
}

static size_t decode_escpr_rle(const uint8_t *src, size_t slen, uint8_t *dst, size_t dcap)
{
    size_t i = 0, o = 0;
    while (i < slen) {
        uint8_t c = src[i++];
        assert(c != 0x80);
        if (c <= 0x7Fu) {
            size_t cnt = (size_t)c + 1u;
            assert(i + cnt * 3u <= slen && o + cnt * 3u <= dcap);
            memcpy(dst + o, src + i, cnt * 3u);
            i += cnt * 3u;
            o += cnt * 3u;
        } else {
            size_t cnt = 257u - (size_t)c;
            assert(i + 3u <= slen && o + cnt * 3u <= dcap);
            for (size_t k = 0; k < cnt; k++) {
                dst[o + k * 3 + 0] = src[i + 0];
                dst[o + k * 3 + 1] = src[i + 1];
                dst[o + k * 3 + 2] = src[i + 2];
            }
            i += 3u;
            o += cnt * 3u;
        }
    }
    return o;
}

static size_t parse_remote1_block(const uint8_t *buf, size_t pos, size_t len, const char *const *want_cmds, size_t ncmds)
{
    static const char r_enter[] = "\x1b(R\x08\x00\x00REMOTE1";
    static const uint8_t r_exit[4] = {0x1b, 0x00, 0x00, 0x00};
    assert(pos + (sizeof(r_enter) - 1) <= len && memcmp(buf + pos, r_enter, sizeof(r_enter) - 1) == 0);
    pos += sizeof(r_enter) - 1;
    for (size_t i = 0; i < ncmds; i++) {
        assert(pos + 4 <= len);
        assert(memcmp(buf + pos, want_cmds[i], 2) == 0);
        uint16_t plen = rd_u16le(buf + pos + 2);
        assert(plen >= 1 && pos + 4 + plen <= len);
        assert(buf[pos + 4] == 0x00);
        pos += 4 + plen;
    }
    assert(pos + sizeof(r_exit) <= len && memcmp(buf + pos, r_exit, sizeof(r_exit)) == 0);
    return pos + sizeof(r_exit);
}

static void test_escpr_driver(void)
{
    const printer_driver_t *d = printer_driver_find("epson-escpr");
    assert(d != NULL && d->color && !d->scanner);

    const int dpi = 360;
    const int paper_w = (21000 * dpi + 2539) / 2540; // 2977
    const int paper_h = (29700 * dpi + 2539) / 2540; // 4210
    const int margin = (300 * dpi) / 2540;           // 42
    const int print_w = paper_w - 2 * margin;        // 2893
    const int print_h = paper_h - 2 * margin;        // 4126

    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    void *j = d->job_begin(d, &io, dpi, 0);
    assert(j != NULL);

    // Page 1: RGB24 covering margins, repeated runs, literals, edge pixels, and skipped blank rows.
    assert(d->page_begin(j, paper_w, 120, 3) == 0);
    uint8_t *rgb = malloc((size_t)paper_w * 3u);
    uint8_t *rgb_edge = malloc((size_t)paper_w * 3u);
    assert(rgb && rgb_edge);
    memset(rgb, 0xff, (size_t)paper_w * 3u);
    for (int x = margin; x < 400; x++) {
        if (x < 200) {
            rgb[x * 3 + 0] = 10; rgb[x * 3 + 1] = 20; rgb[x * 3 + 2] = 30;
        } else if (x < 260) {
            rgb[x * 3 + 0] = (uint8_t)x; rgb[x * 3 + 1] = 128; rgb[x * 3 + 2] = (uint8_t)(255 - x);
        } else if (x == 260) {
            rgb[x * 3 + 0] = 99; rgb[x * 3 + 1] = 1; rgb[x * 3 + 2] = 2;
        } else {
            rgb[x * 3 + 0] = 40; rgb[x * 3 + 1] = 50; rgb[x * 3 + 2] = 60;
        }
    }
    memset(rgb_edge, 0xff, (size_t)paper_w * 3u);
    rgb_edge[margin * 3 + 0] = 7; rgb_edge[margin * 3 + 1] = 8; rgb_edge[margin * 3 + 2] = 9;
    rgb_edge[(margin + print_w - 1) * 3 + 0] = 11;
    rgb_edge[(margin + print_w - 1) * 3 + 1] = 12;
    rgb_edge[(margin + print_w - 1) * 3 + 2] = 13;

    for (int y = 0; y < 120; y++) {
        const uint8_t *row = (y >= 50 && y < 60) ? rgb : (y >= 65 && y < 68) ? rgb_edge : NULL;
        assert(d->page_line(j, y, row) == 0);
    }
    assert(d->page_end(j) == 0);

    // Page 2: Gray8 rows expanded cleanly to RGB in ESC/P-R dsnd packets.
    assert(d->page_begin(j, paper_w, 80, 1) == 0);
    uint8_t *gray = malloc((size_t)paper_w);
    uint8_t *gray_exp = malloc((size_t)print_w * 3u);
    assert(gray && gray_exp);
    memset(gray, 0xff, (size_t)paper_w);
    for (int x = margin; x < 240; x++)
        gray[x] = (x < 120) ? 0x20 : (uint8_t)(x & 0xfe);
    for (int x = 0; x < print_w; x++) {
        uint8_t g = gray[margin + x];
        gray_exp[x * 3 + 0] = g;
        gray_exp[x * 3 + 1] = g;
        gray_exp[x * 3 + 2] = g;
    }
    for (int y = 0; y < 80; y++)
        assert(d->page_line(j, y, (y >= 45 && y < 53) ? gray : NULL) == 0);
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);

    static const char ejl[] = "\x00\x00\x00\x1b\x01@EJL 1284.4\n@EJL     \n";
    static const uint8_t escpr_enter[] = {0x1b, '(', 'R', 6, 0, 0, 'E', 'S', 'C', 'P', 'R'};
    size_t pos = 0;
    assert(out.len >= (sizeof(ejl) - 1) + 2 && memcmp(out.data, ejl, sizeof(ejl) - 1) == 0);
    pos += sizeof(ejl) - 1;
    assert(memcmp(out.data + pos, "\x1b@", 2) == 0);
    pos += 2;
    const char *const start_r1[] = {"JS", "JH", "HD", "PP"};
    pos = parse_remote1_block(out.data, pos, out.len, start_r1, 4);
    assert(pos + sizeof escpr_enter <= out.len && !memcmp(out.data + pos, escpr_enter, sizeof escpr_enter));
    pos += sizeof escpr_enter;

    uint8_t *dec = malloc((size_t)print_w * 3u);
    assert(dec != NULL);
    bool saw_setq = false, saw_setj = false, saw_endj = false;
    int cur_page = 0, dsnd_p1 = 0, dsnd_p2 = 0;
    while (pos < out.len && !saw_endj) {
        assert(pos + 10 <= out.len && out.data[pos] == 0x1b);
        uint8_t cls = out.data[pos + 1];
        uint32_t plen = rd_u32le(out.data + pos + 2);
        const char *op = (const char *)(out.data + pos + 6);
        const uint8_t *pay = out.data + pos + 10;
        assert(pos + 10 + plen <= out.len);
        pos += 10 + plen;
        if (cls == 'q' && memcmp(op, "setq", 4) == 0) {
            assert(plen == 9);
            saw_setq = true;
        } else if (cls == 'j' && memcmp(op, "setj", 4) == 0) {
            assert(plen == 22);
            assert(rd_u32be(pay + 0) == (uint32_t)paper_w && rd_u32be(pay + 4) == (uint32_t)paper_h);
            assert(rd_u16be(pay + 8) == (uint16_t)margin && rd_u16be(pay + 10) == (uint16_t)margin);
            assert(rd_u32be(pay + 12) == (uint32_t)print_w && rd_u32be(pay + 16) == (uint32_t)print_h);
            assert(pay[20] == 0 && pay[21] == 0);
            saw_setj = true;
        } else if (cls == 'p' && memcmp(op, "sttp", 4) == 0) {
            assert(plen == 0);
            cur_page++;
        } else if (cls == 'p' && memcmp(op, "setn", 4) == 0) {
            assert(plen == 1 && pay[0] == (uint8_t)cur_page);
        } else if (cls == 'd' && memcmp(op, "dsnd", 4) == 0) {
            assert(plen >= 7);
            uint16_t x_off = rd_u16be(pay + 0);
            uint16_t y_off = rd_u16be(pay + 2);
            uint8_t cmode = pay[4];
            uint16_t dlen = rd_u16be(pay + 5);
            assert(x_off == 0 && 7u + dlen == plen);
            if (cmode == 1) {
                assert(decode_escpr_rle(pay + 7, dlen, dec, (size_t)print_w * 3u) == (size_t)print_w * 3u);
            } else {
                assert(cmode == 0 && dlen == (size_t)print_w * 3u);
                memcpy(dec, pay + 7, dlen);
            }
            int orig_y = (int)y_off + margin;
            if (cur_page == 1) {
                if (orig_y >= 50 && orig_y < 60)
                    assert(memcmp(dec, rgb + (size_t)margin * 3u, (size_t)print_w * 3u) == 0);
                else {
                    assert(orig_y >= 65 && orig_y < 68);
                    assert(memcmp(dec, rgb_edge + (size_t)margin * 3u, (size_t)print_w * 3u) == 0);
                }
                dsnd_p1++;
            } else {
                assert(cur_page == 2 && orig_y >= 45 && orig_y < 53);
                assert(memcmp(dec, gray_exp, (size_t)print_w * 3u) == 0);
                dsnd_p2++;
            }
        } else if (cls == 'p' && memcmp(op, "endp", 4) == 0) {
            assert(plen == 1 && pay[0] == 0x00);
        } else if (cls == 'j' && memcmp(op, "endj", 4) == 0) {
            assert(plen == 0);
            saw_endj = true;
        } else {
            assert(0 && "unexpected ESC/P-R opcode");
        }
    }
    assert(saw_setq && saw_setj && saw_endj && cur_page == 2 && dsnd_p1 == 13 && dsnd_p2 == 8);
    assert(pos + 2 <= out.len && memcmp(out.data + pos, "\x1b@", 2) == 0);
    pos += 2;
    const char *const end_r1[] = {"LD", "JE"};
    pos = parse_remote1_block(out.data, pos, out.len, end_r1, 2);
    assert(pos == out.len);

    free(dec);
    free(rgb);
    free(rgb_edge);
    free(gray);
    free(gray_exp);
    free(out.data);
    puts("PASS epson-escpr REMOTE1 + RLE dsnd round-trip");
}

static void decompress_algo0x11(const uint8_t *comp, size_t clen, uint16_t width, uint16_t height, uint8_t *out_rows)
{
    size_t band_bytes = ((size_t)width * height + 7u) >> 3;
    assert(clen >= 4u + 128u);
    uint32_t last_occur = rd_u32le(comp);
    int16_t occur[64];
    for (int i = 0; i < 64; i++)
        occur[i] = (int16_t)(~rd_u16le(comp + 4 + (size_t)i * 2u));

    uint8_t *data = malloc(band_bytes);
    assert(data != NULL);
    memset(data, 0xff, band_bytes);
    size_t idx = 4u + 128u;
    size_t w = 0;
    assert(idx + last_occur <= clen && last_occur <= band_bytes);
    memcpy(data, comp + idx, last_occur);
    w = last_occur;
    idx += last_occur;

    while (idx < clen) {
        uint8_t counter = comp[idx++];
        if (counter & 0x80u) {
            assert(idx < clen);
            uint8_t number = comp[idx++];
            size_t to_read = (size_t)(((number & 0xC0u) << 1) + (counter & 0x7Fu) + 3u);
            uint8_t slot = number & 0x3Fu;
            ptrdiff_t ref = (ptrdiff_t)w + 1 + occur[slot];
            assert(ref >= 0 && w + to_read <= band_bytes);
            for (size_t i = 0; i < to_read; i++, w++) {
                assert((size_t)(ref + (ptrdiff_t)i) < w);
                data[w] = data[ref + (ptrdiff_t)i];
            }
        } else {
            size_t cnt = (size_t)counter + 1u;
            assert(idx + cnt <= clen && w + cnt <= band_bytes);
            memcpy(data + w, comp + idx, cnt);
            idx += cnt;
            w += cnt;
        }
    }
    assert(w == band_bytes);

    size_t row_bytes = width / 8u;
    for (size_t i = 0; i < band_bytes; i++) {
        size_t bx = i / height;
        size_t by = i % height;
        out_rows[by * row_bytes + bx] = (uint8_t)(~data[i]);
    }
    free(data);
}

static void test_spl2_driver(void)
{
    const printer_driver_t *d = printer_driver_find("generic-spl2");
    assert(d != NULL && !d->color && !d->scanner);

    const int dpi = 600;
    const int width = 4992; // ((21000*600 + 1270)/2540 = 4961 -> padded up to multiple of 32 = 4992)
    const int row_bytes = width / 8;
    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    void *j = d->job_begin(d, &io, dpi, 0);
    assert(j != NULL);

    // Page 1: horizontal black bar in band 0, alternating checkerboard in band 1, trailing blank band 2.
    assert(d->page_begin(j, 4961, 300, 1) == 0);
    uint8_t *row_bar = malloc(4961);
    uint8_t *row_chk = malloc(4961);
    assert(row_bar && row_chk);
    memset(row_bar, 0xff, 4961);
    memset(row_bar + 100, 0x00, 400); // x = 100..499 black
    memset(row_chk, 0xff, 4961);
    for (int x = 16; x < 240; x++)
        row_chk[x] = (x & 1) ? 0x00 : 0xff;
    for (int y = 0; y < 300; y++) {
        const uint8_t *r = (y >= 10 && y < 26) ? row_bar : (y >= 140 && y < 171) ? row_chk : NULL;
        assert(d->page_line(j, y, r) == 0);
    }
    assert(d->page_end(j) == 0);

    // Page 2: short blank page must still produce 1 clean 128-row blank band.
    assert(d->page_begin(j, 4961, 10, 1) == 0);
    for (int y = 0; y < 10; y++)
        assert(d->page_line(j, y, NULL) == 0);
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);

    static const char enter_qpdl[] = "@PJL ENTER LANGUAGE = QPDL\n";
    assert(has_bytes(&out, enter_qpdl, sizeof(enter_qpdl) - 1));
    const uint8_t *p = NULL;
    for (size_t i = 0; i + sizeof(enter_qpdl) - 1 <= out.len; i++) {
        if (memcmp(out.data + i, enter_qpdl, sizeof(enter_qpdl) - 1) == 0) {
            p = out.data + i + sizeof(enter_qpdl) - 1;
            break;
        }
    }
    assert(p != NULL);
    size_t pos = (size_t)(p - out.data);
    uint8_t *band_rows = malloc((size_t)row_bytes * 128u);
    assert(band_rows != NULL);

    for (int page = 0; page < 2; page++) {
        assert(pos + 17 <= out.len);
        const uint8_t *ph = out.data + pos;
        assert(ph[0] == 0x00 && ph[1] == 6 && rd_u16be(ph + 2) == 1 && ph[4] == 2);
        assert(rd_u16be(ph + 5) == 2480 && rd_u16be(ph + 7) == 3508 && ph[14] == 2 && ph[16] == 6);
        pos += 17;

        int bcount = 0;
        while (pos < out.len && out.data[pos] == 0x0C) {
            assert(pos + 11 <= out.len);
            const uint8_t *bh = out.data + pos;
            assert(bh[1] == (uint8_t)bcount && rd_u16be(bh + 2) == width && rd_u16be(bh + 4) == 128 && bh[6] == 0x11);
            uint32_t dsize = rd_u32be(bh + 7);
            assert(dsize >= 8 && pos + 11 + dsize <= out.len);
            pos += 11;
            const uint8_t *sig = out.data + pos;
            assert(sig[0] == 0xEF && sig[1] == 0xCD && sig[2] == 0xAB && sig[3] == 0x09);
            uint32_t comp_len = dsize - 8;
            const uint8_t *comp = sig + 4;
            uint32_t got_cksum = rd_u32be(comp + comp_len);
            uint32_t want_cksum = 0xEFu + 0xCDu + 0xABu + 0x09u;
            for (uint32_t k = 0; k < comp_len; k++)
                want_cksum += comp[k];
            assert(got_cksum == want_cksum);
            pos += dsize;

            decompress_algo0x11(comp, comp_len, width, 128, band_rows);
            if (page == 0 && bcount == 0) {
                const uint8_t *r15 = band_rows + 15u * (size_t)row_bytes;
                for (int x = 0; x < width; x++) {
                    bool px_black = (r15[x >> 3] & (0x80u >> (x & 7))) != 0;
                    assert(px_black == (x >= 100 && x < 500));
                }
            } else if (page == 0 && bcount == 1) {
                const uint8_t *r22 = band_rows + (150u - 128u) * (size_t)row_bytes;
                for (int x = 16; x < 240; x++) {
                    bool px_black = (r22[x >> 3] & (0x80u >> (x & 7))) != 0;
                    assert(px_black == ((x & 1) != 0));
                }
            } else {
                for (size_t z = 0; z < (size_t)row_bytes * 128u; z++)
                    assert(band_rows[z] == 0);
            }
            bcount++;
        }
        assert(bcount == (page == 0 ? 3 : 1));
        assert(pos + 3 <= out.len && out.data[pos] == 0x01 && out.data[pos + 1] == 0x00 && out.data[pos + 2] == 0x01);
        pos += 3;
    }

    static const char trailer[] = "\x09\033%-12345X";
    assert(pos + sizeof(trailer) - 1 == out.len && memcmp(out.data + pos, trailer, sizeof(trailer) - 1) == 0);

    free(band_rows);
    free(row_bar);
    free(row_chk);
    free(out.data);
    puts("PASS generic-spl2 QPDL v2 + algo 0x11 band decompression round-trip");
}

static void run_zjstream_case(const char *driver_id, uint16_t exp_pid, bool pro, const char *dump_env)
{
    const printer_driver_t *d = printer_driver_find(driver_id);
    assert(d != NULL && !d->color && !d->scanner && d->usb_vid == 0x03f0 && d->usb_pid == exp_pid);

    const int dpi = 600;
    const int raw_w = 4961;
    const int width = (raw_w + 127) & ~127; // 4992
    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    void *j = d->job_begin(d, &io, dpi, 0);
    assert(j != NULL);

    // Page 1: solid black bar (y=10..29, x=100..499), diagonal across stripe L0=128 boundary (y=120..160),
    // and alternating checkerboard (y=180..200) inside stripe 1.
    assert(d->page_begin(j, raw_w, 220, 1) == 0);
    uint8_t *row = malloc(raw_w);
    assert(row != NULL);
    for (int y = 0; y < 220; y++) {
        const uint8_t *px = NULL;
        if (y >= 10 && y < 30) {
            memset(row, 0xff, raw_w);
            memset(row + 100, 0x00, 400);
            px = row;
        } else if (y >= 120 && y <= 160) {
            memset(row, 0xff, raw_w);
            row[200 + (y - 120)] = 0x00;
            row[201 + (y - 120)] = 0x00;
            px = row;
        } else if (y >= 180 && y < 200) {
            memset(row, 0xff, raw_w);
            for (int x = 32; x < 160; x++)
                row[x] = ((x + y) & 1) ? 0x00 : 0xff;
            px = row;
        }
        assert(d->page_line(j, y, px) == 0);
    }
    assert(d->page_end(j) == 0);

    // Page 2: short blank page.
    assert(d->page_begin(j, raw_w, 16, 1) == 0);
    for (int y = 0; y < 16; y++)
        assert(d->page_line(j, y, NULL) == 0);
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);
    free(row);

    static const char marker[] = "JZJZ";
    const uint8_t *z = NULL;
    for (size_t i = 0; i + 4 <= out.len; i++) {
        if (memcmp(out.data + i, marker, 4) == 0) {
            z = out.data + i + 4;
            break;
        }
    }
    assert(z != NULL && has_bytes(&out, "@PJL JOB\n", 9) && has_bytes(&out, "@PJL EOJ\n", 9));

    size_t pos = (size_t)(z - out.data);
    mem_buf_t page1_jbg = {0};
    bool saw_start_doc = false, saw_end_doc = false;
    int pages_started = 0, pages_ended = 0, jbig_ended = 0;

    while (pos + 16 <= out.len && memcmp(out.data + pos + 14, "\x5a\x5a", 2) == 0) {
        uint32_t csize = rd_u32be(out.data + pos + 0);
        uint32_t ctype = rd_u32be(out.data + pos + 4);
        uint32_t items = rd_u32be(out.data + pos + 8);
        uint16_t rsvd = rd_u16be(out.data + pos + 12);
        assert(csize >= 16u && pos + csize <= out.len);
        const uint8_t *pay = out.data + pos + 16;
        size_t plen = csize - 16u;
        pos += csize;

        if (ctype == 0) { // ZJT_START_DOC
            if (pro) {
                assert(items == 2 && rsvd == 0x18 && plen == 24);
                assert(rd_u16be(pay + 4) == 1 && rd_u32be(pay + 8) == 0);
                assert(rd_u16be(pay + 16) == 2 && rd_u32be(pay + 20) == 1);
            } else {
                assert(items == 3 && rsvd == 0x24 && plen == 36);
                assert(rd_u16be(pay + 28) == 0 && rd_u32be(pay + 32) == 0);
            }
            saw_start_doc = true;
        } else if (ctype == 2) { // ZJT_START_PAGE
            assert(items == 13 && rsvd == 0x9c && plen == 13u * 12u);
            if (pro) {
                assert(rd_u16be(pay + 0 * 12 + 4) == 17); // ZJI_VIDEO_X
                assert(rd_u16be(pay + 8 * 12 + 4) == 22 && rd_u32be(pay + 8 * 12 + 8) == 1); // ZJI_RET
            } else {
                assert(rd_u16be(pay + 0 * 12 + 4) == 23); // ZJI_ECONOMODE
                assert(rd_u16be(pay + 1 * 12 + 4) == 17); // ZJI_VIDEO_X
            }
            pages_started++;
        } else if (ctype == 4) { // ZJT_JBIG_BIH
            assert(plen == 20);
            assert(rd_u32be(pay + 4) == (uint32_t)width && rd_u32be(pay + 12) == 128);
            assert(pay[18] == 0x03 && pay[19] == 0x48);
            if (pages_started == 1)
                mem_write(&page1_jbg, pay, plen);
        } else if (ctype == 5) { // ZJT_JBIG_BID
            assert(plen > 0);
            if (pages_started == 1)
                mem_write(&page1_jbg, pay, plen);
        } else if (ctype == 6) { // ZJT_END_JBIG
            jbig_ended++;
        } else if (ctype == 3) { // ZJT_END_PAGE
            pages_ended++;
        } else if (ctype == 1) { // ZJT_END_DOC
            saw_end_doc = true;
            break;
        } else {
            assert(0 && "unexpected ZjStream chunk type");
        }
    }
    assert(saw_start_doc && saw_end_doc && pages_started == 2 && jbig_ended == 2 && pages_ended == 2);
    assert(has_bytes(&page1_jbg, "\xff\x02", 2));

    const char *dump = getenv(dump_env);
    if (dump && dump[0]) {
        FILE *f = fopen(dump, "wb");
        assert(f != NULL);
        assert(fwrite(page1_jbg.data, 1, page1_jbg.len, f) == page1_jbg.len);
        fclose(f);
    }

    free(page1_jbg.data);
    free(out.data);
}

static void test_zjstream_driver(void)
{
    run_zjstream_case("hp-zjstream", 0x2b17, false, "ZJSTREAM_DUMP_JBG");
    puts("PASS hp-zjstream JBIG1 (LRLTWO+TPBON) & ZjStream framing verification");
}

static void test_zjstream_pro_driver(void)
{
    run_zjstream_case("hp-zjstream-pro", 0x002a, true, "ZJSPRO_DUMP_JBG");
    puts("PASS hp-zjstream-pro JBIG1 (LRLTWO+TPBON) & Pro ZjStream framing verification");
}

static void test_xqx_driver(void)
{
    const printer_driver_t *d = printer_driver_find("hp-xqx");
    assert(d != NULL && !d->color && !d->scanner && d->usb_vid == 0x03f0 && d->usb_pid == 0x3d17);
    assert(printer_driver_has_dpi(d, 300) && printer_driver_has_dpi(d, 600) && printer_driver_default_dpi(d) == 600);

    const int dpi = 600;
    const int video_x = 4784;
    const int width = 4864;
    const int height = 6848;
    mem_buf_t out = {0};
    printer_io_t io = {.write = mem_write, .ctx = &out};
    void *j = d->job_begin(d, &io, dpi, 0);
    assert(j != NULL);

    // Page 1: clipped 4784-wide pattern
    assert(d->page_begin(j, video_x, 220, 1) == 0);
    uint8_t *row = malloc(4960);
    assert(row != NULL);
    for (int y = 0; y < 220; y++) {
        const uint8_t *px = NULL;
        if (y >= 10 && y < 30) {
            memset(row, 0xff, video_x);
            memset(row + 100, 0x00, 400);
            px = row;
        } else if (y >= 120 && y <= 160) {
            memset(row, 0xff, video_x);
            row[200 + (y - 120)] = 0x00;
            row[201 + (y - 120)] = 0x00;
            px = row;
        } else if (y >= 180 && y < 200) {
            memset(row, 0xff, video_x);
            for (int x = 32; x < 160; x++)
                row[x] = ((x + y) & 1) ? 0x00 : 0xff;
            px = row;
        }
        assert(d->page_line(j, y, px) == 0);
    }
    assert(d->page_end(j) == 0);

    // A short noise band fits in one 64 KiB plane. The dense page must
    // continue across planes without repeating the JBIG header.
    const int noisy_rows[] = {48, 700};
    for (int page = 0; page < 2; ++page) {
        assert(d->page_begin(j, 4960, 7016, 1) == 0);
        uint32_t lfsr = 0x13579bdfu;
        for (int y = 0; y < 7016; y++) {
            const uint8_t *px = NULL;
            if (y >= 200 && y < 200 + noisy_rows[page]) {
                for (int x = 0; x < 4960; x++) {
                    lfsr = (lfsr >> 1) ^ (-(lfsr & 1u) & 0xd0000001u);
                    row[x] = (uint8_t)(lfsr & 0xffu);
                }
                px = row;
            }
            assert(d->page_line(j, y, px) == 0);
        }
        assert(d->page_end(j) == 0);
    }
    assert(d->job_end(j) == 0);
    free(row);

    static const char marker[] = ",XQX";
    const uint8_t *xqx = NULL;
    for (size_t i = 0; i + 4 <= out.len; i++) {
        if (memcmp(out.data + i, marker, 4) == 0) {
            xqx = out.data + i + 4;
            break;
        }
    }
    assert(xqx != NULL && has_bytes(&out, "@PJL JOB\n", 9) &&
           has_bytes(&out, "@PJL INFO STATUS\n", 17) && has_bytes(&out, "@PJL EOJ\n", 9));
    assert(!has_bytes(&out, "\n\x00\033%-12345X,XQX", 15));

    size_t pos = (size_t)(xqx - out.data);
    mem_buf_t page1_jbg = {0}, page2_jbg = {0};
    size_t dense_bytes = 0;
    bool saw_start_doc = false, saw_end_doc = false;
    int pages_started = 0, pages_ended = 0, planes = 0, cont_planes = 0;

    while (pos + 8 <= out.len) {
        uint32_t ctype = rd_u32be(out.data + pos + 0);
        uint32_t cval = rd_u32be(out.data + pos + 4);
        pos += 8;

        if (ctype == 1) { // XQX_START_DOC
            assert(cval == 7 && pos + 7u * 12u <= out.len);
            assert(rd_u32be(out.data + pos) == 0x80000000u && rd_u32be(out.data + pos + 8) == 84u);
            pos += 7u * 12u;
            saw_start_doc = true;
        } else if (ctype == 3) { // XQX_START_PAGE
            assert(cval == 15 && pos + 15u * 12u <= out.len);
            assert(rd_u32be(out.data + pos) == 0x80000000u && rd_u32be(out.data + pos + 8) == 180u);
            assert(rd_u32be(out.data + pos + 7 * 12 + 8) == (uint32_t)width);
            assert(rd_u32be(out.data + pos + 8 * 12 + 8) == (uint32_t)height);
            assert(rd_u32be(out.data + pos + 10 * 12 + 8) == (uint32_t)video_x);
            assert(rd_u32be(out.data + pos + 11 * 12 + 8) == (uint32_t)height);
            pos += 15u * 12u;
            pages_started++;
        } else if (ctype == 5) { // XQX_START_PLANE
            assert(cval == 4);
            bool first_plane = (rd_u32be(out.data + pos + 8) == 64u);
            assert(first_plane == (planes == pages_started - 1));
            if (first_plane) {
                assert(pos + 64u <= out.len);
                assert(rd_u32be(out.data + pos + 24) == 0x40000002u && rd_u32be(out.data + pos + 28) == 20u);
                const uint8_t *bih = out.data + pos + 32;
                assert(rd_u32be(bih + 4) == (uint32_t)width && rd_u32be(bih + 8) == (uint32_t)height);
                assert(rd_u32be(bih + 12) == 128u && bih[16] == 0 && bih[17] == 0);
                assert(bih[18] == 0x03 && bih[19] == 0x5c);
                if (pages_started == 1)
                    mem_write(&page1_jbg, bih, 20);
                else if (pages_started == 2)
                    mem_write(&page2_jbg, bih, 20);
                pos += 64u;
            } else {
                assert(rd_u32be(out.data + pos + 8) == 48u && pos + 48u <= out.len);
                pos += 48u;
                cont_planes++;
                assert(pages_started == 3 && dense_bytes == (size_t)cont_planes * 65536u);
            }
            planes++;
        } else if (ctype == 7) { // XQX_JBIG
            assert(cval > 0 && cval <= 65536u && pos + cval <= out.len);
            if (pages_started == 1)
                mem_write(&page1_jbg, out.data + pos, cval);
            else if (pages_started == 2)
                mem_write(&page2_jbg, out.data + pos, cval);
            else if (pages_started == 3)
                dense_bytes += cval;
            pos += cval;
        } else if (ctype == 6) { // XQX_END_PLANE
            assert(cval == 0);
        } else if (ctype == 4) { // XQX_END_PAGE
            assert(cval == 0);
            pages_ended++;
        } else if (ctype == 2) { // XQX_END_DOC
            assert(cval == 0);
            saw_end_doc = true;
            break;
        } else {
            assert(0 && "unexpected XQX chunk type");
        }
    }
    assert(saw_start_doc && saw_end_doc && pages_started == 3 && pages_ended == 3);
    // Page 2 has >8 KiB of JBIG1 data yet stays within a single 64 KiB XQX plane.
    assert(page2_jbg.len > 8192u && page2_jbg.len <= 65556u);
    assert(dense_bytes > 65536u && planes == 3 + cont_planes);
    assert((size_t)cont_planes == (dense_bytes - 1) / 65536u);
    assert(has_bytes(&page1_jbg, "\xff\x02", 2) && has_bytes(&page2_jbg, "\xff\x02", 2));

    // Also verify 300 dpi input 2x-expands to native 600 dpi 4784/4864x6848 XQX.
    mem_buf_t out300 = {0};
    printer_io_t io300 = {.write = mem_write, .ctx = &out300};
    void *j300 = d->job_begin(d, &io300, 300, 0);
    assert(j300 != NULL && d->page_begin(j300, 2480, 3508, 1) == 0);
    uint8_t *r300 = malloc(2480);
    assert(r300 != NULL);
    memset(r300, 0xff, 2480);
    memset(r300 + 200, 0x00, 300);
    for (int y = 0; y < 3508; y++)
        assert(d->page_line(j300, y, (y >= 100 && y < 120) ? r300 : NULL) == 0);
    assert(d->page_end(j300) == 0 && d->job_end(j300) == 0);
    assert(out300.len > 500 && has_bytes(&out300, ",XQX", 4));
    free(r300);
    free(out300.data);

    const char *dump = getenv("XQX_DUMP_JBG");
    if (dump && dump[0]) {
        FILE *f = fopen(dump, "wb");
        assert(f != NULL);
        assert(fwrite(page1_jbg.data, 1, page1_jbg.len, f) == page1_jbg.len);
        fclose(f);
    }

    free(page1_jbg.data);
    free(page2_jbg.data);
    free(out.data);
    puts("PASS hp-xqx JBIG1 & XQX (,XQX) framing verification");
}

typedef struct {
    const uint8_t *in;
    size_t len, bitpos;
} hiscoa_dec_t;

static int hs_dec_bit(hiscoa_dec_t *d)
{
    size_t byte_i = d->bitpos >> 3;
    assert(byte_i < d->len);
    uint8_t b = (uint8_t)(d->in[byte_i] ^ 0x43u);
    int bit = (b >> (7u - (d->bitpos & 7u))) & 1u;
    d->bitpos++;
    return bit;
}

static unsigned hs_dec_bits(hiscoa_dec_t *d, unsigned n)
{
    unsigned v = 0;
    for (unsigned i = 0; i < n; i++)
        v = (v << 1) | (unsigned)hs_dec_bit(d);
    return v;
}

static unsigned hs_dec_elias(hiscoa_dec_t *d)
{
    unsigned ones = 0;
    while (ones < 6 && hs_dec_bit(d) == 1)
        ones++;
    if (ones == 6)
        return 0;
    if (ones == 0) {
        if (hs_dec_bit(d) == 0)
            return 1;
        return hs_dec_bit(d) ? 2u : 3u;
    }
    unsigned raw = hs_dec_bits(d, ones + 1u);
    return (1u << (ones + 2u)) - 1u - raw;
}

static size_t hiscoa_decompress_band(const uint8_t *in, size_t in_len, size_t *consumed, uint8_t *out,
                                     size_t out_cap, unsigned line_size)
{
    hiscoa_dec_t d = {.in = in, .len = in_len, .bitpos = 0};
    unsigned origin[6] = {line_size, 0, line_size - 7u, 1u, 0, 4u};
    uint8_t stash[16] = {0};
    unsigned nstash = 0, prefix = 0;
    size_t out_pos = 0;

    for (;;) {
        unsigned ones = 0;
        while (ones < 7 && hs_dec_bit(&d) == 1)
            ones++;
        if (ones == 7) {
            assert(hs_dec_bit(&d) == 0); // END = 11111110
            unsigned eob = hs_dec_bits(&d, 2);
            assert(eob == 0);
            break;
        }

        int rep_cmd = -1;
        if (ones == 0) {
            rep_cmd = 0;
        } else if (ones == 1) {
            assert(prefix == 0);
            unsigned idx = hs_dec_bits(&d, 4);
            unsigned si = (15u - idx) & 0x0Fu;
            assert(si < nstash);
            uint8_t val = stash[si];
            for (unsigned k = si; k > 0; k--)
                stash[k] = stash[k - 1];
            stash[0] = val;
            assert(out_pos < out_cap);
            out[out_pos++] = val;
            continue;
        } else if (ones == 2) {
            if (hs_dec_bit(&d) == 1) {
                assert(prefix == 0);
                uint8_t val = (uint8_t)hs_dec_bits(&d, 8);
                if (nstash < 16u)
                    nstash++;
                for (unsigned k = nstash - 1u; k > 0; k--)
                    stash[k] = stash[k - 1];
                stash[0] = val;
                assert(out_pos < out_cap);
                out[out_pos++] = val;
                continue;
            }
            rep_cmd = 2;
        } else if (ones == 3 || ones == 4 || ones == 5) {
            rep_cmd = (int)ones;
        } else if (ones == 6) {
            if (hs_dec_bit(&d) == 1) {
                assert(prefix == 0);
                if (nstash < 16u)
                    nstash++;
                for (unsigned k = nstash - 1u; k > 0; k--)
                    stash[k] = stash[k - 1];
                stash[0] = 0x00;
                assert(out_pos < out_cap);
                out[out_pos++] = 0x00;
                continue;
            }
            assert(prefix == 0);
            unsigned k = hs_dec_bits(&d, 2);
            unsigned raw = hs_dec_bits(&d, k);
            prefix = 128u * ((2u << k) - 1u - raw);
            continue;
        }

        assert(rep_cmd >= 0 && rep_cmd < 6 && origin[rep_cmd] > 0);
        unsigned count = prefix + hs_dec_elias(&d);
        prefix = 0;
        unsigned dist = origin[rep_cmd];
        assert(out_pos >= dist && out_pos + count <= out_cap);
        for (unsigned c = 0; c < count; c++) {
            uint8_t v = out[out_pos - dist];
            out[out_pos++] = v;
        }
        if (rep_cmd == 2) {
            unsigned t = origin[2];
            origin[2] = origin[0];
            origin[0] = t;
        } else if (rep_cmd == 5) {
            unsigned t = origin[5];
            origin[5] = origin[3];
            origin[3] = t;
        }
    }

    size_t aligned_bits = (d.bitpos + 31u) & ~(size_t)31u;
    *consumed = aligned_bits >> 3;
    return out_pos;
}

typedef struct {
    mem_buf_t rx_accum;
    mem_buf_t tx_queue;
    size_t tx_pos;
    mem_buf_t print_data;
    bool initialized;
    bool got_data_end;
    bool fired;
    bool expect_xstatus_only;
    uint8_t expect_parm0, expect_parm1, expect_media;
    bool saw_ident, saw_job_begin, saw_gpio, saw_chkstatus, saw_lbp3000_setup, saw_lbp6000_setup;
    bool saw_job_setup1, saw_job_setup2, saw_job_setup6, saw_job_setup4;
    bool saw_start1, saw_start2, saw_start3, saw_upload2, saw_parms, saw_job_end;
    uint16_t page_decoding, page_received, page_out, page_completed;
    int status_polls;
} capt_mock_t;

static void capt_mock_push_reply(capt_mock_t *m, uint16_t cmd, const uint8_t *payload, size_t plen)
{
    size_t total = 4u + (plen < 2u ? 2u : plen);
    uint8_t pkt[128] = {0};
    assert(total <= sizeof(pkt));
    pkt[0] = (uint8_t)cmd;
    pkt[1] = (uint8_t)(cmd >> 8);
    pkt[2] = (uint8_t)total;
    pkt[3] = (uint8_t)(total >> 8);
    if (payload && plen)
        memcpy(pkt + 4, payload, plen);
    mem_write(&m->tx_queue, pkt, total);
}

static void capt_mock_handle_pkt(capt_mock_t *m, uint16_t cmd, const uint8_t *pay, size_t plen)
{
    if (cmd == 0xA1A1) { // CAPT_IDENT
        m->saw_ident = true;
        uint8_t id[2] = {0x00, 0x00};
        capt_mock_push_reply(m, cmd, id, sizeof(id));
    } else if (cmd == 0xA3A2) { // CAPT_START_0
        capt_mock_push_reply(m, cmd, NULL, 0);
    } else if (cmd == 0xA2A0) { // CAPT_JOB_BEGIN
        assert(plen == 8 && memcmp(pay, (const uint8_t[8]){0}, 8) == 0);
        m->saw_job_begin = true;
        uint8_t r[4] = {0x00, 0x00, 0x42, 0x00}; // assigned job_id = 0x0042
        capt_mock_push_reply(m, cmd, r, sizeof(r));
    } else if (cmd == 0xE1A2 || cmd == 0xE0A3 || cmd == 0xE0A2 || cmd == 0xE0A4) { // GPIO / START_1..3
        if (cmd == 0xE1A2) m->saw_gpio = true;
        if (cmd == 0xE0A3) m->saw_start1 = true;
        if (cmd == 0xE0A2) m->saw_start2 = true;
        if (cmd == 0xE0A4) m->saw_start3 = true;
        capt_mock_push_reply(m, cmd, NULL, 0);
    } else if (cmd == 0xE0A6) { // CAPT_LBP3000_SETUP_0
        assert(plen == 2);
        m->saw_lbp3000_setup = true;
        capt_mock_push_reply(m, cmd, pay, plen);
    } else if (cmd == 0xE0BA) { // CAPT_LBP6000_SETUP_0
        assert(plen == 2 && pay[0] == 0x01);
        m->saw_lbp6000_setup = true;
        capt_mock_push_reply(m, cmd, pay, plen);
    } else if (cmd == 0xE0A5) { // CAPT_UPLOAD_2
        assert(plen == 16 && pay[0] == 0xEE && pay[1] == 0xDB && pay[2] == 0xEA && pay[3] == 0xAD);
        m->saw_upload2 = true;
        m->initialized = true;
        capt_mock_push_reply(m, cmd, NULL, 0);
    } else if (cmd == 0xE1A1) { // CAPT_JOB_SETUP
        assert(plen == 72 && rd_u16le(pay + 18) == 0x0042);
        if (pay[16] == 1) m->saw_job_setup1 = true;
        else if (pay[16] == 2) m->saw_job_setup2 = true;
        else if (pay[16] == 6) m->saw_job_setup6 = true;
        else if (pay[16] == 4) m->saw_job_setup4 = true;
        capt_mock_push_reply(m, cmd, NULL, 0);
    } else if (cmd == 0xD0A9) { // CAPT_SET_PARMS
        assert(plen >= 48);
        assert(rd_u16le(pay) == 0xD0A0 && rd_u16le(pay + 2) == 44);
        assert(pay[6] == m->expect_parm0 && pay[7] == m->expect_parm1 && pay[16] == m->expect_media);
        assert(pay[8] == 0x02 && rd_u16le(pay + 30) == 592);
        assert(rd_u16le(pay + 26) == (m->saw_lbp3000_setup ? 120 : 118));
        assert(rd_u16le(pay + 28) == (m->saw_lbp3000_setup ? 96 : 118));
        assert(rd_u16le(pay + 32) == (m->saw_lbp3000_setup ? 6776 : 6780));
        m->saw_parms = true;
    } else if (cmd == 0xC0A0) { // CAPT_PRINT_DATA
        assert(plen > 0);
        mem_write(&m->print_data, pay, plen);
        m->page_decoding = 1;
    } else if (cmd == 0xC0A4) { // CAPT_PRINT_DATA_END
        assert(plen == 0);
        m->got_data_end = true;
        m->page_decoding = 1;
    } else if (cmd == 0xE0A7) { // CAPT_FIRE
        assert(plen == 2 && rd_u16le(pay) == 1);
        m->fired = true;
        capt_mock_push_reply(m, cmd, NULL, 0);
    } else if (cmd == 0xE0A9) { // CAPT_JOB_END
        assert(plen == 2 && rd_u16le(pay) == 0x0042);
        m->saw_job_end = true;
        capt_mock_push_reply(m, cmd, NULL, 0);
    } else if (cmd == 0xE0A0 || cmd == 0xA0A8) { // CHKSTATUS / CHKXSTATUS
        if (cmd == 0xE0A0) {
            m->saw_chkstatus = true;
            assert(!m->expect_xstatus_only);
        }
        m->status_polls++;
        if (m->got_data_end)
            m->page_received = 1;
        if (m->fired) {
            m->page_out = 1;
            m->page_completed = 1;
        }
        uint16_t st0 = (uint16_t)((m->initialized ? 0 : (1u << 5)) | (1u << 8));
        if (cmd == 0xE0A0) {
            // Test packed BCD quirk on status reply length (14 in BCD = 0x0014 -> 20, or plain 6)
            uint8_t s[2] = {(uint8_t)st0, (uint8_t)(st0 >> 8)};
            capt_mock_push_reply(m, cmd, s, sizeof(s));
        } else {
            uint8_t xs[84] = {0};
            xs[0] = (uint8_t)st0;
            xs[1] = (uint8_t)(st0 >> 8);
            xs[14] = (uint8_t)m->page_decoding;
            xs[18] = (uint8_t)m->page_out;
            xs[20] = (uint8_t)m->page_completed;
            xs[34] = (uint8_t)m->page_received;
            capt_mock_push_reply(m, cmd, xs, sizeof(xs));
        }
    } else {
        assert(0 && "unexpected CAPT command");
    }
}

static int capt_mock_write(void *ctx, const uint8_t *data, size_t len)
{
    capt_mock_t *m = ctx;
    mem_write(&m->rx_accum, data, len);
    while (m->rx_accum.len >= 4) {
        uint16_t cmd = rd_u16le(m->rx_accum.data);
        uint16_t sz = rd_u16le(m->rx_accum.data + 2);
        assert(sz >= 4);
        if (m->rx_accum.len < sz)
            break;
        capt_mock_handle_pkt(m, cmd, m->rx_accum.data + 4, sz - 4u);
        size_t rem = m->rx_accum.len - sz;
        if (rem)
            memmove(m->rx_accum.data, m->rx_accum.data + sz, rem);
        m->rx_accum.len = rem;
    }
    return 0;
}

static int capt_mock_read(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)timeout_ms;
    capt_mock_t *m = ctx;
    if (m->tx_pos >= m->tx_queue.len)
        return 0;
    size_t avail = m->tx_queue.len - m->tx_pos;
    // Simulate split 6-byte USB packet followed by payload remainder
    size_t take = (avail > 6 && cap >= 6 && m->tx_pos == 0) ? 6 : avail;
    if (take > cap)
        take = cap;
    memcpy(buf, m->tx_queue.data + m->tx_pos, take);
    m->tx_pos += take;
    if (m->tx_pos == m->tx_queue.len) {
        m->tx_queue.len = 0;
        m->tx_pos = 0;
    }
    return (int)take;
}

static void test_capt_driver(void)
{
    const printer_driver_t *d = printer_driver_find("canon-capt");
    assert(d != NULL && !d->color && !d->scanner && d->usb_vid == 0x04a9 && d->usb_pid == 0x2676);

    capt_mock_t mock = {.expect_parm0 = 0x30, .expect_parm1 = 0x2A, .expect_media = 0x00};
    printer_io_t io = {.write = capt_mock_write, .read = capt_mock_read, .ctx = &mock};
    void *j = d->job_begin(d, &io, 600, 0); // A4 @ 600 dpi
    assert(j != NULL);

    const int src_w = 4961, src_h = 7016;
    const int margin = 118, line_bytes = 592, num_lines = 6780;
    assert(d->page_begin(j, src_w, src_h, 1) == 0);

    uint8_t *src_row = malloc(src_w);
    uint8_t *expected_bmp = calloc((size_t)line_bytes * num_lines, 1);
    assert(src_row != NULL && expected_bmp != NULL);

    for (int y = 0; y < src_h; y++) {
        const uint8_t *px = NULL;
        int cy = y - margin;
        if (y >= 130 && y < 146) { // solid black bar (>128 bytes -> LONGREP3 + PREFIX)
            memset(src_row, 0xff, src_w);
            memset(src_row + margin + 16, 0x00, 200 * 8);
            px = src_row;
        } else if (y >= 160 && y < 176) { // 4-byte repeating pattern (LONGREP5 + swap + REPBYTE)
            memset(src_row, 0xff, src_w);
            for (int b = 0; b < 64; b++) {
                uint8_t pat = (b & 3) == 0 ? 0x55 : (b & 3) == 1 ? 0xAA : (b & 3) == 2 ? 0x33 : 0xCC;
                for (int bit = 0; bit < 8; bit++) {
                    if (pat & (0x80u >> bit))
                        src_row[margin + (10 + b) * 8 + bit] = 0x00;
                }
            }
            px = src_row;
        } else if (y >= 200 && y < 232) { // diagonally shifted 7 bytes/line (LONGREP2 + swap)
            memset(src_row, 0xff, src_w);
            int start_b = 10 + (y - 200) * 7;
            for (int bit = 0; bit < 16; bit++)
                src_row[margin + start_b * 8 + bit] = 0x00;
            px = src_row;
        }
        if (px && cy >= 0 && cy < num_lines) {
            uint8_t *erow = expected_bmp + (size_t)cy * line_bytes;
            for (int x = 0; x < line_bytes * 8; x++) {
                if (px[margin + x] == 0x00)
                    erow[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
            }
        }
        assert(d->page_line(j, y, px) == 0);
    }
    assert(d->page_end(j) == 0);
    assert(d->job_end(j) == 0);
    free(src_row);

    assert(mock.rx_accum.len == 0);
    assert(mock.saw_ident && mock.saw_job_begin && mock.saw_gpio && mock.saw_chkstatus &&
           !mock.saw_lbp3000_setup && !mock.saw_lbp6000_setup && mock.saw_job_setup1 && mock.saw_start1 &&
           mock.saw_start2 && mock.saw_start3 && mock.saw_upload2 && mock.saw_parms && mock.got_data_end &&
           mock.saw_job_setup2 && mock.fired && mock.saw_job_setup6 && mock.saw_job_setup4 && mock.saw_job_end);

    uint8_t *decoded_bmp = calloc((size_t)line_bytes * num_lines, 1);
    assert(decoded_bmp != NULL);
    size_t in_pos = 0, out_pos = 0;
    int band_idx = 0;
    while (in_pos < mock.print_data.len) {
        size_t consumed = 0;
        size_t got = hiscoa_decompress_band(mock.print_data.data + in_pos, mock.print_data.len - in_pos, &consumed,
                                            decoded_bmp + out_pos, (size_t)line_bytes * num_lines - out_pos,
                                            line_bytes);
        unsigned expect_lines = (band_idx < num_lines / 70) ? 70u : (unsigned)(num_lines % 70);
        assert(got == (size_t)line_bytes * expect_lines);
        in_pos += consumed;
        out_pos += got;
        band_idx++;
    }
    assert(out_pos == (size_t)line_bytes * num_lines);
    assert(memcmp(decoded_bmp, expected_bmp, (size_t)line_bytes * num_lines) == 0);

    // CAPT requires a back channel before writing even the first command.
    mem_buf_t dry_wire = {0};
    printer_io_t dry_io = {.write = mem_write, .ctx = &dry_wire};
    assert(d->test_page(d, &dry_io, 600, "CAPT") != 0);
    assert(dry_wire.len == 0);

    // Exercise LBP3000, LBP3010 (CAPT v3), and LBP6000 (CAPT v3) protocol variants
    static const struct {
        const char *id;
        bool xstatus_only, expect_gpio, expect_lbp3000, expect_lbp6000;
        uint8_t p0, p1, media;
    } capt_vars[] = {
        {"canon-capt-lbp3000", false, false, true, false, 0x30, 0x2A, 0x00},
        {"canon-capt-v3", true, true, false, false, 0xBA, 0x09, 0x01},
        {"canon-capt-lbp6000", true, true, false, true, 0xBA, 0x09, 0x01},
    };
    for (size_t vi = 0; vi < sizeof(capt_vars) / sizeof(capt_vars[0]); vi++) {
        const printer_driver_t *vd = printer_driver_find(capt_vars[vi].id);
        assert(vd != NULL);
        capt_mock_t vm = {
            .expect_xstatus_only = capt_vars[vi].xstatus_only,
            .expect_parm0 = capt_vars[vi].p0,
            .expect_parm1 = capt_vars[vi].p1,
            .expect_media = capt_vars[vi].media,
        };
        printer_io_t vio = {.write = capt_mock_write, .read = capt_mock_read, .ctx = &vm};
        void *vj = vd->job_begin(vd, &vio, 600, 0);
        assert(vj != NULL && vd->page_begin(vj, src_w, 16, 1) == 0);
        for (int y = 0; y < 16; y++)
            assert(vd->page_line(vj, y, NULL) == 0);
        assert(vd->page_end(vj) == 0 && vd->job_end(vj) == 0);
        assert(vm.saw_parms && vm.got_data_end && vm.fired && vm.saw_job_end);
        assert(vm.saw_gpio == capt_vars[vi].expect_gpio);
        assert(vm.saw_lbp3000_setup == capt_vars[vi].expect_lbp3000);
        assert(vm.saw_lbp6000_setup == capt_vars[vi].expect_lbp6000);
        assert(vm.saw_chkstatus == !capt_vars[vi].xstatus_only);
        free(vm.rx_accum.data);
        free(vm.tx_queue.data);
        free(vm.print_data.data);
    }

    free(dry_wire.data);
    free(decoded_bmp);
    free(expected_bmp);
    free(mock.rx_accum.data);
    free(mock.tx_queue.data);
    free(mock.print_data.data);
    puts("PASS canon-capt (LBP2900/3000/3010/6000) bidirectional handshake + Hi-SCoA decompression round-trip");
}

static int tcp_write_cb(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    return net_printer_write(data, len);
}

static int tcp_sync_cb(void *ctx, const char *what)
{
    (void)ctx;
    (void)what;
    return net_printer_flush();
}

static void test_loopback_tcp9100(void)
{
    // Obtain a closed ephemeral port to verify failed probe.
    int tmp = socket(AF_INET, SOCK_STREAM, 0);
    assert(tmp >= 0);
    struct sockaddr_in caddr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(bind(tmp, (struct sockaddr *)&caddr, sizeof(caddr)) == 0);
    socklen_t clen = sizeof(caddr);
    assert(getsockname(tmp, (struct sockaddr *)&caddr, &clen) == 0);
    uint16_t closed_port = ntohs(caddr.sin_port);
    close(tmp);

    // Bind live mock TCP 9100 server on loopback.
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(lfd >= 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in laddr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(bind(lfd, (struct sockaddr *)&laddr, sizeof(laddr)) == 0 && listen(lfd, 4) == 0);
    socklen_t llen = sizeof(laddr);
    assert(getsockname(lfd, (struct sockaddr *)&laddr, &llen) == 0);
    uint16_t port = ntohs(laddr.sin_port);

    server_ctx_t srv = {.listen_fd = lfd};
    pthread_t th;
    assert(pthread_create(&th, NULL, mock_9100_server, &srv) == 0);

    printer_target_config_t cfg;
    printer_target_defaults(&cfg);
    cfg.mode = PRINTER_TARGET_NET;
    snprintf(cfg.host, sizeof(cfg.host), "127.0.0.1");
    cfg.port = port;
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "generic-pcl5e");
    static const printer_target_hooks_t hooks = {.allow_loopback = true};
    printer_target_init(&cfg, &hooks);

    char err[96];
    assert(net_printer_probe("127.0.0.1", closed_port, 500, err, sizeof(err)) < 0);
    assert(net_printer_probe("127.0.0.1", port, 1000, err, sizeof(err)) == 0);

    // Job 1: PCL5e test page over loopback TCP.
    const printer_driver_t *pcl = printer_target_driver();
    assert(pcl != NULL);
    mem_buf_t ref1 = {0};
    printer_io_t rio1 = {.write = mem_write, .ctx = &ref1};
    assert(pcl->test_page(pcl, &rio1, 300, "REF") == 0);

    // Maintenance lock must block new network print jobs until released.
    assert(net_printer_maintenance_begin());
    assert(!net_printer_maintenance_begin());
    assert(net_printer_job_begin() < 0);
    net_printer_maintenance_end();

    assert(net_printer_job_begin() == 0);
    printer_io_t tio = {.write = tcp_write_cb, .sync = tcp_sync_cb};
    assert(pcl->test_page(pcl, &tio, 300, "REF") == 0);
    net_printer_job_end(false);

    // Job 2: Generic PS test page over loopback TCP.
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "generic-ps");
    printer_target_init(&cfg, &hooks);
    const printer_driver_t *ps = printer_target_driver();
    assert(ps != NULL);
    mem_buf_t ref2 = {0};
    printer_io_t rio2 = {.write = mem_write, .ctx = &ref2};
    assert(ps->test_page(ps, &rio2, 150, "REF") == 0);

    // Maintenance lock must block new network print jobs until released.
    assert(net_printer_maintenance_begin());
    assert(!net_printer_maintenance_begin());
    assert(net_printer_job_begin() < 0);
    net_printer_maintenance_end();

    assert(net_printer_job_begin() == 0);
    assert(ps->test_page(ps, &tio, 150, "REF") == 0);
    net_printer_job_end(false);

    // Job 3: Generic PCL-XL (PCL 6) test page over loopback TCP.
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "generic-pclxl");
    printer_target_init(&cfg, &hooks);
    const printer_driver_t *pclxl = printer_target_driver();
    assert(pclxl != NULL);
    mem_buf_t ref3 = {0};
    printer_io_t rio3 = {.write = mem_write, .ctx = &ref3};
    assert(pclxl->test_page(pclxl, &rio3, 150, "REF") == 0);

    assert(net_printer_job_begin() == 0);
    assert(pclxl->test_page(pclxl, &tio, 150, "REF") == 0);
    net_printer_job_end(false);

    // Job 4: Generic PCLm test page over loopback TCP.
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "generic-pclm");
    printer_target_init(&cfg, &hooks);
    const printer_driver_t *pclm = printer_target_driver();
    assert(pclm != NULL);
    mem_buf_t ref4 = {0};
    printer_io_t rio4 = {.write = mem_write, .ctx = &ref4};
    assert(pclm->test_page(pclm, &rio4, 150, "REF") == 0);

    assert(net_printer_job_begin() == 0);
    assert(pclm->test_page(pclm, &tio, 150, "REF") == 0);
    net_printer_job_end(false);

    // Job 5: Generic IPP/PWG Raster stream over loopback TCP.
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "generic-ipp-pwg");
    printer_target_init(&cfg, &hooks);
    const printer_driver_t *ipp = printer_target_driver();
    assert(ipp != NULL);
    mem_buf_t ref5 = {0};
    printer_io_t rio5 = {.write = mem_write, .ctx = &ref5};
    assert(ipp->test_page(ipp, &rio5, 150, "REF") == 0);

    assert(net_printer_job_begin() == 0);
    assert(ipp->test_page(ipp, &tio, 150, "REF") == 0);
    net_printer_job_end(false);

    // Job 6: Epson ESC/P-R test page over loopback TCP.
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "epson-escpr");
    printer_target_init(&cfg, &hooks);
    const printer_driver_t *escpr = printer_target_driver();
    assert(escpr != NULL);
    mem_buf_t ref6 = {0};
    printer_io_t rio6 = {.write = mem_write, .ctx = &ref6};
    assert(escpr->test_page(escpr, &rio6, 360, "REF") == 0);

    assert(net_printer_job_begin() == 0);
    assert(escpr->test_page(escpr, &tio, 360, "REF") == 0);
    net_printer_job_end(false);

    // Job 7: Generic SPL2 / QPDL test page over loopback TCP.
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "generic-spl2");
    printer_target_init(&cfg, &hooks);
    const printer_driver_t *spl2 = printer_target_driver();
    assert(spl2 != NULL);
    mem_buf_t ref7 = {0};
    printer_io_t rio7 = {.write = mem_write, .ctx = &ref7};
    assert(spl2->test_page(spl2, &rio7, 300, "REF") == 0);

    assert(net_printer_job_begin() == 0);
    assert(spl2->test_page(spl2, &tio, 300, "REF") == 0);
    net_printer_job_end(false);

    // Job 8: HP ZjStream test page over loopback TCP.
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "hp-zjstream");
    printer_target_init(&cfg, &hooks);
    const printer_driver_t *zjs = printer_target_driver();
    assert(zjs != NULL);
    mem_buf_t ref8 = {0};
    printer_io_t rio8 = {.write = mem_write, .ctx = &ref8};
    assert(zjs->test_page(zjs, &rio8, 600, "REF") == 0);

    assert(net_printer_job_begin() == 0);
    assert(zjs->test_page(zjs, &tio, 600, "REF") == 0);
    net_printer_job_end(false);

    pthread_join(th, NULL);
    close(lfd);

    assert(srv.probe_bytes == 0);
    assert(srv.rx[0].len == ref1.len && memcmp(srv.rx[0].data, ref1.data, ref1.len) == 0);
    assert(srv.rx[1].len == ref2.len && memcmp(srv.rx[1].data, ref2.data, ref2.len) == 0);
    assert(srv.rx[2].len == ref3.len && memcmp(srv.rx[2].data, ref3.data, ref3.len) == 0);
    assert(srv.rx[3].len == ref4.len && memcmp(srv.rx[3].data, ref4.data, ref4.len) == 0);
    assert(srv.rx[4].len == ref5.len && memcmp(srv.rx[4].data, ref5.data, ref5.len) == 0);
    assert(srv.rx[5].len == ref6.len && memcmp(srv.rx[5].data, ref6.data, ref6.len) == 0);
    assert(srv.rx[6].len == ref7.len && memcmp(srv.rx[6].data, ref7.data, ref7.len) == 0);
    assert(srv.rx[7].len == ref8.len && memcmp(srv.rx[7].data, ref8.data, ref8.len) == 0);
    free(ref1.data);
    free(ref2.data);
    free(ref3.data);
    free(ref4.data);
    free(ref5.data);
    free(ref6.data);
    free(ref7.data);
    free(ref8.data);
    free(srv.rx[0].data);
    free(srv.rx[1].data);
    free(srv.rx[2].data);
    free(srv.rx[3].data);
    free(srv.rx[4].data);
    free(srv.rx[5].data);
    free(srv.rx[6].data);
    free(srv.rx[7].data);
    puts("PASS loopback TCP 9100 probe & exact stream delivery");
}

typedef struct {
    int lfd;
    uint16_t port;
    volatile bool cancel_on_second_chunk;
    int nextdoc_reqs;
    bool saw_503_retry;
    volatile bool saw_delete;
    mem_buf_t rx_post;
    uint8_t jpeg_payload[512];
} mock_escl_t;

static void *mock_escl_thread(void *arg)
{
    mock_escl_t *m = arg;
    for (;;) {
        int cfd = accept(m->lfd, NULL, NULL);
        if (cfd < 0)
            break;
        char req[2048];
        size_t len = 0;
        while (len + 1 < sizeof(req)) {
            ssize_t n = recv(cfd, req + len, sizeof(req) - 1 - len, 0);
            if (n <= 0)
                break;
            len += (size_t)n;
            req[len] = 0;
            if (strstr(req, "\r\n\r\n"))
                break;
        }
        char *hend = strstr(req, "\r\n\r\n");
        if (hend) {
            const char *cl = strcasestr(req, "Content-Length:");
            if (cl) {
                size_t want = (size_t)atoi(cl + 15);
                size_t have = len - (size_t)((hend + 4) - req);
                while (have < want && len + 1 < sizeof(req)) {
                    ssize_t n = recv(cfd, req + len, sizeof(req) - 1 - len, 0);
                    if (n <= 0)
                        break;
                    len += (size_t)n;
                    have += (size_t)n;
                }
                req[len] = 0;
            }
        }

        if (!strncmp(req, "GET /eSCL/ScannerCapabilities ", 30)) {
            static const char caps[] =
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                "<scan:ScannerCapabilities xmlns:scan=\"http://schemas.hp.com/imaging/escl/2011/05/03\" "
                "xmlns:pwg=\"http://www.pwg.org/schemas/2010/12/sm\">"
                "<pwg:MakeAndModel>Test eSCL Scanner 3000</pwg:MakeAndModel>"
                "</scan:ScannerCapabilities>";
            char resp[1024];
            size_t clen = strlen(caps);
            int n = snprintf(resp, sizeof(resp),
                             "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\nTransfer-Encoding: chunked\r\n"
                             "Connection: close\r\n\r\n%zx\r\n%s\r\n0\r\n\r\n",
                             clen, caps);
            send(cfd, resp, (size_t)n, 0);
        } else if (!strncmp(req, "GET /https/ScannerCapabilities ", 31)) {
            static const char redir[] =
                "HTTP/1.1 301 Moved Permanently\r\n"
                "Location: https://127.0.0.1/eSCL/ScannerCapabilities\r\n"
                "Content-Length: 0\r\nConnection: close\r\n\r\n";
            send(cfd, redir, sizeof(redir) - 1, 0);
        } else if (!strncmp(req, "POST /eSCL/ScanJobs ", 20)) {
            if (hend)
                mem_write(&m->rx_post, (const uint8_t *)(hend + 4), strlen(hend + 4));
            static const char created[] =
                "HTTP/1.1 201 Created\r\n"
                "Location: http://127.0.0.1/eSCL/ScanJobs/job-42\r\n"
                "Content-Length: 0\r\nConnection: close\r\n\r\n";
            send(cfd, created, sizeof(created) - 1, 0);
        } else if (!strncmp(req, "GET /eSCL/ScanJobs/job-42/NextDocument ", 39)) {
            m->nextdoc_reqs++;
            if (m->saw_503_retry && m->nextdoc_reqs == 1) {
                static const char busy[] =
                    "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send(cfd, busy, sizeof(busy) - 1, 0);
            } else {
                static const char hdr[] =
                    "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nTransfer-Encoding: chunked\r\n"
                    "Connection: close\r\n\r\n";
                send(cfd, hdr, sizeof(hdr) - 1, 0);
                char chdr[16];
                int c1 = snprintf(chdr, sizeof(chdr), "%zx\r\n", (size_t)200);
                send(cfd, chdr, (size_t)c1, 0);
                send(cfd, m->jpeg_payload, 200, 0);
                send(cfd, "\r\n", 2, 0);
                if (m->cancel_on_second_chunk) {
                    usleep(120000);
                } else {
                    int c2 = snprintf(chdr, sizeof(chdr), "%zx\r\n", sizeof(m->jpeg_payload) - 200);
                    send(cfd, chdr, (size_t)c2, 0);
                    send(cfd, m->jpeg_payload + 200, sizeof(m->jpeg_payload) - 200, 0);
                    send(cfd, "\r\n0\r\n\r\n", 7, 0);
                }
            }
        } else if (!strncmp(req, "DELETE /eSCL/ScanJobs/job-42 ", 29)) {
            m->saw_delete = true;
            static const char ok[] = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send(cfd, ok, sizeof(ok) - 1, 0);
        }
        close(cfd);
    }
    return NULL;
}

typedef struct {
    mem_buf_t buf;
    volatile bool *cancel_flag;
    size_t cancel_after;
} escl_emit_ctx_t;

static int escl_test_emit(void *u, const uint8_t *data, size_t len)
{
    escl_emit_ctx_t *c = u;
    mem_write(&c->buf, data, len);
    if (c->cancel_flag && c->cancel_after && c->buf.len >= c->cancel_after)
        *c->cancel_flag = true;
    return 0;
}

static void test_scan_target_validation(void)
{
    scan_target_config_t cfg;
    char err[96];

    scan_target_defaults(&cfg);
    assert(cfg.mode == SCAN_TARGET_USB && cfg.port == 80 && strcmp(cfg.root, "/eSCL") == 0);
    assert(scan_target_validate(&cfg, false, err, sizeof(err)));

    cfg.mode = SCAN_TARGET_NET;
    assert(!scan_target_validate(&cfg, false, err, sizeof(err)));

    snprintf(cfg.host, sizeof(cfg.host), "192.168.1.60");
    assert(scan_target_validate(&cfg, false, err, sizeof(err)));

    const char *bad_roots[] = {"eSCL", "/eSCL/../admin", "/a//b", "/bad path", ""};
    for (size_t i = 0; i < sizeof(bad_roots) / sizeof(bad_roots[0]); i++) {
        snprintf(cfg.root, sizeof(cfg.root), "%s", bad_roots[i]);
        assert(!scan_target_validate(&cfg, false, err, sizeof(err)));
    }
    snprintf(cfg.root, sizeof(cfg.root), "/");
    assert(scan_target_validate(&cfg, false, err, sizeof(err)));
    snprintf(cfg.root, sizeof(cfg.root), "/eSCL");

    snprintf(cfg.host, sizeof(cfg.host), "127.0.0.1");
    assert(!scan_target_validate(&cfg, false, err, sizeof(err)));
    assert(scan_target_validate(&cfg, true, err, sizeof(err)));
    puts("PASS scan target validation");
}

static bool mock_is_self_addr(void *ctx, const struct sockaddr *sa, socklen_t len)
{
    (void)ctx;
    if (sa->sa_family == AF_INET && len >= (socklen_t)sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *in4 = (const struct sockaddr_in *)sa;
        return ntohl(in4->sin_addr.s_addr) == 0xC0A80197u; // 192.168.1.151
    }
    return false;
}

static void test_scan_target_self_ip_rejection(void)
{
    scan_target_config_t cfg;
    scan_target_defaults(&cfg);
    scan_target_hooks_t hooks = {.allow_loopback = false, .is_self_addr = mock_is_self_addr};
    scan_target_init(&cfg, &hooks);

    char model[96] = "", err[96] = "";
    assert(net_scan_probe("192.168.1.151", 443, "/eSCL", 200, model, sizeof(model), err, sizeof(err)) < 0);
    assert(strcmp(err, "cannot target bridge itself") == 0);
    assert(net_scan_probe("192.168.1.151", 80, "/eSCL", 200, model, sizeof(model), err, sizeof(err)) < 0);
    assert(strcmp(err, "cannot target bridge itself") == 0);
    puts("PASS scan target self-IP rejection on HTTP & HTTPS 443");
}

static void fill_mock_jpeg(uint8_t *buf, size_t n)
{
    memset(buf, 0x42, n);
    buf[0] = 0xff;
    buf[1] = 0xd8;
    buf[2] = 0xff;
    buf[3] = 0xe0;
    buf[n - 2] = 0xff;
    buf[n - 1] = 0xd9;
}

static void test_net_scan_escl_loopback(void)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(lfd >= 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(lfd, 8) == 0);
    socklen_t alen = sizeof(addr);
    assert(getsockname(lfd, (struct sockaddr *)&addr, &alen) == 0);

    mock_escl_t srv = {.lfd = lfd, .port = ntohs(addr.sin_port), .saw_503_retry = true};
    fill_mock_jpeg(srv.jpeg_payload, sizeof(srv.jpeg_payload));
    pthread_t th;
    assert(pthread_create(&th, NULL, mock_escl_thread, &srv) == 0);

    scan_target_config_t cfg;
    scan_target_defaults(&cfg);
    cfg.mode = SCAN_TARGET_NET;
    snprintf(cfg.host, sizeof(cfg.host), "127.0.0.1");
    cfg.port = srv.port;
    scan_target_hooks_t hooks = {.allow_loopback = true};
    scan_target_init(&cfg, &hooks);

    char model[96] = "", err[96] = "";
    assert(net_scan_probe("127.0.0.1", srv.port, "/eSCL", 1500, model, sizeof(model), err, sizeof(err)) == 0);
    assert(strcmp(model, "Test eSCL Scanner 3000") == 0);

    assert(net_scan_probe("127.0.0.1", srv.port, "/https", 1500, model, sizeof(model), err, sizeof(err)) != 0);
    assert(strcmp(err, "https required") == 0);

    pixma_params_t p = {.dpi = 150, .x = 0, .y = 0, .w = 1240, .h = 1754};
    escl_emit_ctx_t ec = {0};
    volatile bool cancel = false;
    assert(net_scan_acquire_jpeg(&p, false, escl_test_emit, &ec, NULL, NULL, &cancel) == PIXMA_OK);
    assert(ec.buf.len == sizeof(srv.jpeg_payload) && memcmp(ec.buf.data, srv.jpeg_payload, sizeof(srv.jpeg_payload)) == 0);
    assert(srv.nextdoc_reqs == 2);
    assert(has_bytes(&srv.rx_post, "RGB24", 5) && has_bytes(&srv.rx_post, "image/jpeg", 10));
    free(ec.buf.data);
    free(srv.rx_post.data);
    srv.rx_post = (mem_buf_t){0};

    // Verify mid-stream cancel sends DELETE and returns PIXMA_ECANCELED.
    srv.saw_503_retry = false;
    srv.cancel_on_second_chunk = true;
    cancel = false;
    escl_emit_ctx_t ec2 = {.cancel_flag = &cancel, .cancel_after = 100};
    assert(net_scan_acquire_jpeg(&p, true, escl_test_emit, &ec2, NULL, NULL, &cancel) == PIXMA_ECANCELED);
    for (int w = 0; w < 50 && !srv.saw_delete; w++)
        usleep(10000);
    assert(srv.saw_delete);
    free(ec2.buf.data);
    free(srv.rx_post.data);

    shutdown(lfd, SHUT_RDWR);
    close(lfd);
    pthread_join(th, NULL);
    scan_target_defaults(&cfg);
    scan_target_init(&cfg, &hooks);
    puts("PASS loopback HTTP eSCL scan probe, chunked JPEG, 503 retry, and DELETE cancel");
}

typedef struct {
    int lfd;
    mem_buf_t rx;
} mock_9100_one_t;

static void *mock_9100_one_thread(void *arg)
{
    mock_9100_one_t *m = arg;
    int cfd = accept(m->lfd, NULL, NULL);
    if (cfd >= 0) {
        uint8_t buf[2048];
        for (;;) {
            ssize_t n = recv(cfd, buf, sizeof(buf), 0);
            if (n <= 0)
                break;
            mem_write(&m->rx, buf, (size_t)n);
        }
        close(cfd);
    }
    return NULL;
}

typedef struct {
    const printer_driver_t *drv;
    const uint8_t *payload;
    size_t payload_len;
    int rc;
} net_print_job_arg_t;

static int net_test_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    return net_printer_write(data, len) == 0 ? 0 : -1;
}

static int net_test_sync(void *ctx, const char *what)
{
    (void)ctx;
    (void)what;
    return net_printer_flush() == 0 ? 0 : -1;
}

static void *concurrent_print_worker(void *arg)
{
    net_print_job_arg_t *a = arg;
    (void)a->payload;
    (void)a->payload_len;
    printer_io_t io = {.write = net_test_write, .sync = net_test_sync};
    if (net_printer_job_begin() != 0) {
        a->rc = -1;
        return NULL;
    }
    a->rc = a->drv->test_page(a->drv, &io, 300, "CONCURRENT");
    net_printer_job_end(a->rc != 0);
    return NULL;
}

typedef struct {
    escl_emit_ctx_t ec;
    int rc;
} net_scan_job_arg_t;

static void *concurrent_scan_worker(void *arg)
{
    net_scan_job_arg_t *a = arg;
    pixma_params_t p = {.dpi = 150, .x = 0, .y = 0, .w = 1240, .h = 1754};
    volatile bool cancel = false;
    a->rc = net_scan_acquire_jpeg(&p, false, escl_test_emit, &a->ec, NULL, NULL, &cancel);
    return NULL;
}

static void test_concurrent_net_print_and_net_scan(void)
{
    int p_lfd = socket(AF_INET, SOCK_STREAM, 0), s_lfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(p_lfd >= 0 && s_lfd >= 0);
    int one = 1;
    setsockopt(p_lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(s_lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in p_addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct sockaddr_in s_addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(bind(p_lfd, (struct sockaddr *)&p_addr, sizeof(p_addr)) == 0 && listen(p_lfd, 2) == 0);
    assert(bind(s_lfd, (struct sockaddr *)&s_addr, sizeof(s_addr)) == 0 && listen(s_lfd, 4) == 0);
    socklen_t plen = sizeof(p_addr), slen = sizeof(s_addr);
    assert(getsockname(p_lfd, (struct sockaddr *)&p_addr, &plen) == 0);
    assert(getsockname(s_lfd, (struct sockaddr *)&s_addr, &slen) == 0);

    mock_9100_one_t psrv = {.lfd = p_lfd};
    mock_escl_t ssrv = {.lfd = s_lfd, .port = ntohs(s_addr.sin_port)};
    fill_mock_jpeg(ssrv.jpeg_payload, sizeof(ssrv.jpeg_payload));
    pthread_t pth, sth;
    assert(pthread_create(&pth, NULL, mock_9100_one_thread, &psrv) == 0);
    assert(pthread_create(&sth, NULL, mock_escl_thread, &ssrv) == 0);

    printer_target_config_t pcfg;
    printer_target_defaults(&pcfg);
    pcfg.mode = PRINTER_TARGET_NET;
    snprintf(pcfg.host, sizeof(pcfg.host), "127.0.0.1");
    pcfg.port = ntohs(p_addr.sin_port);
    snprintf(pcfg.driver_id, sizeof(pcfg.driver_id), "generic-pcl5e");
    printer_target_hooks_t phooks = {.allow_loopback = true};
    printer_target_init(&pcfg, &phooks);

    scan_target_config_t scfg;
    scan_target_defaults(&scfg);
    scfg.mode = SCAN_TARGET_NET;
    snprintf(scfg.host, sizeof(scfg.host), "127.0.0.1");
    scfg.port = ssrv.port;
    scan_target_hooks_t shooks = {.allow_loopback = true};
    scan_target_init(&scfg, &shooks);

    const printer_driver_t *pcl5 = printer_target_driver();
    assert(pcl5 != NULL);
    mem_buf_t ref = {0};
    printer_io_t rio = {.write = mem_write, .ctx = &ref};
    assert(pcl5->test_page(pcl5, &rio, 300, "CONCURRENT") == 0);

    net_print_job_arg_t pa = {.drv = pcl5};
    net_scan_job_arg_t sa = {0};
    pthread_t pw, sw;
    assert(pthread_create(&pw, NULL, concurrent_print_worker, &pa) == 0);
    assert(pthread_create(&sw, NULL, concurrent_scan_worker, &sa) == 0);
    pthread_join(pw, NULL);
    pthread_join(sw, NULL);
    pthread_join(pth, NULL);

    shutdown(s_lfd, SHUT_RDWR);
    close(s_lfd);
    pthread_join(sth, NULL);
    close(p_lfd);

    assert(pa.rc == 0 && sa.rc == PIXMA_OK);
    assert(psrv.rx.len == ref.len && memcmp(psrv.rx.data, ref.data, ref.len) == 0);
    assert(sa.ec.buf.len == sizeof(ssrv.jpeg_payload) &&
           memcmp(sa.ec.buf.data, ssrv.jpeg_payload, sizeof(ssrv.jpeg_payload)) == 0);

    free(ref.data);
    free(psrv.rx.data);
    free(sa.ec.buf.data);
    free(ssrv.rx_post.data);
    printer_target_defaults(&pcfg);
    printer_target_init(&pcfg, &phooks);
    scan_target_defaults(&scfg);
    scan_target_init(&scfg, &shooks);
    puts("PASS concurrent network print (TCP 9100) + network scan (eSCL) without contention");
}

typedef struct {
    uint16_t port;
    int delay_ms;
    mem_buf_t rx;
} delayed_9100_t;

static void *delayed_9100_thread(void *arg)
{
    delayed_9100_t *d = arg;
    usleep((useconds_t)d->delay_ms * 1000u);
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0)
        return NULL;
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK), .sin_port = htons(d->port)};
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(lfd, 2) == 0) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd >= 0) {
            uint8_t buf[2048];
            for (;;) {
                ssize_t n = recv(cfd, buf, sizeof(buf), 0);
                if (n <= 0)
                    break;
                mem_write(&d->rx, buf, (size_t)n);
            }
            close(cfd);
        }
    }
    close(lfd);
    return NULL;
}

static bool immediate_stop_cb(void *ctx)
{
    int *calls = ctx;
    if (calls) (*calls)++;
    return true;
}

static void test_sleeping_printer_wakeup_and_cancel(void)
{
    // Reserve an unused loopback port, then close it so the initial connect gets
    // ECONNREFUSED until the delayed listener opens ~600 ms later (simulating wake-up).
    int tmp = socket(AF_INET, SOCK_STREAM, 0);
    assert(tmp >= 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    assert(bind(tmp, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    socklen_t alen = sizeof(addr);
    assert(getsockname(tmp, (struct sockaddr *)&addr, &alen) == 0);
    uint16_t port = ntohs(addr.sin_port);
    close(tmp);

    printer_target_config_t cfg;
    printer_target_defaults(&cfg);
    cfg.mode = PRINTER_TARGET_NET;
    snprintf(cfg.host, sizeof(cfg.host), "127.0.0.1");
    cfg.port = port;
    snprintf(cfg.driver_id, sizeof(cfg.driver_id), "generic-pcl5e");
    static const printer_target_hooks_t hooks = {.allow_loopback = true};
    printer_target_init(&cfg, &hooks);

    // Immediate cancel must abort promptly without marking probe as failed.
    int stop_calls = 0;
    struct timespec t0, t1;
    assert(clock_gettime(CLOCK_MONOTONIC, &t0) == 0);
    assert(net_printer_job_begin_wait(NULL, immediate_stop_cb, &stop_calls) < 0);
    assert(clock_gettime(CLOCK_MONOTONIC, &t1) == 0);
    long long cancel_ms = ((long long)t1.tv_sec - (long long)t0.tv_sec) * 1000LL +
                          ((long long)t1.tv_nsec - (long long)t0.tv_nsec) / 1000000LL;
    assert(stop_calls > 0 && cancel_ms < 500);
    char status[384];
    assert(printer_target_status_json(NULL, status, sizeof(status)) > 0);
    assert(strstr(status, "\"probe\":\"idle\"") != NULL);

    // Now simulate a sleeping printer whose port 9100 opens 600 ms after the first SYN.
    delayed_9100_t dsrv = {.port = port, .delay_ms = 600};
    pthread_t th;
    assert(pthread_create(&th, NULL, delayed_9100_thread, &dsrv) == 0);

    const printer_driver_t *pcl = printer_target_driver();
    assert(pcl != NULL);
    mem_buf_t ref = {0};
    printer_io_t rio = {.write = mem_write, .ctx = &ref};
    assert(pcl->test_page(pcl, &rio, 300, "WAKE") == 0);

    assert(net_printer_job_begin() == 0);
    printer_io_t tio = {.write = tcp_write_cb, .sync = tcp_sync_cb};
    assert(pcl->test_page(pcl, &tio, 300, "WAKE") == 0);
    net_printer_job_end(false);
    pthread_join(th, NULL);

    assert(dsrv.rx.len == ref.len && memcmp(dsrv.rx.data, ref.data, ref.len) == 0);
    free(ref.data);
    free(dsrv.rx.data);
    puts("PASS sleeping network printer wake-up retry and prompt cancel");
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_validation();
    test_pcl5e_driver();
    test_pclxl_driver();
    test_brlaser_driver();
    test_pclm_driver();
    test_ipp_pwg_driver();
    test_escpr_driver();
    test_spl2_driver();
    test_zjstream_driver();
    test_zjstream_pro_driver();
    test_xqx_driver();
    test_capt_driver();
    test_thermal_escpos_driver();
    test_thermal_tspl_driver();
    test_thermal_zpl_driver();
    test_ps_driver();
    test_snmp_detect();
    test_loopback_tcp9100();
    test_sleeping_printer_wakeup_and_cancel();
    test_scan_target_validation();
    test_scan_target_self_ip_rejection();
    test_net_scan_escl_loopback();
    test_concurrent_net_print_and_net_scan();
    return 0;
}
