// Regression for legitimate zero-length IPP fields and empty response fragments.
#include <stdio.h>
#include <string.h>
#include "ipp.h"

#define REQUIRE(cond) do { if (!(cond)) { fprintf(stderr, "IPP output check failed: %s\n", #cond); return 1; } } while (0)

int main(void)
{
    ipp_out_t dst, empty;
    ipp_out_init(&dst);
    ipp_out_init(&empty);
    ipp_out_append(&dst, &empty);
    REQUIRE(!dst.oom && !dst.buf && dst.len == 0 && dst.cap == 0);

    ipp_out_coll_begin(&dst, "media");
    ipp_out_member(&dst, "x");
    ipp_out_int(&dst, IPP_TAG_INTEGER, NULL, 42);
    ipp_out_coll_end(&dst);
    static const uint8_t expected[] = {
        0x34, 0, 5, 'm', 'e', 'd', 'i', 'a', 0, 0,
        0x4a, 0, 0, 0, 1, 'x',
        0x21, 0, 0, 0, 4, 0, 0, 0, 42,
        0x37, 0, 0, 0, 0,
    };
    ipp_out_append(&dst, &empty);
    REQUIRE(!dst.oom && dst.len == sizeof(expected) && !memcmp(dst.buf, expected, sizeof(expected)));

    empty.oom = true;
    ipp_out_append(&dst, &empty);
    REQUIRE(dst.oom && dst.len == sizeof(expected));
    ipp_out_free(&dst);
    ipp_out_free(&empty);

    char str_buf[16];
    ipp_attr_t zero_attr = {0};
    REQUIRE(!strcmp(ipp_attr_str(&zero_attr, str_buf, sizeof(str_buf)), ""));
    REQUIRE(!strcmp(ipp_attr_str(&zero_attr, str_buf, 1), ""));
    REQUIRE(ipp_attr_is(&zero_attr, ""));
    REQUIRE(!ipp_attr_is(&zero_attr, "urf"));
    REQUIRE(ipp_attr_int(&zero_attr, -7) == -7);
    puts("IPP empty fields and fragments: wire bytes unchanged");
    return 0;
}
