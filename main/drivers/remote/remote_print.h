// Adapted from OnePrint src/remote_print.h
// Fixed A4 raster on a private, authenticated job channel. The transport owns
// the bounded buffer. Only the local printer driver may emit printer commands.
#pragma once
#include "printer_driver.h"
#include <string.h>
#define RP_WIDTH 2480
#define RP_HEIGHT 3508
#define RP_PAGE ((size_t)(RP_WIDTH / 8) * RP_HEIGHT)
#define RP_MAX_PAGES 3

static inline bool rp_valid_size(size_t n) {
    return n && n <= RP_PAGE * RP_MAX_PAGES && n % RP_PAGE == 0;
}
static inline bool rp_supported(const printer_driver_t *driver) {
    return driver && (!strcmp(driver->id,"brother-mfc7470d"));
}
static inline int rp_render(const printer_driver_t *d, const printer_io_t *io, const uint8_t *bits, size_t n,
                     uint8_t *row, bool (*stop)(void *)) {
    if (!rp_supported(d) || !io || !stop || !bits || !row || !rp_valid_size(n) || stop(io->ctx)) return -1;
    void *job=d->job_begin(d,io,300,0);
    if (!job) return -1;
    int rc=0;
    for (size_t page=0; !rc && page<n/RP_PAGE; ++page) {
        rc=d->page_begin(job,RP_WIDTH,RP_HEIGHT,1);
        for (int y=0; !rc && y<RP_HEIGHT; ++y) {
            if (stop(io->ctx)) { rc=-1; break; }
            for (int x=0;x<RP_WIDTH;x++)
                row[x]=(bits[x>>3] & (0x80 >> (x&7))) ? 0 : 255;
            bits+=RP_WIDTH/8;
            rc=d->page_line(job,y,row);
        }
        if (!rc) rc=d->page_end(job);
    }
    int end=d->job_end(job);
    return rc || end ? -1 : 0;
}
