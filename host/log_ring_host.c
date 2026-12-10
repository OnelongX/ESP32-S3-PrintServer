// Host tests for the bounded log ring used by the cloud `diag` upload.
#include <stdio.h>
#include <string.h>

#include "log_ring.h"

static int failures;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            failures++;                                                                \
        }                                                                              \
    } while (0)

static char buf[16];
static char out[16];

static void empty(void)
{
    log_ring_reset(buf, sizeof buf);
    CHECK(log_ring_size() == 0);
    CHECK(log_ring_copy(out, sizeof out) == 0);
    CHECK(out[0] == 0);
    CHECK(log_ring_append("", 0) == 0);
    CHECK(log_ring_size() == 0);
}

static void plain(void)
{
    log_ring_reset(buf, sizeof buf);
    CHECK(log_ring_append("abc", 3) == 0);
    CHECK(log_ring_size() == 3);
    CHECK(log_ring_copy(out, sizeof out) == 3);
    CHECK(!strcmp(out, "abc"));
}

static void truncation(void)
{
    log_ring_reset(buf, sizeof buf);
    log_ring_append("abcdef", 6);
    // A smaller destination keeps the oldest bytes and NUL-terminates.
    CHECK(log_ring_copy(out, 4) == 3);
    CHECK(!strcmp(out, "abc"));
    CHECK(log_ring_copy(out, 1) == 0);
    CHECK(out[0] == 0);
    CHECK(log_ring_copy(NULL, 8) == 0);
    CHECK(log_ring_copy(out, 0) == 0);
}

static void wrap(void)
{
    log_ring_reset(buf, 8);
    CHECK(log_ring_append("abcdef", 6) == 0);
    CHECK(log_ring_append("gh", 2) == 0);
    CHECK(log_ring_copy(out, sizeof out) == 8);
    CHECK(!strcmp(out, "abcdefgh"));
    // Two more bytes drop "ab".
    CHECK(log_ring_append("ij", 2) == 2);
    CHECK(log_ring_copy(out, sizeof out) == 8);
    CHECK(!strcmp(out, "cdefghij"));
}

static void oversized(void)
{
    log_ring_reset(buf, 8);
    CHECK(log_ring_append("0123456789", 10) == 2);
    CHECK(log_ring_size() == 8);
    CHECK(log_ring_copy(out, sizeof out) == 8);
    CHECK(!strcmp(out, "23456789"));
    // A second oversized write drops everything before it.
    CHECK(log_ring_append("ABCDEFGHIJ", 10) == 10);
    CHECK(log_ring_copy(out, sizeof out) == 8);
    CHECK(!strcmp(out, "CDEFGHIJ"));
}

static void reset(void)
{
    log_ring_reset(buf, 8);
    log_ring_append("hello", 5);
    log_ring_reset(buf, 8);
    CHECK(log_ring_size() == 0);
    CHECK(log_ring_copy(out, sizeof out) == 0);
    CHECK(log_ring_capacity() == 8);
    log_ring_reset(NULL, 0);
    CHECK(log_ring_capacity() == 0);
    CHECK(log_ring_append("x", 1) == 0);
    CHECK(log_ring_copy(out, sizeof out) == 0);
}

int main(void)
{
    empty();
    plain();
    truncation();
    wrap();
    oversized();
    reset();
    if (failures) {
        fprintf(stderr, "log_ring_host: %d failure(s)\n", failures);
        return 1;
    }
    printf("log_ring_host: all checks passed\n");
    return 0;
}
