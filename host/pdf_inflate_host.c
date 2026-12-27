// Round-trip check of the DEFLATE decoder used by the PDF reader: reads
// records of [u32 raw_len][u32 comp_len][comp bytes] and compares each inflated
// result with the matching slice of the raw file. The vectors come from
// tools/gen_pdf_inflate_vectors.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pdf_internal.h"

static uint8_t *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc((size_t)n);
    if (!p || fread(p, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(p);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return p;
}

typedef struct {
    const uint8_t *data;
    size_t left;
    int calls;
    bool stop;
} comparison_t;

static int compare_chunk(void *user, const uint8_t *chunk, size_t len)
{
    comparison_t *c = user;
    c->calls++;
    if (len > c->left || memcmp(c->data, chunk, len))
        return PDF_ERR_FORMAT;
    c->data += len;
    c->left -= len;
    return c->stop ? PDF_ERR_STOPPED : PDF_OK;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s comp.bin raw.bin\n", argv[0]);
        return 2;
    }
    size_t comp_len = 0, raw_len = 0;
    uint8_t *comp = read_all(argv[1], &comp_len);
    uint8_t *raw = read_all(argv[2], &raw_len);
    if (!comp || !raw)
        return 1;

    size_t cpos = 0, rpos = 0;
    int records = 0, failures = 0;
    while (cpos + 8 <= comp_len) {
        uint32_t want = (uint32_t)comp[cpos] | ((uint32_t)comp[cpos + 1] << 8) |
                        ((uint32_t)comp[cpos + 2] << 16) | ((uint32_t)comp[cpos + 3] << 24);
        uint32_t clen = (uint32_t)comp[cpos + 4] | ((uint32_t)comp[cpos + 5] << 8) |
                        ((uint32_t)comp[cpos + 6] << 16) | ((uint32_t)comp[cpos + 7] << 24);
        cpos += 8;
        if (cpos + clen > comp_len || rpos + want > raw_len) {
            fprintf(stderr, "record %d: truncated input\n", records);
            failures++;
            break;
        }
        uint8_t *out = NULL;
        size_t out_len = 0;
        int st = pdf_inflate_zlib(comp + cpos, clen, &out, &out_len, (size_t)want + 1024);
        if (st != PDF_OK || out_len != want || (want && memcmp(out, raw + rpos, want))) {
            fprintf(stderr, "record %d: mismatch (status %d, got %lu want %lu)\n", records, st,
                    (unsigned long)out_len, (unsigned long)want);
            failures++;
        }
        free(out);
        comparison_t check = {.data = raw + rpos, .left = want};
        st = pdf_inflate_zlib_stream(comp + cpos, clen, want, compare_chunk, &check);
        if (st != PDF_OK || check.left) {
            fprintf(stderr, "record %d: streaming mismatch (%d)\n", records, st);
            failures++;
        }
        if (want >= 32768) {
            check = (comparison_t){.data = raw + rpos, .left = want, .stop = true};
            st = pdf_inflate_zlib_stream(comp + cpos, clen, want, compare_chunk, &check);
            if (st != PDF_ERR_STOPPED || check.calls != 1)
                failures++;
            check = (comparison_t){.data = raw + rpos, .left = want};
            st = pdf_inflate_zlib_stream(comp + cpos, clen, want - 1, compare_chunk, &check);
            if (st != PDF_ERR_FORMAT)
                failures++;
        }
        cpos += clen;
        rpos += want;
        records++;
    }
    printf("records: %d, failures: %d\n", records, failures);
    free(comp);
    free(raw);
    return failures ? 1 : 0;
}