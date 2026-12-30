// Canon CARPS (CPCA v1 0xCD 0xCA 0x10) monochrome laser MFP driver.
// Clean-room MIT C implementation for Canon MF3110 / MF5630 / MF5650 / MF5730 /
// MF5750 / MF5770 / imageCLASS D300/D320/D340/D383 / LASERCLASS 500/310 / FAX-L180/L380/L390.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN_HMM 503 // 14.25 pt
#define DICT_SIZE 16
#define STRIP_LINES 64
#define MAX_DATA_LEN 4076 // 4096 - 20-byte CPCA header
#define DATA_XOR 0x43u

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const int paper_codes[] = {14, 30}; // PAPER_A4 = 14, PAPER_LETTER = 30

typedef struct {
    uint8_t *buf;
    size_t len, cap;
    uint8_t bitpos;
} bitw_t;

typedef struct {
    printer_io_t io;
    int dpi, paper, margin, width, height, line_bytes, line_len;
    int src_w, src_h, bpp, next_y, y, strip_used, pages;
    bool open, failed, page_hdr_pending;
    uint8_t *strip_rows;    // STRIP_LINES * line_len
    uint8_t *hist[8];       // previous 8 encoded lines inside current strip
    int16_t *err, *next;
    uint8_t *comp;
    size_t comp_cap;
    uint8_t pkt_buf[MAX_DATA_LEN];
} carps_job_t;

static int send_raw(carps_job_t *j, const void *d, size_t n)
{
    if (!j->failed && n && j->io.write(j->io.ctx, d, n) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int send_block(carps_job_t *j, uint8_t dtype, uint8_t btype, const void *data, uint16_t len)
{
    uint8_t hdr[20] = {0};
    hdr[0] = 0xcd;
    hdr[1] = 0xca;
    hdr[2] = 0x10;
    hdr[3] = dtype;
    hdr[5] = btype;
    hdr[7] = 0x01;
    hdr[8] = (uint8_t)(len >> 8);
    hdr[9] = (uint8_t)len;
    return send_raw(j, hdr, sizeof(hdr)) || (len && send_raw(j, data, len)) ? -1 : 0;
}

static void bw_put(bitw_t *w, int n, uint8_t bits)
{
    if (!w)
        return;
    bits = (uint8_t)(bits << (8 - n));
    for (int i = 0; i < n; i++) {
        if (w->bitpos == 0) {
            if (w->len >= w->cap)
                return;
            w->buf[w->len] = 0;
        }
        if (bits & 0x80u)
            w->buf[w->len] |= (uint8_t)(1u << (7 - w->bitpos));
        bits = (uint8_t)(bits << 1);
        if (++w->bitpos == 8) {
            w->buf[w->len] ^= DATA_XOR;
            w->len++;
            w->bitpos = 0;
        }
    }
}

static int ilog2_u(unsigned n)
{
    int i = 0;
    while (n >>= 1)
        i++;
    return i;
}

static int enc_num(bitw_t *w, int num)
{
    if (num == 0) {
        bw_put(w, 6, 0x3f);
        return 6;
    }
    if (num == 1) {
        bw_put(w, 2, 0x00);
        return 2;
    }
    int nb = ilog2_u((unsigned)num);
    int total = 0;
    if (nb == 1) {
        bw_put(w, 2, 0x01);
        total += 2;
    } else {
        bw_put(w, nb - 1, 0xff);
        bw_put(w, 1, 0x00);
        total += nb;
    }
    uint8_t mask = (uint8_t)((1u << nb) - 1u);
    bw_put(w, nb, (uint8_t)(~((unsigned)num) & mask));
    return total + nb;
}

static int enc_prefix(bitw_t *w, int num)
{
    bw_put(w, 8, 0xfc);
    return 8 + enc_num(w, num / 128);
}

static int enc_last(bitw_t *w, int count, bool *two_flag, int off)
{
    int bits = 0;
    bool change = (off == -1) ? *two_flag : !*two_flag;
    if (w)
        *two_flag = (off == -2);
    if (count >= 128)
        bits += enc_prefix(w, count);
    count %= 128;
    if (change) {
        bw_put(w, 2, 0x03);
        bits += 8; // 2 wire bits + 6 penalty bits matching rastertocarps
    }
    bw_put(w, 4, 0x0e);
    return bits + 4 + enc_num(w, count);
}

static int enc_prev(bitw_t *w, int count, bool *prev8_flag, int idx)
{
    int bits = 0;
    bool change = (idx == 3) ? *prev8_flag : !*prev8_flag;
    if (w)
        *prev8_flag = (idx == 7);
    if (count >= 128)
        bits += enc_prefix(w, count);
    count %= 128;
    if (change) {
        bw_put(w, 3, 0x06);
        bits += 10; // 3 wire bits + 7 penalty bits
    }
    bw_put(w, 1, 0x00);
    return bits + 1 + enc_num(w, count);
}

static int enc_off80(bitw_t *w, int count)
{
    bw_put(w, 5, 0x1e);
    return 5 + enc_num(w, count);
}

static void dict_push(uint8_t dict[DICT_SIZE], uint8_t b)
{
    for (int i = 0; i < DICT_SIZE; i++) {
        if (dict[i] == b) {
            memmove(dict + 1, dict, (size_t)i);
            dict[0] = b;
            return;
        }
    }
    memmove(dict + 1, dict, DICT_SIZE - 1);
    dict[0] = b;
}

static int flush_strip(carps_job_t *j, bool last)
{
    if (j->strip_used <= 0)
        return 0;
    const int nlines = j->strip_used;
    const int ll = j->line_len;
    uint8_t dict[DICT_SIZE];
    memset(dict, 0xaa, sizeof(dict));
    bool prev8 = false, two = false;
    // Leave byte 0 reserved so multi-block continuation can prepend 0x01 in-place.
    bitw_t w = {.buf = j->comp + 1, .len = 0, .cap = j->comp_cap - 4, .bitpos = 0};

    for (int ln = 0; ln < nlines; ln++) {
        const uint8_t *cur = j->strip_rows + (size_t)ln * (size_t)ll;
        int pos = 0;
        while (pos < ll) {
            int c_80 = 0, c_run = 0, c_2 = 0, c_p3 = 0, c_p7 = 0;
            if (pos >= 80) {
                while (c_80 < 127 && pos + c_80 < ll && cur[pos + c_80] == cur[pos + c_80 - 80])
                    c_80++;
            }
            if (ln > 0 || pos > 0) {
                uint8_t ref = pos > 0 ? cur[pos - 1] : j->hist[0][ll - 1];
                while (pos + c_run < ll && cur[pos + c_run] == ref)
                    c_run++;
            }
            if (pos >= 2) {
                while (pos + c_2 < ll && cur[pos + c_2] == cur[pos + c_2 - 2])
                    c_2++;
            }
            if (ln > 3) {
                while (pos + c_p3 < ll && cur[pos + c_p3] == j->hist[3][pos + c_p3])
                    c_p3++;
            }
            if (ln > 7) {
                while (pos + c_p7 < ll && cur[pos + c_p7] == j->hist[7][pos + c_p7])
                    c_p7++;
            }

            int counts[5] = {c_80, c_run, c_2, c_p3, c_p7};
            int best = -1, best_ratio = 0;
            for (int m = 0; m < 5; m++) {
                if (counts[m] <= 1)
                    continue;
                int bits = m == 0 ? enc_off80(NULL, counts[m])
                         : m == 1 ? enc_last(NULL, counts[m], &two, -1)
                         : m == 2 ? enc_last(NULL, counts[m], &two, -2)
                         : m == 3 ? enc_prev(NULL, counts[m], &prev8, 3)
                                  : enc_prev(NULL, counts[m], &prev8, 7);
                int ratio = bits > 0 ? counts[m] * 80 / bits : 0;
                if (ratio > best_ratio) {
                    best_ratio = ratio;
                    best = m;
                }
            }
            if (best >= 0) {
                if (best == 0)
                    enc_off80(&w, counts[0]);
                else if (best == 1)
                    enc_last(&w, counts[1], &two, -1);
                else if (best == 2)
                    enc_last(&w, counts[2], &two, -2);
                else if (best == 3)
                    enc_prev(&w, counts[3], &prev8, 3);
                else
                    enc_prev(&w, counts[4], &prev8, 7);
                pos += counts[best];
                continue;
            }
            uint8_t b = cur[pos++];
            int dpos = -1;
            for (int i = 0; i < DICT_SIZE; i++) {
                if (dict[i] == b) {
                    dpos = i;
                    break;
                }
            }
            if (dpos >= 0) {
                bw_put(&w, 2, 0x02);
                bw_put(&w, 4, (uint8_t)(~((unsigned)dpos) & 0x0fu));
            } else if (b == 0x00) {
                bw_put(&w, 8, 0xfd);
            } else {
                bw_put(&w, 4, 0x0d);
                bw_put(&w, 8, b);
            }
            dict_push(dict, b);
        }
        uint8_t *oldest = j->hist[7];
        for (int k = 7; k > 0; k--)
            j->hist[k] = j->hist[k - 1];
        j->hist[0] = oldest;
        memcpy(j->hist[0], cur, (size_t)ll);
    }

    bw_put(&w, 8, 0xfe);
    bw_put(&w, 2, 0x00);
    bw_put(&w, 8 - w.bitpos, 0xff);
    if (last) {
        bw_put(&w, 8, 0xfe);
        bw_put(&w, 8, 0x7f);
        bw_put(&w, 8, 0xff);
        bw_put(&w, 8, 0xff);
    }
    if (w.len > 0xfffeu)
        return -1;

    uint16_t raw_len = (uint16_t)w.len;
    uint8_t *payload = j->comp + 1;
    payload[w.len++] = 0x80; // raw strip trailer byte

    uint8_t shdr[160];
    shdr[0] = 0x01;
    size_t hlen = 1;
    if (j->page_hdr_pending) {
        hlen += (size_t)snprintf((char *)shdr + hlen, sizeof(shdr) - hlen - 32,
                                 "\033[11h\033[?7;%d I\033[%d;1;0;32;;64;0'c", j->dpi, j->dpi);
        j->page_hdr_pending = false;
    }
    hlen += (size_t)snprintf((char *)shdr + hlen, sizeof(shdr) - hlen - 16,
                             "\033[;%d;%d;15.P", j->width, nlines);
    memset(shdr + hlen, 0, 13);
    shdr[hlen + 0] = 0x01;
    shdr[hlen + 1] = 0x02;
    shdr[hlen + 2] = 0x04;
    shdr[hlen + 3] = 0x08;
    shdr[hlen + 6] = 0x50;
    shdr[hlen + 8] = last ? 0x00 : 0x01;
    shdr[hlen + 9] = (uint8_t)raw_len;
    shdr[hlen + 10] = (uint8_t)(raw_len >> 8);
    hlen += 13;

    j->strip_used = 0;
    if (hlen + w.len <= MAX_DATA_LEN) {
        memcpy(j->pkt_buf, shdr, hlen);
        memcpy(j->pkt_buf + hlen, payload, w.len);
        return send_block(j, 0x02, 0x1a, j->pkt_buf, (uint16_t)(hlen + w.len));
    }
    if (send_block(j, 0x02, 0x1a, shdr, (uint16_t)hlen))
        return -1;
    size_t rem = w.len;
    uint8_t *p = payload;
    while (rem) {
        p--;
        rem++;
        p[0] = 0x01;
        uint16_t take = rem > MAX_DATA_LEN ? MAX_DATA_LEN : (uint16_t)rem;
        if (send_block(j, 0x02, 0x1a, p, take))
            return -1;
        p += take;
        rem -= take;
    }
    return 0;
}

static void free_job(carps_job_t *j)
{
    free(j->strip_rows);
    for (int i = 0; i < 8; i++)
        free(j->hist[i]);
    free(j->err);
    free(j->next);
    free(j->comp);
    free(j);
}

static int send_doc_str(carps_job_t *j, uint16_t type, const char *s)
{
    uint8_t b[72];
    size_t sl = strlen(s);
    if (sl > 64)
        sl = 64;
    b[0] = (uint8_t)(type >> 8);
    b[1] = (uint8_t)type;
    b[2] = 0x00;
    b[3] = 0x11;
    b[4] = (uint8_t)sl;
    memcpy(b + 5, s, sl);
    return send_block(j, 0x00, 0x12, b, (uint16_t)(5 + sl));
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper > 1)
        return NULL;
    carps_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    int sw = (d->papers[paper].width * dpi + 1270) / 2540;
    int sh = (d->papers[paper].height * dpi + 1270) / 2540;
    j->margin = (MARGIN_HMM * dpi + 1270) / 2540;
    j->width = sw - 2 * j->margin;
    j->height = sh - 2 * j->margin;
    j->line_bytes = (j->width + 7) / 8;
    j->line_len = (j->line_bytes + 3) & ~3;
    j->comp_cap = (size_t)STRIP_LINES * (size_t)j->line_len * 2u + 256u;
    j->strip_rows = malloc((size_t)STRIP_LINES * (size_t)j->line_len);
    j->err = calloc((size_t)j->width + 2, sizeof(int16_t));
    j->next = calloc((size_t)j->width + 2, sizeof(int16_t));
    j->comp = malloc(j->comp_cap);
    for (int i = 0; i < 8; i++)
        j->hist[i] = calloc((size_t)j->line_len, 1);
    if (!j->strip_rows || !j->err || !j->next || !j->comp || !j->hist[7]) {
        free_job(j);
        return NULL;
    }

    static const uint8_t begin_data[13] = {0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
    static const uint8_t time_data[10] = {0x00, 0x09, 0, 0, 7, 0, 0, 0, 0, 0};
    static const uint8_t zero4[4] = {0, 0, 0, 0};
    static const uint8_t unk_param[5] = {0x00, 0x2e, 0x82, 0x00, 0x00};
    static const uint8_t refine_on[3] = {0x08, 0x2d, 0x02};
    static const uint8_t tsave_off[3] = {0x08, 0x5a, 0x01};

    if (send_block(j, 0x00, 0x11, begin_data, sizeof(begin_data)) ||
        send_doc_str(j, 0x0004, "OnePrint") ||
        send_doc_str(j, 0x0006, "OnePrint") ||
        send_block(j, 0x00, 0x12, time_data, sizeof(time_data)) ||
        send_block(j, 0x00, 0x14, zero4, sizeof(zero4)) ||
        send_block(j, 0x00, 0x17, zero4, sizeof(zero4)) ||
        send_block(j, 0x00, 0x18, unk_param, sizeof(unk_param)) ||
        send_block(j, 0x00, 0x18, refine_on, sizeof(refine_on)) ||
        send_block(j, 0x00, 0x18, tsave_off, sizeof(tsave_off))) {
        free_job(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    carps_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    if (j->pages == 0) {
        char hdr[160];
        int n = snprintf(hdr, sizeof(hdr),
                         "\x01\033%%@\033P42;%d;1J;ImgColor\033\\\033[11h\033[?7;%d I"
                         "\033[20't\033[%d;;;;;;p\033[?2h\033[1v\033[%d;1;0;32;;64;0'c",
                         j->dpi, j->dpi, paper_codes[j->paper], j->dpi);
        if (n <= 0 || send_block(j, 0x02, 0x1a, hdr, (uint16_t)n))
            return -1;
        j->page_hdr_pending = false;
    } else {
        j->page_hdr_pending = true;
    }
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = j->y = j->strip_used = 0;
    memset(j->err, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    for (int i = 0; i < 8; i++)
        memset(j->hist[i], 0, (size_t)j->line_len);
    j->open = true;
    j->pages++;
    return 0;
}

static int put_line(carps_job_t *j, const uint8_t *px)
{
    uint8_t *dst = j->strip_rows + (size_t)j->strip_used * (size_t)j->line_len;
    memset(dst, 0, (size_t)j->line_len);
    if (!px) {
        memset(j->err, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    } else {
        memset(j->next, 0, (size_t)(j->width + 2) * sizeof(int16_t));
        for (int x = 0; x < j->width; x++) {
            int g = 255;
            if (x + j->margin < j->src_w) {
                const uint8_t *s = px + (size_t)(x + j->margin) * (size_t)j->bpp;
                g = j->bpp == 1 ? s[0] : (int)((77u * s[0] + 150u * s[1] + 29u * s[2] + 128u) >> 8);
            }
            int v = g + j->err[x + 1];
            v = v < 0 ? 0 : v > 255 ? 255 : v;
            const bool black = v < 128;
            const int e = black ? v : v - 255;
            j->err[x + 2] = (int16_t)(j->err[x + 2] + e * 7 / 16);
            j->next[x] = (int16_t)(j->next[x] + e * 3 / 16);
            j->next[x + 1] = (int16_t)(j->next[x + 1] + e * 5 / 16);
            j->next[x + 2] = (int16_t)(j->next[x + 2] + e / 16);
            if (black)
                dst[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
        }
        int16_t *t = j->err;
        j->err = j->next;
        j->next = t;
    }
    j->strip_used++;
    j->y++;
    if (j->strip_used == STRIP_LINES || j->y == j->height)
        return flush_strip(j, j->y == j->height);
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    carps_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    int py = y - j->margin;
    return py < 0 || py >= j->height ? 0 : put_line(j, px);
}

static int page_end(void *job)
{
    carps_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    while (j->y < j->height)
        if (put_line(j, NULL))
            return -1;
    if (j->strip_used && flush_strip(j, true))
        return -1;
    j->open = false;
    static const uint8_t eop[2] = {0x01, 0x0c};
    return send_block(j, 0x02, 0x1a, eop, sizeof(eop));
}

static int job_end(void *job)
{
    carps_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->pages > 0) {
        static const uint8_t data_end[7] = {0x01, 0x1b, 'P', '0', 'J', 0x1b, '\\'};
        static const uint8_t one = 0x01, zero = 0x00;
        if (send_block(j, 0x02, 0x1a, data_end, sizeof(data_end)) ||
            send_block(j, 0x00, 0x1a, &one, 1) ||
            send_block(j, 0x00, 0x19, NULL, 0) ||
            send_block(j, 0x00, 0x16, NULL, 0) ||
            send_block(j, 0x00, 0x13, &zero, 1) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int r = j->failed ? -1 : 0;
    free_job(j);
    return r;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = (d->papers[0].width * dpi + 1270) / 2540;
    int h = (d->papers[0].height * dpi + 1270) / 2540;
    uint8_t *row = malloc((size_t)w);
    void *j = row ? job_begin(d, io, dpi, 0) : NULL;
    int r = j ? page_begin(j, w, h, 1) : -1;
    for (int y = 0; y < h && !r; y++) {
        const bool frame = y > h / 4 && y < h * 3 / 4;
        for (int x = 0; x < w && frame; x++)
            row[x] = x < w / 8 || x >= w * 7 / 8 ? 255 : (uint8_t)((x - w / 8) * 255 / (w * 3 / 4));
        r = page_line(j, y, frame ? row : NULL);
        if (io->progress && (y & 63) == 0)
            io->progress(io->ctx, y, h);
    }
    if (!r)
        r = page_end(j);
    if (j && job_end(j))
        r = -1;
    free(row);
    return r;
}

const printer_driver_t canon_carps_driver = {
    .id = "canon-carps",
    .make_model = "Canon MF3110 / MF5700 / imageCLASS D300 Series (CARPS)",
    .usb_mfg = "Canon",
    .usb_mdl = "MF5730",
    .color = false,
    .scanner = false,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 2,
    .margin_left = MARGIN_HMM,
    .margin_right = MARGIN_HMM,
    .margin_top = MARGIN_HMM,
    .margin_bottom = MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
