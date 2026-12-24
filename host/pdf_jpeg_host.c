// Round-trip check of the PDF JPEG decoder: encodes a synthetic image with
// the scanner's baseline encoder, decodes it again and compares. Luminance is
// the reference for the reduced-resolution paths, because 4:2:0 chroma covers
// a larger area than one output pixel there.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jpeg.h"
#include "jpeg_enc.h"

typedef struct {
    uint8_t *p;
    size_t n, cap;
} sink_t;

static int sink_write(void *user, const uint8_t *data, size_t len)
{
    sink_t *s = user;
    if (s->n + len > s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 65536;
        while (cap < s->n + len)
            cap *= 2;
        uint8_t *p = realloc(s->p, cap);
        if (!p)
            return -1;
        s->p = p;
        s->cap = cap;
    }
    memcpy(s->p + s->n, data, len);
    s->n += len;
    return 0;
}

static void make_image(uint8_t *rgb, int w, int h)
{
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t *p = rgb + ((size_t)y * w + x) * 3;
            p[0] = (uint8_t)(x * 255 / (w - 1));
            p[1] = (uint8_t)(y * 255 / (h - 1));
            p[2] = (uint8_t)(((x / 8 + y / 8) & 1) ? 200 : 60);
        }
    }
}

static int encode(const uint8_t *rgb, int w, int h, bool gray, sink_t *out)
{
    jpeg_enc_t *e = jpeg_enc_create_ex(w, h, 90, 0, gray, sink_write, out);
    if (!e)
        return -1;
    for (int y = 0; y < h; y++)
        if (jpeg_enc_add_line(e, rgb + (size_t)y * w * 3)) {
            jpeg_enc_free(e);
            return -1;
        }
    int rc = jpeg_enc_finish(e);
    jpeg_enc_free(e);
    return rc;
}

static double luma(const uint8_t *p)
{
    return 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
}

static double dec_luma(const pdf_image_t *img, int x, int y)
{
    const uint8_t *p = img->data + ((size_t)y * img->width + x) * img->comps;
    return img->comps == 1 ? p[0] : luma(p);
}

// mean absolute error of the decoded luminance against a box average
static double compare_luma(const pdf_image_t *img, const uint8_t *rgb, int w, int h, int factor)
{
    double sum = 0;
    long count = 0;
    for (int y = 0; y < img->height; y++) {
        for (int x = 0; x < img->width; x++) {
            double acc = 0;
            int n = 0;
            for (int dy = 0; dy < factor; dy++) {
                for (int dx = 0; dx < factor; dx++) {
                    int sx = x * factor + dx, sy = y * factor + dy;
                    if (sx >= w || sy >= h)
                        continue;
                    acc += luma(rgb + ((size_t)sy * w + sx) * 3);
                    n++;
                }
            }
            if (!n)
                continue;
            double d = acc / n - dec_luma(img, x, y);
            sum += d < 0 ? -d : d;
            count++;
        }
    }
    return count ? sum / count : 0;
}

static double compare_rgb(const pdf_image_t *img, const uint8_t *rgb, int w, int h)
{
    double sum = 0;
    long count = 0;
    for (int y = 0; y < img->height; y++) {
        for (int x = 0; x < img->width; x++) {
            const uint8_t *src = rgb + ((size_t)y * w + x) * 3;
            const uint8_t *dst = img->data + ((size_t)y * img->width + x) * img->comps;
            for (int c = 0; c < 3; c++) {
                double d = (double)src[c] - (double)dst[c];
                sum += d < 0 ? -d : d;
                count++;
            }
        }
    }
    return count ? sum / count : 0;
}

int main(void)
{
    const int w = 96, h = 72;
    uint8_t *rgb = malloc((size_t)w * h * 3);
    if (!rgb)
        return 1;
    make_image(rgb, w, h);

    int failures = 0;
    for (int gray = 0; gray <= 1; gray++) {
        sink_t s = {0};
        if (encode(rgb, w, h, gray != 0, &s)) {
            printf("encode failed\n");
            failures++;
            continue;
        }
        printf("%s: encoded %lu bytes\n", gray ? "gray" : "colour", (unsigned long)s.n);

        pdf_image_t img;
        int st = pdf_jpeg_decode(s.p, s.n, w, h, 4u << 20, &img);
        if (st != PDF_OK) {
            printf("  decode failed: %s\n", pdf_strerror(st));
            failures++;
            free(s.p);
            continue;
        }
        double mae = img.comps == 3 ? compare_rgb(&img, rgb, w, h) : compare_luma(&img, rgb, w, h, 1);
        printf("  full size %dx%d comps %d, mean abs error %.2f\n", img.width, img.height, img.comps, mae);
        if (img.width != w || img.height != h || img.comps != (gray ? 1 : 3) || mae > 6.0)
            failures++;
        free(img.data);

        for (int factor = 2; factor <= 8; factor *= 2) {
            st = pdf_jpeg_decode(s.p, s.n, w / factor, h / factor, 4u << 20, &img);
            if (st != PDF_OK) {
                printf("  1/%d decode failed: %s\n", factor, pdf_strerror(st));
                failures++;
                break;
            }
            mae = compare_luma(&img, rgb, w, h, factor);
            printf("  1/%d size %dx%d, luminance error %.2f\n", factor, img.width, img.height, mae);
            if (img.width < w / factor || img.width > (w + factor - 1) / factor || mae > 8.0)
                failures++;
            free(img.data);
        }

        st = pdf_jpeg_decode(s.p, s.n / 2, w, h, 4u << 20, &img);
        printf("  truncated: %s\n", st == PDF_OK ? "decoded (missing data padded)" : pdf_strerror(st));
        free(img.data);

        st = pdf_jpeg_decode(s.p, s.n, w, h, 64, &img);
        printf("  tiny budget: %s\n", pdf_strerror(st));
        if (st == PDF_OK) {
            failures++;
            free(img.data);
        }
        free(s.p);
    }

    free(rgb);
    printf("failures: %d\n", failures);
    return failures ? 1 : 0;
}