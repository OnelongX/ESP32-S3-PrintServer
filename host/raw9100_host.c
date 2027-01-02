#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "raw9100_session.h"

static const uint8_t binary[] = {0, 0xff, '\r', '\n', 0x80, 0x1b, 0, 0xfe, 7};

typedef struct {
    const uint8_t *input, *reply;
    size_t reply_len, received, sent, fragment;
    size_t input_len, pos, written, read_stop;
    bool deny, fail_write, fail_flush, fail_send, fail_read, capt, hp, gap;
    unsigned opens, flushes, ends;
    bool abort_job;
    uint8_t result[256];
} fixture_t;

static int read_data(void *ctx, uint8_t *buf, size_t cap)
{
    fixture_t *f = ctx;
    if (f->read_stop && f->pos + 1 >= f->read_stop)
        return -1;
    if (f->gap && f->pos == 4) {
        f->gap = false;
        return RAW9100_IDLE;
    }
    if (f->hp && f->pos == 4 && f->input_len > 4)
        assert(f->flushes && f->sent == f->reply_len);
    size_t n = f->input_len - f->pos;
    if (n > cap)
        n = cap;
    memcpy(buf, (f->input ? f->input : binary) + f->pos, n);
    f->pos += n;
    return (int)n;
}

static int begin(void *ctx)
{
    fixture_t *f = ctx;
    f->opens++;
    return f->deny ? -1 : 0;
}

static int write_data(void *ctx, const uint8_t *buf, size_t n)
{
    fixture_t *f = ctx;
    if (f->fail_write)
        return -1;
    assert(f->written + n <= sizeof(f->result));
    memcpy(f->result + f->written, buf, n);
    f->written += n;
    return 0;
}

static int flush(void *ctx)
{
    fixture_t *f = ctx;
    f->flushes++;
    return f->fail_flush ? -1 : 0;
}

static void end(void *ctx, int abort_job)
{
    fixture_t *f = ctx;
    f->ends++;
    f->abort_job = abort_job != 0;
}

static bool capt(void *ctx)
{
    fixture_t *f = ctx;
    assert(f->opens == 1);
    return f->capt;
}

static bool hp_bidi(void *ctx)
{
    fixture_t *f = ctx;
    assert(f->opens == 1);
    return f->hp;
}

static int read_reply(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    fixture_t *f = ctx;
    assert((f->capt || f->hp) && f->flushes && !f->ends);
    assert(f->hp ? timeout_ms == 250 || timeout_ms == 50 : timeout_ms == 25 || timeout_ms == 15000);
    if (f->fail_read)
        return -1;
    size_t n = f->reply_len - f->received;
    if (n > cap)
        n = cap;
    if (f->fragment && n > f->fragment)
        n = f->fragment;
    if (n)
        memcpy(buf, f->reply + f->received, n);
    f->received += n;
    return (int)n;
}

static int send_reply(void *ctx, const uint8_t *data, size_t len)
{
    fixture_t *f = ctx;
    assert(f->sent + len <= f->received && !memcmp(data, f->reply + f->sent, len));
    if (f->fail_send)
        return -1;
    f->sent += len;
    return 0;
}

static void run(fixture_t *f, raw9100_result_t status, unsigned opens,
                unsigned flushes, unsigned ends, bool abort_job)
{
    const raw9100_io_t io = {read_data, begin, write_data, flush, end, capt, read_reply, send_reply, hp_bidi};
    uint8_t buf[4];
    assert(raw9100_session(&io, f, buf, sizeof(buf)) == status);
    assert(f->opens == opens && f->flushes == flushes && f->ends == ends && f->abort_job == abort_job);
    if (f->input && status == RAW9100_OK)
        assert(f->written == f->input_len && !memcmp(f->input, f->result, f->written));
}

static void check_hp(void)
{
    static const uint8_t stream[] = "JZJZ\x00\xff@PJL\x00";
    static const uint8_t reply[] = {0, 0xff, 0x1b, 'A', 0, 0x81};
    fixture_t f = {.hp=true, .input=stream, .input_len=sizeof stream, .gap=true,
                   .reply=reply, .reply_len=sizeof reply, .fragment=2};
    run(&f, RAW9100_OK, 1, 2, 1, false);
    assert(f.sent == sizeof reply);
    fixture_t silent = {.hp=true, .input=stream, .input_len=sizeof stream, .gap=true};
    run(&silent, RAW9100_OK, 1, 2, 1, false);
    assert(!silent.sent);
    fixture_t fin = {.hp=true, .input_len=3, .reply=reply, .reply_len=sizeof reply};
    run(&fin, RAW9100_OK, 1, 1, 1, false);
    assert(fin.sent == sizeof reply);
    run(&(fixture_t){.hp=true, .input_len=3, .reply=reply, .reply_len=sizeof reply, .fail_send=true},
        RAW9100_REPLY_ERROR, 1, 1, 1, false);
    run(&(fixture_t){.hp=true, .input_len=5, .gap=true, .fail_read=true},
        RAW9100_REPLY_ERROR, 1, 1, 1, true);
    run(&(fixture_t){.hp=true, .input_len=5, .gap=true, .fail_flush=true},
        RAW9100_WRITE_ERROR, 1, 1, 1, true);
    puts("RAW HP gap, split binary replies, silent printer, half-close and failures passed");
}

static void check_capt(void)
{
    static const uint8_t ident[] = {0xa1, 0xa1, 4, 0};
    uint8_t reply[86] = {0xa1, 0xa1, 0x56, 0, 0, 7};
    fixture_t probe = {.capt=true, .input=ident, .input_len=4, .reply=reply, .fragment=1};
    // LBP3000 binary length 0x38 can look like a decimal 38 at a split.
    reply[2] = 0x38;
    fixture_t binary56 = probe;
    binary56.reply_len = 56;
    run(&binary56, RAW9100_OK, 1, 2, 1, false);
    assert(binary56.sent == 56);
    reply[2] = 0x56;
    for (unsigned n = 56; n <= 86; n += 30) {
        fixture_t f = probe;
        f.reply_len = n;
        run(&f, RAW9100_OK, 1, 2, 1, false);
        assert(f.sent == n);
    }
    fixture_t plain = probe;
    plain.capt = false;
    run(&plain, RAW9100_OK, 1, 1, 1, false);
    assert(!plain.sent);
    // Neither an unrelated prefix nor a query inside a raster starts a dialogue.
    const uint8_t opaque[] = {1,2,3,4, 0xa1,0xa1,4,0};
    fixture_t other = {.capt=true, .input=opaque, .input_len=sizeof(opaque)};
    run(&other, RAW9100_OK, 1, 1, 1, false);
    const uint8_t packet[] = {0xa1,0xa1,4,0, 0xa0,0xc0,9,0, 0xa1,0xa1,4,0,0, 0xa0,0xe0,4,0};
    const uint8_t answers[] = {0xa1,0xa1,6,0,1,2, 0xa0,0xe0,6,0,3,4};
    fixture_t stream = {.capt=true, .input=packet, .input_len=sizeof(packet),
                        .reply=answers, .reply_len=sizeof(answers), .fragment=1};
    run(&stream, RAW9100_OK, 1, 3, 1, false);
    assert(stream.sent == sizeof(answers));
    const uint8_t ack[] = {0xa8,0xa0,4,0, 0xa0,0xc0,5,0,42};
    const uint8_t acks[] = {0xa8,0xa0,6,0,0,0, 0xa0,0xc0,6,0,0,0};
    fixture_t short_status = {.capt=true, .input=ack, .input_len=sizeof(ack),
                              .reply=acks, .reply_len=sizeof(acks), .fragment=2};
    run(&short_status, RAW9100_OK, 1, 3, 1, false);
    assert(short_status.sent == sizeof(acks));
    const uint8_t id[] = {0xa0,0xa1,4,0}, ieee[] = {0,7,'M','F','G',':','C'};
    fixture_t device_id = {.capt=true, .input=id, .input_len=4, .reply=ieee, .reply_len=7};
    run(&device_id, RAW9100_OK, 1, 2, 1, false);
    assert(device_id.sent == 7);
    for (unsigned i = 0; i < 7; ++i) {
        fixture_t bad = probe;
        bad.reply_len = 56;
        reply[0] = i == 0 ? 0xa0 : 0xa1;
        reply[2] = i == 1 ? 3 : 0x56;
        reply[3] = i == 2 ? 3 : 0;
        if (i == 3) bad.reply_len = 0;
        if (i == 4) bad.reply_len = 7;
        bad.fail_read = i == 5;
        bad.fail_send = i == 6;
        run(&bad, RAW9100_REPLY_ERROR, 1, 1, 1, true);
        assert(!bad.sent);
    }
    fixture_t cut = {.capt=true, .input=packet, .input_len=9,
                     .reply=answers, .reply_len=6};
    run(&cut, RAW9100_READ_ERROR, 1, 1, 1, true);
    fixture_t failed = probe;
    failed.fail_flush = true;
    run(&failed, RAW9100_WRITE_ERROR, 1, 1, 1, true);
    assert(!failed.received);
    puts("RAW CAPT framing, split replies, ACK mode, fallback and abort paths passed");
}

int main(void)
{
    fixture_t ok = {.input_len = sizeof(binary)};
    run(&ok, RAW9100_OK, 1, 1, 1, false);
    assert(ok.written == sizeof(binary) && memcmp(binary, ok.result, sizeof(binary)) == 0);
    run(&(fixture_t){0}, RAW9100_EMPTY, 0, 0, 0, false);
    run(&(fixture_t){.read_stop = 1}, RAW9100_READ_ERROR, 0, 0, 0, false);
    run(&(fixture_t){.input_len = 1, .deny = true}, RAW9100_UNAVAILABLE, 1, 0, 0, false);
    run(&(fixture_t){.input_len = sizeof(binary), .read_stop = 5}, RAW9100_READ_ERROR, 1, 0, 1, true);
    run(&(fixture_t){.input_len = 2, .fail_write = true}, RAW9100_WRITE_ERROR, 1, 0, 1, true);
    run(&(fixture_t){.input_len = 2, .fail_flush = true}, RAW9100_WRITE_ERROR, 1, 1, 1, true);

    // Dual-stack IPv4 + IPv6 loopback recognition (USB/IP proxy -> 127.0.0.1:9100 on AF_INET6 socket)
    assert(raw9100_is_loopback_v4((const uint8_t[]){127, 0, 0, 1}));
    assert(raw9100_is_loopback_v4((const uint8_t[]){127, 255, 1, 2}));
    assert(!raw9100_is_loopback_v4((const uint8_t[]){192, 168, 1, 50}));
    assert(!raw9100_is_loopback_v4((const uint8_t[]){0, 0, 0, 0}));
    assert(!raw9100_is_loopback_v4(NULL));

    const uint8_t v6_loopback[16] = {0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,1};
    const uint8_t v6_mapped_lo[16] = {0,0,0,0, 0,0,0,0, 0,0,0xff,0xff, 127,0,0,1};
    const uint8_t v6_mapped_lo2[16] = {0,0,0,0, 0,0,0,0, 0,0,0xff,0xff, 127,12,34,56};
    const uint8_t v6_mapped_lan[16] = {0,0,0,0, 0,0,0,0, 0,0,0xff,0xff, 192,168,1,50};
    const uint8_t v6_unspec[16] = {0};
    const uint8_t v6_ll[16] = {0xfe,0x80,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,1};
    assert(raw9100_is_loopback_v6(v6_loopback));
    assert(raw9100_is_loopback_v6(v6_mapped_lo));
    assert(raw9100_is_loopback_v6(v6_mapped_lo2));
    assert(!raw9100_is_loopback_v6(v6_mapped_lan));
    assert(!raw9100_is_loopback_v6(v6_unspec));
    assert(!raw9100_is_loopback_v6(v6_ll));
    assert(!raw9100_is_loopback_v6(NULL));

    puts("RAW 9100 session & dual-stack loopback: 19 cases passed");
    check_capt();
    check_hp();
    return 0;
}
