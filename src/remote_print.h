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
static inline bool rp_deskjet(const printer_driver_t *d) {
    return d && d->usb_ipp && !strcmp(d->id,"hp-deskjet-2700");
}
static inline bool rp_supported(const printer_driver_t *driver) {
    return rp_deskjet(driver) || (driver && (!strcmp(driver->id,"brother-mfc7470d") || !strcmp(driver->id,"brother-mfc7360")));
}
// The same capability check gates both reporting and execution. An IPP
// interface can never accept raw CUPS output or another driver's stream.
static inline const char *rp_route(const printer_driver_t *d, unsigned vid, unsigned pid, bool ipp) {
    if (!vid) return NULL;
    if (ipp) return vid==0x03f0 && pid==0x1853 && rp_deskjet(d) ? "mono" : NULL;
    if (!d) return "cups";
    return !d->usb_ipp && rp_supported(d) ? "mono" : NULL;
}
static int rp_render(const printer_driver_t *d, const printer_io_t *io, const uint8_t *bits, size_t n,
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
