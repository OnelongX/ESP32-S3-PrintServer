// Baseline JPEG (ITU T.81) decoder for PDF /DCTDecode images. Portable C.
// Progressive JPEG uses the scan reader in stb_image_impl.c.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "pdf.h"
#include "pdf_alloc.h"

typedef struct {
    int width, height;     // decoded size (a multiple of 1/scale of the coded size)
    int comps;             // 1 = gray, 3 = RGB
    uint8_t *data;         // width * height * comps, row 0 first
} pdf_image_t;

// Decodes at the smallest resolution that still covers need_w x need_h, so a
// large photograph placed at print size does not need its full pixel count.
// max_bytes caps the decoded buffer. Returns PDF_OK, PDF_ERR_FORMAT,
// PDF_ERR_UNSUPPORTED or PDF_ERR_MEMORY.
int pdf_jpeg_decode(const uint8_t *data, size_t len, int need_w, int need_h, size_t max_bytes,
                    pdf_image_t *out);

int pdf_jpeg_decode_ex(const uint8_t *data, size_t len, int need_w, int need_h, size_t max_bytes,
                       bool color, int (*tick)(void *), void *user, pdf_image_t *out);
int pdf_progressive_jpeg_decode(const uint8_t *data, size_t len, size_t max_bytes,
                                int (*tick)(void *), void *user, pdf_image_t *out);
