#include <errno.h>
#include <stdatomic.h>
#include <string.h>
#include "usbip_wire.h"

#ifdef ONEPRINT_USBIP_SESSION_TEST
#include "usbip_test_hal.h"
#else
#include "usbip_server.h"
#include <sys/time.h>
#include <unistd.h>

#include "access_control.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "usb/usb_host.h"
#include "wifi.h"
#endif

#define SLOTS 8
#define DMA_CHUNK 4096u
#define NET_TIMEOUT_MS 6000
#define CONTROL_TIMEOUT_MS 5000
#define OUT_TIMEOUT_MS 45000
#define ACL_INTERVAL_MS 2000
#define EP_SLOTS 32
#define NO_IFACE UINT8_MAX

static const char *TAG = "usbip";
enum { FREE, RESERVED, EXPORTED, CANCELED, MAINTENANCE };
static atomic_int s_gate;
static atomic_bool s_attached;

// Network loop and USB client callbacks run in the same task. The library
// task pumps root-port events only; it never touches any session/buffer state.
static usb_host_client_handle_t s_client;
static usb_device_handle_t s_dev;
static const usb_config_desc_t *s_cfg;
static usbip_device_t s_meta;
static bool s_gone, s_fault;
static uint8_t s_mps0, s_ifnum[USBIP_MAX_INTERFACES], s_alt[USBIP_MAX_INTERFACES];
static uint8_t s_classes[USBIP_MAX_INTERFACES][4];
static unsigned s_claimed;
static bool s_halted[EP_SLOTS];

typedef struct { uint16_t mps; uint8_t owner, type; } endpoint_t;
static endpoint_t s_eps[EP_SLOTS];

typedef enum { EMPTY, QUEUED, RUNNING, DONE } phase_t;
typedef enum { NORMAL, SET_IFACE, SET_CONFIG, CLEAR_HALT } control_t;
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
    bool cancel;
} urb_t;
static urb_t s_urbs[SLOTS];
static uint64_t s_order;

typedef struct {
    int fd;
    struct sockaddr_storage peer, local;
    TickType_t acl_at;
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
        if (p[5] == 7) printer = true;
        if (p[3]) continue;
        if (count >= s_meta.interfaces) return false;
        for (unsigned i = 0; i < count; ++i) if (s_ifnum[i] == p[2]) return false;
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
        s_mps0 = info.bMaxPacketSize0;
        memset(s_alt, 0, sizeof(s_alt));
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
    return s->local.ss_family == AF_INET && s->peer.ss_family == AF_INET &&
           wifi_ipv4_on_link(((const struct sockaddr_in *)&s->local)->sin_addr.s_addr,
                             ((const struct sockaddr_in *)&s->peer)->sin_addr.s_addr) &&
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

static bool process_request(session_t *s, const usbip_request_t *r)
{
    if (r->command == USBIP_CMD_UNLINK) return unlink_urb(s, r);
    urb_t *free_slot = NULL;
    for (unsigned i = 0; i < SLOTS; ++i) {
        urb_t *u = &s_urbs[i];
        if (u->phase == EMPTY) free_slot = u;
        else if (u->req.seq == r->seq) return false;
    }
    int status = r->rejection ? r->rejection : free_slot ? 0 : -UIP_EBUSY;
    uint8_t *data = NULL;
    if (!status && r->length) {
        data = heap_caps_malloc(r->length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!data) status = -UIP_ENOMEM;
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
    for (unsigned i = 0; i < s_meta.interfaces; ++i) {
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
    for (unsigned i = 0; i < s_meta.interfaces; ++i) {
        if (usb_host_interface_claim(s_client, s_dev, s_ifnum[i], 0) != ESP_OK) return false;
        s_claimed |= 1u << i;
    }
    return true;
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
    return true;
}

static void end_session(void)
{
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
        if (usb_host_lib_set_root_port_power(true) != ESP_OK) ESP_LOGW(TAG, "root port restart failed");
    } else if (s_gone && drain_usb(pdMS_TO_TICKS(1000))) {
        close_device();
    }
    if (s_dev) {
        // Quarantine rather than free a buffer the USB controller still owns.
        // A physical disconnect can finish cleanup; do not re-export meanwhile.
        s_fault = true;
        ESP_LOGW(TAG, "USB cleanup incomplete; reconnect USB if it does not recover");
    }
    atomic_store(&s_gate, FREE);
}

static void serve(session_t *s)
{
    uint8_t h[USBIP_DEVICE_SIZE];
    if (!peer_allowed(s) || !read_exact(s, h, 8, false, false)) return;
    unsigned op = usbip_operation(h);
    if (op == USBIP_REQ_LIST) {
        bool ready = atomic_load(&s_attached) && atomic_load(&s_gate) == FREE && peer_allowed(s);
        usbip_operation_reply(h, op, 0);
        usbip_put32(h + 8, ready ? 1 : 0);
        if (send_all(s, h, 12) && ready) {
            usbip_device_encode(h, &s_meta);
            if (send_all(s, h, USBIP_DEVICE_SIZE)) send_all(s, s_classes, s_meta.interfaces * 4u);
        }
        return;
    }
    if (op != USBIP_REQ_IMPORT || !read_exact(s, h, USBIP_BUSID_SIZE, false, false)) return;
    int expected = FREE;
    bool owned = usbip_busid_matches(h) && atomic_load(&s_attached) && peer_allowed(s) &&
                 atomic_compare_exchange_strong(&s_gate, &expected, RESERVED);
    expected = RESERVED;
    bool ready = owned && claim_all() && peer_allowed(s) &&
                 atomic_compare_exchange_strong(&s_gate, &expected, EXPORTED);
    usbip_operation_reply(h, op, ready ? 0 : 1);
    if (send_all(s, h, 8) && ready) {
        usbip_device_encode(h, &s_meta);
        if (send_all(s, h, USBIP_DEVICE_SIZE)) {
            ESP_LOGI(TAG, "USB/IP client attached");
            s->acl_at = xTaskGetTickCount();
            while (read_exact(s, h, USBIP_HEADER, true, true)) {
                usbip_request_t r;
                if (!usbip_request_decode(h, (1u << 16) | s_meta.devnum, &r) || !process_request(s, &r)) break;
            }
            ESP_LOGI(TAG, "USB/IP client detached");
        }
    }
    // Close TCP before waiting for USB cleanup, so the client reacts promptly.
    shutdown(s->fd, SHUT_RDWR);
    if (owned) {
        // Before export, no client URBs have reached USB. A failed claim,
        // changed ACL or cancellation only needs to release our interfaces.
        // Keep the gate held throughout rollback. If the release itself
        // fails, quarantine through the existing root-port teardown.
        if (ready || !release_claims()) end_session();
        else atomic_store(&s_gate, FREE);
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
            if (close_device() && usb_host_device_addr_list_fill(sizeof(addresses), addresses, &count) == ESP_OK)
                for (int i = 0; i < count && !s_dev; ++i) open_device(addresses[i]);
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
        const struct timeval timeout = {.tv_sec = 1};
        int one = 1;
        setsockopt(s.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        setsockopt(s.fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        int idle = 30, retry = 5, probes = 3;
        setsockopt(s.fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
        setsockopt(s.fd, IPPROTO_TCP, TCP_KEEPINTVL, &retry, sizeof(retry));
        setsockopt(s.fd, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes));
        if (setsockopt(s.fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0 &&
            getsockname(s.fd, (struct sockaddr *)&s.local, &local_len) == 0) serve(&s);
        close(s.fd);
    }
}

static void lib_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

esp_err_t usbip_start(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return ESP_FAIL;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    const struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(USBIP_PORT),
                                     .sin_addr.s_addr = htonl(INADDR_ANY)};
    esp_err_t err = ESP_FAIL;
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 1) != 0) goto failed;
    const usb_host_config_t cfg = {.intr_flags = ESP_INTR_FLAG_LEVEL1};
    err = usb_host_install(&cfg);
    if (err != ESP_OK) goto failed;
    const usb_host_client_config_t client = {.max_num_event_msg = 5, .async = {.client_event_callback = event_cb}};
    err = usb_host_client_register(&client, &s_client);
    if (err != ESP_OK) {
        usb_host_uninstall();
        goto failed;
    }
    if (xTaskCreate(lib_task, "usbip_lib", 4096, NULL, 6, NULL) != pdPASS) {
        usb_host_client_deregister(s_client);
        usb_host_uninstall();
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    if (xTaskCreate(client_task, "usbip", 6144, (void *)(intptr_t)fd, 5, NULL) != pdPASS) {
        usb_host_client_deregister(s_client);
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    ESP_LOGI(TAG, "experimental USB/IP on TCP %d (requires allowlist)", USBIP_PORT);
    return ESP_OK;
failed:
    close(fd);
    return err;
}

#endif

bool usbip_attached(void) { return atomic_load(&s_attached); }
bool usbip_active(void)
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
