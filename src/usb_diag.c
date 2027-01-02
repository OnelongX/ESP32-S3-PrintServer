#include "usb_diag.h"
#include "capt_diag.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAP 32
static const char *const kinds[UD_COUNT] = {
    "host", "attach", "ids", "open_failed", "no_print", "setup_failed", "print_if",
    "scan_if", "no_scan", "scan_claim_failed", "driver", "detach", "transfer", "timeout",
    "reconnect", "scan_failed", "ignored", "brother_reject", "brother_wait", "raw_result", "scan_driver"
};
typedef struct { unsigned sec; usb_diag_kind_t kind; int a, b; const char *label; int row, header, declared;
    struct { uint16_t missing, planes, zlp, polls, bed_max, bed_mm; } tail;
} entry_t;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    entry_t ring[CAP];
    unsigned write, count, overwritten;
    // Only a claimed, driver-evaluated printer is current. An unsupported
    // device may already have been closed; it belongs in history, not here.
    bool claimed;
    unsigned vid, pid;
    char driver[32];
} logbuf;

static void store(entry_t e)
{
    if ((unsigned)e.kind >= UD_COUNT) return;
    portENTER_CRITICAL(&lock);
    e.sec = (unsigned)(esp_timer_get_time()/1000000);
    logbuf.ring[logbuf.write] = e;
    logbuf.write = (logbuf.write + 1) % CAP;
    if (logbuf.count < CAP) logbuf.count++; else logbuf.overwritten++;
    if (e.kind == UD_DRIVER) {
        logbuf.claimed = true; logbuf.vid = e.a; logbuf.pid = e.b;
        snprintf(logbuf.driver, sizeof(logbuf.driver), "%s", e.label ? e.label : "");
    } else if (e.kind == UD_DETACH) {
        logbuf.claimed = false; logbuf.vid = logbuf.pid = 0; logbuf.driver[0] = 0;
    }
    portEXIT_CRITICAL(&lock);
}
static void record(usb_diag_kind_t k, int a, int b, const char *label)
{
    store((entry_t){.kind=k, .a=a, .b=b, .label=label});
}
void usb_diag_brother_wait(const brother_wait_t *d)
{
    static const char *const fields[BR_FIELD_COUNT]={
        "header","length","wrapper","inner_length","payload","trailer_length","trailer_status","trailer_marker"
    };
    if ((unsigned)d->field >= BR_FIELD_COUNT) return;
    entry_t e = {.kind=UD_BROTHER_WAIT,.label=fields[d->field],.a=d->row,.b=d->goal,
        .tail={.missing=d->missing,.planes=d->planes,.zlp=d->zlp,.polls=d->polls,
               .bed_max=d->bed_max,.bed_mm=d->bed_mm}};
    store(e);
}
void usb_diag_brother_rejected(const brother_rejection_t *d)
{
    static const char *const names[BR_REJECT_COUNT] = {
        [BR_USB_SIZE]="usb_size", [BR_RECORD_LIMIT]="record_limit", [BR_WHITE_PLANES]="white_planes",
        [BR_PACKET_SIZE]="packet_size", [BR_KIND]="record_kind", [BR_MIXED]="mixed", [BR_PACKBITS]="packbits",
        [BR_ROW_CAP]="row_cap", [BR_RGB_SIZE]="rgb_size", [BR_WIDTH]="width", [BR_DUP_PLANE]="dup_plane",
        [BR_PLANE_WIDTH]="plane_width", [BR_END_PLANES]="end_planes", [BR_SHORT_PAGE]="short_page",
        [BR_WRAPPER_SIZE]="wrapper_size", [BR_TRAILER_SIZE]="trailer_size",
        [BR_TRAILER_STATUS]="trailer_status", [BR_TRAILER_END]="trailer_marker"
    };
    if ((unsigned)d->reason >= BR_REJECT_COUNT) return;
    store((entry_t){.kind=UD_BROTHER_REJECT, .label=names[d->reason], .a=d->actual, .b=d->expected,
                    .row=d->row, .header=d->header, .declared=d->declared});
}
// Use the transfer schema accepted by existing control servers.
void usb_diag_fw_delivery(bool fallback, bool descriptor, unsigned bytes, int result) {
    record(UD_TRANSFER, bytes, result, descriptor ? "hp_fw_usb_desc" : fallback ? "hp_fw_cached_id" : "hp_fw_fresh_id");
}
void usb_diag_fw_probe(unsigned attempt, int error) {
    record(UD_TRANSFER, attempt, error, "hp_fw_probe");
}
void usb_diag_fw_id(int actual, int declared) {
    record(UD_TRANSFER, actual, declared, "hp_fw_id_lengths");
}
void usb_diag_event(usb_diag_kind_t k, int a, int b) { record(k, a, b, NULL); }
void usb_diag_raw_result(int result, int bytes, bool hp, bool replied)
{
    record(UD_RAW_RESULT, result, bytes, hp ? (replied ? "hp_reply" : "hp_bidi") : "raw");
}
void usb_diag_control_failed(unsigned bmRequestType, unsigned bRequest, int status)
{
    const char *label = "ctrl_other";
    if (bRequest == 1u && bmRequestType == 0xA1u)
        label = "ctrl_port_status";
    else if (bRequest == 2u && bmRequestType == 0x21u)
        label = "ctrl_soft_reset";
    else if (bRequest == 0u && bmRequestType == 0xA1u)
        label = "ctrl_device_id";
    else if (bRequest == 11u && bmRequestType == 0x01u)
        label = "ctrl_set_interface";
    record(UD_TRANSFER, (int)(((bmRequestType & 0xFFu) << 8) | (bRequest & 0xFFu)), status, label);
}
void usb_diag_capt_event(int stage, int a, int b)
{
    static const char *const labels[CAPT_DIAG_COUNT] = {
        "capt_send", "capt_read", "capt_timeout", "capt_opcode", "capt_len",
        "capt_short", "capt_jobid", "capt_reject", "capt_wait_ready", "capt_wait_buffer",
        "capt_wait_received", "capt_wait_out", "capt_wait_complete", "capt_no_paper",
        "capt_state",
    };
    if ((unsigned)stage >= CAPT_DIAG_COUNT)
        return;
    record(UD_TRANSFER, a, b, labels[stage]);
}
void usb_diag_driver(uint16_t vid, uint16_t pid, const printer_driver_t *driver)
{
    const char *ring_label = NULL;
    for (int i = 0; printer_drivers[i]; i++)
        if (printer_drivers[i] == driver) ring_label = printer_drivers[i]->id; // built-in static identifier
    if (driver && !ring_label)
        ring_label = "opd1"; // static label for dynamic OPD1 driver pack entries
    entry_t e = {.kind = UD_DRIVER, .a = vid, .b = pid, .label = ring_label};
    portENTER_CRITICAL(&lock);
    e.sec = (unsigned)(esp_timer_get_time()/1000000);
    logbuf.ring[logbuf.write] = e;
    logbuf.write = (logbuf.write + 1) % CAP;
    if (logbuf.count < CAP) logbuf.count++; else logbuf.overwritten++;
    logbuf.claimed = true;
    logbuf.vid = vid;
    logbuf.pid = pid;
    snprintf(logbuf.driver, sizeof(logbuf.driver), "%s", (driver && driver->id) ? driver->id : "");
    portEXIT_CRITICAL(&lock);
}
void usb_diag_scan_failed(const char *phase, int error, unsigned ep)
{
    static const char *const phases[] = {"acquire", "StartJob", "ModeShift", "interrupt", "session", "gamma",
        "parameters", "start_scan", "calibration", "read_image", "close_session", "EndJob", "brother_open", "brother_geometry",
        "brother_start", "brother_read", "brother_close"};
    const char *safe = "unknown";
    for (size_t i=0; phase && i<sizeof(phases)/sizeof(phases[0]); i++)
        if (!strcmp(phase, phases[i])) {safe = phases[i]; break;}
    record(UD_SCAN_FAILED, error, ep, safe);
}

char *usb_diag_json(void)
{
    // Snapshot under lock. Format and send with no lock held; one bounded
    // response per reader, never call USB from an HTTP request.
    entry_t entries[CAP]; unsigned n, overwritten, vid, pid; bool claimed; char driver[32];
    portENTER_CRITICAL(&lock);
    n=logbuf.count; overwritten=logbuf.overwritten; vid=logbuf.vid; pid=logbuf.pid;
    claimed=logbuf.claimed; memcpy(driver, logbuf.driver, sizeof(driver));
    for(unsigned i=0;i<n;i++) entries[i]=logbuf.ring[(logbuf.write+CAP-1-i)%CAP];
    portEXIT_CRITICAL(&lock);
    size_t cap=256+n*256, used=0;
    char *buf=malloc(cap);
    if (!buf) goto unavailable;
#define ADD(...) do { int z=snprintf(buf+used,cap-used,__VA_ARGS__); if(z<0 || (size_t)z>=cap-used) goto unavailable; used+=(size_t)z; } while(0)
    ADD("{\"capacity\":%d,\"overwritten\":%u,\"claimed\":%s,\"vid\":%u,\"pid\":%u,\"driver\":\"%s\",\"events\":[",
        CAP,overwritten,claimed?"true":"false",vid,pid,driver);
    for(unsigned i=0;i<n;i++) {
        const entry_t *e=&entries[i];
        ADD("%s{\"s\":%u,\"kind\":\"%s\",\"a\":%d,\"b\":%d,\"label\":\"%s\"", i?",":"",e->sec,kinds[e->kind],e->a,e->b,e->label?e->label:"");
        if (e->kind == UD_BROTHER_REJECT)
            ADD(",\"row\":%d,\"header\":%d,\"declared\":%d", e->row, e->header, e->declared);
        if (e->kind == UD_BROTHER_WAIT)
            ADD(",\"missing\":%u,\"planes\":%u,\"zlp\":%u,\"polls\":%u,\"bed_max\":%u,\"bed_mm\":%u",
                e->tail.missing,e->tail.planes,e->tail.zlp,e->tail.polls,e->tail.bed_max,e->tail.bed_mm);
        ADD("}");
    }
    ADD("]}");
#undef ADD
    return buf;
unavailable:
    free(buf); return NULL;
}

bool usb_diag_http(airprint_http_t *h, const char *method, const char *path)
{
    if (strcmp(path, "/api/usb-diagnostics")) return false;
    if (strcmp(method, "GET")) {
        airprint_http_send_ex(h,"405 Method Not Allowed","text/plain","Allow: GET\r\n", "",0);
        return true;
    }
    char *buf = usb_diag_json();
    if (buf) {
        airprint_http_send_ex(h,"200 OK","application/json","Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n",buf,strlen(buf));
        free(buf);
    } else airprint_http_send(h,"503 Service Unavailable","text/plain","",0);
    return true;
}
