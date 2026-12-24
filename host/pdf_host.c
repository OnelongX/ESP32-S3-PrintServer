// Native check of the PDF reader: opens a document, prints its page geometry
// and the size of each page's content stream. Usage:
//   pdf_host file.pdf            report pages, sizes and content lengths
//   pdf_host file.pdf --dump N   also write page N's content to pdf_content.bin
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pdf.h"

// Opens a buffer and touches every page, so a crash or a hang in the parser
// shows up. Returns 1 when the document opened.
static int exercise(const uint8_t *buf, size_t len)
{
    pdf_doc_t *doc = NULL;
    if (pdf_open(&doc, buf, len, NULL) != PDF_OK)
        return 0;
    for (int p = 0; p < pdf_page_count(doc); p++) {
        const uint8_t *content = NULL;
        size_t n = 0;
        double w = 0, h = 0;
        pdf_page_size(doc, p, &w, &h);
        pdf_page_content(doc, p, &content, &n);
        pdf_release_page_content(doc);
    }
    pdf_close(doc);
    return 1;
}

// Truncations and single-byte corruptions of a real document: the parser must
// either reject the file or read it, never crash.
static int fuzz(const uint8_t *data, size_t size)
{
    uint8_t *copy = malloc(size);
    if (!copy)
        return 1;

    int opened = 0, runs = 0;
    size_t step = size / 64 ? size / 64 : 1;
    for (size_t n = 0; n <= size; n += step) {
        memcpy(copy, data, n);
        opened += exercise(copy, n);
        runs++;
    }

    uint32_t state = 20261223u;
    for (int i = 0; i < 300; i++) {
        memcpy(copy, data, size);
        for (int k = 0; k < 8; k++) {
            state = state * 1664525u + 1013904223u;
            copy[(state >> 8) % size] ^= (uint8_t)(1u << (state & 7));
        }
        opened += exercise(copy, size);
        runs++;
    }

    free(copy);
    printf("fuzz runs: %d, opened: %d\n", runs, opened);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s file.pdf [--dump N | --fuzz]\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror("open");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fprintf(stderr, "empty file\n");
        fclose(f);
        return 1;
    }
    uint8_t *data = malloc((size_t)size);
    if (!data || fread(data, 1, (size_t)size, f) != (size_t)size) {
        fprintf(stderr, "read failed\n");
        fclose(f);
        free(data);
        return 1;
    }
    fclose(f);

    if (argc >= 3 && !strcmp(argv[2], "--fuzz")) {
        int rc = fuzz(data, (size_t)size);
        free(data);
        return rc;
    }

    pdf_doc_t *doc = NULL;
    int st = pdf_open(&doc, data, (size_t)size, NULL);
    if (st != PDF_OK) {
        fprintf(stderr, "open failed: %s (%d)\n", pdf_strerror(st), st);
        free(data);
        return 1;
    }

    int pages = pdf_page_count(doc);
    printf("pages: %d\n", pages);
    int dump = (argc >= 4 && !strcmp(argv[2], "--dump")) ? atoi(argv[3]) : 0;

    for (int p = 0; p < pages; p++) {
        double w = 0, h = 0;
        pdf_page_size(doc, p, &w, &h);
        const uint8_t *content = NULL;
        size_t len = 0;
        st = pdf_page_content(doc, p, &content, &len);
        if (st == PDF_OK)
            printf("page %d: %.1f x %.1f pt, content %lu bytes\n", p + 1, w, h, (unsigned long)len);
        else
            printf("page %d: %.1f x %.1f pt, content failed: %s\n", p + 1, w, h, pdf_strerror(st));

        if (st == PDF_OK && dump == p + 1) {
            FILE *o = fopen("pdf_content.bin", "wb");
            if (o) {
                fwrite(content, 1, len, o);
                fclose(o);
                printf("  wrote pdf_content.bin\n");
            }
        }
        pdf_release_page_content(doc);
    }

    pdf_close(doc);
    free(data);
    return 0;
}