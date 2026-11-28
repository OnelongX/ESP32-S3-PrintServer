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
    mem_buf_t rx[2];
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

    // Conn 1 & 2: actual print jobs.
    for (int i = 0; i < 2; i++) {
        int c = accept(s->listen_fd, NULL, NULL);
        assert(c >= 0);
        read_conn(c, &s->rx[i]);
    }
    return NULL;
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

    pthread_join(th, NULL);
    close(lfd);

    assert(srv.probe_bytes == 0);
    assert(srv.rx[0].len == ref1.len && memcmp(srv.rx[0].data, ref1.data, ref1.len) == 0);
    assert(srv.rx[1].len == ref2.len && memcmp(srv.rx[1].data, ref2.data, ref2.len) == 0);
    free(ref1.data);
    free(ref2.data);
    free(srv.rx[0].data);
    free(srv.rx[1].data);
    puts("PASS loopback TCP 9100 probe & exact stream delivery");
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_validation();
    test_pcl5e_driver();
    test_ps_driver();
    test_loopback_tcp9100();
    return 0;
}
