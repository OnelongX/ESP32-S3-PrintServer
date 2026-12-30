// Exercise production local USB handoff with delayed DMA callbacks.
#define ONEPRINT_USB_SHARE_TEST
#include <stdbool.h>
// usb_printer.c declares this in usb_printer.h, which the test HAL replaces;
// the production body sits in the non-test region that this build excludes.
// The prototype must precede the include because the file calls it above that
// region.
bool usb_printer_connected(void);
#include "../src/usb_printer.c"
bool usb_printer_connected(void) { return s_p.connected && !s_p.gone; }
#include <stdio.h>
#include <stdlib.h>
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
static unsigned ticks, releases, freed, closes, aborts, callbacks, gate_returns;
static bool drain = true, present = true, release_fails, stop_now, previous_job;
static int token;
static int xSemaphoreTake(SemaphoreHandle_t sem, unsigned wait) { return sem && drain; }
static void xSemaphoreGive(SemaphoreHandle_t sem) { CHECK(sem); }
static TickType_t xTaskGetTickCount(void) { return ticks; }
static void vTaskDelay(TickType_t wait) { ticks += wait; share_poll(); }
static bool usb_job_gate_take(usb_job_gate_t *g, unsigned wait, usb_job_stop_fn stop, void *ctx)
{
    CHECK(!g->owned && wait == USB_JOB_WAIT_MS);
    if (stop && stop(ctx)) return false;
    if (previous_job) { ticks += 100; previous_job = false; }
    g->owned = true;
    return true;
}
static void usb_job_gate_give(usb_job_gate_t *g) { CHECK(g->owned); g->owned = false; ++gate_returns; }
static unsigned usb_job_gate_waiting(usb_job_gate_t *g) { CHECK(g); return 0; }
static esp_err_t usb_host_endpoint_halt(void *dev, uint8_t ep) { CHECK(dev && ep); ++aborts; return ESP_OK; }
static esp_err_t usb_host_endpoint_flush(void *dev, uint8_t ep) { CHECK(dev && ep); return ESP_OK; }
static esp_err_t usb_host_endpoint_clear(void *dev, uint8_t ep) { CHECK(dev && ep); return ESP_OK; }
static esp_err_t usb_host_interface_release(void *client, void *dev, uint8_t iface)
{
    CHECK(s_jobs.owned && !s_p.out_inflight && !s_p.in_inflight && !s_p.ctrl_inflight &&
          !s_p.scan_intr_pending && !s_p.p_intr_pending && !s_p.scan_wait.ep);
    if (release_fails) return ESP_FAIL;
    ++releases; return ESP_OK;
}
static esp_err_t usb_host_device_close(void *client, void *dev)
{ CHECK(!s_p.claimed && !s_p.scan_claimed); ++closes; return ESP_OK; }
static void release_device(void) { CHECK(!s_p.dev && !s_p.claimed && !s_p.scan_claimed); ++freed; }
static void scan_wait_complete(void *wait) { s_p.scan_wait.ep = 0; }
static esp_err_t usb_host_device_addr_list_fill(unsigned cap, uint8_t *addr, int *count)
{ CHECK(cap >= 1); *count = present ? 1 : 0; addr[0] = 6; return ESP_OK; }
static void open_device(uint8_t addr)
{ CHECK(addr == 6 && !s_p.dev && s_jobs.owned); s_p.dev = &token; s_p.claimed = s_p.scan_claimed = true; s_p.connected = true; }
static void connection(bool connected, void *info) { CHECK(!connected); ++callbacks; }
static bool stopped(void *ctx) { return stop_now; }
static void reset(void)
{
    CHECK(!s_jobs.owned && !s_share_owned);
    memset(&s_p, 0, sizeof(s_p));
    s_p.dev = s_p.client = s_p.ctrl_mutex = s_p.lock = &token;
    s_p.scan_intr_sem = s_p.p_intr_sem = s_p.scan_in_sem = s_p.scan_out_sem = &token;
    s_p.claimed = s_p.scan_claimed = s_p.connected = true;
    s_p.ep_in = 0x81; s_p.ep_out = 1; s_p.scan_ep_intr = 0x82; s_p.p_intr = 0x84;
    s_p.conn_cb = connection;
    drain = present = true; stop_now = release_fails = false;
    releases = freed = closes = aborts = callbacks = ticks = gate_returns = 0;
}
// share_poll() holds USB for 2 s after a handoff so the USB/IP session can free
// its DMA before the local driver reopens the device. Every expectation below
// that is about the restored state must step over that grace first.
#define RESTORE_GRACE_TICKS 2001

int main(void)
{
    reset(); previous_job = true;
    CHECK(usb_printer_share_begin(stopped, NULL));
    CHECK(!previous_job && !s_p.dev && s_p.connected && s_share_suspended && s_jobs.owned && freed == 1);
    CHECK(releases == 2 && closes == 1 && !callbacks && !s_p.generation);
    usb_printer_share_end(); share_poll(); ticks += RESTORE_GRACE_TICKS; share_poll();
    CHECK(s_p.dev && !s_share_owned && !s_jobs.owned && gate_returns == 1 && !s_p.generation);

    reset(); s_p.out_inflight = s_p.in_inflight = s_p.ctrl_inflight = true;
    s_p.scan_intr_pending = true; s_p.p_intr_pending = true; s_p.scan_wait.ep = 0x83; drain = false;
    CHECK(!usb_printer_share_begin(stopped, NULL)); // bounded handoff timeout
    CHECK(s_jobs.owned && s_share_owned && !s_share_suspended && !freed && !closes && aborts);
    s_p.out_inflight = s_p.in_inflight = s_p.ctrl_inflight = false; drain = true;
    share_poll(); ticks += RESTORE_GRACE_TICKS;
    share_poll();
    CHECK(!s_jobs.owned && !s_share_owned && !s_p.p_intr_pending && freed == 1 && s_p.dev && !s_p.generation);

    reset(); release_fails = true;
    CHECK(!usb_printer_share_begin(stopped, NULL));
    CHECK(!freed && !closes && s_jobs.owned);
    release_fails = false; share_poll(); ticks += RESTORE_GRACE_TICKS; share_poll();
    CHECK(!s_jobs.owned && freed == 1 && s_p.dev);

    reset(); CHECK(usb_printer_share_begin(stopped, NULL));
    present = false; usb_printer_share_end(); share_poll();
    CHECK(s_jobs.owned && !s_p.dev && s_p.connected); // enumeration may still be restarting
    ticks += 5001; share_poll();
    CHECK(!s_jobs.owned && !s_p.connected && s_p.generation == 1 && callbacks == 1);

    reset(); CHECK(usb_printer_share_begin(stopped, NULL));
    present = false; usb_printer_share_detached();
    CHECK(!s_p.connected && s_p.generation == 1 && callbacks == 1);
    usb_printer_share_end(); share_poll(); ticks += RESTORE_GRACE_TICKS; share_poll();
    CHECK(!s_jobs.owned);

    reset(); stop_now = true;
    CHECK(!usb_printer_share_begin(stopped, NULL) && !s_jobs.owned && !s_share_owned && !freed);
    puts("USB local sharing: FIFO handoff, delayed DMA, timeout recovery, failed release, re-enumeration, detach and cancellation passed (fake USB)");
    return 0;
}
