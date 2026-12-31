// DEFLATE (RFC 1951) and zlib (RFC 1950) decoding for the PDF FlateDecode
// filter. Buffered output doubles as the sliding window. For image streams,
// a fixed 32 KiB window feeds a consumer without retaining the decoded image.
#include "pdf_internal.h"

#define INF_MAXBITS 15
#define INF_MAXLCODES 286
#define INF_MAXDCODES 30
#define INF_FIXLCODES 288
#define INF_WINDOW 32768u

typedef struct {
    int16_t count[INF_MAXBITS + 1];
    int16_t symbol[INF_FIXLCODES];
} inf_huff_t;

typedef struct {
    const uint8_t *in;
    size_t in_len, in_pos;
    uint32_t bitbuf;
    int bitcnt;
    uint8_t *out;
    size_t out_len, out_cap;
    size_t limit;
    bool fixed;
    pdf_inflate_sink_t sink;
    void *sink_ctx;
    int status;
} inf_state_t;

static const int16_t inf_lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                     35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const int16_t inf_lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                     3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const int16_t inf_dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                      257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                      8193, 12289, 16385, 24577};
static const int16_t inf_dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                     7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// Returns 0 for a complete code, > 0 for an incomplete one, < 0 when
// over-subscribed (the caller decides which of the first two is acceptable).
static int inf_build(inf_huff_t *h, const uint8_t *lengths, int n)
{
    int len, symbol;
    int offs[INF_MAXBITS + 1];

    for (len = 0; len <= INF_MAXBITS; len++)
        h->count[len] = 0;
    for (symbol = 0; symbol < n; symbol++)
        h->count[lengths[symbol]]++;
    if (h->count[0] == n)
        return 0;

    int left = 1;
    for (len = 1; len <= INF_MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0)
            return left;
    }

    offs[1] = 0;
    for (len = 1; len < INF_MAXBITS; len++)
        offs[len + 1] = offs[len] + h->count[len];
    for (symbol = 0; symbol < n; symbol++)
        if (lengths[symbol])
            h->symbol[offs[lengths[symbol]]++] = (int16_t)symbol;
    return left;
}

static int inf_bit(inf_state_t *s)
{
    if (s->bitcnt == 0) {
        if (s->in_pos >= s->in_len)
            return -1;
        s->bitbuf = s->in[s->in_pos++];
        s->bitcnt = 8;
    }
    int b = (int)(s->bitbuf & 1);
    s->bitbuf >>= 1;
    s->bitcnt--;
    return b;
}

static int inf_bits(inf_state_t *s, int need)
{
    int val = 0;
    for (int i = 0; i < need; i++) {
        int b = inf_bit(s);
        if (b < 0)
            return -1;
        val |= b << i;
    }
    return val;
}

static int inf_decode(inf_state_t *s, const inf_huff_t *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= INF_MAXBITS; len++) {
        int b = inf_bit(s);
        if (b < 0)
            return -1;
        code |= b;
        int count = h->count[len];
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static int inf_put(inf_state_t *s, uint8_t b)
{
    if (s->out_len >= s->limit) {
        s->status = s->sink ? PDF_ERR_FORMAT : PDF_ERR_MEMORY;
        return -1;
    }
    if (s->sink) {
        s->out[s->out_len++ & (INF_WINDOW - 1)] = b;
        if (!(s->out_len & (INF_WINDOW - 1))) {
            s->status = s->sink(s->sink_ctx, s->out, INF_WINDOW);
            return s->status == PDF_OK ? 0 : -1;
        }
        return 0;
    }
    if (s->out_len == s->out_cap) {
        if (s->fixed) {
            s->status = PDF_ERR_FORMAT;
            return -1;
        }
        size_t cap = s->out_cap ? s->out_cap * 2 : 1024;
        if (cap > s->limit)
            cap = s->limit;
        if (cap <= s->out_len)
            cap = s->out_len + 1;
        uint8_t *n = realloc(s->out, cap);
        if (!n) {
            s->status = PDF_ERR_MEMORY;
            return -1;
        }
        s->out = n;
        s->out_cap = cap;
    }
    s->out[s->out_len++] = b;
    return 0;
}

// Stream long matches in spans. Neither end may cross a window boundary
// without updating the cursor and handing a completed window to the sink.
static int inf_match(inf_state_t *s, size_t dist, size_t len)
{
    if (len > s->limit - s->out_len) {
        s->status = PDF_ERR_FORMAT;
        return -1;
    }
    while (len) {
        size_t to = s->out_len & (INF_WINDOW - 1);
        size_t from = (s->out_len - dist) & (INF_WINDOW - 1);
        size_t n = len;
        if (n > INF_WINDOW - to)
            n = INF_WINDOW - to;
        if (n > INF_WINDOW - from)
            n = INF_WINDOW - from;
        if (dist == 1)
            memset(s->out + to, s->out[from], n);
        else if (dist >= n)
            memmove(s->out + to, s->out + from, n);
        else {
            // A short distance repeats a pattern by reading newly written bytes.
            for (size_t i = 0; i < n; i++)
                s->out[to+i] = s->out[from+i];
        }
        s->out_len += n;
        len -= n;
        if (to + n == INF_WINDOW) {
            s->status = s->sink(s->sink_ctx, s->out, INF_WINDOW);
            if (s->status != PDF_OK)
                return -1;
        }
    }
    return 0;
}

static int inf_codes(inf_state_t *s, const inf_huff_t *lencode, const inf_huff_t *distcode)
{
    for (;;) {
        int symbol = inf_decode(s, lencode);
        if (symbol < 0)
            return -1;
        if (symbol < 256) {
            if (inf_put(s, (uint8_t)symbol))
                return -1;
        } else if (symbol > 256) {
            symbol -= 257;
            if (symbol >= 29)
                return -1;
            int extra = inf_bits(s, inf_lext[symbol]);
            if (extra < 0)
                return -1;
            int len = inf_lens[symbol] + extra;

            symbol = inf_decode(s, distcode);
            if (symbol < 0 || symbol >= 30)
                return -1;
            extra = inf_bits(s, inf_dext[symbol]);
            if (extra < 0)
                return -1;
            size_t dist = (size_t)(inf_dists[symbol] + extra);
            if (dist > s->out_len)
                return -1;
            if (s->sink && len >= 16) {
                if (inf_match(s, dist, (size_t)len))
                    return -1;
                continue;
            }
            size_t from = s->out_len - dist;
            for (int i = 0; i < len; i++) {
                size_t pos = from + (size_t)i;
                if (s->sink)
                    pos &= INF_WINDOW - 1;
                if (inf_put(s, s->out[pos]))
                    return -1;
            }
        } else {
            return 0;      // end of block
        }
    }
}

static int inf_stored(inf_state_t *s)
{
    s->bitbuf = 0;
    s->bitcnt = 0;
    if (s->in_pos + 4 > s->in_len)
        return -1;
    unsigned len = (unsigned)s->in[s->in_pos] | ((unsigned)s->in[s->in_pos + 1] << 8);
    unsigned nlen = (unsigned)s->in[s->in_pos + 2] | ((unsigned)s->in[s->in_pos + 3] << 8);
    s->in_pos += 4;
    if (len != ((~nlen) & 0xffffu))
        return -1;
    if (s->in_pos + len > s->in_len)
        return -1;
    for (unsigned i = 0; i < len; i++)
        if (inf_put(s, s->in[s->in_pos + i]))
            return -1;
    s->in_pos += len;
    return 0;
}

static int inf_fixed(inf_state_t *s)
{
    uint8_t lengths[INF_FIXLCODES];
    inf_huff_t lencode, distcode;

    for (int i = 0; i < 144; i++) lengths[i] = 8;
    for (int i = 144; i < 256; i++) lengths[i] = 9;
    for (int i = 256; i < 280; i++) lengths[i] = 7;
    for (int i = 280; i < 288; i++) lengths[i] = 8;
    inf_build(&lencode, lengths, 288);
    for (int i = 0; i < 30; i++) lengths[i] = 5;
    inf_build(&distcode, lengths, 30);
    return inf_codes(s, &lencode, &distcode);
}

static int inf_dynamic(inf_state_t *s)
{
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t lengths[INF_MAXLCODES + INF_MAXDCODES];
    inf_huff_t lencode, distcode;

    int nlen = inf_bits(s, 5);
    int ndist = inf_bits(s, 5);
    int ncode = inf_bits(s, 4);
    if (nlen < 0 || ndist < 0 || ncode < 0)
        return -1;
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > INF_MAXLCODES || ndist > INF_MAXDCODES)
        return -1;

    memset(lengths, 0, 19);
    for (int i = 0; i < ncode; i++) {
        int b = inf_bits(s, 3);
        if (b < 0)
            return -1;
        lengths[order[i]] = (uint8_t)b;
    }
    if (inf_build(&lencode, lengths, 19) != 0)
        return -1;      // the code length code must be complete

    int index = 0;
    while (index < nlen + ndist) {
        int symbol = inf_decode(s, &lencode);
        if (symbol < 0)
            return -1;
        if (symbol < 16) {
            lengths[index++] = (uint8_t)symbol;
            continue;
        }
        int len = 0, rep;
        if (symbol == 16) {
            if (index == 0)
                return -1;
            len = lengths[index - 1];
            rep = inf_bits(s, 2);
            if (rep < 0)
                return -1;
            rep += 3;
        } else if (symbol == 17) {
            rep = inf_bits(s, 3);
            if (rep < 0)
                return -1;
            rep += 3;
        } else {
            rep = inf_bits(s, 7);
            if (rep < 0)
                return -1;
            rep += 11;
        }
        if (index + rep > nlen + ndist)
            return -1;
        while (rep--)
            lengths[index++] = (uint8_t)len;
    }
    if (lengths[256] == 0)
        return -1;      // no end-of-block code

    int err = inf_build(&lencode, lengths, nlen);
    if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1]))
        return -1;
    err = inf_build(&distcode, lengths + nlen, ndist);
    if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1]))
        return -1;
    return inf_codes(s, &lencode, &distcode);
}

static int inf_run(inf_state_t *s)
{
    int err = 0, last = 0;

    while (!last && !err) {
        last = inf_bit(s);
        int type = inf_bits(s, 2);
        if (last < 0 || type < 0) {
            err = -1;
            break;
        }
        if (type == 0)
            err = inf_stored(s);
        else if (type == 1)
            err = inf_fixed(s);
        else if (type == 2)
            err = inf_dynamic(s);
        else
            err = -1;
    }

    if (err)
        return s->status ? s->status : PDF_ERR_FORMAT;
    return PDF_OK;
}

int pdf_inflate_raw(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit)
{
    inf_state_t s = {.in = in, .in_len = in_len, .limit = limit};
    int status = inf_run(&s);
    if (status != PDF_OK) {
        free(s.out);
        *out = NULL;
        *out_len = 0;
        return status;
    }
    *out = s.out;
    *out_len = s.out_len;
    return PDF_OK;
}

int pdf_inflate_raw_bound(const uint8_t *in, size_t in_len, uint8_t *out, size_t expected_len)
{
    if (!in || !in_len || !out || !expected_len)
        return PDF_ERR_FORMAT;
    inf_state_t s = {
        .in = in,
        .in_len = in_len,
        .out = out,
        .out_cap = expected_len,
        .limit = expected_len,
        .fixed = true,
    };
    int status = inf_run(&s);
    if (status != PDF_OK || s.out_len != expected_len)
        return status != PDF_OK ? status : PDF_ERR_FORMAT;
    return PDF_OK;
}

static bool zlib_header(const uint8_t *in, size_t len)
{
    return len >= 2 && in[0] % 16 == 8 && in[0] >> 4 <= 7 &&
           ((unsigned)in[0] * 256 + in[1]) % 31 == 0 && !(in[1] & 0x20);
}

int pdf_inflate_zlib(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit)
{
    *out = NULL;
    *out_len = 0;
    if (!zlib_header(in, in_len))
        return PDF_ERR_FORMAT;    // not deflate, bad check, or a preset dictionary
    return pdf_inflate_raw(in + 2, in_len - 2, out, out_len, limit);
}

int pdf_inflate_zlib_stream(const uint8_t *in, size_t in_len, size_t limit, pdf_inflate_sink_t sink, void *ctx)
{
    if (!in || !sink || !in_len)
        return PDF_ERR_FORMAT;
    // As in decode_chain, accept a bare DEFLATE stream when the wrapper
    // is absent. Decide before emitting any rows so we never replay a sink.
    if (zlib_header(in, in_len)) {
        if (in_len < 6)
            return PDF_ERR_FORMAT;
        in += 2;
        in_len -= 6;
    }
    inf_state_t s = {.in = in, .in_len = in_len, .limit = limit, .sink = sink, .sink_ctx = ctx};
    s.out = malloc(INF_WINDOW);
    if (!s.out)
        return PDF_ERR_MEMORY;
    int status = inf_run(&s);
    if (status == PDF_OK && s.out_len != limit)
        status = PDF_ERR_FORMAT;
    size_t tail = s.out_len & (INF_WINDOW - 1);
    if (status == PDF_OK && tail)
        status = sink(ctx, s.out, tail);
    free(s.out);
    return status;
}
