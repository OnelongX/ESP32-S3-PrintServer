// Canon CAPT v1 (SCoA) driver: LBP-800 / LBP-810 / LBP-1120 / LBP-1210 / LBP3200.
//
// Ported from the OnePrint lite branch (oneprint/lite,
// overlay/trunk/user/printbridge/printers/canon_capt.c) as a standalone
// translation unit, so the CAPT v2/v3 variants in canon_capt.c that were
// validated against real hardware stay untouched. The v1 path below only
// needs the paper table, the opcode enum and the little-endian helpers
// defined here; it shares no state with canon_capt.c.
#include "printer_driver.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#include <unistd.h>
#endif

// The v1 handshake was written against these values in the reference build.
#define CAPT_DPI 600
#define CAPT_IO_TIMEOUT_MS 15000
#define CAPT_STALE_REPLIES 8
#define CAPT_FULL_STATUS_BYTES 36
#ifndef CAPT_V1_POLL_MS
#define CAPT_V1_POLL_MS 20
#endif
#define CAPT_POLL_RETRIES (60000 / CAPT_V1_POLL_MS)
#define CAPT_COMPLETE_RETRIES (120000 / CAPT_V1_POLL_MS)

// Shared CAPT opcodes (same values as canon_capt.c).
enum {
    CAPT_CHKJOBSTAT = 0xA0A1,
    CAPT_CHKXSTATUS = 0xA0A8,
    CAPT_IDENT = 0xA1A1,
    CAPT_JOB_BEGIN = 0xA2A0,
    CAPT_START_0 = 0xA3A2,
    CAPT_PRINT_DATA = 0xC0A0,
    CAPT_PRINT_DATA_END = 0xC0A4,
    CAPT_SET_PARM_PAGE = 0xD0A0,
    CAPT_SET_PARM_1 = 0xD0A1,
    CAPT_SET_PARM_2 = 0xD0A2,
    CAPT_SET_PARM_HISCOA = 0xD0A4,
    CAPT_SET_PARMS = 0xD0A9,
    CAPT_CHKSTATUS = 0xE0A0,
    CAPT_CLEAR_ERROR = 0xE0A2,
    CAPT_CLEAR_MISPRINT = 0xE0A3,
    CAPT_DISCARD_DATA = 0xE0A4,
    CAPT_GO_ONLINE = 0xE0A5,
    CAPT_GO_OFFLINE = 0xE0A6,
    CAPT_FIRE = 0xE0A7,
    CAPT_JOB_END = 0xE0A9,
    CAPT_LBP6000_SETUP_0 = 0xE0BA,
    CAPT_JOB_SETUP = 0xE1A1,
    CAPT_GPIO = 0xE1A2,
};

// Engine status bits reported by the extended status reply.
#define CAPT_ENG_DOOR (1u << 14)
#define CAPT_ENG_NO_CARTRIDGE (1u << 13)
#define CAPT_ENG_JAM (1u << 8)
#define CAPT_ENG_SERVICE (1u << 1)

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const uint8_t capt_paper_codes[] = {0x02, 0x0D}; // A4, Letter

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void poll_sleep(void)
{
#ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(CAPT_V1_POLL_MS));
#else
    usleep(CAPT_V1_POLL_MS * 1000);
#endif
}

// ---------------------------------------------------------------------------
// Canon CAPT v1 (SCoA compression + 0xA0A0/0xD0A0-34B/0xD0A1/0xC0A0/0xD0A2)
// Supports LBP-800, LBP-810 (04a9:260a), LASER SHOT LBP-1120 (04a9:262b),
// LBP-1210 (04a9:2617), and LBP3200 (04a9:2636).
//
// SCoA command encoding and CAPT v1 packet specification adapted from libcapt /
// captppd, Copyright (c) 2025 Andrey Antufyev (BSD-2-Clause License).

#define CAPT_V1_REPEAT_X_BYTE 0x43u
#define CAPT_V1_DEFAULT_BLOCK 4096u
#define CAPT_V1_MAX_BLOCK 32766u
#define CAPT_V1_MAX_LINE_BYTES 640u

enum {
    CAPT_V1_GET_XSTATUS = 0xA0A0,
    CAPT_V1_RESET_ENGINE = 0xE0A1,
};

// CAPT v1 BasicStatus bits (0xE0A0 byte 0 & 0xA0A0 byte 0)
#define CAPT_V1_BAS_NOT_READY    0x02u
#define CAPT_V1_BAS_CMD_BUSY     0x04u
#define CAPT_V1_BAS_IM_DATA_BUSY 0x08u
#define CAPT_V1_BAS_OFFLINE      0x10u
#define CAPT_V1_BAS_UNIT_FREE    0x40u
#define CAPT_V1_BAS_ERROR_BIT    0x80u

// CAPT v1 AuxStatus bits (0xA0A0 byte 2)
#define CAPT_V1_AUX_PAPER_DELIVERY 0x04u
#define CAPT_V1_AUX_SAFE_TIMER     0x80u

// CAPT v1 ControllerStatus bits (0xA0A0 byte 3)
#define CAPT_V1_CTL_VIDEO_ERR   0x0Fu // OVERRUN|UNDERRUN|MISSING_EOP|INVALID_DATA
#define CAPT_V1_CTL_ENG_COMM    0x10u
#define CAPT_V1_CTL_REJECTED    0x40u

// CAPT v1 additional EngineReadyStatus bits (0xA0A0 bytes 6..7)
#define CAPT_V1_ENG_CLEANING    0x0004u
#define CAPT_V1_ENG_MISPRINT    0x00C0u
#define CAPT_V1_ENG_NO_PAPER    0x0200u

typedef struct {
    uint8_t basic;
    uint8_t changed;
    uint8_t aux;
    uint8_t controller;
    uint8_t paper_avail;
    uint16_t engine;
    uint16_t start;
    uint16_t printing;
    uint16_t shipped;
    uint16_t printed;
} capt_v1_status_t;

typedef enum {
    SCOA_COPY = 0,
    SCOA_REPEAT = 1,
    SCOA_RAW = 2,
} scoa_type_t;

typedef struct {
    uint8_t type;
    uint16_t index;
    uint16_t count;
} scoa_run_t;

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    size_t video_size;
    bool fail;
} scoa_buf_t;

static void scoa_put(scoa_buf_t *b, uint8_t v)
{
    if (b->len >= b->cap) {
        b->fail = true;
        return;
    }
    b->buf[b->len++] = v;
    b->video_size++;
}

static void scoa_put_bytes(scoa_buf_t *b, const uint8_t *src, size_t n)
{
    if (b->len + n > b->cap) {
        b->fail = true;
        return;
    }
    memcpy(b->buf + b->len, src, n);
    b->len += n;
    b->video_size += n;
}

static void scoa_extend(scoa_buf_t *b, unsigned count)
{
    scoa_put(b, (uint8_t)(0xA0u | ((count >> 3) & 0x1Fu)));
}

static void scoa_copy_long(scoa_buf_t *b, unsigned copy_n)
{
    scoa_put(b, (uint8_t)(0x80u | ((copy_n >> 3) & 0x1Fu)));
}

static void scoa_copy_short(scoa_buf_t *b, unsigned copy_n)
{
    scoa_put(b, (uint8_t)(0xC0u | (copy_n & 7u)));
}

static void scoa_copy_then_raw(scoa_buf_t *b, unsigned copy_n, const uint8_t *raw, size_t raw_n)
{
    scoa_put(b, (uint8_t)(((raw_n & 7u) << 3) | (copy_n & 7u)));
    scoa_put_bytes(b, raw, raw_n);
}

static void scoa_copy_then_raw_long(scoa_buf_t *b, unsigned copy_n, const uint8_t *raw, size_t raw_n)
{
    scoa_extend(b, (unsigned)raw_n);
    scoa_put(b, (uint8_t)(0xC0u | ((raw_n & 7u) << 3) | (copy_n & 7u)));
    scoa_put_bytes(b, raw, raw_n);
}

static void scoa_copy_then_repeat(scoa_buf_t *b, unsigned copy_n, unsigned rep_n, uint8_t rep_b)
{
    scoa_put(b, (uint8_t)(0x40u | ((rep_n & 7u) << 3) | (copy_n & 7u)));
    scoa_put(b, rep_b);
}

static void scoa_copy_then_repeat_long(scoa_buf_t *b, unsigned copy_n, unsigned rep_n, uint8_t rep_b)
{
    scoa_extend(b, rep_n);
    scoa_put(b, (uint8_t)(0x80u | ((rep_n & 7u) << 3) | (copy_n & 7u)));
    scoa_put(b, rep_b);
}

static void scoa_repeat_then_raw(scoa_buf_t *b, unsigned rep_n, uint8_t rep_b, const uint8_t *raw, size_t raw_n)
{
    scoa_put(b, (uint8_t)(0xC0u | ((rep_n & 7u) << 3) | (raw_n & 7u)));
    scoa_put(b, rep_b);
    scoa_put_bytes(b, raw, raw_n);
}

static void scoa_repeat_then_raw_long(scoa_buf_t *b, unsigned rep_n, uint8_t rep_b, const uint8_t *raw, size_t raw_n)
{
    scoa_extend(b, (unsigned)raw_n);
    scoa_put(b, (uint8_t)(0x40u | ((rep_n & 7u) << 3) | (raw_n & 7u)));
    scoa_put(b, rep_b);
    scoa_put_bytes(b, raw, raw_n);
}

static void scoa_repeat_x(scoa_buf_t *b, unsigned rep_n)
{
    scoa_put(b, (uint8_t)(0xC0u | ((rep_n & 7u) << 3)));
}

static void scoa_repeat_x_long(scoa_buf_t *b, unsigned rep_n)
{
    scoa_extend(b, rep_n);
    scoa_put(b, (uint8_t)((rep_n & 7u) << 3));
}

static void scoa_cmd_copy(scoa_buf_t *b, unsigned copy_n)
{
    while (copy_n >= 8u) {
        unsigned c = copy_n > 248u ? 248u : (copy_n & ~7u);
        scoa_copy_long(b, c);
        copy_n -= c;
    }
    if (copy_n)
        scoa_copy_short(b, copy_n);
}

static void scoa_cmd_copy_then_raw(scoa_buf_t *b, unsigned copy_n, const uint8_t *raw, size_t raw_n)
{
    while (copy_n >= 8u) {
        unsigned c = copy_n > 248u ? 248u : (copy_n & ~7u);
        scoa_copy_long(b, c);
        copy_n -= c;
    }
    while (raw_n >= 8u) {
        size_t n = raw_n > 255u ? 255u : raw_n;
        scoa_copy_then_raw_long(b, copy_n, raw, n);
        copy_n = 0;
        raw += n;
        raw_n -= n;
    }
    if (copy_n || raw_n)
        scoa_copy_then_raw(b, copy_n, raw, raw_n);
}

static void scoa_cmd_write_raw(scoa_buf_t *b, const uint8_t *raw, size_t raw_n)
{
    scoa_cmd_copy_then_raw(b, 0, raw, raw_n);
}

static void scoa_cmd_copy_then_repeat(scoa_buf_t *b, unsigned copy_n, unsigned rep_n, uint8_t rep_b)
{
    while (copy_n >= 8u) {
        unsigned c = copy_n > 248u ? 248u : (copy_n & ~7u);
        scoa_copy_long(b, c);
        copy_n -= c;
    }
    while (rep_n >= 8u) {
        unsigned r = rep_n > 255u ? 255u : rep_n;
        scoa_copy_then_repeat_long(b, copy_n, r, rep_b);
        copy_n = 0;
        rep_n -= r;
    }
    if (rep_n >= 2u)
        scoa_copy_then_repeat(b, copy_n, rep_n, rep_b);
    else if (rep_n == 1u)
        scoa_copy_then_raw(b, copy_n, &rep_b, 1u);
    else if (copy_n)
        scoa_copy_short(b, copy_n);
}

static void scoa_cmd_repeat(scoa_buf_t *b, unsigned rep_n, uint8_t rep_b)
{
    if (rep_b == CAPT_V1_REPEAT_X_BYTE) {
        while (rep_n >= 8u) {
            unsigned r = rep_n > 255u ? 255u : rep_n;
            scoa_repeat_x_long(b, r);
            rep_n -= r;
        }
        if (rep_n)
            scoa_repeat_x(b, rep_n);
        return;
    }
    scoa_cmd_copy_then_repeat(b, 0, rep_n, rep_b);
}

static void scoa_cmd_repeat_then_raw(scoa_buf_t *b, unsigned rep_n, uint8_t rep_b,
                                     const uint8_t *raw, size_t raw_n)
{
    while (rep_n >= 8u) {
        unsigned r = rep_n > 255u ? 255u : rep_n;
        scoa_copy_then_repeat_long(b, 0, r, rep_b);
        rep_n -= r;
    }
    if (raw_n <= 7u) {
        if (!raw_n) {
            if (rep_n)
                scoa_cmd_copy_then_repeat(b, 0, rep_n, rep_b);
        } else if (!rep_n) {
            scoa_copy_then_raw(b, 0, raw, raw_n);
        } else if (rep_n >= 2u) {
            scoa_repeat_then_raw(b, rep_n, rep_b, raw, raw_n);
        } else {
            scoa_cmd_copy_then_repeat(b, 0, rep_n, rep_b);
            scoa_copy_then_raw(b, 0, raw, raw_n);
        }
    } else {
        if (rep_n >= 2u) {
            size_t n = raw_n > 255u ? 255u : raw_n;
            scoa_repeat_then_raw_long(b, rep_n, rep_b, raw, n);
            raw += n;
            raw_n -= n;
        } else if (rep_n) {
            scoa_cmd_copy_then_repeat(b, 0, rep_n, rep_b);
        }
        while (raw_n >= 8u) {
            size_t n = raw_n > 255u ? 255u : raw_n;
            scoa_copy_then_raw_long(b, 0, raw, n);
            raw += n;
            raw_n -= n;
        }
        if (raw_n)
            scoa_copy_then_raw(b, 0, raw, raw_n);
    }
}

static size_t scoa_tokenize_line(const uint8_t *line, const uint8_t *prev, size_t line_size,
                                 scoa_run_t *runs)
{
    if (!line_size)
        return 0;
    size_t nruns = 0;
    scoa_run_t last;
    if (prev && line[0] == prev[0])
        last = (scoa_run_t){SCOA_COPY, 0, 1};
    else
        last = (scoa_run_t){SCOA_RAW, 0, 1};

    for (size_t idx = 1; idx < line_size; idx++) {
        if (line[idx] == line[idx - 1] && last.type != SCOA_COPY) {
            if (last.type == SCOA_REPEAT) {
                last.count++;
            } else if (last.count == 1) {
                last.type = SCOA_REPEAT;
                last.count = 2;
            } else {
                last.count--;
                runs[nruns++] = last;
                last = (scoa_run_t){SCOA_REPEAT, (uint16_t)(idx - 1), 2};
            }
        } else if (prev && line[idx] == prev[idx]) {
            if (last.type == SCOA_COPY) {
                last.count++;
            } else {
                runs[nruns++] = last;
                last = (scoa_run_t){SCOA_COPY, (uint16_t)idx, 1};
            }
        } else if (last.type == SCOA_RAW) {
            last.count++;
        } else {
            runs[nruns++] = last;
            last = (scoa_run_t){SCOA_RAW, (uint16_t)idx, 1};
        }
    }
    runs[nruns++] = last;
    return nruns;
}

static int scoa_encode_line(scoa_buf_t *b, const uint8_t *line, const uint8_t *prev,
                            size_t line_size, scoa_run_t *runs)
{
    size_t nruns = scoa_tokenize_line(line, prev, line_size, runs);
    for (size_t i = 0; i < nruns && !b->fail;) {
        scoa_run_t curr = runs[i++];
        if (curr.type == SCOA_COPY) {
            if ((size_t)curr.index + curr.count == line_size) {
                scoa_put(b, 0x41u); // EOL
            } else if (i < nruns) {
                scoa_run_t next = runs[i++];
                if (next.type == SCOA_REPEAT)
                    scoa_cmd_copy_then_repeat(b, curr.count, next.count, line[next.index]);
                else
                    scoa_cmd_copy_then_raw(b, curr.count, line + next.index, next.count);
            } else {
                scoa_cmd_copy(b, curr.count);
            }
        } else if (curr.type == SCOA_REPEAT) {
            if (i < nruns && runs[i].type == SCOA_RAW) {
                scoa_run_t next = runs[i++];
                scoa_cmd_repeat_then_raw(b, curr.count, line[curr.index], line + next.index, next.count);
            } else {
                scoa_cmd_repeat(b, curr.count, line[curr.index]);
            }
        } else {
            scoa_cmd_write_raw(b, line + curr.index, curr.count);
        }
    }
    return b->fail ? -1 : 0;
}

static int scoa_encode_eop(scoa_buf_t *b)
{
    if (((b->video_size + 1u) & 1u) != 0u)
        scoa_put(b, 0x40u); // NOP pad so total SCoA byte length is even
    scoa_put(b, 0x42u);     // EOP
    return b->fail ? -1 : 0;
}


typedef struct {
    printer_io_t io;
    int dpi, paper;
    int paper_w, paper_h, margin_x, margin_y, line_size, img_w, num_lines;
    int src_w, src_h, bpp, next_y, out_rows;
    unsigned block_size, pages;
    bool open, failed, link_dead, reserved, fit, ack_data, has_prev_line;
    capt_v1_status_t st;
    scoa_buf_t scoa;
    uint8_t *curr_line, *prev_line;
    scoa_run_t *runs;
    int16_t *err_cur, *err_nxt;
} capt_v1_job_t;

static bool v1_cancelled(const capt_v1_job_t *j)
{
    return j->io.stopped && j->io.stopped(j->io.ctx);
}

static int v1_fail(capt_v1_job_t *j, const char *why, uint16_t cmd)
{
    if (!j->failed && j->io.note)
        j->io.note(j->io.ctx, why, cmd, j->st.basic);
    j->failed = true;
    return -1;
}

static int v1_raw_write(capt_v1_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0) {
        j->link_dead = true;
        v1_fail(j, "usb-write", 0);
    }
    return j->failed ? -1 : 0;
}

#ifdef ESP_PLATFORM
#define CAPT_V1_WRITE_BLOCK 1024
#else
#define CAPT_V1_WRITE_BLOCK 4096
#endif

static int v1_send(capt_v1_job_t *j, uint16_t cmd, const void *payload, size_t len)
{
    uint8_t hdr[4];
    put_le16(hdr + 0, cmd);
    put_le16(hdr + 2, (uint16_t)(4u + len));
    uint8_t block[CAPT_V1_WRITE_BLOCK];
    size_t total = 4u + len, sent = 0;
    while (sent < total) {
        size_t n = total - sent;
        if (n > sizeof(block))
            n = sizeof(block);
        for (size_t i = 0; i < n; i++) {
            size_t at = sent + i;
            block[i] = at < 4 ? hdr[at] : ((const uint8_t *)payload)[at - 4];
        }
        if (v1_raw_write(j, block, n))
            return -1;
        sent += n;
    }
    return 0;
}

static int v1_sendrecv(capt_v1_job_t *j, uint16_t cmd, const void *payload, size_t len,
                       uint8_t *reply, size_t cap, size_t *reply_len)
{
    if (reply_len)
        *reply_len = 0;
    if (v1_send(j, cmd, payload, len))
        return -1;
    if (!j->io.read)
        return 0;

    uint8_t rx[256];
    size_t got = 0;
    int stale = 0;
again:
    while (got < 6) {
        int r = j->io.read(j->io.ctx, rx + got, sizeof(rx) - got, CAPT_IO_TIMEOUT_MS);
        if (r <= 0) {
            j->link_dead = true;
            return v1_fail(j, "no-reply", cmd);
        }
        got += (size_t)r;
    }
    if (get_le16(rx) != cmd) {
        if (++stale > CAPT_STALE_REPLIES)
            return v1_fail(j, "bad-reply", cmd);
        got = 0;
        goto again;
    }

    uint16_t wlen = get_le16(rx + 2);
    if (wlen < 6 || wlen > sizeof(rx) || got > wlen)
        return v1_fail(j, "bad-reply", cmd);
    while (got < wlen) {
        int r = j->io.read(j->io.ctx, rx + got, wlen - got, CAPT_IO_TIMEOUT_MS);
        if (r <= 0) {
            j->link_dead = true;
            return v1_fail(j, "no-reply", cmd);
        }
        got += (size_t)r;
    }

    size_t plen = got - 4u;
    if (reply && cap && plen) {
        size_t copy = plen < cap ? plen : cap;
        memcpy(reply, rx + 4, copy);
    }
    if (reply_len)
        *reply_len = plen;
    return 0;
}

static int v1_get_xstatus(capt_v1_job_t *j, size_t *out_plen)
{
    uint8_t buf[64] = {0};
    size_t plen = 0;
    if (v1_sendrecv(j, CAPT_V1_GET_XSTATUS, NULL, 0, buf, sizeof(buf), &plen))
        return -1;
    if (out_plen)
        *out_plen = plen;
    if (plen >= 1) j->st.basic = buf[0];
    if (plen >= 2) j->st.changed = buf[1];
    if (plen >= 3) j->st.aux = buf[2];
    if (plen >= 4) j->st.controller = buf[3];
    if (plen >= 5) j->st.paper_avail = buf[4];
    if (plen >= 8) j->st.engine = get_le16(buf + 6);
    if (plen >= 10) j->st.start = get_le16(buf + 8);
    if (plen >= 12) j->st.printing = get_le16(buf + 10);
    if (plen >= 14) j->st.shipped = get_le16(buf + 12);
    if (plen >= 16) j->st.printed = get_le16(buf + 14);
    return 0;
}

static const char *v1_engine_problem(const capt_v1_job_t *j)
{
    if (j->ack_data)
        return NULL;
    uint16_t e = j->st.engine;
    return (e & CAPT_ENG_DOOR) ? "door-open" :
           (e & CAPT_ENG_JAM) ? "paper-jam" :
           (e & CAPT_ENG_NO_CARTRIDGE) ? "no-cartridge" :
           (e & CAPT_ENG_SERVICE) ? "service-call" : NULL;
}

static bool v1_clear_error_needed(const capt_v1_status_t *st)
{
    return (st->controller & (CAPT_V1_CTL_VIDEO_ERR | CAPT_V1_CTL_REJECTED | CAPT_V1_CTL_ENG_COMM)) != 0 ||
           (st->engine & CAPT_V1_ENG_MISPRINT) != 0 ||
           (st->basic & CAPT_V1_BAS_ERROR_BIT) != 0;
}

static bool v1_is_printing(const capt_v1_status_t *st)
{
    return (st->aux & (CAPT_V1_AUX_PAPER_DELIVERY | CAPT_V1_AUX_SAFE_TIMER)) != 0 ||
           (((st->basic & CAPT_V1_BAS_OFFLINE) == 0) && st->start != st->printing) ||
           (st->engine & CAPT_V1_ENG_CLEANING) != 0;
}

static int v1_exec_cmd(capt_v1_job_t *j, uint16_t cmd)
{
    uint8_t rep[8] = {0};
    size_t n = 0;
    if (v1_sendrecv(j, cmd, NULL, 0, rep, sizeof(rep), &n))
        return -1;
    if (!j->ack_data && (!n || rep[0] != 0))
        return v1_fail(j, "cmd-rejected", cmd);
    return 0;
}

static int v1_clear_error(capt_v1_job_t *j)
{
    if (v1_exec_cmd(j, CAPT_CLEAR_ERROR) || v1_exec_cmd(j, CAPT_DISCARD_DATA))
        return -1;
    if ((j->st.engine & CAPT_V1_ENG_MISPRINT) && v1_exec_cmd(j, CAPT_CLEAR_MISPRINT))
        return -1;
    if ((j->st.controller & CAPT_V1_CTL_ENG_COMM) && v1_exec_cmd(j, CAPT_V1_RESET_ENGINE))
        return -1;
    return 0;
}

static void v1_release(capt_v1_job_t *j)
{
    if (!j->reserved || j->link_dead)
        return;
    bool failed = j->failed;
    j->failed = false;
    (void)v1_sendrecv(j, CAPT_GO_OFFLINE, NULL, 0, NULL, 0, NULL);
    (void)v1_sendrecv(j, CAPT_JOB_END, NULL, 0, NULL, 0, NULL);
    j->failed = failed;
    j->reserved = false;
}

static void v1_free(capt_v1_job_t *j)
{
    if (!j)
        return;
    free(j->scoa.buf);
    free(j->curr_line);
    free(j->prev_line);
    free(j->runs);
    free(j->err_cur);
    free(j->err_nxt);
    free(j);
}

static int v1_flush_chunk(capt_v1_job_t *j, size_t nbytes)
{
    if (!nbytes)
        return 0;
    if (j->ack_data) {
        if (v1_sendrecv(j, CAPT_PRINT_DATA, j->scoa.buf, nbytes, NULL, 0, NULL))
            return -1;
    } else {
        int tries = 0;
        for (; tries < CAPT_POLL_RETRIES; tries++) {
            uint8_t bs[8] = {0};
            size_t n = 0;
            if (v1_sendrecv(j, CAPT_CHKSTATUS, NULL, 0, bs, sizeof(bs), &n))
                return -1;
            if (bs[0] & CAPT_V1_BAS_NOT_READY) {
                (void)v1_get_xstatus(j, NULL);
                const char *why = v1_engine_problem(j);
                if (!why && ((j->st.engine & CAPT_V1_ENG_NO_PAPER) || !j->st.paper_avail ||
                             (j->st.controller & CAPT_V1_CTL_REJECTED)))
                    why = "out-of-paper";
                return v1_fail(j, why ? why : "not-ready", CAPT_CHKSTATUS);
            }
            if (!(bs[0] & CAPT_V1_BAS_IM_DATA_BUSY))
                break;
            if (v1_cancelled(j))
                return -1;
            poll_sleep();
        }
        if (tries == CAPT_POLL_RETRIES)
            return v1_fail(j, "stays-busy", CAPT_CHKSTATUS);
        if (v1_send(j, CAPT_PRINT_DATA, j->scoa.buf, nbytes))
            return -1;
    }
    if (nbytes < j->scoa.len)
        memmove(j->scoa.buf, j->scoa.buf + nbytes, j->scoa.len - nbytes);
    j->scoa.len -= nbytes;
    return 0;
}

static int v1_push_row(capt_v1_job_t *j, const uint8_t *packed)
{
    if (packed)
        memcpy(j->curr_line, packed, (size_t)j->line_size);
    else
        memset(j->curr_line, 0, (size_t)j->line_size);

    if (scoa_encode_line(&j->scoa, j->curr_line, j->has_prev_line ? j->prev_line : NULL,
                         (size_t)j->line_size, j->runs))
        return v1_fail(j, "scoa-overflow", CAPT_PRINT_DATA);

    uint8_t *tmp = j->prev_line;
    j->prev_line = j->curr_line;
    j->curr_line = tmp;
    j->has_prev_line = true;

    while (j->scoa.len >= j->block_size) {
        if (v1_flush_chunk(j, j->block_size))
            return -1;
    }
    return 0;
}

static void *v1_job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    if (!io->read) {
        if (io->note)
            io->note(io->ctx, "no-backchannel", 0, 0);
        return NULL;
    }

    capt_v1_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->fit = dpi != CAPT_DPI;
    j->dpi = CAPT_DPI;
    j->paper = paper;
    // Exact 600-dpi CAPT v1 hardware media & image tables from captppd genmedia.py
    if (paper == 0) { // A4
        j->paper_w = 4960;
        j->paper_h = 7014;
        j->line_size = 596; // 4768 px (multiple of 4 bytes)
        j->num_lines = 6784; // multiple of 32 lines
    } else { // Letter
        j->paper_w = 5100;
        j->paper_h = 6600;
        j->line_size = 612; // 4896 px (multiple of 4 bytes)
        j->num_lines = 6368; // multiple of 32 lines
    }
    j->margin_x = 47; // 2.0 mm @ 600 dpi
    j->margin_y = 84; // 3.556 mm @ 600 dpi
    j->img_w = j->line_size * 8;
    j->block_size = CAPT_V1_DEFAULT_BLOCK;

    j->scoa.cap = CAPT_V1_MAX_BLOCK + 2048u;
    j->scoa.buf = malloc(j->scoa.cap);
    j->curr_line = malloc((size_t)j->line_size);
    j->prev_line = malloc((size_t)j->line_size);
    j->runs = malloc((size_t)j->line_size * sizeof(*j->runs));
    j->err_cur = calloc((size_t)(j->img_w + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->img_w + 2), sizeof(int16_t));
    if (!j->scoa.buf || !j->curr_line || !j->prev_line || !j->runs || !j->err_cur || !j->err_nxt) {
        v1_free(j);
        return NULL;
    }

    uint8_t info[32] = {0};
    size_t info_len = 0, xlen = 0;
    if (v1_sendrecv(j, CAPT_IDENT, NULL, 0, info, sizeof(info), &info_len))
        goto fail;
    if (info_len >= 8) {
        unsigned bs = get_le16(info + 6) & ~1u;
        if (bs >= 512u && bs <= CAPT_V1_MAX_BLOCK)
            j->block_size = bs;
    }
    if (v1_get_xstatus(j, &xlen))
        goto fail;
    j->ack_data = xlen < 16u;

    uint8_t rrep[8] = {0};
    size_t rlen = 0;
    if (v1_sendrecv(j, CAPT_JOB_BEGIN, NULL, 0, rrep, sizeof(rrep), &rlen))
        goto fail;
    if (!j->ack_data && (!rlen || (rrep[0] != 0))) {
        v1_fail(j, "reserve-refused", CAPT_JOB_BEGIN);
        goto fail;
    }
    j->reserved = true;

    if (!j->ack_data) {
        if (v1_get_xstatus(j, NULL))
            goto fail;
        if (j->st.basic & CAPT_V1_BAS_UNIT_FREE) {
            j->reserved = false;
            v1_fail(j, "reserve-refused", CAPT_JOB_BEGIN);
            goto fail;
        }
        const char *why = v1_engine_problem(j);
        if (why) {
            v1_fail(j, why, CAPT_JOB_BEGIN);
            goto fail;
        }
        if (v1_clear_error_needed(&j->st)) {
            if (v1_clear_error(j) || v1_get_xstatus(j, NULL))
                goto fail;
            if (j->st.basic & CAPT_V1_BAS_ERROR_BIT) {
                v1_fail(j, "error-stays", CAPT_CLEAR_ERROR);
                goto fail;
            }
        }
    }
    return j;

fail:
    v1_release(j);
    v1_free(j);
    return NULL;
}

static int v1_page_begin(void *job, int src_w, int src_h, int bpp)
{
    capt_v1_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;

    if (!j->ack_data) {
        int i = 0;
        for (; i < CAPT_POLL_RETRIES; i++) {
            if (v1_get_xstatus(j, NULL))
                return -1;
            const char *why = v1_engine_problem(j);
            if (why)
                return v1_fail(j, why, CAPT_V1_GET_XSTATUS);
            if (v1_clear_error_needed(&j->st)) {
                if (v1_clear_error(j) || v1_get_xstatus(j, NULL))
                    return -1;
                if (j->st.basic & CAPT_V1_BAS_ERROR_BIT)
                    return v1_fail(j, "error-stays", CAPT_CLEAR_ERROR);
            }
            if ((j->st.engine & CAPT_V1_ENG_NO_PAPER) || j->st.paper_avail == 0)
                return v1_fail(j, "out-of-paper", CAPT_V1_GET_XSTATUS);
            if (!(j->st.basic & (CAPT_V1_BAS_NOT_READY | CAPT_V1_BAS_CMD_BUSY)))
                break;
            if (v1_cancelled(j))
                return -1;
            poll_sleep();
        }
        if (i == CAPT_POLL_RETRIES)
            return v1_fail(j, "stays-busy", CAPT_V1_GET_XSTATUS);
    }

    if (j->ack_data || (j->st.basic & CAPT_V1_BAS_OFFLINE) || j->st.start != (uint16_t)j->pages) {
        uint8_t online8[8] = {
            0xEE, 0xDB, 0xEA, 0xAD,
            (uint8_t)j->pages, (uint8_t)(j->pages >> 8),
            0x00, 0x00,
        };
        uint8_t rep[8] = {0};
        size_t rlen = 0;
        if (v1_sendrecv(j, CAPT_GO_ONLINE, online8, sizeof(online8), rep, sizeof(rep), &rlen))
            return -1;
        if (!j->ack_data) {
            if (!rlen || rep[0] != 0 || v1_get_xstatus(j, NULL))
                return v1_fail(j, "online-refused", CAPT_GO_ONLINE);
            if (j->st.basic & CAPT_V1_BAS_OFFLINE)
                return v1_fail(j, "stays-offline", CAPT_GO_ONLINE);
        }
    }

    uint8_t page_parms[34] = {
        0x00, 0x00,
        0xFC, 0x03, // TargetModel = 0x03fc (CAPT v1)
        capt_paper_codes[j->paper],
        0x01,
        0x01,       // InputSlot = 1
        0x00,
        0x1F, 0x1F, 0x1F, 0x1F, // TonerDensity = Normal (0x1f)
        0x00,       // Mode = PlainPaper
        0x11,       // Resolution = RES_600
        0x03, 0x01, 0x01, 0x01,
        0x02,       // SmoothEnable = true
        0x00,       // TonerSaving = false
        0x00, 0x00,
    };
    put_le16(page_parms + 22, (uint16_t)j->margin_x);
    put_le16(page_parms + 24, (uint16_t)j->margin_y);
    put_le16(page_parms + 26, (uint16_t)j->line_size);
    put_le16(page_parms + 28, (uint16_t)j->num_lines);
    put_le16(page_parms + 30, (uint16_t)j->paper_w);
    put_le16(page_parms + 32, (uint16_t)j->paper_h);

    if (j->ack_data) {
        if (v1_sendrecv(j, CAPT_SET_PARM_PAGE, page_parms, sizeof(page_parms), NULL, 0, NULL) ||
            v1_sendrecv(j, CAPT_SET_PARM_1, NULL, 0, NULL, 0, NULL))
            return -1;
    } else {
        if (v1_send(j, CAPT_SET_PARM_PAGE, page_parms, sizeof(page_parms)) ||
            v1_send(j, CAPT_SET_PARM_1, NULL, 0))
            return -1;
    }

    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->out_rows = 0;
    j->has_prev_line = false;
    j->scoa.len = 0;
    j->scoa.video_size = 0;
    j->scoa.fail = false;
    memset(j->err_cur, 0, (size_t)(j->img_w + 2) * sizeof(int16_t));
    memset(j->err_nxt, 0, (size_t)(j->img_w + 2) * sizeof(int16_t));
    return 0;
}

static int v1_render_fit_row(capt_v1_job_t *j, const uint8_t *px)
{
    uint8_t row_bits[CAPT_V1_MAX_LINE_BYTES];
    memset(row_bits, 0, (size_t)j->line_size);
    memset(j->err_nxt, 0, (size_t)(j->img_w + 2) * sizeof(int16_t));
    for (int x = 0; x < j->img_w; x++) {
        int sx = (int)(((long long)x * j->src_w) / j->img_w);
        const uint8_t *p = px + (size_t)sx * (size_t)j->bpp;
        int lum = j->bpp == 1 ? p[0] : (int)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
        int val = lum + j->err_cur[x + 1];
        if (val < 0) val = 0;
        else if (val > 255) val = 255;
        bool black = val < 128;
        int qerr = val - (black ? 0 : 255);
        j->err_cur[x + 2] += (int16_t)((qerr * 7) / 16);
        j->err_nxt[x + 0] += (int16_t)((qerr * 3) / 16);
        j->err_nxt[x + 1] += (int16_t)((qerr * 5) / 16);
        j->err_nxt[x + 2] += (int16_t)(qerr / 16);
        if (black) row_bits[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
    }
    int16_t *tmp = j->err_cur;
    j->err_cur = j->err_nxt;
    j->err_nxt = tmp;
    j->out_rows++;
    return v1_push_row(j, row_bits);
}

static int v1_page_line(void *job, int y, const uint8_t *px)
{
    capt_v1_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (j->fit) {
        int first = (int)(((long long)y * j->num_lines) / j->src_h);
        int end = (int)(((long long)(y + 1) * j->num_lines) / j->src_h);
        for (int row = first; row < end; row++) {
            if (px) {
                if (v1_render_fit_row(j, px))
                    return -1;
            } else {
                if (v1_push_row(j, NULL))
                    return -1;
                j->out_rows++;
            }
        }
        return 0;
    }
    if (y < j->margin_y || y >= j->margin_y + j->num_lines)
        return 0;

    if (!px || j->src_w <= j->margin_x) {
        memset(j->err_cur, 0, (size_t)(j->img_w + 2) * sizeof(int16_t));
        return v1_push_row(j, NULL);
    }

    uint8_t row_bits[CAPT_V1_MAX_LINE_BYTES];
    memset(row_bits, 0, (size_t)j->line_size);
    memset(j->err_nxt, 0, (size_t)(j->img_w + 2) * sizeof(int16_t));
    int limit = j->src_w - j->margin_x;
    if (limit > j->img_w)
        limit = j->img_w;
    for (int x = 0; x < limit; x++) {
        const uint8_t *p = px + (size_t)(x + j->margin_x) * (size_t)j->bpp;
        int lum = j->bpp == 1 ? p[0] : (int)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
        int val = lum + j->err_cur[x + 1];
        if (val < 0) val = 0;
        else if (val > 255) val = 255;
        bool black = val < 128;
        int qerr = val - (black ? 0 : 255);
        j->err_cur[x + 2] += (int16_t)((qerr * 7) / 16);
        j->err_nxt[x + 0] += (int16_t)((qerr * 3) / 16);
        j->err_nxt[x + 1] += (int16_t)((qerr * 5) / 16);
        j->err_nxt[x + 2] += (int16_t)(qerr / 16);
        if (black) row_bits[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
    }
    int16_t *tmp = j->err_cur;
    j->err_cur = j->err_nxt;
    j->err_nxt = tmp;
    return v1_push_row(j, row_bits);
}

static int v1_page_end(void *job)
{
    capt_v1_job_t *j = job;
    if (!j->open || j->failed)
        return -1;

    int delivered = j->fit ? j->out_rows :
        (j->next_y > j->margin_y ? j->next_y - j->margin_y : 0);
    if (delivered > j->num_lines)
        delivered = j->num_lines;
    for (int y = delivered; y < j->num_lines; y++) {
        if (v1_push_row(j, NULL))
            return -1;
    }
    if (scoa_encode_eop(&j->scoa))
        return v1_fail(j, "scoa-overflow", CAPT_PRINT_DATA);
    if (v1_flush_chunk(j, j->scoa.len))
        return -1;
    if (j->ack_data ? v1_sendrecv(j, CAPT_SET_PARM_2, NULL, 0, NULL, 0, NULL)
                    : v1_send(j, CAPT_SET_PARM_2, NULL, 0))
        return -1;

    j->open = false;
    j->pages++;

    if (!j->ack_data) {
        int i = 0;
        for (; i < CAPT_COMPLETE_RETRIES; i++) {
            if (v1_get_xstatus(j, NULL))
                return -1;
            const char *why = v1_engine_problem(j);
            if (!why && (j->st.controller & CAPT_V1_CTL_VIDEO_ERR))
                why = "video-data-error";
            if (!why && ((j->st.controller & CAPT_V1_CTL_REJECTED) ||
                         (j->st.engine & CAPT_V1_ENG_NO_PAPER) || !j->st.paper_avail))
                why = "out-of-paper";
            if (why)
                return v1_fail(j, why, CAPT_SET_PARM_2);
            if (!v1_is_printing(&j->st))
                return 0;
            if (v1_cancelled(j))
                return -1;
            poll_sleep();
        }
        return v1_fail(j, "page-not-printed", CAPT_SET_PARM_2);
    }
    return 0;
}

static int v1_job_end(void *job)
{
    capt_v1_job_t *j = job;
    bool cancelled = v1_cancelled(j);
    if (!cancelled && j->open && v1_page_end(j))
        j->failed = true;

    v1_release(j);

    if (!cancelled && !j->failed && j->io.sync && j->io.sync(j->io.ctx, NULL) < 0)
        j->failed = true;
    int rc = j->failed ? -1 : 0;
    v1_free(j);
    return rc;
}

static int v1_test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w);
    if (!row)
        return -1;
    void *j = v1_job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = v1_page_begin(j, w, h, 1);
    for (int y = 0; y < h && !rc; y++) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w);
            for (int x = w / 8; x < w - w / 8; x++) {
                if (y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 || x < w / 8 + dpi / 16 ||
                    x >= w - w / 8 - dpi / 16)
                    row[x] = 0;
                else if (y > h / 2 && y < h / 2 + dpi / 3)
                    row[x] = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
            }
            px = row;
        }
        rc = v1_page_line(j, y, px);
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = v1_page_end(j);
    free(row);
    int end = v1_job_end(j);
    return rc || end ? -1 : 0;
}

const printer_driver_t canon_capt_v1_driver = {
    .id = "canon-capt-v1",
    .make_model = "Canon LBP-810 / 1120 / 1210 / 3200 CAPT v1",
    .usb_mfg = "Canon",
    .usb_mdl = "LBP-1120",
    .usb_vid = 0x04a9,
    .usb_pid = 0x262b,
    .color = false,
    .scanner = false,
    .resolutions = {300, CAPT_DPI},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 2,
    .margin_left = 200,
    .margin_right = 200,
    .margin_top = 356,
    .margin_bottom = 356,
    .job_begin = v1_job_begin,
    .page_begin = v1_page_begin,
    .page_line = v1_page_line,
    .page_end = v1_page_end,
    .job_end = v1_job_end,
    .test_page = v1_test_page,
};