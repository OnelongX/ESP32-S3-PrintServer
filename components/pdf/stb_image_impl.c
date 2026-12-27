#include "jpeg.h"

#include <limits.h>

#ifdef ESP_PLATFORM
#include "pdf_alloc.h"
#define STBI_MALLOC pdf_heap_malloc
#define STBI_REALLOC pdf_heap_realloc
#define STBI_FREE free
#else
#define STBI_MALLOC malloc
#define STBI_REALLOC realloc
#define STBI_FREE free
#endif

#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_MAX_DIMENSIONS 10000
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

// Keep an independent entropy cursor and the Huffman tables in force at
// each SOS. Complete every refinement of a strip before reusing its blocks.
// The input is the seekable PDF spool. No full-frame coefficient array.
typedef struct {
    stbi__context input;
    stbi__jpeg j;
} scan_t;

static int next_mcu(stbi__jpeg *j)
{
    if (!j->todo) {
        if (j->code_bits < 24)
            stbi__grow_buffer_unsafe(j);
        if (!STBI__RESTART(j->marker))
            return 0;
        stbi__jpeg_reset(j);
    }
    --j->todo;
    return 1;
}

static int scan_strip(stbi__jpeg *j, short *blocks, int my, int cols)
{
    int h = j->img_comp[0].h, v = j->img_comp[0].v;
    int stride = cols * h;
    if (j->scan_n == 1) {
        // Only Y is needed for grayscale. Single-component scans omit
        // padding blocks at the right and bottom edges.
        if (j->order[0] != 0)
            return 1;
        int ac = j->img_comp[0].ha, dc = j->img_comp[0].hd;
        for (int y = 0; y < v && (my*v + y)*8 < (int)j->s->img_y; y++) {
            for (int x = 0; x*8 < (int)j->s->img_x; x++) {
                short *block = blocks + (y * stride + x) * 64;
                if (!next_mcu(j))
                    return 0;
                if (j->spec_start) {
                    if (!stbi__jpeg_decode_block_prog_ac(j, block, &j->huff_ac[ac], j->fast_ac[ac]))
                        return 0;
                } else if (!stbi__jpeg_decode_block_prog_dc(j, block, &j->huff_dc[dc], 0))
                    return 0;
            }
        }
        return 1;
    }
    // Interleaved progressive scans contain DC only. Consume chroma to
    // preserve the cursor and predictors, retaining only luminance.
    if (j->spec_start || j->spec_end)
        return 0;
    short unused[64] = {0};
    for (int x = 0; x < cols; x++) {
        if (!next_mcu(j))
            return 0;
        for (int i = 0; i < j->scan_n; i++) {
            int c = j->order[i];
            for (int dy = 0; dy < j->img_comp[c].v; dy++)
                for (int dx = 0; dx < j->img_comp[c].h; dx++) {
                    short *block = c ? unused : blocks + (dy * stride + x*h + dx)*64;
                    if (!stbi__jpeg_decode_block_prog_dc(j, block, &j->huff_dc[j->img_comp[c].hd], c))
                        return 0;
                }
        }
    }
    return 1;
}

static void store_block(short *block, stbi__uint16 *quant, int x0, int y0,
                        int w, int h, int step, pdf_image_t *out)
{
    uint8_t pixels[64];
    stbi__jpeg_dequantize(block, quant);
    stbi__idct_block(pixels, 8, block);
    for (int y = 0; y < 8 && y0+y < h; y += step)
        for (int x = 0; x < 8 && x0+x < w; x += step) {
            unsigned sum = 0, count = 0;
            for (int v = y; v < y+step && y0+v < h; v++)
                for (int u = x; u < x+step && x0+u < w; u++) {
                    sum += pixels[v*8+u];
                    count++;
                }
            out->data[(size_t)((y0+y)/step) * out->width + (x0+x)/step] =
                (uint8_t)((sum + count/2) / count);
        }
}

int pdf_progressive_jpeg_decode(const uint8_t *data, size_t len, size_t max_bytes,
                                int (*tick)(void *), void *user, pdf_image_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!data || len > INT_MAX)
        return PDF_ERR_FORMAT;
    enum { MAX_SCANS = 24 };
    scan_t *scans[MAX_SCANS];
    int count = 0, status = PDF_ERR_FORMAT;
    short *blocks = NULL;
    stbi__context input;
    stbi__jpeg *j = calloc(1, sizeof(*j));
    if (!j)
        return PDF_ERR_MEMORY;
    stbi__start_mem(&input, data, (int)len);
    j->s = &input;
    if (!stbi__decode_jpeg_header(j, STBI__SCAN_header))
        goto done;
    int w = input.img_x, h = input.img_y;
    int hs = j->img_comp[0].h, vs = j->img_comp[0].v;
    if (!j->progressive || (input.img_n != 1 && input.img_n != 3) ||
        (input.img_n == 3 && (j->rgb == 3 || j->app14_color_transform == 0))) {
        status = PDF_ERR_UNSUPPORTED;
        goto done;
    }
    for (int i = 1; i < input.img_n; i++)
        if (j->img_comp[i].h > hs || j->img_comp[i].v > vs)
            goto done;
    int cols = (w + hs*8 - 1) / (hs*8);
    size_t block_bytes = (size_t)cols * hs * vs * 64 * sizeof(short);
    size_t scratch = sizeof(*j) + block_bytes;
    bool have_dc = false;
    int marker = stbi__get_marker(j);
    while (!stbi__EOI(marker)) {
        if (!stbi__SOS(marker)) {
            if (!stbi__process_marker(j, marker))
                goto done;
            marker = stbi__get_marker(j);
            continue;
        }
        if (!stbi__process_scan_header(j))
            goto done;
        if (count == MAX_SCANS || (scratch += sizeof(scan_t)) >= max_bytes) {
            status = PDF_ERR_MEMORY;
            goto done;
        }
        scan_t *s = malloc(sizeof(*s));
        if (!s) {
            status = PDF_ERR_MEMORY;
            goto done;
        }
        scans[count++] = s;
        s->input = input;
        s->j = *j;
        s->j.s = &s->input;
        stbi__jpeg_reset(&s->j);
        if (!j->spec_start && !j->succ_high)
            for (int i = 0; i < j->scan_n; i++)
                if (!j->order[i])
                    have_dc = true;
        do {
            marker = stbi__skip_jpeg_junk_at_end(j);
        } while (STBI__RESTART(marker));
        if (marker == STBI__MARKER_none)
            goto done;
        s->input.img_buffer_end = input.img_buffer;
    }
    if (!have_dc || !j->dequant[j->img_comp[0].tq][0])
        goto done;

    status = PDF_ERR_MEMORY;
    blocks = malloc(block_bytes);
    if (!blocks)
        goto done;
    int step;
    for (step = 1; step <= 8; step *= 2) {
        out->width = (w + step - 1) / step;
        out->height = (h + step - 1) / step;
        size_t size = (size_t)out->width * out->height;
        if (size <= max_bytes - scratch && (out->data = malloc(size)) != NULL)
            break;
    }
    if (!out->data)
        goto done;
    out->comps = 1;
    for (int my = 0; my*vs*8 < h; my++) {
        if (!(my % 4) && tick && tick(user)) {
            status = PDF_ERR_STOPPED;
            goto done;
        }
        memset(blocks, 0, block_bytes);
        for (int i = 0; i < count; i++) {
            if (!scan_strip(&scans[i]->j, blocks, my, cols)) {
                status = PDF_ERR_FORMAT;
                goto done;
            }
        }
        for (int y = 0; y < vs && (my*vs+y)*8 < h; y++)
            for (int x = 0; x*8 < w; x++)
                store_block(blocks + 64*(y*cols*hs+x), j->dequant[j->img_comp[0].tq],
                            x*8, (my*vs+y)*8, w, h, step, out);
    }
    status = PDF_OK;
done:
    if (status != PDF_OK) {
        free(out->data);
        memset(out, 0, sizeof(*out));
    }
    for (int i = 0; i < count; i++)
        free(scans[i]);
    free(blocks);
    free(j);
    return status;
}
