#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "printer_driver.h"
#include "printer_target.h"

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

    char urf[64];
    const printer_driver_t *ps = printer_driver_find("generic-ps");
    assert(ps != NULL);
    printer_driver_urf(ps, urf, sizeof(urf));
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
    mem_buf_t rx[3];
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

    // Conn 1..3: actual print jobs.
    for (int i = 0; i < 3; i++) {
        int c = accept(s->listen_fd, NULL, NULL);
        assert(c >= 0);
        read_conn(c, &s->rx[i]);
    }
    return NULL;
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

    pthread_join(th, NULL);
    close(lfd);

    assert(srv.probe_bytes == 0);
    assert(srv.rx[0].len == ref1.len && memcmp(srv.rx[0].data, ref1.data, ref1.len) == 0);
    assert(srv.rx[1].len == ref2.len && memcmp(srv.rx[1].data, ref2.data, ref2.len) == 0);
    assert(srv.rx[2].len == ref3.len && memcmp(srv.rx[2].data, ref3.data, ref3.len) == 0);
    free(ref1.data);
    free(ref2.data);
    free(ref3.data);
    free(srv.rx[0].data);
    free(srv.rx[1].data);
    free(srv.rx[2].data);
    puts("PASS loopback TCP 9100 probe & exact stream delivery");
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_validation();
    test_pcl5e_driver();
    test_pclxl_driver();
    test_brlaser_driver();
    test_ps_driver();
    test_loopback_tcp9100();
    return 0;
}
