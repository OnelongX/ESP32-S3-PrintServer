#include "fake_brother_scanner.h"

#include <stdio.h>
#include <string.h>

enum { CLOSED, OPEN, QUERY, READY, SCAN, ENDED };

static int reject(fake_brother_t *d)
{
    ++d->errors;
    return PIXMA_EPROTO;
}

static int session(void *ctx, uint8_t request, uint8_t reply[5])
{
    fake_brother_t *d = ctx;
    if (request == 1 && d->state == CLOSED) {
        d->state = OPEN;
        d->row = d->plane = 0;
        d->pos = d->len = 0;
        memcpy(reply, "\x05\x10\x01\x02\x00", 5);
        if (d->busy)
            reply[4] = 0x80;
        return 5;
    }
    if (request == 2 && d->state != CLOSED) {
        ++d->closes;
        d->state = CLOSED;
        memset(reply, 0, 5);
        return 5;
    }
    return reject(d);
}

static int write_cmd(void *ctx, const uint8_t *data, size_t len, int timeout_ms)
{
    (void)timeout_ms;
    fake_brother_t *d = ctx;
    if (len == 2 && data[0] == 27 && data[1] == 'R' && d->state != CLOSED) {
        ++d->cancels;
        d->state = READY;
        return 2;
    }
    if (len < 4 || len >= 160 || data[0] != 27 || data[len - 1] != 0x80)
        return reject(d);
    char cmd[160];
    memcpy(cmd, data, len);
    cmd[len] = 0;
    int dx, dy;
    if (d->state == OPEN && sscanf(cmd, "\x1bI\nR=%d,%d", &dx, &dy) == 2 && dx == dy && dx > 0 &&
        strstr(cmd, "M=CGRAY\n")) {
        d->dpi = d->native_dpi ? d->native_dpi : dx;
        int w = d->bed_w ? d->bed_w : 17 * d->dpi / 2;
        int h = d->bed_h ? d->bed_h : 1169 * d->dpi / 100;
        d->pending[0] = d->pending[1] = d->pending[2] = 0;
        size_t prefix = d->short_prefix ? 2 : 3;
        int n = snprintf((char *)d->pending + prefix, sizeof(d->pending) - prefix, "%d,%d,2,210,%d,%d,%d,",
                         d->dpi, d->dpi, w, d->bed_mm ? d->bed_mm : 297, h);
        d->pos = 0;
        d->len = (size_t)n + prefix + 1;  // includes the final NUL
        d->state = QUERY;
        return (int)len;
    }
    char *area = strstr(cmd, "\nA=");
    if (d->state == READY && sscanf(cmd, "\x1bX\nR=%d,%d", &dx, &dy) == 2 && dx == d->dpi && dy == d->dpi &&
        area && sscanf(area, "\nA=%d,%d,%d,%d", &d->left, &d->top, &d->right, &d->bottom) == 4 &&
        d->right > d->left && d->right <= 5200 && d->bottom > d->top && d->bottom <= 7300 &&
        strstr(cmd, "M=CGRAY\nC=NONE\n") && strstr(cmd, "S=NORMAL_SCAN\n")) {
        d->state = SCAN;
        return (int)len;
    }
    return reject(d);
}

static void record(fake_brother_t *d)
{
    d->pos = 0;
    d->len = 0;
    if (d->malformed) {
        memcpy(d->pending, "\x12\xff\xff", 3);
        d->len = 3;
        d->state = ENDED;
        return;
    }
    if (d->row == d->bottom - d->top || (d->short_page && d->row == 1) || (d->tail_row && d->row == d->tail_row && d->plane == d->tail_plane)) {
        d->pending[0] = 0x80;
        d->len = !d->no_end;
        if (d->wrapped && !d->no_end) {
            static const uint8_t end[] = {0x82,7,0,1,0,0x84,0,0,0,0,0x80};
            d->len = d->trailer ? d->trailer_size : sizeof(end);
            if (d->len > sizeof(d->pending)) d->len = 0;
            memcpy(d->pending, d->trailer ? d->trailer : end, d->len);
        }
        d->state = ENDED;
        return;
    }
    int art_row = d->broad_bands ? d->row / 16 : d->row;
    if (art_row % 5 == 0) {
        d->pending[0] = 0; // white row marker
        d->len = 1;
        ++d->row;
        return;
    }
    // The three planar records represent gray except for every fourth row.
    d->pending[0] = (uint8_t)(6 + 4 * d->plane);
    uint8_t value = d->plane == 1 ? (uint8_t)(80 + art_row % 150)
                  : d->plane == 0 && art_row % 4 == 0 ? 160 : 128;
    size_t n = 3;
    if (d->wrapped) {
        int width = d->right - d->left;
        d->pending[0] = (uint8_t)(0x44 + 4*d->plane);
        d->pending[1] = 7; d->pending[2] = 0;
        // Opaque metadata, including marker-like bytes to catch accidental parsing.
        memcpy(d->pending+3, "\x80\x00\x44\xff\x07\x48\x81", 7);
        d->pending[10] = (uint8_t)width;
        d->pending[11] = (uint8_t)(width >> 8);
        memset(d->pending+12, value, (size_t)width);
        n = 12 + (size_t)width;
        if (d->stall_payload && d->plane==1 && width>5) {
            d->len=17; d->state=ENDED; return; // only five sample bytes of second plane
        }
    } else {
        for (int remaining = d->right - d->left; remaining;) {
            int run = remaining < 128 ? remaining : 128;
            d->pending[n++] = (uint8_t)(run == 1 ? 0 : 257 - run);
            d->pending[n++] = value;
            remaining -= run;
        }
        d->pending[1] = (uint8_t)(n - 3);
        d->pending[2] = (uint8_t)((n - 3) >> 8);
    }
    d->len = n;
    if (++d->plane == 3) {
        ++d->row;
        d->plane = 0;
    }
}

static int read_data(void *ctx, uint8_t *buf, size_t len, int timeout_ms)
{
    (void)timeout_ms;
    fake_brother_t *d = ctx;
    if (d->pos == d->len && d->state == SCAN && !d->no_data)
        record(d);
    size_t n = d->len - d->pos;
    if (!n)
        return ((d->no_data && d->state == SCAN) || (d->pending_end && d->state == ENDED)) ? PIXMA_ETIMEDOUT : 0;
    if (len > n)
        len = n;
    if (d->fragment > 0 && len > (size_t)d->fragment)
        len = (size_t)d->fragment;
    memcpy(buf, d->pending + d->pos, len);
    d->pos += len;
    if (d->state == QUERY && d->pos == d->len)
        d->state = READY;
    return (int)len;
}

static void sleep_ms(void *ctx, int ms)
{
    (void)ctx;
    (void)ms;
}

brother_scan_io_t fake_brother_io(fake_brother_t *device)
{
    return (brother_scan_io_t){
        .bulk = {.write = write_cmd, .read = read_data, .sleep_ms = sleep_ms, .ctx = device},
        .session = session,
    };
}
