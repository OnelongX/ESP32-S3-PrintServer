// Stream filters other than Flate: ASCIIHex, ASCII85, RunLength, LZW and the
// PNG/TIFF predictors that Flate and LZW streams may carry. Portable C.
#include "pdf_internal.h"

static int hexval(uint8_t c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int pdf_asciihex_decode(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit)
{
    pdf_buf_t b;
    pdf_buf_init(&b, limit);
    int hi = -1;
    for (size_t i = 0; i < in_len; i++) {
        uint8_t c = in[i];
        if (c == '>')
            break;
        int v = hexval(c);
        if (v < 0)
            continue;
        if (hi < 0) {
            hi = v;
        } else {
            if (!pdf_buf_put(&b, (uint8_t)((hi << 4) | v))) {
                free(b.p);
                return PDF_ERR_MEMORY;
            }
            hi = -1;
        }
    }
    if (hi >= 0 && !pdf_buf_put(&b, (uint8_t)(hi << 4))) {
        free(b.p);
        return PDF_ERR_MEMORY;
    }
    *out = pdf_buf_finish(&b, out_len);
    return *out || !*out_len ? PDF_OK : PDF_ERR_MEMORY;
}

int pdf_ascii85_decode(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit)
{
    pdf_buf_t b;
    pdf_buf_init(&b, limit);
    uint64_t tuple = 0;
    int count = 0;
    size_t i = 0;
    if (in_len >= 2 && in[0] == '<' && in[1] == '~')
        i = 2;

    for (; i < in_len; i++) {
        uint8_t c = in[i];
        if (c == '~')
            break;
        if (pdf_is_ws(c))
            continue;
        if (c == 'z' && count == 0) {
            static const uint8_t zeros[4] = {0, 0, 0, 0};
            if (!pdf_buf_write(&b, zeros, 4)) {
                free(b.p);
                return PDF_ERR_MEMORY;
            }
            continue;
        }
        if (c < '!' || c > 'u') {
            free(b.p);
            return PDF_ERR_FORMAT;
        }
        tuple = tuple * 85 + (uint64_t)(c - '!');
        if (++count == 5) {
            if (tuple > 0xffffffffULL) {
                free(b.p);
                return PDF_ERR_FORMAT;
            }
            uint8_t t[4] = {(uint8_t)(tuple >> 24), (uint8_t)(tuple >> 16), (uint8_t)(tuple >> 8), (uint8_t)tuple};
            if (!pdf_buf_write(&b, t, 4)) {
                free(b.p);
                return PDF_ERR_MEMORY;
            }
            tuple = 0;
            count = 0;
        }
    }
    if (count == 1) {
        free(b.p);
        return PDF_ERR_FORMAT;
    }
    if (count > 1) {
        for (int k = count; k < 5; k++)
            tuple = tuple * 85 + 84;
        if (tuple > 0xffffffffULL) {
            free(b.p);
            return PDF_ERR_FORMAT;
        }
        uint8_t t[4] = {(uint8_t)(tuple >> 24), (uint8_t)(tuple >> 16), (uint8_t)(tuple >> 8), (uint8_t)tuple};
        if (!pdf_buf_write(&b, t, (size_t)count - 1)) {
            free(b.p);
            return PDF_ERR_MEMORY;
        }
    }
    *out = pdf_buf_finish(&b, out_len);
    return *out || !*out_len ? PDF_OK : PDF_ERR_MEMORY;
}

int pdf_runlength_decode(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit)
{
    pdf_buf_t b;
    pdf_buf_init(&b, limit);
    size_t i = 0;
    while (i < in_len) {
        uint8_t n = in[i++];
        if (n == 128)
            break;
        if (n < 128) {
            size_t cnt = (size_t)n + 1;
            if (cnt > in_len - i)
                cnt = in_len - i;
            if (!pdf_buf_write(&b, in + i, cnt)) {
                free(b.p);
                return PDF_ERR_MEMORY;
            }
            i += cnt;
        } else {
            if (i >= in_len)
                break;
            uint8_t v = in[i++];
            size_t cnt = 257 - (size_t)n;
            for (size_t k = 0; k < cnt; k++)
                if (!pdf_buf_put(&b, v)) {
                    free(b.p);
                    return PDF_ERR_MEMORY;
                }
        }
    }
    *out = pdf_buf_finish(&b, out_len);
    return *out || !*out_len ? PDF_OK : PDF_ERR_MEMORY;
}

// --- LZW ------------------------------------------------------------------

#define LZW_MAX 4096

static int lzw_code(const uint8_t *in, size_t in_len, size_t *bitpos, int bits)
{
    if (*bitpos + (size_t)bits > in_len * 8)
        return -1;
    int v = 0;
    for (int i = 0; i < bits; i++) {
        size_t p = *bitpos + (size_t)i;
        v = (v << 1) | ((in[p >> 3] >> (7 - (p & 7))) & 1);
    }
    *bitpos += (size_t)bits;
    return v;
}

// Writes the string of table entry e, last character first on a stack.
static bool lzw_emit(pdf_buf_t *b, uint8_t *stack, const uint16_t *prefix, const uint8_t *suffix, int e)
{
    int sp = 0;
    while (e >= 258 && sp < LZW_MAX) {
        stack[sp++] = suffix[e];
        e = prefix[e];
    }
    stack[sp++] = (uint8_t)e;
    for (int i = sp - 1; i >= 0; i--)
        if (!pdf_buf_put(b, stack[i]))
            return false;
    return true;
}

int pdf_lzw_decode(const uint8_t *in, size_t in_len, int early_change, uint8_t **out, size_t *out_len, size_t limit)
{
    uint16_t *prefix = malloc(LZW_MAX * sizeof(uint16_t));
    uint8_t *suffix = malloc(LZW_MAX);
    uint8_t *firstb = malloc(LZW_MAX);
    uint8_t *stack = malloc(LZW_MAX);
    if (!prefix || !suffix || !firstb || !stack) {
        free(prefix);
        free(suffix);
        free(firstb);
        free(stack);
        return PDF_ERR_MEMORY;
    }
    for (int i = 0; i < 256; i++) {
        prefix[i] = 0;
        suffix[i] = (uint8_t)i;
        firstb[i] = (uint8_t)i;
    }

    pdf_buf_t b;
    pdf_buf_init(&b, limit);
    int next = 258, bits = 9, prev = -1, status = PDF_OK;
    size_t bitpos = 0;

    for (;;) {
        int code = lzw_code(in, in_len, &bitpos, bits);
        if (code < 0)
            break;                                  // truncated input: keep what we have
        if (code == 256) {
            next = 258;
            bits = 9;
            prev = -1;
            continue;
        }
        if (code == 257)
            break;
        if (code > next || (code == next && (prev < 0 || next >= LZW_MAX))) {
            status = PDF_ERR_FORMAT;
            break;
        }

        bool ok;
        if (code == next) {
            // the encoder used the entry it is about to define
            ok = lzw_emit(&b, stack, prefix, suffix, prev) && pdf_buf_put(&b, firstb[prev]);
            if (ok) {
                prefix[next] = (uint16_t)prev;
                suffix[next] = firstb[prev];
                firstb[next] = firstb[prev];
                next++;
            }
        } else {
            ok = lzw_emit(&b, stack, prefix, suffix, code);
            if (ok && prev >= 0 && next < LZW_MAX) {
                prefix[next] = (uint16_t)prev;
                suffix[next] = firstb[code];
                firstb[next] = firstb[prev];
                next++;
            }
        }
        if (!ok) {
            status = PDF_ERR_MEMORY;
            break;
        }
        prev = code;
        if (bits < 12 && next + (early_change ? 1 : 0) >= (1 << bits))
            bits++;
    }

    free(prefix);
    free(suffix);
    free(firstb);
    free(stack);
    if (status != PDF_OK) {
        free(b.p);
        *out = NULL;
        *out_len = 0;
        return status;
    }
    *out = pdf_buf_finish(&b, out_len);
    return *out || !*out_len ? PDF_OK : PDF_ERR_MEMORY;
}

// --- predictors -----------------------------------------------------------

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc)
        return a;
    return pb <= pc ? b : c;
}

int pdf_png_predict_row(uint8_t filter, uint8_t *row, const uint8_t *prev, size_t len, size_t bpp)
{
    switch (filter) {
    case 0: break;
    case 1:
        for (size_t i = bpp; i < len; i++)
            row[i] = (uint8_t)(row[i] + row[i - bpp]);
        break;
    case 2:
        for (size_t i = 0; i < len; i++)
            row[i] = (uint8_t)(row[i] + prev[i]);
        break;
    case 3:
        for (size_t i = 0; i < len; i++) {
            int left = i >= bpp ? row[i - bpp] : 0;
            row[i] = (uint8_t)(row[i] + (left + prev[i]) / 2);
        }
        break;
    case 4:
        for (size_t i = 0; i < len; i++) {
            int left = i >= bpp ? row[i - bpp] : 0;
            int upper_left = i >= bpp ? prev[i - bpp] : 0;
            row[i] = (uint8_t)(row[i] + paeth(left, prev[i], upper_left));
        }
        break;
    default: return PDF_ERR_FORMAT;
    }
    return PDF_OK;
}

int pdf_apply_predictor(uint8_t *data, size_t len, size_t *out_len, int predictor, int colors, int bpc, int columns)
{
    *out_len = len;
    if (predictor < 2)
        return PDF_OK;
    if (colors <= 0 || colors > 32 || bpc <= 0 || bpc > 16 || columns <= 0)
        return PDF_ERR_FORMAT;

    size_t bpp = ((size_t)colors * (size_t)bpc + 7) / 8;
    uint64_t row_bits = (uint64_t)columns * (uint64_t)colors * (uint64_t)bpc;
    uint64_t row_bytes = (row_bits + 7) / 8;
    if (row_bytes == 0 || row_bytes >= SIZE_MAX)
        return PDF_ERR_FORMAT;
    size_t row_len = (size_t)row_bytes;

    if (predictor == 2) {
        if (bpc != 8)
            return PDF_ERR_UNSUPPORTED;             // sub-byte TIFF prediction is rare
        size_t rows = len / row_len;
        for (size_t r = 0; r < rows; r++) {
            uint8_t *row = data + r * row_len;
            for (size_t i = bpp; i < row_len; i++)
                row[i] = (uint8_t)(row[i] + row[i - bpp]);
        }
        *out_len = rows * row_len;
        return PDF_OK;
    }

    if (predictor < 10 || predictor > 15)
        return PDF_ERR_FORMAT;

    size_t stride = row_len + 1;
    size_t rows = len / stride;
    if (rows == 0)
        return PDF_ERR_FORMAT;

    uint8_t *prev = calloc(1, row_len);
    uint8_t *cur = malloc(row_len);
    if (!prev || !cur) {
        free(prev);
        free(cur);
        return PDF_ERR_MEMORY;
    }

    int status = PDF_OK;
    for (size_t r = 0; r < rows; r++) {
        const uint8_t *src = data + r * stride;
        uint8_t filter = src[0];
        memcpy(cur, src + 1, row_len);
        status = pdf_png_predict_row(filter, cur, prev, row_len, bpp);
        if (status != PDF_OK)
            break;
        memcpy(data + r * row_len, cur, row_len);
        uint8_t *swap = prev;
        prev = cur;
        cur = swap;
    }

    free(prev);
    free(cur);
    if (status == PDF_OK)
        *out_len = rows * row_len;
    return status;
}
