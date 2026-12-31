#include "print_job.h"
#include "usb_diag.h"
#include "cloud_control.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "canon_bjl.h"
#include "esp_log.h"
#include "events.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "printer_target.h"
#include "sdkconfig.h"
#include "usb_ipp_transport.h"
#include "usb_printer.h"

static const char *TAG = "print_job";

static const printer_driver_t *configured_driver(void)
{
    static const printer_driver_t *d;
    if (!d) {
        d = printer_driver_find(CONFIG_PRINTER_DRIVER);
        if (!d) {
            ESP_LOGE(TAG, "no printer driver \"%s\", using \"%s\"", CONFIG_PRINTER_DRIVER, printer_drivers[0]->id);
            d = printer_drivers[0];
        }
    }
    return d;
}

// the driver of the last printer plugged in, NULL if it had none
static _Atomic(const printer_driver_t *) s_attached;
static atomic_bool s_start_answered;

void print_job_reset_sync(void)
{
    atomic_store(&s_start_answered, false);
}

const printer_driver_t *print_job_driver(void)
{
    const printer_driver_t *net = printer_target_driver();
    if (net)
        return net;
    const printer_driver_t *d = s_attached;
    return d ? d : configured_driver();
}

const printer_driver_t *print_job_match_usb(const usb_printer_info_t *info)
{
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    if (info->vid == 0x04a9 && info->pid == 0x183b && usb_printer_qemu_cups_mismatch())
        return printer_driver_find("generic-pcl5e");
#endif
    const printer_driver_t *d = printer_driver_match_usb(info->vid, info->pid, info->device_id, info->product);
    if (info->ipp_usb && !info->ipp_usb_vendor &&
        (printer_g3030_ipp(info->vid, info->pid, info->device_id) ||
         printer_hp_m28_m31_ipp(info->vid, info->pid, info->device_id, info->product)))
        return printer_driver_find("generic-ipp-usb");
    if (info->ipp_usb) {
        const printer_driver_t *cd = cloud_profile_driver(info, (d && d->usb_ipp) ? d : NULL);
        if (cd && cd->usb_ipp)
            return cd;
        return d && d->usb_ipp ? d : printer_driver_find("generic-ipp-pwg");
    }
    d = cloud_profile_driver(info, (d && d->usb_ipp) ? NULL : d);
    return d && !d->usb_ipp ? d : NULL;
}

const printer_driver_t *print_job_usb_driver(void)
{
    usb_printer_info_t info;
    return usb_printer_get_info(&info) ? print_job_match_usb(&info) : NULL;
}

static const char *scan_model_for(const usb_printer_info_t *info, const printer_driver_t *driver)
{
    return (!info->ipp_usb || usb_scanner_is_hp_escl()) && usb_scanner_present()
        ? printer_usb_scan_model(driver, info->vid, info->pid, info->device_id, info->product) : NULL;
}

const char *print_job_usb_scan_model(void)
{
    usb_printer_info_t info;
    return usb_printer_get_info(&info) ? scan_model_for(&info, print_job_match_usb(&info)) : NULL;
}

bool print_job_usb_status_http(airprint_http_t *h, const char *method, const char *path)
{
    if (strcmp(path, "/api/usb-printer"))
        return false;
    if (strcmp(method, "GET")) {
        airprint_http_close_after_response(h);
        airprint_http_send_ex(h, "405 Method Not Allowed", "text/plain", "Allow: GET\r\n", "", 0);
        return true;
    }
    static const char headers[] = "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n";
    const char *body = "{\"connected\":false}";
    // Product strings may need six bytes of JSON escaping per character. Never
    // emit serial numbers or the unfiltered IEEE 1284 Device ID here.
    usb_printer_info_t info;
    char json[768];
    const uint32_t generation = usb_printer_generation();
    if (usb_printer_get_info(&info)) {
        const printer_driver_t *driver = print_job_match_usb(&info);
        const char *scan = scan_model_for(&info, driver);
        if (generation == usb_printer_generation()) {
            const char *model = info.product[0] ? info.product : driver ? driver->make_model : scan;
            size_t n = (size_t)snprintf(json, sizeof(json),
                "{\"connected\":true,\"vid\":%u,\"pid\":%u,\"scan\":%s,\"model\":",
                (unsigned)info.vid, (unsigned)info.pid, scan ? "true" : "false");
            n = events_json_str(json, n, sizeof(json), model);
            n += (size_t)snprintf(json + n, sizeof(json) - n, ",\"driver\":");
            n = events_json_str(json, n, sizeof(json), driver ? driver->id : NULL);
            json[n++] = '}';
            json[n] = 0;
            body = json;
        }
    }
    airprint_http_send_ex(h, "200 OK", "application/json", headers, body, strlen(body));
    return true;
}

const printer_driver_t *print_job_active_driver(void)
{
    if (printer_target_is_net())
        return printer_target_driver();
    return print_job_usb_driver();
}

bool print_job_printer_ready(void)
{
    if (printer_target_is_net())
        return net_printer_configured();
    return usb_printer_connected();
}

void print_job_set_printer(const usb_printer_info_t *info)
{
    const printer_driver_t *d = print_job_match_usb(info);
    s_attached = d;
    print_job_reset_sync();
    usb_diag_driver(info->vid, info->pid, d);
    const char *scan_model = scan_model_for(info, d);
    if (d)
        ESP_LOGI(TAG, "printer %04x:%04x: driver %s (%s)", info->vid, info->pid, d->id, d->make_model);
    else
        ESP_LOGW(TAG, "printer %04x:%04x \"%s\" has no built-in print driver; attempting RAW only",
                 info->vid, info->pid, info->product);
    if (scan_model && !d) {
        usb_diag_event(UD_SCAN_DRIVER, info->vid, info->pid);
        ESP_LOGI(TAG, "independent USB scan driver: %s", scan_model);
    }
}

void print_job_clear_printer(void)
{
    s_attached = NULL;
    print_job_reset_sync();
}

int print_job_default_dpi(void)
{
    return printer_driver_default_dpi(print_job_driver());
}

// Canon's driver waits for each IVEC response; Gutenprint does not wait at
// all. Wait a bit, but carry on either way. The end of the job is answered
// once the page is out (which keeps the job "processing" until then), by a
// printer that answered the start of the job: one that did not (a model whose
// back channel we do not know) is not waited for for minutes.
int print_job_sync(const char *what)
{
    if (usb_ipp_active())
        return usb_ipp_sync() == 0 ? 0 : -1;
    if (usb_printer_flush() != ESP_OK)
        return -1;
    if (!what)
        return 0;
    bool end = strcmp(what, "EndJob") == 0;
    uint32_t timeout = !end ? 5000 : atomic_load(&s_start_answered) ? 180000 : 5000;
    esp_err_t err = usb_printer_wait_response(what, timeout);
    if (strcmp(what, "StartJob") == 0)
        atomic_store(&s_start_answered, err == ESP_OK);
    else if (end)
        atomic_store(&s_start_answered, false);
    if (err == ESP_OK)
        ESP_LOGI(TAG, "%s acknowledged", what);
    else if (err == ESP_ERR_TIMEOUT)
        ESP_LOGW(TAG, "no %s reply within %lu ms, continuing", what, (unsigned long)timeout);
    else if (err != ESP_ERR_NOT_SUPPORTED)
        return -1;
    return 0;
}

typedef struct {
    bool dry_run;
    bool net;
    bool ipp;
    uint32_t crc, bytes;
} test_out_t;

static int test_write(void *ctx, const uint8_t *data, size_t len)
{
    test_out_t *o = ctx;
    o->bytes += len;
    if (o->dry_run) {
        o->crc = bjl_crc32(o->crc, data, len);
        return 0;
    }
    if (o->net)
        return net_printer_write(data, len) == 0 ? 0 : -1;
    if (o->ipp)
        return usb_ipp_write(data, len) == 0 ? 0 : -1;
    return usb_printer_write(data, len) == ESP_OK ? 0 : -1;
}

static int test_sync(void *ctx, const char *what)
{
    test_out_t *o = ctx;
    if (o->net)
        return net_printer_flush() == 0 ? 0 : -1;
    return print_job_sync(what);
}

static int test_read(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    test_out_t *o = ctx;
    if (o->dry_run || o->net)
        return -1;
    return o->ipp ? usb_ipp_read(buf, cap, timeout_ms) : usb_printer_read(buf, cap, timeout_ms);
}

static void test_progress(void *ctx, int line, int lines)
{
    vTaskDelay(1);      // let the idle task run (task watchdog)
    if (line % 1024 == 0)
        ESP_LOGI(TAG, "line %d/%d, %lu bytes", line, lines, (unsigned long)((test_out_t *)ctx)->bytes);
}

// "MDL:MG2500 series;" from the IEEE 1284 ID, else the USB product string
static void printer_label(char *out, size_t n)
{
    usb_printer_info_t info;
    if (!usb_printer_get_info(&info)) {
        snprintf(out, n, "PRINTER: ?");
        return;
    }
    const char *mdl = strstr(info.device_id, "MDL:");
    char model[sizeof(info.product)] = "";
    if (mdl) {
        mdl += 4;
        size_t i = 0;
        while (mdl[i] && mdl[i] != ';' && i < sizeof(model) - 1) {
            model[i] = mdl[i];
            i++;
        }
        model[i] = 0;
    } else {
        snprintf(model, sizeof(model), "%s", info.product);
    }
    snprintf(out, n, "PRINTER: %s %04X:%04X", model, info.vid, info.pid);
}

esp_err_t print_job_test_page(bool dry_run, int dpi, print_stats_t *stats)
{
    const printer_driver_t *d = print_job_driver();
    int64_t t0 = esp_timer_get_time();
    memset(stats, 0, sizeof(*stats));
    if (!d->test_page)
        return ESP_ERR_NOT_SUPPORTED;
    bool use_net = !dry_run && printer_target_is_net();
    bool use_ipp = false;
    esp_err_t err;
    char label[96];
    if (use_net) {
        if (net_printer_job_begin() != 0) {
            ESP_LOGE(TAG, "network printer not reachable");
            return ESP_FAIL;
        }
        d = printer_target_driver();
        if (!d || !d->test_page) {
            net_printer_job_end(false);
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (!printer_driver_has_dpi(d, dpi))
            dpi = d->resolutions[0];
        printer_target_config_t cfg;
        printer_target_get(&cfg);
        snprintf(label, sizeof(label), "NET: %s:%u", cfg.host, (unsigned)cfg.port);
    } else if (!dry_run) {
        const printer_driver_t *usb_drv = print_job_usb_driver();
        use_ipp = usb_drv && usb_drv->usb_ipp;
        usb_printer_info_t info;
        if (use_ipp) {
            if (!usb_printer_get_info(&info) || usb_ipp_open(info.vid, info.pid, 0, 0, !info.ipp_usb_vendor) != 0) {
                ESP_LOGE(TAG, "printer not ready: IPP-over-USB open failed");
                return ESP_FAIL;
            }
        } else if ((err = usb_printer_job_begin_wait(NULL, NULL)) != ESP_OK) {
            ESP_LOGE(TAG, "printer not ready: %s", esp_err_to_name(err));
            return err;
        }
        d = print_job_usb_driver();
        if (!d || !d->test_page || d->usb_ipp != use_ipp) {
            if (use_ipp)
                usb_ipp_close();
            else
                usb_printer_job_end(false);
            return ESP_ERR_NOT_SUPPORTED;
        }
        print_job_reset_sync();
        if (!printer_driver_has_dpi(d, dpi))
            dpi = d->resolutions[0];
        printer_label(label, sizeof(label));
    } else {
        snprintf(label, sizeof(label), "DRY RUN");      // = TESTPAGE_DRYRUN_INFO, as the host harness
    }
    ESP_LOGI(TAG, "%s: %s test page at %d dpi, free heap %lu", dry_run ? "dry run" : "printing", d->id, dpi,
             (unsigned long)esp_get_free_heap_size());
    test_out_t out = {.dry_run = dry_run, .net = use_net, .ipp = use_ipp};
    printer_io_t io = {
        .write = test_write,
        .sync = dry_run ? NULL : test_sync,
        .read = (dry_run || use_net) ? NULL : test_read,
        .progress = test_progress,
        .ctx = &out,
    };
    err = d->test_page(d, &io, dpi, label) == 0 ? ESP_OK : ESP_FAIL;
    if (use_net) {
        net_printer_job_end(err != ESP_OK);
    } else if (!dry_run) {
        if (use_ipp) {
            usb_ipp_close();
        } else {
            if (err != ESP_OK && usb_printer_connected())
                ESP_LOGW(TAG, "job aborted, resetting printer");
            usb_printer_job_end(err != ESP_OK);
        }
    }
    stats->bytes = out.bytes;
    stats->crc32 = out.crc;
    stats->ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    return err;
}
