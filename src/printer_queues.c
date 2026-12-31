#include "printer_queues.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "driver_pack.h"
#include "events.h"
#include "management.h"
#include "nvs.h"
#include "web_ota.h"
#include "wifi_setup_form.h"

#define QUEUES_KEY "prt_queues_v1"
#define QUEUES_VERSION 1u
#define QUEUES_NS "net_setup"

// IDs are never reused. Changing address, port or driver creates a new ID,
// so an old tab or an IPP Create-Job cannot print to a different machine.
typedef struct {
    uint32_t id;
    char name[64];
    printer_target_config_t target;
} queue_entry_t;

typedef struct {
    uint32_t version, next_id;
    queue_entry_t entry[PRINTER_QUEUE_MAX_NETWORK];
} queue_table_t;

static queue_table_t s_table = {.version = QUEUES_VERSION, .next_id = PRINTER_QUEUE_USB + 1};
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static const char *s_bridge_uuid;
static const printer_driver_t *(*s_usb_driver)(void);
static bool (*s_authorize)(void *, const char *);
static bool s_allow_loopback;

static unsigned paper_flags(const printer_driver_t *drv)
{
    unsigned flags = 0;
    for (int i = 0; drv && i < drv->npapers; ++i) {
        if (!strcmp(drv->papers[i].pwg, "iso_a4_210x297mm")) flags |= 1;
        if (!strcmp(drv->papers[i].pwg, "na_letter_8.5x11in")) flags |= 2;
        if (!strcmp(drv->papers[i].pwg, "iso_a3_297x420mm")) flags |= 16;
        if (!strcmp(drv->papers[i].pwg, "om_label-100x150_100x150mm")) flags |= 32;
    }
    return flags;
}

static bool workbench_driver(const printer_driver_t *drv)
{
    return paper_flags(drv) && (printer_driver_has_dpi(drv, 300) || printer_driver_has_dpi(drv, 600));
}

// IPP-over-USB personas speak HTTP/IPP framing, which a raw 9100 socket cannot carry.
static bool ipp_usb_persona(const printer_driver_t *drv)
{
    if (drv->usb_ipp)
        return true;
    const size_t n = strlen(drv->id);
    return (n >= 4 && !strcmp(drv->id + n - 4, "-urf")) || strstr(drv->id, "ippusb") != NULL;
}

static bool raw_driver(const printer_driver_t *drv)
{
    return drv && workbench_driver(drv) && strcmp(drv->id, "generic-ipp-pwg") &&
           strncmp(drv->id, "canon-capt", 10) && !ipp_usb_persona(drv);
}

static bool valid_entry(const queue_entry_t *e)
{
    const printer_target_config_t *t = &e->target;
    return memchr(e->name, 0, sizeof(e->name)) && *e->name && wifi_setup_name_valid(e->name) &&
           memchr(t->host, 0, sizeof(t->host)) && memchr(t->driver_id, 0, sizeof(t->driver_id)) &&
           t->version == PRINTER_TARGET_VERSION && t->mode == PRINTER_TARGET_NET && t->port != 631 &&
           printer_target_validate(t, s_allow_loopback, NULL, 0) && raw_driver(printer_driver_find(t->driver_id));
}

static bool same_target(const printer_target_config_t *a, const printer_target_config_t *b)
{
    return a->port == b->port && !strcasecmp(a->host, b->host);
}

static bool valid_table(const queue_table_t *table)
{
    if (table->version != QUEUES_VERSION || table->next_id <= PRINTER_QUEUE_USB) return false;
    for (unsigned i = 0; i < PRINTER_QUEUE_MAX_NETWORK; ++i) {
        const queue_entry_t *e = &table->entry[i];
        if (!e->id) continue;
        if (e->id <= PRINTER_QUEUE_USB || e->id >= table->next_id || !valid_entry(e)) return false;
        for (unsigned j = 0; j < i; ++j) {
            const queue_entry_t *prev = &table->entry[j];
            if (prev->id && (prev->id == e->id || same_target(&prev->target, &e->target))) return false;
        }
    }
    return true;
}

void printer_queues_init(const char *bridge_uuid, const printer_driver_t *(*usb_driver)(void),
                         bool (*authorize)(void *, const char *), bool allow_loopback)
{
    s_bridge_uuid = bridge_uuid;
    s_usb_driver = usb_driver;
    s_authorize = authorize;
    s_allow_loopback = allow_loopback;
    nvs_handle_t h;
    if (nvs_open(QUEUES_NS, NVS_READONLY, &h) != ESP_OK) return;
    queue_table_t stored;
    size_t len = sizeof(stored);
    if (nvs_get_blob(h, QUEUES_KEY, &stored, &len) == ESP_OK && len == sizeof(stored) && valid_table(&stored))
        s_table = stored;
    nvs_close(h);
}

static bool find_entry(uint32_t id, queue_entry_t *out)
{
    if (id <= PRINTER_QUEUE_USB) return false;
    bool found = false;
    pthread_mutex_lock(&s_lock);
    for (unsigned i = 0; i < PRINTER_QUEUE_MAX_NETWORK; ++i) {
        if (s_table.entry[i].id == id) {
            *out = s_table.entry[i];
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&s_lock);
    return found;
}

static void net_status(void *ctx, airprint_status_t *st)
{
    (void)ctx;
    // Configured, not a live reachability check. Connecting is done per job.
    st->connected = true;
    st->busy = web_ota_busy() || management_restarting() || net_printer_job_active();
}

static int net_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    return net_printer_write(data, len);
}

static int net_sync(void *ctx, const char *what)
{
    (void)ctx;
    (void)what;
    return net_printer_flush();
}

static void net_close(void *ctx, bool ok)
{
    (void)ctx;
    net_printer_job_end(!ok);
}

static void net_cancel(void *ctx)
{
    (void)ctx;
    net_printer_cancel();
}

bool printer_queues_get(uint32_t id, airprint_queue_t *out)
{
    if (!s_bridge_uuid) return false;
    const printer_driver_t *drv;
    memset(out, 0, sizeof(*out));
    if (id == PRINTER_QUEUE_USB) {
        drv = s_usb_driver ? s_usb_driver() : NULL;
        if (!workbench_driver(drv)) return false;
        snprintf(out->name, sizeof(out->name), "%s (USB)", drv->make_model);
    } else {
        queue_entry_t entry;
        if (!find_entry(id, &entry)) return false;
        drv = printer_driver_find(entry.target.driver_id);
        snprintf(out->name, sizeof(out->name), "%s", entry.name);
        out->cfg.get_status = net_status;
        out->cfg.job_write = net_write;
        out->cfg.job_sync = net_sync;
        out->cfg.job_close = net_close;
        out->cfg.job_cancel = net_cancel;
    }
    // Keep all 48 bridge identity bits and append the independent queue ID.
    snprintf(out->uuid, sizeof(out->uuid), "%08lx-0b6f-4c3e-9d2a-%.12s", (unsigned long)id, s_bridge_uuid + 24);
    snprintf(out->device_id, sizeof(out->device_id), "MFG:%s;MDL:%s;CMD:URF,PWG;CLS:PRINTER;", drv->usb_mfg, drv->usb_mdl);
    out->cfg.name = out->name;
    out->cfg.uuid = out->uuid;
    out->cfg.device_id = out->device_id;
    out->cfg.driver = drv;
    out->cfg.make_model = drv->make_model;
    return true;
}

int printer_queues_open_wait(uint32_t id, const printer_driver_t *driver,
                             airprint_stop_fn stop, void *stop_ctx)
{
    queue_entry_t entry;
    if (web_ota_busy() || management_restarting() || !find_entry(id, &entry) ||
        printer_driver_find(entry.target.driver_id) != driver) return -1;
    return net_printer_job_begin_wait(&entry.target, stop, stop_ctx);
}

int printer_queues_open(uint32_t id, const printer_driver_t *driver)
{
    return printer_queues_open_wait(id, driver, NULL, NULL);
}

static void json_result(airprint_http_t *h, const char *status, const char *error)
{
    char buf[96];
    if (error) snprintf(buf, sizeof(buf), "{\"error\":\"%s\"}", error);
    else snprintf(buf, sizeof(buf), "{\"ok\":true}");
    airprint_http_send_ex(h, status, "application/json", "Cache-Control: no-store\r\n", buf, strlen(buf));
}

void printer_queues_list(airprint_http_t *h, const char *token)
{
    if (!s_bridge_uuid) {
        json_result(h, "404 Not Found", "unavailable");
        return;
    }
    queue_table_t table;
    pthread_mutex_lock(&s_lock);
    table = s_table;
    pthread_mutex_unlock(&s_lock);
    const size_t cap = 4096 + 2 * OPD_MAX_DRIVERS * 40;
    char *buf = malloc(cap);
    if (!buf) {
        json_result(h, "503 Service Unavailable", "unavailable");
        return;
    }
    const printer_driver_t *usb = s_usb_driver ? s_usb_driver() : NULL;
    bool usb_ready = workbench_driver(usb);
    const printer_driver_t *primary = printer_target_is_net() ? printer_target_driver() : usb;
    size_t p = snprintf(buf, cap, "{\"token\":\"%s\",\"maxNetwork\":%u,\"defaultDpi\":%d,"
                        "\"dpi300\":%s,\"dpi600\":%s,\"queues\":[", token, PRINTER_QUEUE_MAX_NETWORK,
                        printer_preferred_dpi(), !primary || printer_driver_has_dpi(primary, 300) ? "true" : "false",
                        !primary || printer_driver_has_dpi(primary, 600) ? "true" : "false");
    bool comma = false;
    for (int i = -1; i < PRINTER_QUEUE_MAX_NETWORK; ++i) {
        const queue_entry_t *e = i < 0 ? NULL : &table.entry[i];
        if (e ? !e->id : !usb_ready) continue;
        const printer_driver_t *drv = e ? printer_driver_find(e->target.driver_id) : usb;
        if (!drv) drv = printer_driver_find(PRINTER_TARGET_DEFAULT_DRIVER);
        if (!drv) continue;
        p += snprintf(buf + p, cap - p, "%s{\"id\":%lu,\"mode\":\"%s\",\"name\":", comma ? "," : "",
                      (unsigned long)(e ? e->id : PRINTER_QUEUE_USB), e ? "net" : "usb");
        comma = true;
        p = events_json_str(buf, p, cap, e ? e->name : drv->make_model);
        p += snprintf(buf + p, cap - p, ",\"host\":\"%s\",\"port\":%u,\"driver\":\"%s\",\"color\":%s,\"papers\":%u,\"dpi300\":%s,\"dpi600\":%s}",
                      e ? e->target.host : "", e ? e->target.port : 0, drv->id, drv->color ? "true" : "false", paper_flags(drv),
                      printer_driver_has_dpi(drv, 300) ? "true" : "false", printer_driver_has_dpi(drv, 600) ? "true" : "false");
    }
    p += snprintf(buf + p, cap - p, "],\"drivers\":[");
    comma = false;
    for (unsigned i = 0; printer_drivers[i]; ++i) {
        const printer_driver_t *drv = printer_drivers[i];
        if (!raw_driver(drv)) continue;
        // IDs are bounded build-time constants. Stop rather than return invalid JSON.
        int n = snprintf(buf + p, cap - p, "%s\"%s\"", comma ? "," : "", drv->id);
        if (n < 0 || (size_t)n >= cap - p - 3) {
            free(buf);
            json_result(h, "500 Internal Server Error", "encode_error");
            return;
        }
        comma = true;
        p += (size_t)n;
    }
    const printer_driver_t *dyn[2 * OPD_MAX_DRIVERS];
    size_t ndyn = opd_list_active_drivers(dyn, 2 * OPD_MAX_DRIVERS);
    for (size_t i = 0; i < ndyn; ++i) {
        const printer_driver_t *drv = dyn[i];
        if (!raw_driver(drv)) continue;
        int n = snprintf(buf + p, cap - p, "%s\"%s\"", comma ? "," : "", drv->id);
        if (n < 0 || (size_t)n >= cap - p - 3) {
            free(buf);
            json_result(h, "500 Internal Server Error", "encode_error");
            return;
        }
        comma = true;
        p += (size_t)n;
    }
    memcpy(buf + p, "]}", 3);
    airprint_http_send_ex(h, "200 OK", "application/json", "Cache-Control: no-store\r\n", buf, p + 2);
    free(buf);
}

static bool decimal(const char *s, uint32_t max, uint32_t *out)
{
    uint32_t n = 0;
    if (!*s) return false;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || n > (max - (*s - '0')) / 10) return false;
        n = n * 10 + (*s - '0');
    }
    *out = n;
    return true;
}

static esp_err_t persist(const queue_table_t *table)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(QUEUES_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, QUEUES_KEY, table, sizeof(*table));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

const char *printer_queues_update(airprint_http_t *h, const char *body, size_t len, const char *token)
{
    if (!s_bridge_uuid || web_ota_busy() || management_restarting()) {
        json_result(h, s_bridge_uuid ? "409 Conflict" : "404 Not Found", s_bridge_uuid ? "busy" : "unavailable");
        return NULL;
    }
    if (s_authorize && !s_authorize(NULL, airprint_http_auth_token(h))) {
        json_result(h, "401 Unauthorized", "unauthorized");
        return NULL;
    }
    queue_entry_t entry = {0};
    printer_target_defaults(&entry.target);
    entry.target.mode = PRINTER_TARGET_NET;
    char id_text[11], port_text[6], action[8];
    const wifi_setup_field_t fields[] = {
        {"action", action, sizeof(action)}, {"id", id_text, sizeof(id_text)},
        {"name", entry.name, sizeof(entry.name)}, {"host", entry.target.host, sizeof(entry.target.host)},
        {"port", port_text, sizeof(port_text)}, {"driver", entry.target.driver_id, sizeof(entry.target.driver_id)},
    };
    uint32_t id, port;
    if (!wifi_setup_parse_fields(body, len, PRINTER_QUEUE_FORM_MAX, token, fields, sizeof(fields) / sizeof(*fields)) ||
        !decimal(id_text, UINT32_MAX, &id) || id == PRINTER_QUEUE_USB) return "invalid_queue";
    bool remove = !strcmp(action, "delete");
    if (remove) {
        if (!id || *entry.name || *entry.target.host || *port_text || *entry.target.driver_id) return "invalid_queue";
    } else {
        if (strcmp(action, "save") || !decimal(port_text, UINT16_MAX, &port)) return "invalid_queue";
        entry.target.port = (uint16_t)port;
        if (!valid_entry(&entry)) return "invalid_queue";
    }
    // Keep an active RAW backend and its cancellation path intact, including
    // during connect. OTA also uses this maintenance gate.
    if (!net_printer_maintenance_begin()) {
        json_result(h, "409 Conflict", "busy");
        return NULL;
    }
    pthread_mutex_lock(&s_lock);
    queue_table_t next = s_table;
    int index = -1;
    const char *error = NULL;
    for (int i = 0; i < PRINTER_QUEUE_MAX_NETWORK; ++i) {
        const queue_entry_t *current = &next.entry[i];
        if (current->id == id && index == -1) index = i;
        if (!remove && current->id && current->id != id && same_target(&current->target, &entry.target)) error = "duplicate_target";
    }
    if (index < 0) error = id ? "unknown_queue" : "queue_limit";
    if (!error) {
        const queue_entry_t *old = &next.entry[index];
        if (!remove) {
            if (id && same_target(&old->target, &entry.target) && !strcmp(old->target.driver_id, entry.target.driver_id))
                entry.id = id;
            else if (next.next_id == UINT32_MAX)
                error = "queue_limit";
            else entry.id = next.next_id++;
        }
        if (!error) {
            next.entry[index] = remove ? (queue_entry_t){0} : entry;
            if (persist(&next) == ESP_OK) s_table = next;
            else error = "save_failed";
        }
    }
    pthread_mutex_unlock(&s_lock);
    net_printer_maintenance_end();
    if (error) json_result(h, !strcmp(error, "save_failed") ? "500 Internal Server Error" : "409 Conflict", error);
    else json_result(h, "200 OK", NULL);
    return NULL;
}
