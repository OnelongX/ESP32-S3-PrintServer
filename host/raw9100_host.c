#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "raw9100_session.h"

static const uint8_t binary[] = {0, 0xff, '\r', '\n', 0x80, 0x1b, 0, 0xfe, 7};

typedef struct {
    size_t input_len, pos, written, read_stop;
    bool deny, fail_write, fail_flush;
    unsigned opens, flushes, ends;
    bool abort_job;
    uint8_t result[sizeof(binary)];
} fixture_t;

static int read_data(void *ctx, uint8_t *buf, size_t cap)
{
    fixture_t *f = ctx;
    if (f->read_stop && f->pos + 1 >= f->read_stop)
        return -1;
    size_t n = f->input_len - f->pos;
    if (n > cap)
        n = cap;
    memcpy(buf, binary + f->pos, n);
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

static void run(fixture_t *f, raw9100_result_t status, unsigned opens,
                unsigned flushes, unsigned ends, bool abort_job)
{
    const raw9100_io_t io = {read_data, begin, write_data, flush, end};
    uint8_t buf[4];
    assert(raw9100_session(&io, f, buf, sizeof(buf)) == status);
    assert(f->opens == opens && f->flushes == flushes && f->ends == ends && f->abort_job == abort_job);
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
    return 0;
}
