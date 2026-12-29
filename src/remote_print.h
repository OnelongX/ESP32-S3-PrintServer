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
#define RP600_WIDTH 4960
#define RP600_HEIGHT 7016
#define RP600_ROW_BYTES (RP600_WIDTH / 8)
#define RP600_HDR_BYTES 16
#define RP600_MAX_BYTES (8u * 1024u * 1024u)

static inline bool rp_has_600(const printer_driver_t *d) {
    return rp_supported(d) && printer_driver_has_dpi(d, 600);
}

static inline bool rp_mono_pack_parse(const uint8_t *buf, size_t n, uint32_t *w_out, uint32_t *h_out,
                                      uint16_t *dpi_out, uint16_t *pages_out) {
    if (!buf || n < RP600_HDR_BYTES + 1 || n > RP600_MAX_BYTES) return false;
    if (buf[0]!='O' || buf[1]!='P' || buf[2]!='R' || buf[3]!='1') return false;
    uint32_t w = (uint32_t)buf[4] | ((uint32_t)buf[5]<<8) | ((uint32_t)buf[6]<<16) | ((uint32_t)buf[7]<<24);
    uint32_t h = (uint32_t)buf[8] | ((uint32_t)buf[9]<<8) | ((uint32_t)buf[10]<<16) | ((uint32_t)buf[11]<<24);
    uint16_t dpi = (uint16_t)buf[12] | ((uint16_t)buf[13]<<8);
    uint16_t pages = (uint16_t)buf[14] | ((uint16_t)buf[15]<<8);
    bool geom_ok = (dpi == 600 && w == RP600_WIDTH && h == RP600_HEIGHT) ||
                   (dpi == 300 && w == RP_WIDTH && h == RP_HEIGHT);
    if (!geom_ok || pages < 1 || pages > RP_MAX_PAGES) return false;
    if (w_out) *w_out = w;
    if (h_out) *h_out = h;
    if (dpi_out) *dpi_out = dpi;
    if (pages_out) *pages_out = pages;
    return true;
}

static inline bool rp_mono600_parse(const uint8_t *buf, size_t n, uint16_t *pages_out) {
    return rp_mono_pack_parse(buf, n, NULL, NULL, NULL, pages_out);
}

// Stream-decode OPR1 PackBits 1-bit stream (300 or 600 dpi) one row at a time.
static inline int rp_render_mono600(const printer_driver_t *d, const printer_io_t *io, const uint8_t *buf, size_t n,
                                    uint8_t *row, bool (*stop)(void *)) {
    uint32_t w = 0, h = 0;
    uint16_t dpi = 0, pages = 0;
    if (!rp_supported(d) || !io || !stop || !row ||
        !rp_mono_pack_parse(buf, n, &w, &h, &dpi, &pages) ||
        !printer_driver_has_dpi(d, (int)dpi) || stop(io->ctx))
        return -1;
    void *job = d->job_begin(d, io, (int)dpi, 0);
    if (!job) return -1;
    const size_t row_bytes = w / 8;
    uint8_t bits[RP600_ROW_BYTES];
    size_t pos = RP600_HDR_BYTES;
    int8_t run_hdr = 0;
    size_t run_left = 0;
    uint8_t run_val = 0;
    int rc = 0;
    for (uint16_t page = 0; !rc && page < pages; ++page) {
        rc = d->page_begin(job, (int)w, (int)h, 1);
        for (uint32_t y = 0; !rc && y < h; ++y) {
            if (stop(io->ctx)) { rc = -1; break; }
            for (size_t bx = 0; bx < row_bytes; ) {
                while (!run_left) {
                    if (pos >= n) { rc = -1; break; }
                    run_hdr = (int8_t)buf[pos++];
                    if (run_hdr >= 0) {
                        run_left = (size_t)run_hdr + 1;
                        if (pos + run_left > n) { rc = -1; break; }
                    } else if (run_hdr > -128) {
                        if (pos >= n) { rc = -1; break; }
                        run_val = buf[pos++];
                        run_left = (size_t)(1 - run_hdr);
                    }
                }
                if (rc) break;
                size_t take = row_bytes - bx;
                if (take > run_left) take = run_left;
                if (run_hdr >= 0) {
                    memcpy(bits + bx, buf + pos, take);
                    pos += take;
                } else {
                    memset(bits + bx, run_val, take);
                }
                bx += take;
                run_left -= take;
            }
            if (rc) break;
            for (uint32_t x = 0; x < w; ++x)
                row[x] = (bits[x >> 3] & (0x80 >> (x & 7))) ? 0 : 255;
            rc = d->page_line(job, (int)y, row);
        }
        if (!rc) rc = d->page_end(job);
    }
    if (!rc && (run_left || pos != n)) rc = -1;
    int end = d->job_end(job);
    return rc || end ? -1 : 0;
}
