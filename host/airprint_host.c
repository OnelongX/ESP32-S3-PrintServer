// Runs the AirPrint server on the development machine for testing with
// ipptool / CUPS. Each job's printer stream is written to out/job-<n>.prn.
// The web UI is at http://localhost:<port>/; scanning uses the emulated
// scanner. SIGUSR1 presses the device's button (a kept scan).
//
//   ./airprint_host [port]          (default 8631)
//   FAKE_SCANNER_KBPS=800           emulated USB rate (0: no delays)
//   SCAN_BUF_KB=7680                size of the shared buffer (the ESP32's PSRAM)
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "airprint.h"
#include "events.h"
#include "printer_driver.h"
#include "printer_target.h"
#include "fake_scanner.h"
#include "oled_ui.h"
#include "scan_service.h"
#include "scan_target.h"
#include "shared_buf.h"
#include "webui.h"

static FILE *s_out;
static int s_job;
static bool s_job_is_net;
static const printer_driver_t *s_usb_driver;
static char s_usb_make_model[64];
static char s_usb_device_id[128];
static char s_net_device_id[128];

// Host-only deterministic driver callback failures (no hardware side effects).
static printer_driver_t s_fault_driver;
static void *fail_job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    (void)d; (void)io; (void)dpi; (void)paper;
    return NULL;
}
static int fail_page_begin(void *job, int width, int height, int bytes_pp)
{
    (void)job; (void)width; (void)height; (void)bytes_pp;
    return -1;
}
static int fail_page_line(void *job, int y, const uint8_t *pixels)
{
    (void)job; (void)y; (void)pixels;
    return -1;
}
static int fail_page_end(void *job)
{
    (void)job;
    return -1;
}

static airprint_config_t cfg = {
    .name = "Canon MG2500 (host test)",
    .make_model = "Canon MG2500 series",
    .uuid = "a4d1e9b2-0b6f-4c3e-9d2a-5e8f7c6b1a00",
    .device_id = "MFG:Canon;MDL:MG2500 series;CMD:URF,PWG;",
    .port = 8631,
    .home_html = SCAN_HOME_HTML,
};

static void get_status(void *ctx, airprint_status_t *st)
{
    if (printer_target_is_net()) {
        st->connected = true;
        st->busy = net_printer_job_active();
        return;
    }
    st->connected = true;
    st->nsupplies = 2;
    st->supply[0].name = "Black";
    st->supply[0].color = "#000000";
    st->supply[0].level = 60;
    st->supply[1].name = "Color";
    st->supply[1].color = "#00FFFF#FF00FF#FFFF00";
    st->supply[1].level = 5;
    st->reasons[st->nreasons++] = "marker-supply-low-warning";
}

static int job_open(void *ctx)
{
    const char *delay = getenv("AIRPRINT_HOST_OPEN_DELAY_MS");
    if (delay) usleep(atoi(delay) * 1000);
    if (printer_target_is_net()) {
        if (scan_service_active() || net_printer_job_begin() != 0)
            return -1;
        s_job_is_net = true;
        return 0;
    }
    if (scan_service_active())
        return -1;      // the device is scanning
    char path[64];
    snprintf(path, sizeof(path), "out/job-%d.prn", ++s_job);
    s_out = fopen(path, "wb");
    s_job_is_net = false;
    fprintf(stderr, "host: job output -> %s\n", path);
    return s_out ? 0 : -1;
}

// Host-only injection: exercise the typed admission failure without real USB.
static int firmware_timeout_open(void *ctx, const printer_driver_t *driver, airprint_stop_fn stop, void *stop_ctx)
{
    (void)ctx; (void)driver; (void)stop; (void)stop_ctx;
    return AIRPRINT_OPEN_FW_TIMEOUT;
}

static int s_slow_us;    // AIRPRINT_HOST_SLOW_US: delay per write, emulates a slow printer
static long s_fail_after = -1;  // host-only deterministic backend write failure
static long s_written;

static int job_write(void *ctx, const uint8_t *data, size_t len)
{
    if (s_slow_us)
        usleep(s_slow_us);
    if (s_fail_after >= 0 && s_written >= s_fail_after)
        return -1;
    s_written += (long)len;
    if (s_job_is_net)
        return net_printer_write(data, len) == 0 ? 0 : -1;
    return fwrite(data, 1, len, s_out) == len ? 0 : -1;
}

static int job_sync(void *ctx, const char *what)
{
    if (s_job_is_net)
        return net_printer_flush() == 0 ? 0 : -1;
    fprintf(stderr, "host: sync %s\n", what ? what : "flush only");
    return 0;
}

static void job_close(void *ctx, bool ok)
{
    if (s_job_is_net) {
        net_printer_job_end(!ok);
        s_job_is_net = false;
        return;
    }
    fclose(s_out);
    s_out = NULL;
    fprintf(stderr, "host: job closed (%s)\n", ok ? "ok" : "printer error");
}

static void identify(void *ctx)
{
    fprintf(stderr, "host: identify (LED would blink)\n");
}

// --- emulated scanner
static fake_scanner_t s_scanner;

static int scan_open(void *ctx)
{
    if (scan_target_is_net())
        return 0;
    if (s_out)
        return -1;      // printing
    fprintf(stderr, "host: scanner opened\n");
    return 0;
}

static bool host_scan_is_jpeg_source(void *ctx)
{
    (void)ctx;
    return scan_target_is_net();
}

static int host_scan_acquire_jpeg(void *ctx, const pixma_params_t *params, bool gray,
                                  int (*emit)(void *u, const uint8_t *data, size_t len), void *emit_u,
                                  void (*phase)(void *u, const char *name), void *phase_u,
                                  volatile bool *cancel)
{
    (void)ctx;
    return net_scan_acquire_jpeg(params, gray, emit, emit_u, phase, phase_u, cancel);
}

static void scan_close(void *ctx)
{
    fprintf(stderr, "host: scanner closed (%d protocol violations%s%s)\n", s_scanner.errors,
            s_scanner.errors ? ", first: " : "", s_scanner.error);
}

// GET /dev/oled.pbm: the device's status screen for the current state
static void send_oled(airprint_http_t *h)
{
    static oled_state_t st;
    memset(&st, 0, sizeof(st));
    st.name = "airprint-host";
    st.wifi_configured = true;
    strcpy(st.ip, "127.0.0.1");
    st.started = airprint_get_activity(&st.print) == 0;
    scan_service_get_info(&st.scan);
    uint8_t fb[OLED_FB_SIZE];
    oled_ui_render(&st, fb);
    char pbm[16 + OLED_FB_SIZE];
    int n = snprintf(pbm, sizeof(pbm), "P4\n%d %d\n", OLED_WIDTH, OLED_HEIGHT);
    for (int y = 0; y < OLED_HEIGHT; y++)
        for (int x = 0; x < OLED_WIDTH; x += 8) {
            uint8_t b = 0;
            for (int k = 0; k < 8; k++)
                b |= (uint8_t)((fb[(y >> 3) * OLED_WIDTH + x + k] >> (y & 7) & 1) << (7 - k));
            pbm[n++] = (char)b;
        }
    airprint_http_send(h, "200 OK", "image/x-portable-bitmap", pbm, (size_t)n);
}

static bool host_target_is_busy(void *ctx)
{
    (void)ctx;
    return s_out != NULL || net_printer_job_active();
}

static bool host_scan_target_is_busy(void *ctx)
{
    (void)ctx;
    return scan_service_active();
}

static void host_scan_target_on_change(void *ctx)
{
    (void)ctx;
    events_poke();
}

static void host_target_on_change(void *ctx)
{
    (void)ctx;
    const printer_driver_t *net = printer_target_driver();
    if (net) {
        cfg.driver = net;
        cfg.make_model = net->make_model;
        snprintf(s_net_device_id, sizeof(s_net_device_id), "MFG:%s;MDL:%s;CMD:URF,PWG;", net->usb_mfg, net->usb_mdl);
        cfg.device_id = s_net_device_id;
    } else {
        cfg.driver = s_usb_driver;
        cfg.make_model = s_usb_make_model;
        cfg.device_id = s_usb_device_id;
    }
    events_poke();
}

static bool http_handler(void *ctx, airprint_http_t *h, const char *method, const char *path)
{
    fprintf(stderr, "host: %s %s (Host: %s)\n", method, path, airprint_http_host(h));
    if (!strcmp(method, "GET") && !strcmp(path, "/dev/oled.pbm")) {
        send_oled(h);
        return true;
    }
    return printer_target_http(h, method, path) || scan_target_http(h, method, path) ||
           scan_service_http(h, method, path) || events_http(h, method, path) || webui_http(h, method, path);
}

static volatile sig_atomic_t s_button;

static void on_usr1(int sig)
{
    s_button = 1;
}

static void run_selftest(void)
{
    assert(airprint_token_matches(NULL, NULL));
    assert(airprint_token_matches("", "anything"));
    assert(!airprint_token_matches("secret123", ""));
    assert(!airprint_token_matches("secret123", NULL));
    assert(!airprint_token_matches("secret123", "secret12"));
    assert(!airprint_token_matches("secret123", "secret124"));
    assert(airprint_token_matches("secret123", "secret123"));

    // UTF-8 boundary truncation must never emit a split multi-byte sequence.
    char buf[10];
    size_t pos = events_json_str(buf, 0, sizeof(buf), "打印测试XYZ");
    assert(pos < sizeof(buf) && buf[0] == '"' && buf[pos - 1] == '"' && buf[pos] == 0);
    // "打" (3B) + "印" (3B) fit inside buf[10] with quotes ("打印" = 8 bytes + NUL);
    // the 3rd Chinese char would overflow and must be cleanly omitted before its lead byte.
    assert(strcmp(buf, "\"打印\"") == 0);
    puts("PASS airprint token match and UTF-8 JSON escaping");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "selftest")) {
        run_selftest();
        return 0;
    }
    signal(SIGPIPE, SIG_IGN);
    cfg.get_status = get_status;
    cfg.job_open = job_open;
    if (getenv("AIRPRINT_HOST_PDF")) {
        cfg.pdf_spool_bytes = 3 * 1024 * 1024;
        cfg.pdf_memory_bytes = 5 * 1024 * 1024;
    }
    if (getenv("AIRPRINT_HOST_FW_TIMEOUT")) cfg.job_wait_open = firmware_timeout_open;
    cfg.job_write = job_write;
    cfg.job_sync = job_sync;
    cfg.job_close = job_close;
    cfg.identify = identify;
    cfg.http_handler = http_handler;
    if (argc > 1)
        cfg.port = atoi(argv[1]);
    // PRINTER_DRIVER=<id> picks another driver (components/printers/printers.c)
    s_usb_driver = printer_driver_find(getenv("PRINTER_DRIVER") ? getenv("PRINTER_DRIVER") : "canon-mg2500");
    if (!s_usb_driver) {
        fprintf(stderr, "unknown PRINTER_DRIVER\n");
        return 1;
    }
    const char *failure = getenv("AIRPRINT_HOST_FAIL_CALLBACK");
    if (failure) {
        s_fault_driver = *s_usb_driver;
        if (!strcmp(failure, "job_begin")) s_fault_driver.job_begin = fail_job_begin;
        else if (!strcmp(failure, "page_begin")) s_fault_driver.page_begin = fail_page_begin;
        else if (!strcmp(failure, "page_line")) s_fault_driver.page_line = fail_page_line;
        else if (!strcmp(failure, "page_end")) s_fault_driver.page_end = fail_page_end;
        else return 1;
        s_usb_driver = &s_fault_driver;
    }
    cfg.driver = s_usb_driver;
    snprintf(s_usb_make_model, sizeof(s_usb_make_model), "%s", s_usb_driver->make_model);
    snprintf(s_usb_device_id, sizeof(s_usb_device_id), "MFG:%s;MDL:%s;CMD:URF,PWG;", s_usb_driver->usb_mfg, s_usb_driver->usb_mdl);
    cfg.make_model = s_usb_make_model;
    cfg.device_id = s_usb_device_id;

    printer_target_config_t tcfg;
    printer_target_defaults(&tcfg);
    static const printer_target_hooks_t thooks = {
        .is_busy = host_target_is_busy,
        .on_change = host_target_on_change,
        .allow_loopback = true,
    };
    printer_target_init(&tcfg, &thooks);

    scan_target_config_t stcfg;
    scan_target_defaults(&stcfg);
    static const scan_target_hooks_t shooks = {
        .is_busy = host_scan_target_is_busy,
        .on_change = host_scan_target_on_change,
        .allow_loopback = true,
    };
    scan_target_init(&stcfg, &shooks);

    if (getenv("AIRPRINT_HOST_SLOW_US"))
        s_slow_us = atoi(getenv("AIRPRINT_HOST_SLOW_US"));
    if (getenv("AIRPRINT_HOST_FAIL_AFTER_BYTES"))
        s_fail_after = atol(getenv("AIRPRINT_HOST_FAIL_AFTER_BYTES"));
    unsigned kbps = getenv("FAKE_SCANNER_KBPS") ? (unsigned)atoi(getenv("FAKE_SCANNER_KBPS")) : 800;
    size_t buf_kb = getenv("SCAN_BUF_KB") ? (size_t)atoi(getenv("SCAN_BUF_KB")) : 7680;
    if (fake_scanner_init(&s_scanner, kbps * 1024) != 0)
        return 1;
    sbuf_init(malloc(buf_kb * 1024), buf_kb * 1024);
    static scan_config_t scfg = {.open = scan_open, .close = scan_close, .is_jpeg_source = host_scan_is_jpeg_source,
                                 .acquire_jpeg = host_scan_acquire_jpeg, .make_model = "Canon MG2500 series",
                                 .uuid = "a4d1e9b2-0b6f-4c3e-9d2a-5e8f7c6b1a00"};
    scfg.io = fake_scanner_io(&s_scanner);
    scan_service_init(&scfg);
    fprintf(stderr, "host: scanner emulated at %u KB/s, %u KB buffer\n", kbps, (unsigned)buf_kb);
    events_add_source("printer", airprint_status_json, NULL);
    events_add_source("scan", scan_service_status_json, NULL);
    events_add_source("target", printer_target_status_json, NULL);
    events_add_source("scan_target", scan_target_status_json, NULL);
    if (airprint_start(&cfg) != 0 || events_start() != 0)
        return 1;
    signal(SIGUSR1, on_usr1);
    for (;;) {
        pause();
        if (s_button) {
            s_button = 0;
            const char *why;
            if (scan_service_start_button(&why))
                fprintf(stderr, "host: button: %s\n", why);
        }
    }
}
