// HP DeskJet 1110 / 1210 family: PCL3GUI2 / Mode 10 RGB colour raster.
//
// The wire format follows HPLIP's Pcl3Gui2 and Mode10 encoder (BSD-style
// HP licence, hplip 3.26.4). The driver is print-only and speaks the
// device's advertised PCL3GUI command set. It deliberately does not claim
// generic PCL3 inkjets: matching requires an HP DeskJet 1110/1210/2130 family name
// plus a PCL3GUI command token.
//
// The PCL3GUI2 framing and Mode 10 compression logic are derived from
// HPLIP 3.26.4 (hpcups/Pcl3Gui2.cpp, hpcups/Mode10.cpp, hpcups/PrinterCommands.h):
//   Copyright (c) 1996-2015, HP Co.
//   All rights reserved.
//   Redistribution and use in source and binary forms, with or without
//   modification, are permitted provided that the following conditions are met:
//   1. Redistributions of source code must retain the above copyright notice,
//      this list of conditions and the following disclaimer.
//   2. Redistributions in binary form must reproduce the above copyright notice,
//      this list of conditions and the following disclaimer in the documentation
//      and/or other materials provided with the distribution.
//   3. Neither the name of HP nor the names of its contributors may be used to
//      endorse or promote products derived from this software without specific
//      prior written permission.
//   THIS SOFTWARE IS PROVIDED BY THE AUTHOR "AS IS" AND ANY EXPRESS OR IMPLIED
//   WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
//   MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO
//   EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
//   SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
//   TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
//   PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
//   LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
//   NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
//   SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HP1110_DPI 600
#define HP1110_LEFT 70
#define HP1110_TOP 70
#define HP1110_MARGIN_LEFT 296
#define HP1110_MARGIN_RIGHT 296
#define HP1110_MARGIN_TOP 296
#define HP1110_MARGIN_BOTTOM 1448
#define M10_WHITE 0x00FFFFFEu

// HPLIP PyramidRefresh15 PPD: A4 595.44x841.68 pt, Letter 612x792 pt;
// HWMargins 8.4 41.04 8.4 8.4 (left bottom right top, points).
static const uint16_t hp1110_printable_w[] = {4822, 4960};
static const uint16_t hp1110_printable_h[] = {6602, 6188};
static const uint8_t hp1110_pcl_paper[] = {26, 2};
static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

typedef struct {
    printer_io_t io;
    int dpi, paper, src_w, src_h, bpp, next_y, pages;
    int width, height;
    bool open, failed;
    uint32_t *row;
    uint32_t *seed;
    uint32_t *work;
    uint8_t *out;
    size_t out_cap;
} hp1110_job_t;

static int raw_write(hp1110_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int raw_str(hp1110_job_t *j, const char *s)
{
    return raw_write(j, s, strlen(s));
}

static void out_vli(uint8_t **p, unsigned n)
{
    do {
        unsigned m = n < 255 ? n : 255;
        *(*p)++ = (uint8_t)m;
        if (n == 255)
            *(*p)++ = 0;
        n -= m;
    } while (n);
}

static uint16_t short_delta(uint32_t a, uint32_t b)
{
    int dr = (int)((a >> 16) & 0xFF) - (int)((b >> 16) & 0xFF);
    int dg = (int)((a >> 8) & 0xFF) - (int)((b >> 8) & 0xFF);
    int db = (int)(a & 0xFF) - (int)(b & 0xFF);
    if (dr <= 15 && dr >= -16 && dg <= 15 && dg >= -16 && db <= 30 && db >= -32)
        return (uint16_t)(((unsigned)dr << 10 & 0x7C00u) |
                          ((unsigned)dg << 5 & 0x3E0u) |
                          ((unsigned)db >> 1 & 0x1Fu) | 0x8000u);
    return 0;
}

// Port of HPLIP Mode10::Process for one RGB row. The seed row persists from
// the previous row. Returns the compressed byte count.
static int mode10_row(const uint32_t *src, uint32_t *seed, uint32_t *row,
                      unsigned n, uint8_t *out, size_t cap)
{
    if (n < 2)
        return -1;
    memcpy(row, src, (size_t)n * sizeof(*row));
    uint8_t *w = out;
    uint32_t realLast = row[n - 1];
    uint32_t newLast = realLast;
    while (row[n - 2] == newLast || seed[n - 1] == newLast) {
        newLast = (newLast + 0x100u) & M10_WHITE;
        row[n - 1] = newLast;
    }
    unsigned cur = 0;
    uint32_t cached = M10_WHITE;
    do {
        uint8_t cmd = 0;
        int repl = 0;
        unsigned seedCopy = cur;
        while (cur < n && seed[cur] == row[cur])
            cur++;
        seedCopy = cur - seedCopy;
        int source = 0;
        if (cur >= n)
            goto done;
        if (cur == n - 1) {
            row[n - 1] = realLast;
            if (seed[cur] == realLast)
                goto done;
            cmd = 0;
            source = 0;
            repl = 1;
            cur++;
        } else {
            repl = (int)cur;
            uint32_t rle = row[cur];
            cur++;
            while (cur < n && rle == row[cur])
                cur++;
            cur--;
            repl = (int)(cur - (unsigned)repl);
            if (repl > 0) {
                cur++;
                repl++;
                if (cached == rle)
                    source = 0x60;
                else if (seed[cur - (unsigned)repl + 1] == rle)
                    source = 0x40;
                else if (cur > (unsigned)repl && row[cur - (unsigned)repl - 1] == rle)
                    source = 0x20;
                else {
                    source = 0;
                    cached = rle;
                }
                cmd = 0x80;
            }
            if (cur == n - 1) {
                if (realLast == rle) {
                    row[n - 1] = realLast;
                    repl++;
                    cur++;
                }
            }
            if (repl == 0) {
                uint32_t temp = row[cur];
                cmd = 0;
                if (cached == temp)
                    source = 0x60;
                else if (seed[cur + 1] == temp)
                    source = 0x40;
                else if (cur > 0 && row[cur - 1] == temp)
                    source = 0x20;
                else {
                    source = 0;
                    cached = temp;
                }
                if (cur + 1 >= n) {
                    row[n - 1] = realLast;
                    repl = 1;
                    cur = n;
                } else {
                    uint32_t next = row[cur + 1];
                    unsigned start = cur;
                    do {
                        if (++cur >= n - 1) {
                            row[n - 1] = realLast;
                            cur = n;
                            break;
                        }
                        uint32_t cache = next;
                        next = row[cur + 1];
                        if (cache == next || cache == seed[cur])
                            break;
                    } while (1);
                    repl = (int)(cur - start);
                }
            }
        }
        if (cmd == 0) {
            repl -= 1;
            cmd |= (uint8_t)source;
            cmd |= (uint8_t)((seedCopy < 3 ? seedCopy : 3) << 3);
            cmd |= (uint8_t)(repl < 7 ? repl : 7);
            *w++ = cmd;
            if (seedCopy >= 3)
                out_vli(&w, seedCopy - 3);
            repl += 1;
            int total = repl;
            int up = 1;
            if (source != 0) {
                repl -= 1;
                up = 2;
            }
            for (; up <= total; up++) {
                if ((size_t)(w - out) + 8 > cap)
                    return -1;
                uint32_t cp = row[cur - (unsigned)repl];
                uint32_t sp = seed[cur - (unsigned)repl];
                uint16_t delta = short_delta(cp, sp);
                if (delta) {
                    *w++ = (uint8_t)(delta >> 8);
                    *w++ = (uint8_t)delta;
                } else {
                    uint32_t pix = cp >> 1;
                    *w++ = (uint8_t)(pix >> 16);
                    *w++ = (uint8_t)(pix >> 8);
                    *w++ = (uint8_t)pix;
                }
                if (((up - 8) % 255) == 0)
                    *w++ = (uint8_t)(total - up < 255 ? total - up : 255);
                repl--;
            }
        } else {
            repl -= 2;
            cmd |= (uint8_t)source;
            cmd |= (uint8_t)((seedCopy < 3 ? seedCopy : 3) << 3);
            cmd |= (uint8_t)(repl < 7 ? repl : 7);
            *w++ = cmd;
            if (seedCopy >= 3)
                out_vli(&w, seedCopy - 3);
            repl += 2;
            if (source == 0) {
                uint32_t cp = row[cur - (unsigned)repl];
                uint32_t sp = seed[cur - (unsigned)repl];
                uint16_t delta = short_delta(cp, sp);
                if (delta) {
                    *w++ = (uint8_t)(delta >> 8);
                    *w++ = (uint8_t)delta;
                } else {
                    uint32_t pix = cp >> 1;
                    *w++ = (uint8_t)(pix >> 16);
                    *w++ = (uint8_t)(pix >> 8);
                    *w++ = (uint8_t)pix;
                }
            }
            if (repl - 2 >= 7)
                out_vli(&w, (unsigned)(repl - 9));
        }
        if ((size_t)(w - out) + 32 > cap)
            return -1;
    } while (cur <= n - 1);
done:
    memcpy(seed, src, (size_t)n * sizeof(*seed));
    return (int)(w - out);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || dpi != HP1110_DPI ||
        paper < 0 || paper >= d->npapers)
        return NULL;
    hp1110_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->width = hp1110_printable_w[paper];
    j->height = hp1110_printable_h[paper];
    j->out_cap = (size_t)j->width * 3 * 2 + 256;
    j->row = calloc((size_t)j->width, sizeof(uint32_t));
    j->seed = malloc((size_t)j->width * sizeof(uint32_t));
    j->work = malloc((size_t)j->width * sizeof(uint32_t));
    j->out = malloc(j->out_cap);
    if (!j->row || !j->seed || !j->work || !j->out) {
        free(j->row); free(j->seed); free(j->work); free(j->out); free(j);
        return NULL;
    }
    for (int i = 0; i < j->width; i++)
        j->seed[i] = M10_WHITE;
    j->pages = 0;
    // HPLIP Encapsulator StartJob: Reset, UEL, PJL language selection.
    if (raw_str(j, "\x1b" "E\x1b%-12345X@PJL ENTER LANGUAGE=PCL3GUI\n")) {
        free(j->row); free(j->seed); free(j->work); free(j->out); free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    hp1110_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 ||
        (bpp != 1 && bpp != 3))
        return -1;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->pages++;
    j->open = true;
    char s[128];
    int n = snprintf(s, sizeof(s), "\x1b&l1H\x1b&l0M\x1b&l%dA\x1b*o0M", hp1110_pcl_paper[j->paper]);
    if (n < 0 || n >= (int)sizeof(s) || raw_write(j, s, (size_t)n))
        return -1;
    // MediaSubtypeSeq + media_subtype (default 0).
    static const uint8_t subtype[] = {0x1b, 0x2a, 0x6f, 0x35, 0x57, 0x0d, 0x03, 0x00, 0x00, 0x00};
    if (raw_write(j, subtype, sizeof(subtype)))
        return -1;
    // crd_sequence_color with 600x600 dpi at bytes 10..13.
    uint8_t crd[18] = {0x1b, 0x2a, 0x67, 0x31, 0x32, 0x57, 0x06, 0x07, 0x00, 0x01,
                       0x00, 0x00, 0x00, 0x00, 0x0a, 0x01, 0x20, 0x01};
    crd[10] = (uint8_t)(j->dpi >> 8);
    crd[11] = (uint8_t)j->dpi;
    crd[12] = (uint8_t)(j->dpi >> 8);
    crd[13] = (uint8_t)j->dpi;
    if (raw_write(j, crd, sizeof(crd)) ||
        raw_str(j, "\x1b&u600D\x1b*t600R"))
        return -1;
    n = snprintf(s, sizeof(s), "\x1b*r%dS", j->width);
    if (n < 0 || n >= (int)sizeof(s) || raw_write(j, s, (size_t)n) ||
        raw_str(j, "\x1b&l-2H\x1b*r1A\x1b*p0Y"))
        return -1;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    hp1110_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < HP1110_TOP || y >= HP1110_TOP + j->height)
        return 0;
    for (int x = 0; x < j->width; x++) {
        uint32_t r = 0xFF, g = 0xFF, b = 0xFE;
        int sx = HP1110_LEFT + x;
        if (px && sx < j->src_w) {
            if (j->bpp == 1) {
                r = g = b = px[sx];
            } else {
                const uint8_t *p = px + (size_t)sx * 3;
                r = p[0]; g = p[1]; b = p[2];
            }
        }
        j->row[x] = ((r << 16) | (g << 8) | b) & M10_WHITE;
    }
    int n = mode10_row(j->row, j->seed, j->work, (unsigned)j->width, j->out, j->out_cap);
    if (n < 0)
        return -1;
    char s[32];
    int sl = snprintf(s, sizeof(s), "\x1b*b%dW", n);
    if (sl < 0 || raw_write(j, s, (size_t)sl) || raw_write(j, j->out, (size_t)n))
        return -1;
    return 0;
}

static int page_end(void *job)
{
    hp1110_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    j->open = false;
    return raw_write(j, "\x1b*rC\x0c", 5);
}

static int job_end(void *job)
{
    hp1110_job_t *j = job;
    if (!j)
        return 0;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed)
        raw_str(j, "\x1b" "E\x1b%-12345X");
    int rc = j->failed ? -1 : 0;
    free(j->row); free(j->seed); free(j->work); free(j->out); free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = (int)hp1110_printable_w[0] + 2 * HP1110_LEFT;
    int h = (int)hp1110_printable_h[0] + HP1110_TOP + 342;
    uint8_t *row = malloc((size_t)w);
    if (!row)
        return -1;
    void *job = job_begin(d, io, dpi, 0);
    if (!job) {
        free(row);
        return -1;
    }
    int rc = page_begin(job, w, h, 1);
    for (int y = 0; !rc && y < h; y++) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w);
            for (int x = w / 8; x < w - w / 8; x++) {
                if (y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 ||
                    x < w / 8 + dpi / 16 || x >= w - w / 8 - dpi / 16)
                    row[x] = 0;
                else if (y > h / 2 && y < h / 2 + dpi / 3)
                    row[x] = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
            }
            px = row;
        }
        rc = page_line(job, y, px);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = page_end(job);
    int end = job_end(job);
    free(row);
    return rc || end ? -1 : 0;
}

const printer_driver_t hp_deskjet1110_driver = {
    .id = "hp-deskjet1110",
    .make_model = "HP DeskJet 1110 / 1210 / 2130 series (PCL3GUI2 colour)",
    .usb_mfg = "HP",
    .usb_mdl = "DeskJet 1110 series",
    .usb_vid = 0x03f0,
    .usb_pid = 0xdf11,
    .color = true,
    .scanner = false,
    .resolutions = {600},
    .nresolutions = 1,
    .papers = papers,
    .npapers = 2,
    .margin_left = HP1110_MARGIN_LEFT,
    .margin_right = HP1110_MARGIN_RIGHT,
    .margin_top = HP1110_MARGIN_TOP,
    .margin_bottom = HP1110_MARGIN_BOTTOM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
