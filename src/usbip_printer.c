// Imported printer backend (PRINTSERVER_USBIP_IMPORT).
//
// After usbip_client imports the virtual printer, read its device/config
// descriptors and the printer-class IEEE-1284 id, then offer write/read over
// USB/IP URBs. This is the first half of milestone 2 in docs/usbip-import.md:
// routing usb_printer.c through this backend is still to do.
#include "usbip_printer.h"

#if PRINTSERVER_USBIP_IMPORT

#include <string.h>

#include "esp_log.h"
#include "usbip_client.h"

static const char *TAG = "usbip_printer";

static usb_printer_info_t s_info;
static uint8_t s_ep_out = 0x01, s_ep_in = 0x82;
static bool s_ready;

static bool control_in(uint8_t bm, uint8_t req, uint16_t value, uint16_t index,
                       uint8_t *data, uint16_t len)
{
    uint8_t setup[8] = {bm, req, (uint8_t)value, (uint8_t)(value >> 8),
                        (uint8_t)index, (uint8_t)(index >> 8),
                        (uint8_t)len, (uint8_t)(len >> 8)};
    size_t actual = 0;
    return usbip_client_submit(0, true, setup, data, len, &actual) && actual == len;
}

static void copy_string(char *dst, size_t cap, const char *src)
{
    snprintf(dst, cap, "%s", src ? src : "");
}

bool usbip_printer_import(const char *host, uint16_t port)
{
    s_ready = false;
    if (!usbip_client_start(host, port))
        return false;
    uint8_t dd[18];
    if (!control_in(0x80, 6, 0x0100, 0, dd, sizeof dd)) {
        ESP_LOGE(TAG, "device descriptor failed");
        return false;
    }
    s_info.vid = (uint16_t)(dd[8] | (dd[9] << 8));
    s_info.pid = (uint16_t)(dd[10] | (dd[11] << 8));
    s_info.bidirectional = true;
    s_info.raw_stream = true;

    uint8_t cfg[256];
    if (!control_in(0x80, 6, 0x0200, 0, cfg, 9) || cfg[0] < 9) {
        ESP_LOGE(TAG, "config descriptor failed");
        return false;
    }
    uint16_t total = (uint16_t)(cfg[2] | (cfg[3] << 8));
    if (total > sizeof cfg || !control_in(0x80, 6, 0x0200, 0, cfg, total)) {
        ESP_LOGE(TAG, "config descriptor read failed");
        return false;
    }
    // Walk the interface/endpoint descriptors; keep the printer-class bulk pair.
    unsigned cls = 0;
    for (unsigned at = 0; at + 2 <= total && cfg[at] >= 2; at += cfg[at]) {
        if (cfg[at + 1] == 4) { // interface
            cls = cfg[at + 5];
        } else if (cfg[at + 1] == 5 && cfg[at] >= 7) { // endpoint
            uint8_t addr = cfg[at + 2], attr = cfg[at + 3] & 3;
            if (cls == 7 && attr == 2) {
                if (addr & 0x80) s_ep_in = addr;
                else s_ep_out = addr;
            }
        }
    }

    // USB printer class GET_DEVICE_ID: 2-byte big-endian length + the 1284 string.
    uint8_t raw[384];
    if (control_in(0xA1, 0, 0, 0, raw, sizeof raw)) {
        size_t declared = ((size_t)raw[0] << 8) | raw[1];
        if (declared >= 2 && declared <= sizeof raw) {
            size_t n = declared - 2;
            if (n >= sizeof s_info.device_id) n = sizeof s_info.device_id - 1;
            memcpy(s_info.device_id, raw + 2, n);
            s_info.device_id[n] = 0;
        }
    }
    if (!s_info.device_id[0]) {
        snprintf(s_info.device_id, sizeof s_info.device_id,
                 "MFG:HP;MDL:Imported printer;CLS:PRINTER;");
    }
    // A minimal name from the 1284 MDL field when present.
    const char *mdl = strstr(s_info.device_id, "MDL:");
    char model[48] = "Imported printer";
    if (mdl) {
        sscanf(mdl + 4, "%47[^;]", model);
    }
    copy_string(s_info.product, sizeof s_info.product, model);
    copy_string(s_info.manufacturer, sizeof s_info.manufacturer, "Imported");
    s_ready = true;
    ESP_LOGI(TAG, "imported %04x:%04x %s", s_info.vid, s_info.pid, s_info.product);
    return true;
}

bool usbip_printer_info(usb_printer_info_t *out)
{
    if (!s_ready)
        return false;
    *out = s_info;
    return true;
}

int usbip_printer_write(const uint8_t *data, size_t len)
{
    if (!s_ready || !len)
        return 0;
    size_t actual = 0;
    if (!usbip_client_submit(s_ep_out, false, NULL, data, len, &actual))
        return -1;
    return (int)actual;
}

int usbip_printer_read(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!s_ready || !cap)
        return 0;
    size_t actual = 0;
    if (!usbip_client_submit(s_ep_in, true, NULL, buf, cap, &actual))
        return -1;
    return (int)actual;
}

#endif // PRINTSERVER_USBIP_IMPORT
