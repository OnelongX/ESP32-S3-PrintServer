#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "usbip_wire.h"

#ifdef ONEPRINT_USBIP_SESSION_TEST
#include "usbip_test_hal.h"
#else
#include "usbip_server.h"
#include <sys/time.h>
#include <unistd.h>
#include <arpa/inet.h>

#include "access_control.h"
#include "usb_printer.h"
#include "nvs.h"
#include <pthread.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "lwip/sockets.h"
#include "usb/usb_host.h"
#include "wifi.h"
#endif

#define SLOTS 8
#define DMA_CHUNK 4096u
#define MAX_PACKETS 127u // ESP32-S3 USB Host non-isochronous hardware limit
#define NET_TIMEOUT_MS 6000
#define CONTROL_TIMEOUT_MS 5000
#define OUT_TIMEOUT_MS 45000
#define ACL_INTERVAL_MS 2000
// A mounted but idle computer is asked to release the device when local work
// is waiting. Traffic resets the idle clock, so an active driver keeps it.
// Local 9100/631/scan requests share the USB job gate with USB/IP. When a
// remote session has been idle for this long and a local request is queued,
// close the remote session and let the FIFO run the local job. The Windows
// client re-attaches after the local job, so all three ingress paths remain
// available without an operator toggling USB/IP.
#define LOCAL_HANDBACK_MS 5000u
#define EP_SLOTS 32
#define NO_IFACE UINT8_MAX

static const char *TAG = "usbip";
enum { FREE, RESERVED, EXPORTED, CANCELED, MAINTENANCE };
static atomic_int s_gate;
static atomic_bool s_attached;

// Read-only telemetry for HTTP/SSE. The gate remains the authority for USB
// ownership; never inspect the USB task's private device/transfer fields here.
enum { SERVICE_DISABLED, SERVICE_FAILED, SERVICE_LISTENING };
enum { REPORT_IDLE, REPORT_IMPORTED, REPORT_CLEANUP, REPORT_REPLUG, REPORT_WAITING };
static atomic_int s_service, s_report;
static atomic_bool s_discovery;
static atomic_bool s_enabled = true;
static bool s_shared_lease;
static unsigned s_attachment;
typedef enum {
    ERR_NONE, ERR_SOCKET, ERR_BIND, ERR_LISTEN, ERR_HOST, ERR_CLIENT, ERR_TASK,
    ERR_DEVICE, ERR_CLAIM, ERR_BUS_ID, ERR_NO_DEVICE, ERR_BUSY, ERR_PROTOCOL, ERR_PORT_RESET,
    ERR_HANDSHAKE, ERR_NET_READ, ERR_NET_WRITE, ERR_NET_STALL, ERR_CONTROL,
    ERR_OUT, ERR_CANCEL, ERR_TRANSFER, ERR_HANDBACK, ERR_MEMORY, ERR_CLEANUP,
} diagnostic_t;
static const char *const diagnosis[] = {
    [ERR_NONE] = "none", [ERR_SOCKET] = "socket", [ERR_BIND] = "bind", [ERR_LISTEN] = "listen",
    [ERR_HOST] = "usb_host", [ERR_CLIENT] = "usb_client", [ERR_TASK] = "task",
    [ERR_DEVICE] = "usb_device", [ERR_CLAIM] = "usb_claim", [ERR_BUS_ID] = "busid",
    [ERR_NO_DEVICE] = "no_device", [ERR_BUSY] = "busy", [ERR_PROTOCOL] = "protocol",
    [ERR_PORT_RESET] = "port_reset",
    [ERR_HANDSHAKE] = "handshake_timeout", [ERR_NET_READ] = "tcp_read", [ERR_NET_WRITE] = "tcp_write",
    [ERR_NET_STALL] = "tcp_write_timeout", [ERR_CONTROL] = "control_timeout", [ERR_OUT] = "out_timeout",
    [ERR_CANCEL] = "cancel_failed", [ERR_TRANSFER] = "usb_transfer", [ERR_HANDBACK] = "local_handback",
    [ERR_MEMORY] = "memory", [ERR_CLEANUP] = "cleanup",
};
enum { ALLOWED, DENY_SUBNET, DENY_RULE };
static atomic_int s_error, s_denial;
static void note(diagnostic_t reason) { atomic_store(&s_error, reason); }

// Network loop and USB client callbacks run in the same task. The library
// task pumps root-port events only; it never touches any session/buffer state.
static usb_host_client_handle_t s_client;
static usb_device_handle_t s_dev;
static const usb_config_desc_t *s_cfg;
static usbip_device_t s_meta;
// The S3 HCD cannot claim the third interface of a Brother MFP (2+3+3
// endpoints). Export only the first two interfaces; the remote host must not
// see interface 2, otherwise Windows enumerates a configuration whose
// endpoints cannot exist.
static unsigned s_export_interfaces;
static bool s_gone, s_fault;

// Virtual printer proxy: Windows sees the cached printer descriptors, while
// the physical device remains owned by the local usb_printer driver. Remote
// printer bytes are fed to the local RAW 9100 queue, so local print/scan and
// USB/IP print share the same USB job FIFO without any interface handoff.
static uint8_t s_proxy_dev[32];
static unsigned s_proxy_dev_len;
static uint8_t s_proxy_cfg[256];
static unsigned s_proxy_cfg_len;
static int s_proxy_fd = -1;
static atomic_ulong s_proxy_bytes, s_proxy_urbs;
static StreamBufferHandle_t s_proxy_sb;
static atomic_bool s_proxy_active;
static atomic_uint s_proxy_epoch;
static TickType_t s_proxy_last_out;
static usbip_eoj_t s_proxy_eoj; // worker-only: end of the current PJL job
static uint8_t s_mps0, s_ifnum[USBIP_MAX_INTERFACES], s_alt[USBIP_MAX_INTERFACES];
static uint8_t s_classes[USBIP_MAX_INTERFACES][4];
static uint8_t s_printer_if;   // printer-class interface number (may be != 0)
static int s_printer_rank;     // protocol preference, -1 until discovery
// Scanner passthrough (opt-in). s_scan_if is the physical scanner interface
// number; 0xff means none. The proxy claims the local scan session only while
// a scan is active, so local printing is not blocked by an idle Windows driver.
static uint8_t s_scan_if = 0xff;
static bool s_scan_export;
static bool s_scan_claim;
static TickType_t s_scan_last;
static uint8_t *s_scan_in_buf;   // 8 KB PSRAM for one scanner bulk IN reply
static void proxy_scan_end(void);
static unsigned s_claimed;
static bool s_halted[EP_SLOTS];

typedef struct { uint16_t mps; uint8_t owner, type; } endpoint_t;
static endpoint_t s_eps[EP_SLOTS];

typedef enum { EMPTY, QUEUED, RUNNING, DONE } phase_t;
typedef enum { NORMAL, SET_IFACE, SET_CONFIG, CLEAR_HALT, PORT_RESET } control_t;
typedef struct {
    usbip_request_t req;
    usb_transfer_t *dma;
    uint8_t *data;
    uint32_t offset, chunk, unlink;
    uint64_t order;
    TickType_t deadline;
    phase_t phase;
    control_t control;
    uint8_t key, target, new_alt;
    bool cancel, large_dma;
} urb_t;
static urb_t s_urbs[SLOTS];
static uint64_t s_order;
static bool s_large_dma; // Only one enlarged internal DMA buffer at a time.

typedef struct {
    int fd;
    struct sockaddr_storage peer, local;
    TickType_t acl_at;
    TickType_t idle_at;         // last complete request or session start
    TickType_t out_at;          // last USB/IP bulk OUT (print data)
    TickType_t local_at;        // first observation of a waiting local job
    bool imported;
    bool local_waiting;
} session_t;

static unsigned ep_key(uint8_t addr)
{
    return (addr & 15u) + ((addr & 0x80u) ? 16u : 0u);
}

static uint8_t ep_addr(unsigned key)
{
    return (key & 15u) | ((key & 16u) ? 0x80u : 0u);
}

static int interface_index(uint8_t number)
{
    for (unsigned i = 0; i < s_meta.interfaces; ++i)
        if (s_ifnum[i] == number) return i;
    return -1;
}

// The buffer and wTotalLength are owned by the ESP USB library. Never
// preserve descriptor pointers across a physical detach/usb_host_device_close.
static const uint8_t *descriptor_next(const uint8_t **cursor, unsigned *left)
{
    const uint8_t *p = *cursor;
    if (*left < 2 || p[0] < 2 || p[0] > *left) return NULL;
    *left -= p[0];
    *cursor += p[0];
    return p;
}

static bool discover_interfaces(void)
{
    const uint8_t *cursor = (const uint8_t *)s_cfg, *p;
    unsigned left = s_cfg->wTotalLength, count = 0;
    bool printer = false;
    while ((p = descriptor_next(&cursor, &left))) {
        if (p[1] != 4) continue;
        if (p[0] < 9) return false;
        if (p[5] == 7) {
            printer = true;
            // Prefer the bidirectional printer protocol when a device exposes
            // more than one printer-class alternate setting.
            if (p[3] == 0) {
                int rank = p[7] == 2 ? 3 : p[7] == 1 ? 2 : p[7] == 3 ? 1 : 0;
                if (rank > s_printer_rank) {
                    s_printer_rank = rank;
                    s_printer_if = p[2];
                }
            }
        }
        if (p[3]) continue;
        if (count >= s_meta.interfaces) return false;
        for (unsigned i = 0; i < count; ++i) if (s_ifnum[i] == p[2]) return false;
        if (p[5] == 0xff && s_scan_if == 0xff) s_scan_if = p[2];
        s_ifnum[count] = p[2];
        memcpy(s_classes[count++], p + 5, 3);
    }
    return !left && printer && count == s_meta.interfaces;
}

static bool has_alt(uint8_t number, uint8_t alt)
{
    const uint8_t *cursor = (const uint8_t *)s_cfg, *p;
    unsigned left = s_cfg->wTotalLength;
    while ((p = descriptor_next(&cursor, &left)))
        if (p[1] == 4 && p[2] == number && p[3] == alt) return true;
    return false;
}

static bool map_endpoints(void)
{
    const uint8_t *cursor = (const uint8_t *)s_cfg, *p;
    unsigned left = s_cfg->wTotalLength;
    uint8_t owner = NO_IFACE;
    memset(s_eps, 0, sizeof(s_eps));
    while ((p = descriptor_next(&cursor, &left))) {
        if (p[1] == 4) {
            int i = interface_index(p[2]);
            owner = i >= 0 && p[3] == s_alt[i] ? (uint8_t)i : NO_IFACE;
        } else if (p[1] == 5 && owner != NO_IFACE) {
            if (p[0] < 7) return false;
            unsigned mps = (p[4] | (p[5] << 8)) & 0x7ff;
            if (!(p[2] & 15) || (p[2] & 0x70) || !mps) return false;
            unsigned key = ep_key(p[2]);
            if (s_eps[key].mps) return false;
            s_eps[key] = (endpoint_t){.mps = mps, .owner = owner, .type = p[3] & 3};
        }
    }
    return !left;
}

static bool open_device(uint8_t addr)
{
    if (s_dev || usb_host_device_open(s_client, addr, &s_dev) != ESP_OK) return false;
    const usb_device_desc_t *d;
    usb_device_info_t info;
    if (usb_host_get_device_descriptor(s_dev, &d) == ESP_OK &&
        usb_host_get_active_config_descriptor(s_dev, &s_cfg) == ESP_OK &&
        usb_host_device_info(s_dev, &info) == ESP_OK &&
        info.speed == USB_SPEED_FULL && !info.parent.dev_hdl &&
        d->bNumConfigurations == 1 && s_cfg->bNumInterfaces && s_cfg->bNumInterfaces <= USBIP_MAX_INTERFACES &&
        s_cfg->wTotalLength >= 9 && (info.bMaxPacketSize0 == 8 || info.bMaxPacketSize0 == 16 ||
        info.bMaxPacketSize0 == 32 || info.bMaxPacketSize0 == 64)) {
        s_meta = (usbip_device_t){.speed = 2, .devnum = addr,
            .vid = d->idVendor, .pid = d->idProduct, .release = d->bcdDevice, .cls = d->bDeviceClass,
            .subclass = d->bDeviceSubClass, .protocol = d->bDeviceProtocol, .config = s_cfg->bConfigurationValue,
            .configs = d->bNumConfigurations, .interfaces = s_cfg->bNumInterfaces};
        s_proxy_dev_len = d->bLength < sizeof(s_proxy_dev) ? d->bLength : sizeof(s_proxy_dev);
        memcpy(s_proxy_dev, d, s_proxy_dev_len);
        // Keep the physical string indices and forward GET_DESCRIPTOR string
        // requests to the device. Several vendor scanner WIA minidrivers need
        // the product/serial strings to register their STI device; the old
        // "clear all indices" behavior left PnP Image bound but WIA empty.
        s_proxy_cfg_len = s_cfg->wTotalLength < sizeof(s_proxy_cfg) ? s_cfg->wTotalLength : sizeof(s_proxy_cfg);
        memcpy(s_proxy_cfg, s_cfg, s_proxy_cfg_len);
        s_mps0 = info.bMaxPacketSize0;
        memset(s_alt, 0, sizeof(s_alt));
        s_printer_if = 0;
        s_printer_rank = -1;
        s_scan_if = 0xff;
        s_scan_claim = false;
        if (discover_interfaces() && map_endpoints()) {
            s_fault = false;
            atomic_store(&s_attached, true);
            ESP_LOGI(TAG, "USB printer %04x:%04x available", s_meta.vid, s_meta.pid);
            return true;
        }
    }
    usb_host_device_close(s_client, s_dev);
    s_dev = NULL;
    return false;
}

static void event_cb(const usb_host_client_event_msg_t *msg, void *arg)
{
    (void)arg;
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV && !s_dev)
        open_device(msg->new_dev.address);
    else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE && msg->dev_gone.dev_hdl == s_dev) {
        atomic_store(&s_attached, false);
        s_gone = true;
    }
}

static void transfer_cb(usb_transfer_t *x)
{
    urb_t *u = x->context;
    u->phase = DONE;
}

static void pump(TickType_t wait)
{
    usb_host_client_handle_events(s_client, wait);
}

static void release_urb(urb_t *u)
{
    if (u->dma) usb_host_transfer_free(u->dma);
    heap_caps_free(u->data);
    *u = (urb_t){0};
}

static bool stop_ep(unsigned key)
{
    uint8_t ep = ep_addr(key);
    // For a stalled endpoint, the hardware has already halted the pipe.
    return (s_halted[key] || usb_host_endpoint_halt(s_dev, ep) == ESP_OK) &&
           usb_host_endpoint_flush(s_dev, ep) == ESP_OK;
}

static bool stage2_alive(void)
{
    return !s_fault && !s_gone && atomic_load(&s_gate) == EXPORTED && wifi_connected();
}

static bool peer_allowed(session_t *s)
{
    if (s->local.ss_family != AF_INET || s->peer.ss_family != AF_INET)
        return false;
    // Copy instead of type-punning the sockaddr_storage: the cast form is
    // undefined behaviour under -O2 and the compiler is free to reorder it.
    struct sockaddr_in local, peer;
    memcpy(&local, &s->local, sizeof(local));
    memcpy(&peer, &s->peer, sizeof(peer));
    return wifi_ipv4_on_link(local.sin_addr.s_addr, peer.sin_addr.s_addr) &&
           access_control_allows_usbip(&s->peer, &s->local);
}

static bool send_all(const session_t *s, const void *data, size_t length)
{
    const uint8_t *p = data;
    const TickType_t start = xTaskGetTickCount();
    while (length && xTaskGetTickCount() - start < pdMS_TO_TICKS(NET_TIMEOUT_MS)) {
        if (!wifi_connected() || atomic_load(&s_gate) == CANCELED) return false;
        int n = send(s->fd, p, length, 0);
        if (n <= 0) return false;
        p += n;
        length -= n;
    }
    return !length;
}

static bool reply(session_t *s, uint32_t cmd, uint32_t seq, int status, uint32_t actual, const uint8_t *data)
{
    uint8_t header[USBIP_HEADER];
    usbip_transfer_reply(header, cmd, seq, status, actual);
    return send_all(s, header, sizeof(header)) && (!data || send_all(s, data, actual));
}

static bool finish(session_t *s, urb_t *u, int status)
{
    bool ok;
    if (u->cancel) ok = reply(s, USBIP_RET_UNLINK, u->unlink, -UIP_ECONNRESET, 0, NULL);
    else ok = reply(s, USBIP_RET_SUBMIT, u->req.seq, status, u->offset, u->req.in ? u->data : NULL);
    release_urb(u);
    return ok;
}

static int transfer_status(usb_transfer_status_t status)
{
    switch (status) {
    case USB_TRANSFER_STATUS_COMPLETED: return 0;
    case USB_TRANSFER_STATUS_TIMED_OUT: return -UIP_ETIMEDOUT;
    case USB_TRANSFER_STATUS_STALL: return -UIP_EPIPE;
    case USB_TRANSFER_STATUS_NO_DEVICE: return -UIP_ENODEV;
    case USB_TRANSFER_STATUS_OVERFLOW: return -UIP_EOVERFLOW;
    case USB_TRANSFER_STATUS_CANCELED: return -UIP_ECONNRESET;
    default: return -UIP_EIO;
    }
}

static bool swap_alt(unsigned index, unsigned next)
{
    uint8_t number = s_ifnum[index];
    if (usb_host_interface_release(s_client, s_dev, number) != ESP_OK) return false;
    if (usb_host_interface_claim(s_client, s_dev, number, next) != ESP_OK) {
        // Release bookkeeping still has to match reality when cleanup runs.
        if (usb_host_interface_claim(s_client, s_dev, number, s_alt[index]) != ESP_OK)
            s_claimed &= ~(1u << index);
        return false;
    }
    s_alt[index] = next;
    return map_endpoints();
}

static bool endpoint_busy(int owner, bool exact)
{
    for (unsigned i = 0; i < SLOTS; ++i) {
        const urb_t *u = &s_urbs[i];
        if ((u->phase != RUNNING && u->phase != DONE) || !u->key) continue;
        if (owner < 0 || (exact ? u->key == owner : s_eps[u->key].owner == owner)) return true;
    }
    return false;
}

// USB stack bookkeeping must not be bypassed by a client's standard requests.
// Return positive for a locally handled request, zero to send it to USB.
static int prepare_control(urb_t *u)
{
    const uint8_t *p = u->req.setup;
    unsigned value = p[2] | (p[3] << 8), index = p[4] | (p[5] << 8);
    if (p[0] == 0 && p[1] == 5)  // The client's virtual address is not the physical address.
        return !index && !u->req.length && value < 128 ? 1 : -UIP_EINVAL;
    if (p[0] == 0 && p[1] == 9) {
        if (index || u->req.length || value != s_meta.config) return -UIP_EOPNOTSUPP;
        if (endpoint_busy(-1, false)) return -UIP_EBUSY;
        u->control = SET_CONFIG;
    } else if (p[0] == 1 && p[1] == 11) {
        int i = index <= 255 ? interface_index(index) : -1;
        if (i < 0 || u->req.length || value > 255 || !has_alt(index, value))
            return -UIP_EINVAL;
        if (endpoint_busy(i, false)) return -UIP_EBUSY;
        u->target = i;
        u->new_alt = value;
        u->control = SET_IFACE;
    } else if (p[0] == 2 && p[1] == 1 && value == 0) {
        unsigned key = ep_key(index);
        if (u->req.length || index > 255 || (index & 0x70) || !s_eps[key].mps) return -UIP_EINVAL;
        if (endpoint_busy(key, true)) return -UIP_EBUSY;
#ifndef USB_HOST_RESET_ENDPOINT_PID_SUPPORTED
        return -UIP_EOPNOTSUPP;
#else
        u->target = key;
        u->control = CLEAR_HALT;
#endif
    } else if (p[0] == 0x23 && p[1] == 3 && value == 4) {
        // This is a guest hub request, not Printer Class SOFT_RESET.
        // The public host API can power-cycle the root port, but doing so
        // disconnects the device and invalidates the imported handle. Do not
        // forward this to the printer or acknowledge a reset we did not do.
        return -UIP_EOPNOTSUPP;
    } else if (p[0] == 2 && p[1] == 3 && value == 0) {
        return -UIP_EOPNOTSUPP; // Halt recovery must keep device and host toggles in sync.
    }
    return 0;
}

static bool control_effect(urb_t *u)
{
    if (u->control == SET_IFACE) {
        // SET_INTERFACE resets data toggles even when re-selecting the same alt.
        for (unsigned k = 1; k < EP_SLOTS; ++k)
            if (s_eps[k].mps && s_eps[k].owner == u->target) s_halted[k] = false;
        return swap_alt(u->target, u->new_alt);
    }
    if (u->control == SET_CONFIG) {
        // Release all old interfaces first; endpoint addresses can move between
        // interfaces when reverting to alt 0.
        for (unsigned i = 0; i < s_meta.interfaces; ++i) {
            if (usb_host_interface_release(s_client, s_dev, s_ifnum[i]) != ESP_OK) return false;
            s_claimed &= ~(1u << i);
        }
        for (unsigned i = 0; i < s_meta.interfaces; ++i) {
            if (usb_host_interface_claim(s_client, s_dev, s_ifnum[i], 0) != ESP_OK) return false;
            s_claimed |= 1u << i;
            s_alt[i] = 0;
        }
        memset(s_halted, 0, sizeof(s_halted));
        return map_endpoints();
    }
#ifdef USB_HOST_RESET_ENDPOINT_PID_SUPPORTED
    if (u->control == CLEAR_HALT) {
        unsigned key = u->target;
        uint8_t ep = ep_addr(key);
        if ((!s_halted[key] && usb_host_endpoint_halt(s_dev, ep) != ESP_OK) ||
            usb_host_endpoint_reset_data_toggle(s_dev, ep) != ESP_OK ||
            usb_host_endpoint_clear(s_dev, ep) != ESP_OK) return false;
        s_halted[key] = false;
    }
#endif
    return true;
}

static int start_chunk(urb_t *u)
{
    const bool control = u->key == 0;
    endpoint_t ep = s_eps[u->key];
    if (!control && (!ep.mps || (ep.type != 2 && ep.type != 3))) return -UIP_EPIPE;
    if (!control && s_halted[u->key]) return -UIP_EPIPE;
    unsigned mps = control ? s_mps0 : ep.mps;
    unsigned packets = DMA_CHUNK / mps;
    unsigned limit = control ? USBIP_MAX_CONTROL : (packets < 127 ? packets : 127) * mps;
    if (!limit) return -UIP_EOPNOTSUPP;
    unsigned remain = u->req.length - u->offset;
    u->chunk = remain < limit ? remain : limit;
    unsigned capacity = u->req.in ? ((u->chunk + mps - 1) / mps) * mps : u->chunk;
    unsigned prefix = control ? 8 : 0;
    size_t bytes = prefix + capacity;
    // Allocate on first chunk, reuse the exact DMA buffer until final callback.
    if (!u->dma && usb_host_transfer_alloc(bytes ? bytes : 1, 0, &u->dma) != ESP_OK) return -UIP_ENOMEM;
    usb_transfer_t *x = u->dma;
    if (control) memcpy(x->data_buffer, u->req.setup, prefix);
    if (!u->req.in && u->chunk) memcpy(x->data_buffer + prefix, u->data + u->offset, u->chunk);
    x->device_handle = s_dev;
    x->bEndpointAddress = ep_addr(u->key);
    x->num_bytes = bytes;
    x->flags = !control && !u->req.in && ep.type == 2 && remain == u->chunk &&
               u->chunk && (u->req.flags & USBIP_ZERO_PACKET) ? USB_TRANSFER_FLAG_ZERO_PACK : 0;
    x->callback = transfer_cb;
    x->context = u;
    esp_err_t result = control ? usb_host_transfer_submit_control(s_client, x) : usb_host_transfer_submit(x);
    if (result != ESP_OK) return result == ESP_ERR_NO_MEM ? -UIP_ENOMEM : -UIP_EIO;
    u->phase = RUNNING;
    u->deadline = xTaskGetTickCount() + pdMS_TO_TICKS(control ? CONTROL_TIMEOUT_MS : OUT_TIMEOUT_MS);
    return 0;
}

static bool completion(session_t *s, urb_t *u)
{
    int status = transfer_status(u->dma->status);
    if (u->key && (status == -UIP_EPIPE || status == -UIP_EOVERFLOW || status == -UIP_EIO))
        s_halted[u->key] = true;
    if (!u->key && !status && !control_effect(u)) {
        s_fault = true;
        return finish(s, u, -UIP_EIO);
    }
    if (u->cancel) {
        if (u->key && !s_halted[u->key] && usb_host_endpoint_clear(s_dev, ep_addr(u->key)) != ESP_OK)
            s_fault = true;
        return finish(s, u, status);
    }
    int actual = status ? 0 : u->dma->actual_num_bytes - (u->key ? 0 : 8);
    if (actual > 0) {
        if ((unsigned)actual > u->chunk) {
            status = -UIP_EOVERFLOW;
            actual = u->chunk;
        }
        if (u->req.in) memcpy(u->data + u->offset, u->dma->data_buffer + (u->key ? 0 : 8), actual);
        u->offset += actual;
    }
    if (!status && !u->req.in && actual != (int)u->chunk && (u->key || u->req.length)) status = -UIP_EIO;
    if (!status && u->req.in && u->offset < u->req.length && actual != (int)u->chunk &&
        (u->req.flags & USBIP_SHORT_NOT_OK)) status = -UIP_EREMOTEIO;
    if (!status && u->key && actual == (int)u->chunk && u->offset < u->req.length) {
        status = start_chunk(u);
        if (!status) return true;
    }
    return finish(s, u, status);
}

static bool control_blocks(unsigned key)
{
    if (!key) return false;
    for (unsigned i = 0; i < SLOTS; ++i) {
        const urb_t *u = &s_urbs[i];
        if ((u->phase != RUNNING && u->phase != DONE) || u->key) continue;
        if (u->control == SET_CONFIG || (u->control == SET_IFACE && s_eps[key].mps &&
            s_eps[key].owner == u->target) || (u->control == CLEAR_HALT && key == u->target)) return true;
        // The new alt can expose an address the old alt did not have.
        if (u->control == SET_IFACE && !s_eps[key].mps) return true;
    }
    return false;
}

static bool progress(session_t *s)
{
    pump(0);
    if (!stage2_alive()) return false;
    TickType_t now = xTaskGetTickCount();
    // Release an idle remote scanner so local printing is not blocked by a
    // Windows driver that keeps the scanner interface open between scans.
    if (s_scan_claim && now - s_scan_last >= pdMS_TO_TICKS(5000))
        proxy_scan_end();
    if (now - s->acl_at >= pdMS_TO_TICKS(ACL_INTERVAL_MS)) {
        if (!peer_allowed(s)) return false;
        s->acl_at = now;
    }
    for (unsigned i = 0; i < SLOTS; ++i) {
        urb_t *u = &s_urbs[i];
        if (u->phase == DONE && (!completion(s, u) || s_fault)) return false;
        if (u->phase == RUNNING && (!u->key || u->cancel || !u->req.in) && (int32_t)(now - u->deadline) >= 0)
            return false;
    }
    for (;;) {
        urb_t *next = NULL;
        for (unsigned i = 0; i < SLOTS; ++i) {
            urb_t *u = &s_urbs[i];
            if (u->phase != QUEUED || (next && u->order > next->order) || control_blocks(u->key)) continue;
            bool blocked = false;
            for (unsigned j = 0; j < SLOTS; ++j)
                if (s_urbs[j].phase == RUNNING && s_urbs[j].key == u->key) blocked = true;
            if (!blocked) next = u;
        }
        if (!next) return true;
        int status = next->key ? 0 : prepare_control(next);
        if (!status) {
            status = start_chunk(next);
            if (!status) continue;
        }
        if (!finish(s, next, status > 0 ? 0 : status)) return false;
    }
}

static bool read_exact(session_t *s, void *buf, size_t length, bool imported, bool allow_idle)
{
    TickType_t start = xTaskGetTickCount();
    uint8_t discard[512];
    uint8_t *p = buf;
    size_t done = 0;
    while (done < length) {
        if (imported) {
            if (!progress(s)) return false;
        } else {
            pump(0);
            if (!wifi_connected()) return false;
        }
        size_t count = !p && length - done > sizeof(discard) ? sizeof(discard) : length - done;
        int n = recv(s->fd, p ? p + done : discard, count, MSG_DONTWAIT);
        if (n > 0) {
            if (allow_idle && !done) start = xTaskGetTickCount();
            done += n;
        } else if (!n || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            return false;
        } else {
            pump(1);
        }
        if ((!allow_idle || done) && xTaskGetTickCount() - start >= pdMS_TO_TICKS(NET_TIMEOUT_MS))
            return false;
    }
    return true;
}

static bool unlink_urb(session_t *s, const usbip_request_t *r)
{
    for (unsigned i = 0; i < SLOTS; ++i) {
        urb_t *u = &s_urbs[i];
        if (u->phase == EMPTY || u->req.seq != r->unlink_seq || u->cancel) continue;
        if (u->phase == QUEUED) {
            release_urb(u);
            return reply(s, USBIP_RET_UNLINK, r->seq, -UIP_ECONNRESET, 0, NULL);
        }
        // The public ESP host API cannot cancel a default-pipe URB. Close the
        // session; teardown will wait for callback or force re-enumeration.
        if (!u->key) return false;
        if (!stop_ep(u->key)) return false;
        u->cancel = true;
        u->unlink = r->seq;
        u->deadline = xTaskGetTickCount() + pdMS_TO_TICKS(CONTROL_TIMEOUT_MS);
        return true;
    }
    return reply(s, USBIP_RET_UNLINK, r->seq, 0, 0, NULL);
}


static bool proxy_request(session_t *s, const usbip_request_t *r);
static void proxy_close(void)
{
    if (s_proxy_fd >= 0) {
        shutdown(s_proxy_fd, SHUT_RDWR);
        close(s_proxy_fd);
        s_proxy_fd = -1;
    }
}

static bool proxy_connect(void)
{
    if (s_proxy_fd >= 0) return true;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(9100)};
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGW(TAG, "proxy connect 127.0.0.1:9100 failed: %d", errno);
        close(fd);
        return false;
    }
    s_proxy_fd = fd;
    usbip_eoj_reset(&s_proxy_eoj);
    ESP_LOGI(TAG, "proxy connected to local 9100");
    return true;
}

// The USB/IP server must acknowledge OUT URBs quickly. A printer-aware local
// queue can be busy for seconds, so a dedicated worker drains a PSRAM
// stream buffer while the server only enqueues. This prevents Windows USB
// print timeouts/reset-restarts when a local job is already running.
static void proxy_worker(void *arg)
{
    (void)arg;
    // Keep this buffer out of the worker stack. The task is created with a
    // 4 KiB stack; a 4 KiB automatic frame overflows it on first entry.
    static uint8_t buf[4096];
    unsigned seen_epoch = atomic_load(&s_proxy_epoch);
    bool job_started = false;
    bool discarding = false;
    for (;;) {
        unsigned ep = atomic_load(&s_proxy_epoch);
        if (ep != seen_epoch) {
            seen_epoch = ep;
            proxy_close();
            usbip_eoj_reset(&s_proxy_eoj);
            job_started = false;
            discarding = false;
        }
        size_t n = xStreamBufferReceive(s_proxy_sb, buf, sizeof(buf), pdMS_TO_TICKS(200));
        if (n) {
            if (discarding) {
                usbip_eoj_feed(&s_proxy_eoj, buf, n);
                s_proxy_last_out = xTaskGetTickCount();
                continue;
            }
            size_t done = 0;
            while (done < n) {
                if (!proxy_connect()) {
                    // The local 9100 listener may still be starting or a local
                    // job may still be finishing. Retry the same bytes; never
                    // re-queue them at the tail, which would reorder the job.
                    if (!atomic_load(&s_proxy_active)) break;
                    vTaskDelay(pdMS_TO_TICKS(100));
                    continue;
                }
                int w = send(s_proxy_fd, buf + done, n - done, 0);
                if (w <= 0) {
                    proxy_close();
                    if (job_started && !s_proxy_eoj.seen) {
                        // Never open a fresh 9100 job in the middle of an
                        // already started binary print stream: drain the rest
                        // of the broken job so headerless bytes cannot print
                        // as pages of raw garbage.
                        ESP_LOGW(TAG, "proxy 9100 closed mid-job; draining aborted stream");
                        discarding = true;
                        job_started = false;
                        usbip_eoj_feed(&s_proxy_eoj, buf + done, n - done);
                        s_proxy_last_out = xTaskGetTickCount();
                        break;
                    }
                    job_started = false;
                    continue;
                }
                // Connecting resets the job parser. Feed only the bytes accepted
                // by this socket, including the first write and any short writes.
                job_started = true;
                usbip_eoj_feed(&s_proxy_eoj, buf + done, (size_t)w);
                done += (size_t)w;
            }
            if (done) s_proxy_last_out = xTaskGetTickCount();
        } else if (discarding) {
            TickType_t idle = xTaskGetTickCount() - s_proxy_last_out;
            if (!atomic_load(&s_proxy_active) ||
                (s_proxy_eoj.seen && idle >= pdMS_TO_TICKS(250)) ||
                idle >= pdMS_TO_TICKS(2000)) {
                ESP_LOGI(TAG, "proxy aborted stream drained");
                discarding = false;
                job_started = false;
                usbip_eoj_reset(&s_proxy_eoj);
            }
        } else if (s_proxy_fd >= 0) {
            TickType_t idle = xTaskGetTickCount() - s_proxy_last_out;
            // PCL/PJL jobs end with "@PJL EOJ"; PostScript ends with "%%EOF".
            // Close shortly after the last byte so the local 9100 job finishes
            // and the USB gate returns. Streams without either marker (raw
            // PCL/PS) keep the old idle fallback, widened so a slow multi-page
            // render is not split into jobs.
            if ((s_proxy_eoj.seen && idle >= pdMS_TO_TICKS(250)) ||
                idle >= pdMS_TO_TICKS(5000)) {
                ESP_LOGI(TAG, "proxy job end: %s",
                         s_proxy_eoj.seen ? (s_proxy_eoj.ps ? "PS EOF" : "PJL EOJ")
                                          : "idle timeout");
                proxy_close();
                job_started = false;
            }
        }
    }
}

static bool proxy_write(const uint8_t *data, size_t len)
{
    if (!s_proxy_sb || !len) return true;
    TickType_t start = xTaskGetTickCount();
    size_t done = 0;
    while (done < len) {
        // Queue everything before acknowledging the OUT URB. A partial send
        // must not drop the tail of a print job; backpressure stalls this
        // session only, never the local job, until the 512 KiB buffer drains.
        done += xStreamBufferSend(s_proxy_sb, data + done, len - done, pdMS_TO_TICKS(250));
        if (done == len) break;
        if (!atomic_load(&s_proxy_active)) return false;
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(30000)) {
            ESP_LOGW(TAG, "proxy queue stalled: %u of %u", (unsigned)done, (unsigned)len);
            return false;
        }
    }
    s_proxy_last_out = xTaskGetTickCount();
    return true;
}

static void proxy_finish(void)
{
    atomic_store(&s_proxy_active, false);
    atomic_fetch_add(&s_proxy_epoch, 1);
}

// Expose only the printer-class interface, renumbered to 0. The printer may be
// interface 1 on devices whose interface 0 is a scanner (e.g. Canon MG2500).
static unsigned proxy_config(uint8_t *out, unsigned cap)
{
    if (s_printer_rank < 0) return 0;
    if (s_scan_export && s_scan_if != 0xff)
        return usbip_config_printer_scanner(out, cap, s_proxy_cfg, s_proxy_cfg_len, s_printer_if, s_scan_if);
    return usbip_config_printer_only(out, cap, s_proxy_cfg, s_proxy_cfg_len, s_printer_if);
}

// Opt in to exposing the scanner interface. Kept off until the Windows driver
// and the ownership tests pass; the enable is a single policy switch.
void usbip_scanner_export_enable(bool on) { s_scan_export = on; }

// USB/IP device-info interface count: 0 keeps the legacy printer-only view,
// 2 is the printer + scanner configuration built by usbip_config_printer_scanner().
static uint8_t exported_interfaces(void)
{
    return (s_scan_export && s_scan_if != 0xff) ? 2 : 0;
}

// Drain an OUT URB that will not be consumed (error path), keeping the
// USB/IP stream in sync.
static bool drain_urb(session_t *s, const usbip_request_t *r)
{
    if (r->in || !r->length) return true;
    uint8_t tmp[64];
    size_t left = r->length;
    while (left) {
        size_t take = left < sizeof(tmp) ? left : sizeof(tmp);
        if (!read_exact(s, tmp, take, true, false)) return false;
        left -= take;
    }
    return true;
}

static bool proxy_scan_stop(void *ctx)
{
    session_t *s = ctx;
    if (s_gone || !s) return true;
    uint8_t byte;
    int n = recv(s->fd, &byte, 1, MSG_DONTWAIT | MSG_PEEK);
    return n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
}

// Take the local scanner session for a remote scan. The local web/eSCL scan
// joins the same usb_job_gate and therefore returns busy while this claim is
// held; the claim is released by proxy_scan_end() on idle/session teardown.
static bool proxy_scan_begin(session_t *s)
{
    if (!s_scan_export || s_scan_if == 0xff) return false;
    if (s_scan_claim) {
        s_scan_last = xTaskGetTickCount();
        return true;
    }
    if (usb_scanner_begin_wait(proxy_scan_stop, s) != ESP_OK) {
        ESP_LOGW(TAG, "scanner busy; USB/IP scan rejected");
        return false;
    }
    s_scan_claim = true;
    s_scan_last = xTaskGetTickCount();
    if (!s_scan_in_buf)
        s_scan_in_buf = heap_caps_malloc(USB_SCAN_MAX_READ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "scanner session acquired for USB/IP");
    return true;
}

static void proxy_scan_end(void)
{
    if (!s_scan_claim) return;
    s_scan_claim = false;
    // Close the physical Brother session as well. The vendor driver's own
    // session was opened through this proxy; freeing our transfer/claim alone
    // leaves the scanner in PC-scanning/busy state until a cable replug.
    if (usb_scanner_is_brother()) {
        uint8_t reply[5];
        usb_scanner_brother_session(2, reply);
    }
    usb_scanner_end();
    heap_caps_free(s_scan_in_buf);
    s_scan_in_buf = NULL;
    ESP_LOGI(TAG, "scanner session released");
}

static bool proxy_request(session_t *s, const usbip_request_t *r)
{
    if (r->command == USBIP_CMD_UNLINK)
        return reply(s, USBIP_RET_UNLINK, r->seq, 0, 0, NULL);
    if (r->command != USBIP_CMD_SUBMIT) return false;
    if (r->rejection) {
        if (!r->in && r->length && !drain_urb(s, r)) return false;
        return reply(s, USBIP_RET_SUBMIT, r->seq, r->rejection, 0, NULL);
    }

    if (r->ep == 0) {
        uint8_t out[512], ctl[512];
        unsigned n = 0, ctl_len = 0;
        unsigned want = (unsigned)r->setup[6] | ((unsigned)r->setup[7] << 8);
        unsigned wValue = (unsigned)r->setup[2] | ((unsigned)r->setup[3] << 8);
        unsigned wIndex = (unsigned)r->setup[4] | ((unsigned)r->setup[5] << 8);
        unsigned type = r->setup[0] & 0x60;
        // Scanner vendor requests (Canon pixma/Brother session) use the vendor
        // type; the class requests below stay with the printer's cached
        // device-ID/status so existing Canon/Brother printer behavior is kept.
        bool scanner_ctl = s_scan_export && s_scan_if != 0xff && type == 0x40;
        ESP_LOGI(TAG, "proxy ctl %02x/%02x v=%u i=%u len=%u in=%d",
                 r->setup[0], r->setup[1], wValue, wIndex, want, r->in);
        int status = 0;
        if (!r->in && r->length) {
            uint8_t tmp[64];
            size_t left = r->length;
            while (left) {
                size_t take = left < sizeof(tmp) ? left : sizeof(tmp);
                if (!read_exact(s, tmp, take, true, false)) return false;
                if (scanner_ctl && ctl_len < sizeof(ctl)) {
                    size_t copy = take < sizeof(ctl) - ctl_len ? take : sizeof(ctl) - ctl_len;
                    memcpy(ctl + ctl_len, tmp, copy);
                    ctl_len += copy;
                }
                left -= take;
            }
        }
        if (r->in && type == 0) {
            if (r->setup[1] == 6 && r->setup[3] == 1 && s_proxy_dev_len) {
                n = s_proxy_dev_len;
                memcpy(out, s_proxy_dev, n);
            } else if (r->setup[1] == 6 && r->setup[3] == 2) {
                n = proxy_config(out, sizeof(out));
            } else if (r->setup[1] == 6 && r->setup[3] == 3) {
                // Forward the physical string descriptor (0 = LANGID,
                // 1 = manufacturer, 2 = product, 3 = serial). Some vendor
                // scanner WIA minidrivers need the product/serial strings to
                // register their STI device.
                size_t got = 0;
                if (usb_printer_get_string(r->setup[2], (uint16_t)wIndex, out, sizeof(out), &got) == ESP_OK)
                    n = (unsigned)got;
                else
                    status = -UIP_EIO;
            } else if (r->setup[1] == 8) {
                out[0] = s_meta.config;
                n = 1;
            } else if (r->setup[1] == 0) {
                out[0] = 0;
                out[1] = 0;
                n = 2;
            }
        } else if (r->in && type == 0x20 && r->setup[1] == 0) {
            usb_printer_info_t info;
            if (usb_printer_get_info(&info))
                n = usbip_printer_id_encode(out, sizeof(out), info.device_id, want);
        } else if (r->in && type == 0x20 && r->setup[1] == 1) {
            // Serve the last status the local driver read; 0x18 (selected, no
            // error) until it has one. Some printers briefly report 0x00 while
            // idle; the Windows class/WIA driver treats that as a hard error,
            // so never pass 0x00 through to the virtual device.
            uint8_t st = 0x18;
            if (!usb_printer_cached_port_status(&st) || st == 0x00)
                st = 0x18;
            out[0] = st;
            n = 1;
        }
        if (scanner_ctl) {
            // A Brother WIA/TWAIN driver polls a status request (bRequest 3)
            // about once a second while idle. Forward it under a transient
            // claim so the USB/IP session is serialized with the local scan
            // gate: forwarding it unclaimed lets the 1 Hz control transfer
            // interleave with the local scan's bulk geometry and breaks it.
            bool session = (wValue == 2) || !r->in;
            if ((r->in && want > sizeof(out)) || (!r->in && r->length > sizeof(ctl))) {
                status = -UIP_EIO;
            } else if (!proxy_scan_begin(s)) {
                status = -UIP_EIO;
            } else {
                size_t got = 0;
                esp_err_t err = usb_printer_scanner_control(r->setup[0], r->setup[1], (uint16_t)wValue,
                                                            (uint16_t)wIndex, r->in ? out : ctl,
                                                            (uint16_t)(r->in ? want : ctl_len), &got);
                if (err == ESP_OK) {
                    n = (unsigned)got;
                    if (r->in && got) {
                        char hx[3 * 16 + 1];
                        size_t take = got < 16 ? got : 16;
                        for (size_t i = 0; i < take; i++)
                            snprintf(hx + i * 3, 4, "%02x ", (unsigned)out[i]);
                        hx[take * 3] = 0;
                        ESP_LOGI(TAG, "scanner ctl reply: %s%s", hx, got > take ? "..." : "");
                    }
                } else status = -UIP_EIO;
                if (!session) proxy_scan_end();
            }
        }
        if (n > want) n = want;
        ESP_LOGI(TAG, "proxy ctl done len=%u status=%d", n, status);
        return reply(s, USBIP_RET_SUBMIT, r->seq, status, n, n ? out : NULL);
    }

    uint8_t po = 0, pi = 0, so = 0, si = 0, sint = 0, pint = 0;
    usb_printer_proxy_endpoints(&po, &pi, &so, &si, &sint, &pint);
    if (pint && r->ep == pint) {
        uint8_t ibuf[64];
        size_t icap = r->length < sizeof(ibuf) ? r->length : sizeof(ibuf);
        int got = usb_printer_read_interrupt(ibuf, icap, 500);
        ESP_LOGI(TAG, "printer INTR ep=%u got=%d", r->ep, got);
        if (got < 0) return reply(s, USBIP_RET_SUBMIT, r->seq, -UIP_EIO, 0, NULL);
        return reply(s, USBIP_RET_SUBMIT, r->seq, 0, (unsigned)got, got ? ibuf : NULL);
    }
    bool scanner_out = s_scan_export && so && r->ep == so;
    bool scanner_in = s_scan_export && si && r->ep == si;
    bool scanner_intr = s_scan_export && sint && r->ep == sint;
    if (scanner_out || scanner_in || scanner_intr) {
        if (!proxy_scan_begin(s)) {
            if (!drain_urb(s, r)) return false;
            return reply(s, USBIP_RET_SUBMIT, r->seq, -UIP_EIO, 0, NULL);
        }
        s_scan_last = xTaskGetTickCount();
        if (scanner_out) {
            if (!r->length) return reply(s, USBIP_RET_SUBMIT, r->seq, 0, 0, NULL);
            uint8_t buf[1024];
            size_t left = r->length;
            bool ok = true;
            while (left) {
                size_t take = left < sizeof(buf) ? left : sizeof(buf);
                if (!read_exact(s, buf, take, true, false)) return false;
                if (ok && usb_scanner_write(buf, take, 2000) < 0) ok = false;
                left -= take;
            }
            ESP_LOGI(TAG, "scanner OUT ep=%u len=%u ok=%d", r->ep, (unsigned)r->length, ok);
            return reply(s, USBIP_RET_SUBMIT, r->seq, ok ? 0 : -UIP_EIO, ok ? r->length : 0, NULL);
        }
        if (scanner_in) {
            size_t cap = r->length < USB_SCAN_MAX_READ ? r->length : USB_SCAN_MAX_READ;
            if (!s_scan_in_buf) return reply(s, USBIP_RET_SUBMIT, r->seq, -UIP_EIO, 0, NULL);
            int got = usb_scanner_read(s_scan_in_buf, cap, 2000);
            ESP_LOGI(TAG, "scanner IN ep=%u len=%u got=%d", r->ep, (unsigned)cap, got);
            if (got < 0) return reply(s, USBIP_RET_SUBMIT, r->seq, -UIP_EIO, 0, NULL);
            return reply(s, USBIP_RET_SUBMIT, r->seq, 0, (unsigned)got, got ? s_scan_in_buf : NULL);
        }
        uint8_t ibuf[64];
        size_t icap = r->length < sizeof(ibuf) ? r->length : sizeof(ibuf);
        int got = usb_scanner_read_interrupt(ibuf, icap, 500);
        ESP_LOGI(TAG, "scanner INTR ep=%u got=%d", r->ep, got);
        if (got < 0) return reply(s, USBIP_RET_SUBMIT, r->seq, -UIP_EIO, 0, NULL);
        return reply(s, USBIP_RET_SUBMIT, r->seq, 0, (unsigned)got, got ? ibuf : NULL);
    }

    if (!r->in) {
        if (!r->length) return reply(s, USBIP_RET_SUBMIT, r->seq, 0, 0, NULL);
        if (po && r->ep != po) {
            if (!drain_urb(s, r)) return false;
            return reply(s, USBIP_RET_SUBMIT, r->seq, -UIP_EIO, 0, NULL);
        }
        // Stream the URB straight into the proxy buffer. Windows usbprint
        // submits the whole test page as one bulk OUT URB (hundreds of KiB);
        // allocating it would exhaust PSRAM and reject the job.
        uint8_t buf[1024];
        size_t left = r->length;
        bool ok = true;
        while (left) {
            size_t take = left < sizeof(buf) ? left : sizeof(buf);
            if (!read_exact(s, buf, take, true, false)) return false;
            if (ok && !proxy_write(buf, take)) ok = false;
            left -= take;
        }
        atomic_fetch_add(&s_proxy_bytes, r->length);
        atomic_fetch_add(&s_proxy_urbs, 1);
        ESP_LOGI(TAG, "proxy OUT ep=%u len=%u ok=%d", r->ep, (unsigned)r->length, ok);
        if (!ok) atomic_fetch_add(&s_proxy_epoch, 1);
        return reply(s, USBIP_RET_SUBMIT, r->seq, ok ? 0 : -UIP_EIO, ok ? r->length : 0, NULL);
    }
    // Bulk IN: forward reverse-channel bytes the local driver queued. An empty
    // queue returns a zero-length reply, as before.
    if (pi && r->ep != pi) return reply(s, USBIP_RET_SUBMIT, r->seq, -UIP_EIO, 0, NULL);
    uint8_t tmp[512];
    size_t cap = r->length < sizeof(tmp) ? r->length : sizeof(tmp);
    size_t n = usb_printer_usbip_rx_take(tmp, cap);
    return reply(s, USBIP_RET_SUBMIT, r->seq, 0, n, n ? tmp : NULL);
}

static bool process_request(session_t *s, const usbip_request_t *r)
{
    if (s->imported) return proxy_request(s, r);
    s->idle_at = xTaskGetTickCount();
    if (r->ep && !r->in) s->out_at = s->idle_at; // print data keeps the remote session busy

    if (r->command == USBIP_CMD_UNLINK) return unlink_urb(s, r);
    urb_t *free_slot = NULL;
    for (unsigned i = 0; i < SLOTS; ++i) {
        urb_t *u = &s_urbs[i];
        if (u->phase == EMPTY) free_slot = u;
        else if (u->req.seq == r->seq) { note(ERR_PROTOCOL); return false; }
    }
    int status = r->rejection ? r->rejection : free_slot ? 0 : -UIP_EBUSY;
    uint8_t *data = NULL;
    if (!status && r->length) {
        data = heap_caps_malloc(r->length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!data) { note(ERR_MEMORY); status = -UIP_ENOMEM; }
    }
    if (!r->in && r->length && !read_exact(s, data, r->length, true, false)) {
        heap_caps_free(data);
        return false;
    }
    if (status) return reply(s, USBIP_RET_SUBMIT, r->seq, status, 0, NULL);
    *free_slot = (urb_t){.phase = QUEUED, .data = data, .req = *r, .order = ++s_order,
        .key = r->ep ? r->ep + (r->in ? 16 : 0) : 0};
    return true;
}

static bool release_claims(void)
{
    bool ok = true;
    for (unsigned i = 0; i < s_export_interfaces; ++i) {
        if (!(s_claimed & (1u << i))) continue;
        if (usb_host_interface_release(s_client, s_dev, s_ifnum[i]) == ESP_OK)
            s_claimed &= ~(1u << i);
        else
            ok = false;
    }
    return ok;
}

static bool claim_all(void)
{
    memset(s_halted, 0, sizeof(s_halted));
    for (unsigned i = 0; i < s_export_interfaces; ++i) {
        esp_err_t err = usb_host_interface_claim(s_client, s_dev, s_ifnum[i], 0);
        if (err != ESP_OK) {
            // The S3 HCD has eight channels. A multifunction device with three
            // interfaces can exceed that (Brother MFC-7470D: 2+3+3 endpoints).
            // Interface 2 is an auxiliary vendor function; printer interface 0
            // and scanner interface 1 are the ones the host drivers use.
            ESP_LOGW(TAG, "claim interface %u failed: %s (continuing)", s_ifnum[i],
                     esp_err_to_name(err));
            continue;
        }
        s_claimed |= 1u << i;
    }
    // The printer interface must be present; auxiliary interfaces may be
    // skipped when the HCD is out of channels.
    return (s_claimed & 1u) != 0;
}

static bool drain_usb(TickType_t wait)
{
    const TickType_t start = xTaskGetTickCount();
    for (;;) {
        bool running = false;
        for (unsigned i = 0; i < SLOTS; ++i) {
            if (s_urbs[i].phase == RUNNING) running = true;
            else if (s_urbs[i].phase != EMPTY) release_urb(&s_urbs[i]);
        }
        if (!running) return true;
        if (xTaskGetTickCount() - start >= wait) return false;
        pump(1);
    }
}

static bool close_device(void)
{
    if (!release_claims()) return false;
    if (usb_host_device_close(s_client, s_dev) != ESP_OK) return false;
    s_dev = NULL;
    s_gone = false;
    s_fault = false;
    int expected = REPORT_REPLUG;
    atomic_compare_exchange_strong(&s_report, &expected, REPORT_IDLE);
    return true;
}

static void return_local(void)
{
    if (!s_shared_lease) return;
    s_shared_lease = false;
    usb_printer_share_end();
}

static void end_session(void)
{
    atomic_store(&s_report, REPORT_CLEANUP);
    atomic_store(&s_attached, false);
    pump(0);
    if (!s_gone) {
        for (unsigned i = 0; i < SLOTS; ++i)
            if (s_urbs[i].phase == RUNNING && s_urbs[i].key && !s_urbs[i].cancel)
                stop_ep(s_urbs[i].key);
    }
    drain_usb(pdMS_TO_TICKS(200));
    // A new remote host must see a fresh USB configuration and data toggles.
    // Cycling the root port also retires a control URB that cannot be flushed.
    pump(0);
    if (!s_gone && usb_host_lib_set_root_port_power(false) == ESP_OK) {
        TickType_t start = xTaskGetTickCount();
        while (!s_gone && xTaskGetTickCount() - start < pdMS_TO_TICKS(1200)) pump(1);
        if (s_gone && drain_usb(pdMS_TO_TICKS(1000))) close_device();
        vTaskDelay(pdMS_TO_TICKS(100));
        if (usb_host_lib_set_root_port_power(true) != ESP_OK) {
            note(ERR_CLEANUP);
            ESP_LOGW(TAG, "root port restart failed");
        }
    } else if (s_gone && drain_usb(pdMS_TO_TICKS(1000))) {
        close_device();
    }
    if (s_dev) {
        // Quarantine rather than free a buffer the USB controller still owns.
        // A physical disconnect can finish cleanup; do not re-export meanwhile.
        s_fault = true;
        note(ERR_CLEANUP);
        ESP_LOGW(TAG, "USB cleanup incomplete; reconnect USB if it does not recover");
    }
    if (!s_dev) return_local();
    atomic_store(&s_report, s_dev ? REPORT_REPLUG : REPORT_IDLE);
    atomic_store(&s_gate, FREE);
}

typedef struct { session_t *session; unsigned attachment; } handoff_t;

static bool handoff_stopped(void *ctx)
{
    handoff_t *h = ctx;
    pump(0);
    if (s_gone || h->attachment != s_attachment || atomic_load(&s_gate) != RESERVED ||
        !wifi_connected() || !peer_allowed(h->session)) return true;
    uint8_t byte;
    int n = recv(h->session->fd, &byte, 1, MSG_DONTWAIT | MSG_PEEK);
    return n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
}

// Re-select the physical configuration after local alt-settings are released.
// Endpoint allocation and the real device must both start at alternate zero.
static bool initialize_import(handoff_t *h)
{
    urb_t *u = &s_urbs[0];
    *u = (urb_t){.req = {.setup = {0, 9, s_meta.config}, .length = 0}};
    if (prepare_control(u) < 0 || start_chunk(u) < 0) {
        release_urb(u);
        return false;
    }
    TickType_t start = xTaskGetTickCount();
    while (u->phase == RUNNING) {
        if (handoff_stopped(h)) return false;
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(CONTROL_TIMEOUT_MS)) {
            note(ERR_CONTROL);
            return false; // Teardown retires the DMA before freeing it.
        }
        pump(1);
    }
    bool ok = u->dma->status == USB_TRANSFER_STATUS_COMPLETED && control_effect(u);
    if (!ok) note(ERR_TRANSFER);
    release_urb(u);
    return ok;
}

static void serve(session_t *s)
{
    uint8_t h[USBIP_DEVICE_SIZE];
    struct sockaddr_in local, peer;
    memcpy(&local, &s->local, sizeof(local));
    memcpy(&peer, &s->peer, sizeof(peer));
    ESP_LOGW(TAG, "serve: local=%08x peer=%08x sta=%08x fam=%d/%d",
             (unsigned)local.sin_addr.s_addr, (unsigned)peer.sin_addr.s_addr,
             (unsigned)wifi_ipv4_address(), s->local.ss_family, s->peer.ss_family);
    if (!peer_allowed(s)) {
        ESP_LOGW(TAG, "serve: peer denied %d", atomic_load(&s_denial));
        return;
    }
    if (!read_exact(s, h, 8, false, false)) {
        ESP_LOGW(TAG, "serve: header read failed");
        return;
    }
    unsigned op = usbip_operation(h);
    if (op == USBIP_REQ_LIST) {
        bool ready = atomic_load(&s_attached) && atomic_load(&s_gate) == FREE && peer_allowed(s);
        usbip_operation_reply(h, op, 0);
        usbip_put32(h + 8, ready ? 1 : 0);
        if (send_all(s, h, 12) && ready) {
            usbip_device_t visible=s_meta; visible.interfaces=exported_interfaces();
            usbip_device_encode(h, &visible);
            if (send_all(s, h, USBIP_DEVICE_SIZE)) send_all(s, s_classes, 0);
        }
        return;
    }
    if (op != USBIP_REQ_IMPORT) { note(ERR_PROTOCOL); return; }
    if (!read_exact(s, h, USBIP_BUSID_SIZE, false, false)) return;
    int expected = FREE;
    bool owned = false;
    if (peer_allowed(s)) {
        if (!usbip_busid_matches(h)) note(ERR_BUS_ID);
        else if (!atomic_load(&s_attached)) note(ERR_NO_DEVICE);
        else if (usb_printer_local_waiting()) note(ERR_BUSY);
        else if (!(owned = atomic_compare_exchange_strong(&s_gate, &expected, RESERVED))) note(ERR_BUSY);
    }
    if (owned) atomic_store(&s_report, REPORT_WAITING);
    // Virtual-printer proxy: do not claim or hand off the physical device.
    // The local usb_printer driver keeps it; the remote host only sees cached
    // descriptors, and its OUT stream is routed into the local 9100 queue.
    bool ready = owned && s_dev && s_cfg && s_proxy_dev_len && s_proxy_cfg_len && peer_allowed(s);
    expected = RESERVED;
    if (ready)
        ready = atomic_compare_exchange_strong(&s_gate, &expected, EXPORTED);
    ESP_LOGW(TAG, "import: owned=%d dev=%d cfg=%d devlen=%u cfg_len=%u peer=%d attached=%d waiting=%d gate=%d ready=%d",
             owned ? 1 : 0, s_dev ? 1 : 0, s_cfg ? 1 : 0, s_proxy_dev_len, s_proxy_cfg_len,
             peer_allowed(s) ? 1 : 0, atomic_load(&s_attached) ? 1 : 0,
             usb_printer_local_waiting() ? 1 : 0, atomic_load(&s_gate), ready ? 1 : 0);
    usbip_operation_reply(h, op, ready ? 0 : 1);
    if (send_all(s, h, 8) && ready) {
        usbip_device_t visible = s_meta;
        visible.interfaces = exported_interfaces();
        usbip_device_encode(h, &visible);
        if (send_all(s, h, USBIP_DEVICE_SIZE) && send_all(s, s_classes, 0)) {
            atomic_store(&s_report, REPORT_IMPORTED);
            ESP_LOGI(TAG, "USB/IP virtual printer attached");
            note(ERR_NONE);
            atomic_store(&s_denial, ALLOWED);
            s->acl_at = xTaskGetTickCount();
            s->idle_at = xTaskGetTickCount();
            s->out_at = xTaskGetTickCount();
            s->local_waiting = false;
            xStreamBufferReset(s_proxy_sb);
            s_proxy_last_out = xTaskGetTickCount();
            atomic_fetch_add(&s_proxy_epoch, 1);
            atomic_store(&s_proxy_active, true);
            s->imported = true;
            while (read_exact(s, h, USBIP_HEADER, true, true)) {
                usbip_request_t r;
                if (!usbip_request_decode(h, (1u << 16) | s_meta.devnum, &r)) { note(ERR_PROTOCOL); break; }
                if (!process_request(s, &r)) break;
            }
            s->imported = false;
            proxy_scan_end();
            proxy_finish();
            ESP_LOGI(TAG, "USB/IP virtual printer detached");
        }
    }
    shutdown(s->fd, SHUT_RDWR);
    proxy_scan_end();
    proxy_finish();
    if (owned) {
        atomic_store(&s_report, REPORT_IDLE);
        atomic_store(&s_gate, FREE);
    }
}

#ifndef ONEPRINT_USBIP_SESSION_TEST
static void client_task(void *arg)
{
    int listen_fd = (int)(intptr_t)arg;
    uint8_t addresses[USBIP_MAX_INTERFACES];
    int count = 0;
    if (usb_host_device_addr_list_fill(sizeof(addresses), addresses, &count) == ESP_OK)
        for (int i = 0; i < count && !s_dev; ++i) open_device(addresses[i]);
    for (;;) {
        pump(0);
        if (s_gone && drain_usb(0)) {
            if (close_device()) {
                return_local();
                if (usb_host_device_addr_list_fill(sizeof(addresses), addresses, &count) == ESP_OK)
                    for (int i = 0; i < count && !s_dev; ++i) open_device(addresses[i]);
            }
        } else if (s_fault) {
            drain_usb(0);
        }
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(listen_fd, &ready);
        struct timeval wait = {.tv_usec = 20000};
        if (select(listen_fd + 1, &ready, NULL, NULL, &wait) <= 0) {
            vTaskDelay(1);
            continue;
        }
        session_t s = {0};
        socklen_t peer_len = sizeof(s.peer), local_len = sizeof(s.local);
        s.fd = accept(listen_fd, (struct sockaddr *)&s.peer, &peer_len);
        if (s.fd < 0) continue;
        if (!usbip_enabled()) {
            close(s.fd);
            continue;
        }
        int one = 1;
        setsockopt(s.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        setsockopt(s.fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        int idle = 30, retry = 5, probes = 3;
        setsockopt(s.fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
        setsockopt(s.fd, IPPROTO_TCP, TCP_KEEPINTVL, &retry, sizeof(retry));
        setsockopt(s.fd, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes));
        if (getsockname(s.fd, (struct sockaddr *)&s.local, &local_len) == 0) {
            // wifi_ipv4_on_link requires the exact station address; lwIP's
            // accepted-socket local address is not reliable across configs.
            ((struct sockaddr_in *)&s.local)->sin_addr.s_addr = wifi_ipv4_address();
            serve(&s);
        } else note(ERR_SOCKET);
        close(s.fd);
    }
}

static esp_err_t start_server(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) { ESP_LOGE(TAG, "socket failed: errno %d", errno); note(ERR_SOCKET); return ESP_FAIL; }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    const struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(USBIP_PORT),
                                     .sin_addr.s_addr = htonl(INADDR_ANY)};
    esp_err_t err = ESP_FAIL;
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind failed: errno %d", errno); note(ERR_BIND); goto failed;
    }
    if (listen(fd, 1) != 0) { ESP_LOGE(TAG, "listen failed: errno %d", errno); note(ERR_LISTEN); goto failed; }
    const usb_host_client_config_t client = {.max_num_event_msg = 5, .async = {.client_event_callback = event_cb}};
    err = usb_host_client_register(&client, &s_client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "client register failed: %s", esp_err_to_name(err)); note(ERR_CLIENT); goto failed;
    }
    if (xTaskCreate(client_task, "usbip", 6144, (void *)(intptr_t)fd, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "client task create failed");
        usb_host_client_deregister(s_client);
        note(ERR_TASK);
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    ESP_LOGI(TAG, "automatic USB/IP sharing on TCP %d", USBIP_PORT);
    access_config_t ac;
    access_control_get(&ac);
    if (!ac.enabled)
        ESP_LOGW(TAG, "USB/IP on TCP %d is plaintext and the access allowlist is disabled; use only on a trusted LAN",
                 USBIP_PORT);
    return ESP_OK;
failed:
    close(fd);
    return err;
}

static pthread_mutex_t s_preferences_lock = PTHREAD_MUTEX_INITIALIZER;

void usbip_preferences_init(void)
{
    pthread_mutex_lock(&s_preferences_lock);
    nvs_handle_t handle;
    esp_err_t err = nvs_open("usbip", NVS_READONLY, &handle);
    uint8_t enabled = 1;
    if (err == ESP_OK) {
        err = nvs_get_u8(handle, "enabled", &enabled);
        nvs_close(handle);
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        enabled = 0;
        ESP_LOGW(TAG, "USB/IP preference unavailable: %s", esp_err_to_name(err));
    }
    atomic_store(&s_enabled, enabled == 1);
    pthread_mutex_unlock(&s_preferences_lock);
}

esp_err_t usbip_set_enabled(bool enabled)
{
    pthread_mutex_lock(&s_preferences_lock);
    nvs_handle_t handle;
    esp_err_t err = nvs_open("usbip", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, "enabled", enabled);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err == ESP_OK) {
        atomic_store(&s_enabled, enabled);
        if (!enabled) {
            usbip_cancel();
        }
#ifndef PRINTSERVER_QEMU_SELFTEST
        // The QEMU management fixture persists preferences without a USB transport.
        else if (!usbip_listening()) {
            esp_err_t start = usbip_start();
            if (start != ESP_OK) err = start;
        }
#endif
    }
    pthread_mutex_unlock(&s_preferences_lock);
    return err;
}

esp_err_t usbip_start(void)
{
    if (!usbip_enabled()) {
        atomic_store(&s_service, SERVICE_DISABLED);
        return ESP_OK;
    }
    if (usbip_listening()) return ESP_OK;
    if (!s_proxy_sb) {
        s_proxy_sb = xStreamBufferCreateWithCaps(512 * 1024, 0, MALLOC_CAP_SPIRAM);
        if (!s_proxy_sb) {
            ESP_LOGE(TAG, "cannot allocate proxy stream buffer");
            return ESP_ERR_NO_MEM;
        }
        if (xTaskCreate(proxy_worker, "usbip_proxy", 4096, NULL, 4, NULL) != pdPASS) {
            vStreamBufferDelete(s_proxy_sb);
            s_proxy_sb = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t err = start_server();
    atomic_store(&s_service, err == ESP_OK ? SERVICE_LISTENING : SERVICE_FAILED);
    return err;
}

bool usbip_listening(void) { return atomic_load(&s_service) == SERVICE_LISTENING; }
void usbip_discovery_registered(bool ok) { atomic_store(&s_discovery, ok); }
#endif

bool usbip_enabled(void) { return atomic_load(&s_enabled); }

int usbip_status_json(void *ctx, char *buf, size_t n)
{
    (void)ctx;
    int service = atomic_load(&s_service);
    bool enabled = atomic_load(&s_enabled);
    const char *state = service == SERVICE_FAILED ? "start_failed" : "disabled";
    if (service == SERVICE_LISTENING && enabled) {
        int gate = atomic_load(&s_gate);
        int report = atomic_load(&s_report);
        bool attached = atomic_load(&s_attached);
        if (gate == MAINTENANCE) state = "maintenance";
        else if (gate == CANCELED || report == REPORT_CLEANUP) state = "disconnecting";
        else if (!wifi_connected() || wifi_setup_active()) state = "network_paused";
        else if (report == REPORT_REPLUG) state = "replug";
        else if (report == REPORT_WAITING && gate == RESERVED) state = "waiting";
        else if (gate == FREE && usb_printer_share_active()) state = "restoring";
        else if (gate == RESERVED || gate == EXPORTED) {
            state = !attached ? "disconnecting" : report == REPORT_IMPORTED ? "attached" : "attaching";
        } else state = attached ? "ready" : "wait_usb";
    }
    int deny = atomic_load(&s_denial);
    int k = snprintf(buf, n, "{\"state\":\"%s\",\"listening\":%s,\"port\":%d,\"busid\":\"%s\","
                     "\"enabled\":%s,\"automatic\":true,\"discovery\":%s,\"lastError\":\"%s\",\"lastDenied\":\"%s\","
                     "\"proxyBytes\":%lu,\"proxyUrbs\":%lu}",
                     state, service == SERVICE_LISTENING ? "true" : "false", USBIP_PORT, USBIP_BUSID,
                     enabled ? "true" : "false",
                     service == SERVICE_LISTENING && atomic_load(&s_discovery) ? "true" : "false",
                     diagnosis[atomic_load(&s_error)], deny == DENY_SUBNET ? "subnet" : deny == DENY_RULE ? "allowlist" : "none",
                     (unsigned long)atomic_load(&s_proxy_bytes), (unsigned long)atomic_load(&s_proxy_urbs));
    return k < 0 || (size_t)k >= n ? -1 : k;
}

bool usbip_attached(void) { return atomic_load(&s_attached); }
bool usbip_active(void)
{
    int state = atomic_load(&s_gate);
    return state == EXPORTED || state == RESERVED || state == CANCELED || usb_printer_share_active();
}
bool usbip_exported(void)
{
    int state = atomic_load(&s_gate);
    return state == EXPORTED || state == RESERVED || state == CANCELED;
}
void usbip_cancel(void)
{
    int state = atomic_load(&s_gate);
    while (state == EXPORTED || state == RESERVED)
        if (atomic_compare_exchange_strong(&s_gate, &state, CANCELED)) break;
}
bool usbip_maintenance_begin(void)
{
    int expected = FREE;
    return atomic_compare_exchange_strong(&s_gate, &expected, MAINTENANCE);
}
void usbip_maintenance_end(void) { atomic_store(&s_gate, FREE); }






