// Canon LBP2900 / LBP2900+ / LBP3000 CAPT (v2/v3) streaming printer driver.
// Clean-room MIT implementation of bidirectional CAPT command/status packets,
// Floyd-Steinberg 1-bpp dithering, and Hi-SCoA band compression.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "capt_diag.h"

#ifdef ESP_PLATFORM
#define CAPT_DIAG(stage, a, b) usb_diag_capt_event((stage), (a), (b))
#else
#define CAPT_DIAG(stage, a, b) ((void)0)
#endif

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#include <unistd.h>
#endif
#define CAPT_DPI 600
#define CAPT_MARGIN_HMM 500
#define CAPT_MARGIN_DOTS 118
#define CAPT_BAND_LINES 70
#define CAPT_DATA_CHUNK 0xFF00
#define CAPT_IO_TIMEOUT_MS 15000
#define CAPT_STALE_REPLIES 8
#define CAPT_POLL_MS 20
#ifndef CAPT_POLL_SLEEP_US
#define CAPT_POLL_SLEEP_US (CAPT_POLL_MS * 1000)
#endif
#define CAPT_POLL_RETRIES (60000 / CAPT_POLL_MS)
#define CAPT_COMPLETE_RETRIES (120000 / CAPT_POLL_MS)
#define CAPT_FULL_STATUS_BYTES 36
// capt_send assembles each packet in a stack block before handing it to the
// transport. The wire bytes do not depend on the block size; the ESP print
// task runs on a 16 KB stack, so keep the block small there.
#ifdef ESP_PLATFORM
#define CAPT_WRITE_BLOCK 1024
#else
#define CAPT_WRITE_BLOCK 4096
#endif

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

typedef struct {
    bool xstatus_only;
    bool skip_gpio_pre;
    bool send_lbp3000_setup;
    bool send_lbp6000_setup;
    bool official_data;
    uint16_t band_lines;
    uint16_t margin_x;
    uint16_t margin_y;
    uint8_t parm_id0;
    uint8_t parm_id1;
    uint8_t media_type;
} capt_variant_t;

static const capt_variant_t v_lbp2900 = {
    .xstatus_only = false,
    .skip_gpio_pre = false,
    .send_lbp3000_setup = false,
    .send_lbp6000_setup = false,
    .parm_id0 = 0x30,
    .parm_id1 = 0x2A,
    .media_type = 0x00,
};

static const capt_variant_t v_lbp3000 = {
    .xstatus_only = false,
    .skip_gpio_pre = true,
    .send_lbp3000_setup = true,
    .send_lbp6000_setup = false,
    .official_data = true,
    .band_lines = 128,
    .margin_x = 96,
    .margin_y = 120,
    .parm_id0 = 0x30,
    .parm_id1 = 0x2A,
    .media_type = 0x00,
};

static const capt_variant_t v_lbp3010 = {
    .xstatus_only = true,
    .skip_gpio_pre = false,
    .send_lbp3000_setup = false,
    .send_lbp6000_setup = false,
    .parm_id0 = 0xBA,
    .parm_id1 = 0x09,
    .media_type = 0x01,
};

static const capt_variant_t v_lbp6000 = {
    .xstatus_only = true,
    .skip_gpio_pre = false,
    .send_lbp3000_setup = false,
    .send_lbp6000_setup = true,
    .parm_id0 = 0xBA,
    .parm_id1 = 0x09,
    .media_type = 0x01,
};

// Status-bit meanings follow this repository's validated mapping. The reference
// driver reads bit 7 as a latched error, bit 4 as offline and bit 2 as busy;
// here bit 7 stays busy, bit 4 stays uninit and bit 2 stays buffer-full. Bit 9
// was never interpreted here, so the reference's "input needed" meaning is
// added rather than remapped.
#define CAPT_FL_NEED_INPUT (1u << 9)
#define CAPT_FL_XSTATUS_CHNG (1u << 8)
#define CAPT_FL_BUSY (1u << 7)
#define CAPT_FL_UNINIT1 (1u << 5)
#define CAPT_FL_UNINIT2 (1u << 4)
// Defined for completeness: the reference handshake drops the buffer-full wait.
#define CAPT_FL_BUFFERFULL (1u << 2)
#define CAPT_FL_NOPAPER1 (1u << 1)

#define CAPT_FL1_NOPAPER2 (1u << 14)
#define CAPT_FL1_PROCESSING1 (1u << 7)
#define CAPT_FL1_PRINTING (1u << 2)

#define CAPT_ENG_DOOR (1u << 14)
#define CAPT_ENG_NO_CARTRIDGE (1u << 13)
#define CAPT_ENG_JAM (1u << 8)
#define CAPT_ENG_SERVICE (1u << 1)

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const uint8_t capt_paper_codes[] = {0x02, 0x0D};

typedef struct {
    uint16_t status0;
    uint16_t status1;
    uint16_t status2;
    uint16_t status3;
    uint16_t status4;
    uint16_t page_decoding;
    uint16_t page_printing;
    uint16_t page_out;
    uint16_t page_completed;
    uint16_t page_received;
} capt_status_t;

typedef struct {
    printer_io_t io;
    const capt_variant_t *var;
    int dpi, paper;
    int paper_w, paper_h;
    int line_size, img_w, num_lines;
    int band_lines, margin_x, margin_y;
    int src_w, src_h, bpp, next_y;
    int out_rows;
    uint16_t job_id;
    unsigned band_row, data_pkts, pages;
    bool open, failed;
    bool link_dead;
    bool reserved;
    uint16_t base_page;
    bool fit;
    bool ack_data;
    bool official_data;
    unsigned status_bytes;
    capt_status_t st;
    uint8_t *band_buf;
    uint8_t *comp_buf;
    size_t comp_cap;
    int16_t *err_cur, *err_nxt;
} capt_job_t;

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

static uint16_t get_bcd16(const uint8_t *p)
{
    unsigned d1 = (p[0] >> 4) & 0x0Fu;
    unsigned d0 = p[0] & 0x0Fu;
    if (p[1] != 0 || d1 > 9 || d0 > 9)
        return get_le16(p);
    return (uint16_t)(d1 * 10u + d0);
}

static void poll_sleep(void)
{
    if (!CAPT_POLL_SLEEP_US)
        return;
#ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(CAPT_POLL_MS));
#else
    usleep(CAPT_POLL_SLEEP_US);
#endif
}

static bool capt_cancelled(const capt_job_t *j)
{
    return j->io.stopped && j->io.stopped(j->io.ctx);
}

static int capt_fail(capt_job_t *j, const char *why, uint16_t cmd)
{
    if (!j->failed && j->io.note)
        j->io.note(j->io.ctx, why, cmd, j->st.status0);
    j->failed = true;
    return -1;
}

static int raw_write(capt_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0) {
        j->link_dead = true;
        capt_fail(j, "usb-write", 0);
    }
    return j->failed ? -1 : 0;
}

static int capt_send(capt_job_t *j, uint16_t cmd, const void *payload, size_t len)
{
    uint8_t hdr[4];
    put_le16(hdr + 0, cmd);
    put_le16(hdr + 2, (uint16_t)(4u + len));
    uint8_t block[CAPT_WRITE_BLOCK];
    size_t total = 4u + len, sent = 0;
    while (sent < total) {
        size_t n = total - sent;
        if (n > sizeof(block))
            n = sizeof(block);
        for (size_t i = 0; i < n; i++) {
            size_t at = sent + i;
            block[i] = at < 4 ? hdr[at] : ((const uint8_t *)payload)[at - 4];
        }
        if (raw_write(j, block, n)) {
            CAPT_DIAG(CAPT_DIAG_SEND, cmd, -1);
            return -1;
        }
        sent += n;
    }
    return 0;
}

static int capt_sendrecv(capt_job_t *j, uint16_t cmd, const void *payload, size_t len,
                         uint8_t *reply, size_t cap, size_t *reply_len);

static int capt_send_multi2(capt_job_t *j, const uint8_t *p0, size_t n0, const uint8_t *p1, size_t n1)
{
    size_t inner = (4u + n0) + (4u + n1) + 4u + 4u;
    uint8_t pkt[4 + 4 + 64 + 4 + 16 + 4 + 4];
    if (4u + inner > sizeof(pkt))
        return -1;
    size_t pos = 0;
    put_le16(pkt + pos, CAPT_SET_PARMS);
    put_le16(pkt + pos + 2, (uint16_t)(4u + inner));
    pos += 4;

    put_le16(pkt + pos, CAPT_SET_PARM_PAGE);
    put_le16(pkt + pos + 2, (uint16_t)(4u + n0));
    pos += 4;
    if (n0) {
        memcpy(pkt + pos, p0, n0);
        pos += n0;
    }

    put_le16(pkt + pos, CAPT_SET_PARM_HISCOA);
    put_le16(pkt + pos + 2, (uint16_t)(4u + n1));
    pos += 4;
    if (n1) {
        memcpy(pkt + pos, p1, n1);
        pos += n1;
    }

    put_le16(pkt + pos, CAPT_SET_PARM_1);
    put_le16(pkt + pos + 2, 4u);
    pos += 4;

    put_le16(pkt + pos, CAPT_SET_PARM_2);
    put_le16(pkt + pos + 2, 4u);
    pos += 4;

    if (j->ack_data ? capt_sendrecv(j, CAPT_SET_PARMS, pkt + 4, pos - 4, NULL, 0, NULL)
                    : raw_write(j, pkt, pos)) {
        CAPT_DIAG(CAPT_DIAG_SEND, CAPT_SET_PARMS, -1);
        return -1;
    }
    return 0;
}

static int capt_sendrecv(capt_job_t *j, uint16_t cmd, const void *payload, size_t len, uint8_t *reply, size_t cap,
                         size_t *reply_len)
{
    if (reply_len)
        *reply_len = 0;
    if (capt_send(j, cmd, payload, len))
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
            CAPT_DIAG(r == 0 ? CAPT_DIAG_TIMEOUT : CAPT_DIAG_READ, cmd, r);
            j->link_dead = true;
            return capt_fail(j, "no-reply", cmd);
        }
        got += (size_t)r;
    }
    if (get_le16(rx) != cmd) {
        CAPT_DIAG(CAPT_DIAG_OPCODE, cmd, (int)get_le16(rx));
        if (++stale > CAPT_STALE_REPLIES) {
            j->link_dead = true;
            return capt_fail(j, "bad-reply", cmd);
        }
        got = 0;
        goto again;
    }

    uint16_t wlen = get_le16(rx + 2);
    uint16_t blen = (cmd == CAPT_IDENT) ? get_bcd16(rx + 2) : wlen;
    for (;;) {
        if (got == wlen)
            break;
        if (got == blen) {
            if (wlen > blen && wlen <= sizeof(rx)) {
                // printer_io_t.read returns >0 bytes, 0 on timeout and <0 on a
                // link error. The reference tells the two apart with errno,
                // which the ESP-IDF transports never set.
                int tr = j->io.read(j->io.ctx, rx + got, wlen - got, 25);
                if (tr > 0) {
                    got += (size_t)tr;
                    blen = wlen;
                    continue;
                }
                if (tr < 0) {
                    j->link_dead = true;
                    return capt_fail(j, "no-reply", cmd);
                }
            }
            break;
        }
        uint16_t target = (wlen > got && blen > got) ? (blen < wlen ? blen : wlen) : (wlen > got ? wlen : blen);
        if (target < 6 || target < got || target > sizeof(rx) || got == sizeof(rx)) {
            CAPT_DIAG(CAPT_DIAG_LENGTH, cmd, (int)got);
            // The declared length does not match what arrived, so the stream is
            // desynchronised and nothing after this can be framed safely.
            j->link_dead = true;
            return capt_fail(j, "bad-reply", cmd);
        }
        int r = j->io.read(j->io.ctx, rx + got, sizeof(rx) - got, CAPT_IO_TIMEOUT_MS);
        if (r <= 0) {
            j->link_dead = true;
            return capt_fail(j, "no-reply", cmd);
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

static void decode_status(capt_status_t *st, const uint8_t *p, size_t n)
{
    if (n >= 2)
        st->status0 = get_le16(p + 0);
    if (n >= 10)
        st->status1 = get_le16(p + 8);
    if (n >= 12)
        st->status2 = get_le16(p + 10);
    if (n >= 14)
        st->status3 = get_le16(p + 12);
    if (n >= 16)
        st->page_decoding = get_le16(p + 14);
    if (n >= 18)
        st->page_printing = get_le16(p + 16);
    if (n >= 20)
        st->page_out = get_le16(p + 18);
    if (n >= 22)
        st->page_completed = get_le16(p + 20);
    if (n >= 26)
        st->status4 = get_le16(p + 24);
    if (n >= 36)
        st->page_received = get_le16(p + 34);
}

static int capt_poll_status_cmd(capt_job_t *j, uint16_t cmd)
{
    uint8_t buf[128];
    size_t plen = 0;
    if (capt_sendrecv(j, cmd, NULL, 0, buf, sizeof(buf), &plen))
        return -1;
    j->status_bytes = (unsigned)plen;
    decode_status(&j->st, buf, plen);
    return 0;
}

static int capt_get_xstatus(capt_job_t *j)
{
    if (j->var->xstatus_only)
        return capt_poll_status_cmd(j, CAPT_CHKXSTATUS);
    if (capt_poll_status_cmd(j, CAPT_CHKSTATUS))
        return -1;
    if (!j->io.read)
        return 0;
    if (j->st.status0 & CAPT_FL_XSTATUS_CHNG)
        return capt_poll_status_cmd(j, CAPT_CHKXSTATUS);
    return 0;
}

static int capt_get_counters(capt_job_t *j)
{
    return capt_poll_status_cmd(j, CAPT_CHKXSTATUS);
}

static int capt_classify(capt_job_t *j)
{
    if (!j->io.read)
        return 0;
    if (capt_get_counters(j))
        return -1;
    j->ack_data = j->status_bytes < CAPT_FULL_STATUS_BYTES;
    return 0;
}

static const char *capt_engine_problem(const capt_job_t *j)
{
    uint16_t e = j->st.status3;
    return j->ack_data ? NULL : e & CAPT_ENG_DOOR ? "door-open" : e & CAPT_ENG_JAM ? "paper-jam" :
           e & CAPT_ENG_NO_CARTRIDGE ? "no-cartridge" : e & CAPT_ENG_SERVICE ? "service-call" : NULL;
}

static int capt_wait_ready(capt_job_t *j)
{
    if (!j->io.read)
        return 0;
    uint16_t cmd = j->var->xstatus_only ? CAPT_CHKXSTATUS : CAPT_CHKSTATUS;
    for (int i = 0; i < CAPT_POLL_RETRIES; i++) {
        if (capt_poll_status_cmd(j, cmd))
            return -1;
        if (j->ack_data || !(j->st.status0 & CAPT_FL_BUSY))
            return 0;
        if (capt_cancelled(j))
            return -1;
        poll_sleep();
    }
    CAPT_DIAG(CAPT_DIAG_WAIT_READY, cmd, (int)j->st.status0);
    return capt_fail(j, "stays-busy", cmd);
}

static int capt_go_online(capt_job_t *j, bool force_offline)
{
    static const uint8_t online[16] = {0xEE, 0xDB, 0xEA, 0xAD};
    static const uint8_t offline[2] = {0};
    bool live = j->io.read && !j->ack_data;
    if (live && capt_get_counters(j))
        return -1;
    if (force_offline || (live && !(j->st.status0 & (CAPT_FL_UNINIT1 | CAPT_FL_UNINIT2)))) {
        if (capt_sendrecv(j, CAPT_GO_OFFLINE, offline, sizeof(offline), NULL, 0, NULL))
            return -1;
        for (int i = 0; live && i < 5000 / CAPT_POLL_MS; i++) {
            if (capt_get_counters(j))
                return -1;
            if (j->st.status0 & (CAPT_FL_UNINIT1 | CAPT_FL_UNINIT2))
                break;
            poll_sleep();
        }
    }
    if (capt_sendrecv(j, CAPT_CLEAR_MISPRINT, NULL, 0, NULL, 0, NULL) ||
        capt_sendrecv(j, CAPT_CLEAR_ERROR, NULL, 0, NULL, 0, NULL) ||
        capt_sendrecv(j, CAPT_DISCARD_DATA, NULL, 0, NULL, 0, NULL) ||
        capt_wait_ready(j) ||
        capt_sendrecv(j, CAPT_GO_ONLINE, online, sizeof(online), NULL, 0, NULL) ||
        capt_wait_ready(j))
        return -1;
    if (!live)
        return 0;
    if (capt_get_counters(j))
        return -1;
    // This mapping has no latched-error bit, so only the engine (status3)
    // problems are checked after going back online.
    const char *why = capt_engine_problem(j);
    return why ? capt_fail(j, why, CAPT_GO_ONLINE) : 0;
}

static int capt_send_job_setup(capt_job_t *j, uint8_t fg, uint16_t page)
{
    uint8_t buf[72] = {0};
    put_le16(buf + 4, page);
    buf[16] = fg;
    buf[17] = 0x01;
    put_le16(buf + 18, j->job_id);
    buf[20] = 0xC4;
    buf[21] = 0xFF;
    buf[22] = 0x88;
    buf[23] = 0xFF;
    buf[24] = 0x7E;
    buf[25] = 0x00;
    buf[26] = 0x00;
    buf[27] = 0x01;
    buf[31] = 0x01;
    return capt_sendrecv(j, CAPT_JOB_SETUP, buf, sizeof(buf), NULL, 0, NULL);
}

typedef struct {
    const uint8_t *in;
    size_t in_size, in_pos;
    uint8_t *out;
    size_t out_bits, bitpos;
    unsigned line_size;
    unsigned nstash;
    uint8_t stash[16];
    unsigned origin[6];
} hiscoa_enc_t;

static void hs_push_bits(hiscoa_enc_t *s, uint32_t bits, unsigned count)
{
    while (count && s->bitpos < s->out_bits) {
        unsigned byte_i = (unsigned)(s->bitpos >> 3);
        unsigned spc = 8u - (unsigned)(s->bitpos & 7u);
        unsigned cnt = count > spc ? spc : count;
        uint8_t mask = (uint8_t)((0xFFu >> (8u - cnt)) << (spc - cnt));
        uint8_t val = (uint8_t)((bits >> (count - cnt)) << (spc - cnt));
        uint8_t x = (uint8_t)(s->out[byte_i] ^ 0x43u);
        x = (uint8_t)((x & ~mask) | (val & mask));
        s->out[byte_i] = (uint8_t)(x ^ 0x43u);
        s->bitpos += cnt;
        count -= cnt;
    }
}

static unsigned hs_msb(unsigned v)
{
    unsigned bits = 0;
    while (v) {
        v >>= 1;
        bits++;
    }
    return bits;
}

static unsigned hs_match_len(const hiscoa_enc_t *s, unsigned dist)
{
    size_t pos = s->in_pos;
    if (pos < dist)
        return 0;
    while (pos < s->in_size && s->in[pos] == s->in[pos - dist]) {
        pos++;
        if (pos >= s->in_pos + 512u + 127u)
            break;
        if (pos % s->line_size == 0)
            break;
    }
    return (unsigned)(pos - s->in_pos);
}

static bool hs_try_longrep(hiscoa_enc_t *s)
{
    unsigned best_cmd = 0, best_len = 0;
    for (unsigned cmd = 0; cmd < 6; cmd++) {
        if (s->origin[cmd]) {
            unsigned len = hs_match_len(s, s->origin[cmd]);
            if (len > best_len) {
                best_cmd = cmd;
                best_len = len;
            }
        }
    }
    if (best_len <= 1)
        return false;

    unsigned len = best_len;
    if (len > 127u) {
        unsigned val = len >> 7;
        unsigned k = hs_msb(val) - 1u;
        hs_push_bits(s, 0xFCu, 8);
        hs_push_bits(s, k, 2);
        hs_push_bits(s, ~val, k);
        len &= 127u;
    }

    hs_push_bits(s, 0xFFFFFFFEu, best_cmd + 1u);
    if (best_cmd == 2)
        hs_push_bits(s, 0u, 1);

    if (len == 0) {
        hs_push_bits(s, 0x3Fu, 6);
    } else if (len == 1) {
        hs_push_bits(s, 0u, 2);
    } else if (len == 2) {
        hs_push_bits(s, 3u, 3);
    } else if (len == 3) {
        hs_push_bits(s, 2u, 3);
    } else {
        unsigned nbits = hs_msb(len) - 1u;
        hs_push_bits(s, 0xFFFFFFFEu, nbits);
        hs_push_bits(s, ~len, nbits);
    }

    if (best_cmd == 2) {
        unsigned t = s->origin[2];
        s->origin[2] = s->origin[0];
        s->origin[0] = t;
    } else if (best_cmd == 5) {
        unsigned t = s->origin[5];
        s->origin[5] = s->origin[3];
        s->origin[3] = t;
    }
    s->in_pos += best_len;
    return true;
}

static bool hs_try_repbyte(hiscoa_enc_t *s)
{
    uint8_t b = s->in[s->in_pos];
    for (unsigned i = 0; i < s->nstash; i++) {
        if (s->stash[i] == b) {
            for (unsigned k = i; k > 0; k--)
                s->stash[k] = s->stash[k - 1];
            s->stash[0] = b;
            hs_push_bits(s, 0x20u | ((15u - i) & 0x0Fu), 6);
            s->in_pos++;
            return true;
        }
    }
    return false;
}

static void hs_write_literal(hiscoa_enc_t *s)
{
    uint8_t b = s->in[s->in_pos++];
    if (s->nstash < 16u)
        s->nstash++;
    for (unsigned k = s->nstash - 1u; k > 0; k--)
        s->stash[k] = s->stash[k - 1];
    s->stash[0] = b;
    if (b == 0)
        hs_push_bits(s, 0xFDu, 8);
    else
        hs_push_bits(s, 0xD00u | b, 12);
}

static size_t hiscoa_encode_band(uint8_t *out, size_t out_cap, const uint8_t *band, unsigned line_size,
                                 unsigned nlines)
{
    hiscoa_enc_t s = {
        .in = band,
        .in_size = (size_t)line_size * nlines,
        .out = out,
        .out_bits = out_cap * 8u,
        .line_size = line_size,
        .origin = {line_size, 0, line_size - 7u, 1u, 0, 4u},
    };
    while (s.in_pos < s.in_size) {
        if (hs_try_longrep(&s) || hs_try_repbyte(&s))
            continue;
        hs_write_literal(&s);
    }
    hs_push_bits(&s, 0xFEu, 8);
    hs_push_bits(&s, 0u, 2);
    unsigned rem = (unsigned)(s.bitpos & 31u);
    hs_push_bits(&s, 0xFFFFFFFFu, 32u - rem);
    return (s.bitpos + 7u) >> 3;
}

static size_t hiscoa_encode_band_ref(uint8_t *out, size_t out_cap, const uint8_t *band,
                                     unsigned line_size, unsigned nlines)
{
    size_t used = 0;
    for (unsigned y = 0; y < nlines; y++) {
        const uint8_t *row = band + (size_t)y * line_size;
        unsigned end = line_size;
        while (end && row[end - 1] == 0) end--;
        for (unsigned x = 0; x < end;) {
            unsigned run = 1;
            while (x + run < end && run < 63 && row[x + run] == row[x]) run++;
            if (run >= 2) {
                if (used + 2 > out_cap) return 0;
                out[used++] = (uint8_t)(0x80u | run);
                out[used++] = row[x];
                x += run;
                continue;
            }
            unsigned start = x;
            while (x < end && x - start < 63) {
                if (x + 1 < end && row[x] == row[x + 1]) break;
                x++;
            }
            unsigned cnt = x - start;
            if (used + 1 + cnt > out_cap) return 0;
            out[used++] = (uint8_t)(0xC0u | cnt);
            memcpy(out + used, row + start, cnt);
            used += cnt;
        }
        if (used + 1 > out_cap) return 0;
        out[used++] = 0;
    }
    return used;
}

typedef struct {
    uint8_t *out;
    size_t cap;
    unsigned bitpos;
    bool fail;
} capt_bw_t;

static void capt_bw_bits(capt_bw_t *w, uint32_t bits, unsigned count)
{
    for (unsigned i = count; i > 0; i--) {
        size_t bi = w->bitpos >> 3;
        if (bi >= w->cap) {
            w->fail = true;
            return;
        }
        if ((bits >> (i - 1)) & 1u)
            w->out[bi] |= (uint8_t)(0x80u >> (w->bitpos & 7));
        w->bitpos++;
    }
}

static void capt_bw_longnum(capt_bw_t *w, unsigned n)
{
    if (n == 0) {
        capt_bw_bits(w, 0x3Fu, 6);
    } else if (n <= 3) {
        capt_bw_bits(w, 0, 1);
        if (n == 1) capt_bw_bits(w, 0, 1);
        else if (n == 2) capt_bw_bits(w, 3, 2);
        else capt_bw_bits(w, 2, 2);
    } else {
        unsigned k = 0;
        while ((1u << (k + 2)) <= n) k++;
        unsigned upper = (1u << (k + 2)) - 1u;
        capt_bw_bits(w, (1u << k) - 1u, k);
        capt_bw_bits(w, 0, 1);
        capt_bw_bits(w, upper - n, k + 1);
    }
}

static void capt_bw_prefix(capt_bw_t *w, unsigned p)
{
    unsigned m = p / 128u, nbits, val;
    if (m == 1) { nbits = 0; val = 0; }
    else if (m <= 3) { nbits = 1; val = 3 - m; }
    else if (m <= 7) { nbits = 2; val = 7 - m; }
    else { nbits = 3; val = 15 - m; }
    capt_bw_bits(w, 0xFCu, 8);
    capt_bw_bits(w, nbits, 2);
    capt_bw_bits(w, val, nbits);
}

static void capt_bw_copy(capt_bw_t *w, unsigned group, unsigned length)
{
    if (!length) return;
    if (length > 2047) {
        while (length) {
            unsigned chunk = length > 2047 ? 2047 : length;
            capt_bw_copy(w, group, chunk);
            if (w->fail) return;
            length -= chunk;
        }
        return;
    }
    unsigned prefix = 0, number;
    if (length <= 127) {
        number = length;
    } else {
        prefix = (length / 128u) * 128u;
        if (prefix > 1920) prefix = 1920;
        while (prefix >= 128 && length - prefix > 127) prefix -= 128;
        number = length - prefix;
    }
    if (prefix) capt_bw_prefix(w, prefix);
    if (group == 0) capt_bw_bits(w, 0, 1);
    else capt_bw_bits(w, 0xEu, 4);
    capt_bw_longnum(w, number);
}

static void capt_bw_literal(capt_bw_t *w, uint8_t value)
{
    if (value == 0) capt_bw_bits(w, 0xFDu, 8);
    else capt_bw_bits(w, 0xD00u | value, 12);
}

static size_t hiscoa_encode_band_capt(uint8_t *out, size_t out_cap, const uint8_t *band,
                                      unsigned line_size, unsigned nlines, unsigned eob_type)
{
    if (!out || out_cap < 4) return 0;
    memset(out, 0, out_cap);
    capt_bw_t w = { .out = out, .cap = out_cap };
    for (unsigned row = 0; row < nlines; row++) {
        const uint8_t *r = band + (size_t)row * line_size;
        const uint8_t *prev = row ? band + (size_t)(row - 1) * line_size : NULL;
        for (unsigned col = 0; col < line_size; ) {
            if (prev && r[col] == prev[col]) {
                unsigned run = 1;
                while (col + run < line_size && r[col + run] == prev[col + run]) run++;
                capt_bw_copy(&w, 0, run);
                col += run;
            } else {
                uint8_t v = r[col];
                unsigned run = 1;
                while (col + run < line_size && r[col + run] == v) run++;
                capt_bw_literal(&w, v);
                if (run > 1) capt_bw_copy(&w, 3, run - 1);
                col += run;
            }
            if (w.fail) return 0;
        }
    }
    capt_bw_bits(&w, 0xFEu, 8);
    capt_bw_bits(&w, eob_type & 3u, 2);
    while (w.bitpos % 32u) capt_bw_bits(&w, 1, 1);
    if (w.fail) return 0;
    size_t nbytes = w.bitpos / 8u;
    for (size_t i = 0; i < nbytes; i++) out[i] ^= 0x43u;
    return nbytes;
}

static int capt_send_band_bytes(capt_job_t *j, const uint8_t *p, size_t left)
{
    while (left) {
        size_t chunk = left > CAPT_DATA_CHUNK ? CAPT_DATA_CHUNK : left;
        j->data_pkts++;
        if (j->ack_data) {
            if (capt_wait_ready(j) ||
                capt_sendrecv(j, CAPT_PRINT_DATA, p, chunk, NULL, 0, NULL))
                return -1;
        } else {
            if ((j->data_pkts % 16u) == 0 && capt_wait_ready(j))
                return -1;
            if (capt_send(j, CAPT_PRINT_DATA, p, chunk))
                return -1;
        }
        p += chunk;
        left -= chunk;
    }
    return 0;
}

static int flush_band(capt_job_t *j)
{
    if (!j->band_row)
        return 0;
    size_t clen;
    if (j->official_data)
        clen = hiscoa_encode_band_capt(j->comp_buf, j->comp_cap, j->band_buf,
                                       (unsigned)j->line_size, j->band_row, 0);
    else
        clen = j->fit && j->ack_data
            ? hiscoa_encode_band_ref(j->comp_buf, j->comp_cap, j->band_buf, (unsigned)j->line_size, j->band_row)
            : hiscoa_encode_band(j->comp_buf, j->comp_cap, j->band_buf, (unsigned)j->line_size, j->band_row);
    j->band_row = 0;
    if (!clen)
        return -1;
    return capt_send_band_bytes(j, j->comp_buf, clen);
}

static int flush_eob(capt_job_t *j)
{
    if (!j->official_data)
        return 0;
    uint8_t eob[8];
    size_t n = hiscoa_encode_band_capt(eob, sizeof(eob), NULL, 0, 0, 1);
    if (!n)
        return -1;
    return capt_send_band_bytes(j, eob, n);
}

static int emit_raster_row(capt_job_t *j, const uint8_t *packed)
{
    uint8_t *dst = j->band_buf + (size_t)j->band_row * (size_t)j->line_size;
    if (packed)
        memcpy(dst, packed, (size_t)j->line_size);
    else
        memset(dst, 0, (size_t)j->line_size);
    j->band_row++;
    if (j->band_row == (unsigned)j->band_lines)
        return flush_band(j);
    return 0;
}

static int capt_read_input_status(capt_job_t *j)
{
    for (int i = 0; j->io.read && !j->ack_data && (j->st.status0 & CAPT_FL_NEED_INPUT) && i < 50; i++) {
        if (capt_sendrecv(j, CAPT_CHKJOBSTAT, NULL, 0, NULL, 0, NULL) || capt_get_counters(j))
            return -1;
        poll_sleep();
    }
    return 0;
}

static int capt_reserve(capt_job_t *j)
{
    static const uint8_t zero[8] = {0};
    for (int attempt = 0;; attempt++) {
        uint8_t reply[16] = {0};
        size_t n = 0;
        if (capt_sendrecv(j, CAPT_JOB_BEGIN, zero, sizeof(zero), reply, sizeof(reply), &n))
            return -1;
        if (!j->io.read)
            return 0;
        if (n >= 4 && (j->ack_data || !(reply[0] & 0x80))) {
            j->job_id = get_le16(reply + 2);
            j->reserved = true;
            return 0;
        }
        if (n < 4) {
            CAPT_DIAG(CAPT_DIAG_JOBID, CAPT_JOB_BEGIN, (int)n);
#ifdef ESP_PLATFORM
            ESP_LOGW("canon_capt", "A2A0 reply missing job ID (%u payload bytes)", (unsigned)n);
#endif
        } else {
            CAPT_DIAG(CAPT_DIAG_REJECT, CAPT_JOB_BEGIN, reply[0]);
#ifdef ESP_PLATFORM
            ESP_LOGW("canon_capt", "A2A0 reservation rejected (status 0x%02x)", (unsigned)reply[0]);
#endif
        }
        if (attempt || n < 4)
            return capt_fail(j, "reserve-refused", CAPT_JOB_BEGIN);
        if (capt_go_online(j, false))
            return -1;
    }
}

static void capt_release(capt_job_t *j)
{
    if (!j->reserved || j->link_dead || j->ack_data)
        return;
    bool failed = j->failed;
    uint8_t gpio_off[16] = {j->var->xstatus_only ? 0x13 : 0x00};
    uint8_t jbuf[2];
    put_le16(jbuf, j->job_id);
    j->failed = false;
    if (capt_sendrecv(j, CAPT_GPIO, gpio_off, j->var->xstatus_only ? 16 : 12, NULL, 0, NULL) ||
        capt_get_counters(j) || capt_send_job_setup(j, 4, j->st.page_completed) ||
        capt_sendrecv(j, CAPT_JOB_END, jbuf, sizeof(jbuf), NULL, 0, NULL))
        failed = true;
    j->failed = failed;
    j->reserved = false;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    if (!io->read) {
        if (io->note)
            io->note(io->ctx, "no-backchannel", 0, 0);
        return NULL;
    }

    capt_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->var = d->model ? (const capt_variant_t *)d->model : &v_lbp2900;
    j->fit = dpi != CAPT_DPI;
    j->dpi = CAPT_DPI;
    j->paper = paper;
    j->band_lines = j->var->band_lines ? j->var->band_lines : CAPT_BAND_LINES;
    j->margin_x = j->var->margin_x ? j->var->margin_x : CAPT_MARGIN_DOTS;
    j->margin_y = j->var->margin_y ? j->var->margin_y : CAPT_MARGIN_DOTS;
    j->official_data = j->var->official_data;
    j->paper_w = dots(d->papers[paper].width, CAPT_DPI);
    j->paper_h = dots(d->papers[paper].height, CAPT_DPI);
    int printable_w = j->paper_w - 2 * CAPT_MARGIN_DOTS;
    j->line_size = ((printable_w + 31) / 32) * 4;
    j->img_w = j->line_size * 8;
    j->num_lines = j->paper_h - 2 * j->margin_y;
    j->job_id = 1;

    j->comp_cap = ((size_t)j->line_size * j->band_lines * 3u) / 2u + 64u;
    j->band_buf = malloc((size_t)j->line_size * j->band_lines);
    j->comp_buf = malloc(j->comp_cap);
    j->err_cur = calloc((size_t)(j->img_w + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->img_w + 2), sizeof(int16_t));
    if (!j->band_buf || !j->comp_buf || !j->err_cur || !j->err_nxt) {
        free(j->band_buf);
        free(j->comp_buf);
        free(j->err_cur);
        free(j->err_nxt);
        free(j);
        return NULL;
    }

    static const uint8_t gpio_init[16] = {0x13};

    if (capt_sendrecv(j, CAPT_IDENT, NULL, 0, NULL, 0, NULL))
        goto fail;
    // captdriver's LBP2900/LBP3000 prologue sleeps one second after IDENT
    // before querying status. Do not race the CAPT controller with an
    // immediate CHKSTATUS; host fixtures leave the timing out by design.
#ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(1000));
#endif
    if (capt_get_xstatus(j) || capt_classify(j) || capt_read_input_status(j) ||
        capt_sendrecv(j, CAPT_START_0, NULL, 0, NULL, 0, NULL) || capt_reserve(j))
        goto fail;

    if (!j->var->skip_gpio_pre) {
        if (capt_sendrecv(j, CAPT_GPIO, gpio_init, sizeof(gpio_init), NULL, 0, NULL) || capt_wait_ready(j))
            goto fail;
    }
    if (j->var->send_lbp6000_setup) {
        static const uint8_t lbp6000_init[2] = {0x01, 0x00};
        if (capt_sendrecv(j, CAPT_LBP6000_SETUP_0, lbp6000_init, sizeof(lbp6000_init), NULL, 0, NULL) ||
            capt_wait_ready(j))
            goto fail;
    }
    if (capt_send_job_setup(j, 1, 0) || capt_go_online(j, j->var->send_lbp3000_setup))
        goto fail;

    return j;

fail:
    capt_release(j);
    free(j->band_buf);
    free(j->comp_buf);
    free(j->err_cur);
    free(j->err_nxt);
    free(j);
    return NULL;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    capt_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;

    if (j->io.read && !j->ack_data) {
        if (capt_wait_ready(j)) {
            CAPT_DIAG(CAPT_DIAG_WAIT_BUFFER, (int)j->st.status0, (int)j->st.status1);
            return -1;
        }
        if (capt_get_counters(j) || capt_read_input_status(j))
            return -1;
        if ((j->st.status0 & (CAPT_FL_UNINIT1 | CAPT_FL_UNINIT2)) && capt_go_online(j, false))
            return -1;
        j->base_page = j->st.page_decoding;
    }

    uint8_t page_parms[40];
    if (j->official_data) {
        static const uint8_t official[40] = {
            0x00,0x00,0x30,0x2A,0x00,0x00,0x00,0x00,
            0x1C,0x1C,0x1C,0x1C,0x00,0x11,0x04,0x00,
            0x01,0x01,0x02,0x00,0x01,0x00,0x00,0x00,
            0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
            0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,
        };
        memcpy(page_parms, official, sizeof(page_parms));
    } else {
        memset(page_parms, 0, sizeof(page_parms));
        page_parms[2] = j->var->parm_id0;
        page_parms[3] = j->var->parm_id1;
        page_parms[8] = 0x1C; page_parms[9] = 0x1C;
        page_parms[10] = 0x1C; page_parms[11] = 0x1C;
        page_parms[12] = j->var->media_type;
        page_parms[13] = 0x11; page_parms[14] = 0x04;
        page_parms[16] = 0x01; page_parms[17] = 0x01; page_parms[18] = 0x02;
        page_parms[36] = 0x01;
    }
    page_parms[4] = capt_paper_codes[j->paper];
    put_le16(page_parms + 22, (uint16_t)j->margin_y);
    put_le16(page_parms + 24, (uint16_t)j->margin_x);
    put_le16(page_parms + 26, (uint16_t)j->line_size);
    put_le16(page_parms + 28, (uint16_t)j->num_lines);
    put_le16(page_parms + 30, (uint16_t)(j->official_data ? papers[j->paper].width * 300 / 2540 * 2 : j->paper_w));
    put_le16(page_parms + 32, (uint16_t)(j->official_data ? papers[j->paper].height * 300 / 2540 * 2 : j->paper_h));

    static const uint8_t hiscoa_parms[8] = {0x01, 0x04, 0x01, 0x01, 0x00, 0xF9, 0x00, 0x00};
    static const uint8_t hiscoa_parms_official[8] = {0x01, 0x04, 0x01, 0x01, 0x00, 0xF9, 0x80, 0x00};
    const uint8_t *hp = j->official_data ? hiscoa_parms_official : hiscoa_parms;

    if (capt_send_multi2(j, page_parms, sizeof(page_parms), hp, 8))
        return -1;

    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->out_rows = 0;
    j->band_row = 0;
    j->data_pkts = 0;
    memset(j->err_cur, 0, (size_t)(j->img_w + 2) * sizeof(int16_t));
    memset(j->err_nxt, 0, (size_t)(j->img_w + 2) * sizeof(int16_t));
    return 0;
}

static int render_fit_row(capt_job_t *j, const uint8_t *px)
{
    uint8_t *dst = j->band_buf + (size_t)j->band_row * (size_t)j->line_size;
    memset(dst, 0, (size_t)j->line_size);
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
        if (black) dst[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
    }
    int16_t *tmp = j->err_cur;
    j->err_cur = j->err_nxt;
    j->err_nxt = tmp;
    j->out_rows++;
    j->band_row++;
    if (j->band_row == (unsigned)j->band_lines)
        return flush_band(j);
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    capt_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (j->fit) {
        int first = (int)(((long long)y * j->num_lines) / j->src_h);
        int end = (int)(((long long)(y + 1) * j->num_lines) / j->src_h);
        for (int row = first; row < end; row++) {
            if (px) {
                if (render_fit_row(j, px))
                    return -1;
            } else {
                if (emit_raster_row(j, NULL))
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
        return emit_raster_row(j, NULL);
    }

    uint8_t *dst = j->band_buf + (size_t)j->band_row * (size_t)j->line_size;
    memset(dst, 0, (size_t)j->line_size);
    memset(j->err_nxt, 0, (size_t)(j->img_w + 2) * sizeof(int16_t));

    int limit = j->src_w - j->margin_x;
    if (limit > j->img_w)
        limit = j->img_w;
    for (int x = 0; x < limit; x++) {
        const uint8_t *p = px + (size_t)(x + j->margin_x) * (size_t)j->bpp;
        int lum = j->bpp == 1 ? p[0] : (int)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
        int val = lum + j->err_cur[x + 1];
        if (val < 0)
            val = 0;
        else if (val > 255)
            val = 255;
        bool black = val < 128;
        int qerr = val - (black ? 0 : 255);
        j->err_cur[x + 2] += (int16_t)((qerr * 7) / 16);
        j->err_nxt[x + 0] += (int16_t)((qerr * 3) / 16);
        j->err_nxt[x + 1] += (int16_t)((qerr * 5) / 16);
        j->err_nxt[x + 2] += (int16_t)(qerr / 16);
        if (black)
            dst[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
    }
    int16_t *tmp = j->err_cur;
    j->err_cur = j->err_nxt;
    j->err_nxt = tmp;

    j->band_row++;
    if (j->band_row == (unsigned)j->band_lines)
        return flush_band(j);
    return 0;
}

static int page_end(void *job)
{
    capt_job_t *j = job;
    if (!j->open || j->failed)
        return -1;

    int delivered = j->fit ? j->out_rows :
        (j->next_y > j->margin_y ? j->next_y - j->margin_y : 0);
    if (delivered > j->num_lines)
        delivered = j->num_lines;
    for (int y = delivered; y < j->num_lines; y++) {
        if (emit_raster_row(j, NULL))
            return -1;
    }
    if (flush_band(j) || flush_eob(j))
        return -1;
    if (j->ack_data ? capt_sendrecv(j, CAPT_PRINT_DATA_END, NULL, 0, NULL, 0, NULL)
                    : capt_send(j, CAPT_PRINT_DATA_END, NULL, 0))
        return -1;

    j->open = false;
    j->pages++;
    uint16_t page_seq = (uint16_t)j->pages;

    if (j->io.read && !j->ack_data) {
        int i = 0;
        for (; i < CAPT_COMPLETE_RETRIES; i++) {
            if (capt_get_counters(j))
                return -1;
            if (j->st.page_decoding && j->st.page_decoding != j->base_page &&
                (j->st.page_received == j->st.page_decoding || i >= 2000 / CAPT_POLL_MS))
                break;
            const char *why = capt_engine_problem(j);
            if (why) {
                CAPT_DIAG(CAPT_DIAG_STATE, (int)j->st.status3, CAPT_PRINT_DATA_END);
                return capt_fail(j, why, CAPT_PRINT_DATA_END);
            }
            if (capt_cancelled(j))
                return -1;
            poll_sleep();
        }
        if (i == CAPT_COMPLETE_RETRIES) {
            CAPT_DIAG(CAPT_DIAG_WAIT_RECEIVED, (int)j->st.page_received, (int)j->st.page_decoding);
            return capt_fail(j, "page-not-accepted", CAPT_PRINT_DATA_END);
        }
        page_seq = j->st.page_decoding;
    }

    uint8_t fire_buf[2];
    put_le16(fire_buf, page_seq);
    if (capt_send_job_setup(j, 2, page_seq) ||
        capt_sendrecv(j, CAPT_FIRE, fire_buf, sizeof(fire_buf), NULL, 0, NULL) ||
        capt_send_job_setup(j, 6, page_seq))
        return -1;

    if (j->io.read && !j->ack_data) {
        for (int i = 0; i < CAPT_COMPLETE_RETRIES; i++) {
            if (capt_get_counters(j))
                return -1;
            if (j->st.page_decoding && j->st.page_out == j->st.page_decoding)
                return 0;
            if (capt_cancelled(j))
                return -1;
            const char *why = capt_engine_problem(j);
            if (!why && ((j->st.status0 & CAPT_FL_NOPAPER1) || (j->st.status1 & CAPT_FL1_NOPAPER2)) &&
                !(j->st.status1 & (CAPT_FL1_PRINTING | CAPT_FL1_PROCESSING1))) {
                why = "out-of-paper";
                CAPT_DIAG(CAPT_DIAG_NO_PAPER, (int)j->st.status0, (int)j->st.status1);
            } else if (why) {
                CAPT_DIAG(CAPT_DIAG_STATE, (int)j->st.status3, CAPT_FIRE);
            }
            if (why)
                return capt_fail(j, why, CAPT_FIRE);
            poll_sleep();
        }
        CAPT_DIAG(CAPT_DIAG_WAIT_OUT, (int)j->st.page_out, (int)page_seq);
        return capt_fail(j, "page-not-printed", CAPT_FIRE);
    }
    return 0;
}

static int job_end(void *job)
{
    capt_job_t *j = job;
    bool cancelled = capt_cancelled(j);
    if (!cancelled && j->open && page_end(j))
        j->failed = true;

    if (!cancelled && !j->failed && j->pages) {
        uint16_t done_page = (uint16_t)j->pages;
        if (j->io.read && !j->ack_data) {
            int i = 0;
            for (; i < CAPT_COMPLETE_RETRIES; i++) {
                if (capt_get_counters(j))
                    break;
                if (j->st.page_decoding && j->st.page_completed == j->st.page_decoding) {
                    done_page = j->st.page_completed;
                    break;
                }
                poll_sleep();
            }
            if (i == CAPT_COMPLETE_RETRIES) {
                CAPT_DIAG(CAPT_DIAG_WAIT_COMPLETE, (int)j->st.page_completed, (int)j->pages);
                capt_fail(j, "page-not-printed", CAPT_JOB_END);
            }
        }
        if (!j->failed) {
            uint8_t jbuf[2];
            put_le16(jbuf, j->job_id);
            if (capt_send_job_setup(j, 4, done_page) ||
                capt_sendrecv(j, CAPT_JOB_END, jbuf, sizeof(jbuf), NULL, 0, NULL))
                j->failed = true;
            else
                j->reserved = false;
        }
    }

    if (cancelled || j->failed)
        capt_release(j);

    if (!cancelled && !j->failed && j->io.sync && j->io.sync(j->io.ctx, NULL) < 0)
        j->failed = true;
    int rc = j->failed ? -1 : 0;
    free(j->band_buf);
    free(j->comp_buf);
    free(j->err_cur);
    free(j->err_nxt);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 1);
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
        rc = page_line(j, y, px);
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = page_end(j);
    free(row);
    int end = job_end(j);
    return rc || end ? -1 : 0;
}

#define CAPT_DRIVER_DEF(sym, id_str, model_str, mdl_str, pid_hex, var_ptr) \
    const printer_driver_t sym = {                                         \
        .id = id_str,                                                      \
        .make_model = model_str,                                           \
        .usb_mfg = "Canon",                                                \
        .usb_mdl = mdl_str,                                                \
        .usb_vid = 0x04a9,                                                 \
        .usb_pid = pid_hex,                                                \
        .color = false,                                                    \
        .scanner = false,                                                  \
        .resolutions = {300, CAPT_DPI},                                    \
        .nresolutions = 2,                                                 \
        .papers = papers,                                                  \
        .npapers = 2,                                                      \
        .margin_left = CAPT_MARGIN_HMM,                                    \
        .margin_right = CAPT_MARGIN_HMM,                                   \
        .margin_top = CAPT_MARGIN_HMM,                                     \
        .margin_bottom = CAPT_MARGIN_HMM,                                  \
        .model = var_ptr,                                                  \
        .job_begin = job_begin,                                            \
        .page_begin = page_begin,                                          \
        .page_line = page_line,                                            \
        .page_end = page_end,                                              \
        .job_end = job_end,                                                \
        .test_page = test_page,                                            \
    }

CAPT_DRIVER_DEF(canon_capt_driver, "canon-capt", "Canon LBP2900 / CAPT", "LBP2900", 0x2676, &v_lbp2900);
CAPT_DRIVER_DEF(canon_capt_lbp3000_driver, "canon-capt-lbp3000", "Canon LBP3000 / CAPT", "LBP3000", 0x266a, &v_lbp3000);
CAPT_DRIVER_DEF(canon_capt_v3_driver, "canon-capt-v3", "Canon LBP3010 / 3100 CAPT v3", "LBP3010", 0x26da, &v_lbp3010);
CAPT_DRIVER_DEF(canon_capt_lbp6000_driver, "canon-capt-lbp6000", "Canon LBP6000 / 6018 CAPT v3", "LBP6000", 0x271a, &v_lbp6000);
