// Object model of the PDF reader: memory accounting, the object maps, the
// lexer and the parser. Objects are parsed on demand from the cross-reference
// table and stay owned by the document until pdf_close().
#include "pdf_internal.h"

// --- memory ---------------------------------------------------------------

void *pdf_alloc(pdf_doc_t *doc, size_t size)
{
    if (!size)
        size = 1;
    if (size > doc->mem_limit || doc->mem_used > doc->mem_limit - size)
        return NULL;
    void *p = calloc(1, size);
    if (p)
        doc->mem_used += size;
    return p;
}

void *pdf_realloc(pdf_doc_t *doc, void *p, size_t old_size, size_t size)
{
    if (!size)
        size = 1;
    if (size > old_size && (size - old_size > doc->mem_limit || doc->mem_used > doc->mem_limit - (size - old_size)))
        return NULL;
    void *n = realloc(p, size);
    if (!n)
        return NULL;
    doc->mem_used = doc->mem_used - old_size + size;
    return n;
}

void pdf_free(pdf_doc_t *doc, void *p, size_t size)
{
    if (!p)
        return;
    free(p);
    doc->mem_used = doc->mem_used >= size ? doc->mem_used - size : 0;
}

pdf_obj_t *pdf_obj_new(pdf_doc_t *doc, pdf_type_t type)
{
    pdf_obj_t *o = pdf_alloc(doc, sizeof(*o));
    if (!o)
        return NULL;
    if (doc->nobjs == doc->objs_cap) {
        size_t cap = doc->objs_cap ? doc->objs_cap * 2 : 64;
        pdf_obj_t **n = realloc(doc->objs, cap * sizeof(*n));
        if (!n) {
            pdf_free(doc, o, sizeof(*o));
            return NULL;
        }
        doc->objs = n;
        doc->objs_cap = cap;
    }
    o->type = (uint8_t)type;
    doc->objs[doc->nobjs++] = o;
    return o;
}

// --- growable buffer ------------------------------------------------------

void pdf_buf_init(pdf_buf_t *b, size_t limit)
{
    memset(b, 0, sizeof(*b));
    b->limit = limit;
}

static bool buf_grow(pdf_buf_t *b, size_t need)
{
    if (need > b->limit || b->n > b->limit - need) {
        b->oom = true;
        return false;
    }
    if (b->n + need <= b->cap)
        return true;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->n + need) {
        if (cap > b->limit / 2) {
            cap = b->limit;
            break;
        }
        cap *= 2;
    }
    if (cap > b->limit)
        cap = b->limit;
    uint8_t *p = realloc(b->p, cap);
    if (!p) {
        b->oom = true;
        return false;
    }
    b->p = p;
    b->cap = cap;
    return true;
}

bool pdf_buf_put(pdf_buf_t *b, uint8_t c)
{
    if (!buf_grow(b, 1))
        return false;
    b->p[b->n++] = c;
    return true;
}

bool pdf_buf_write(pdf_buf_t *b, const uint8_t *data, size_t len)
{
    if (!len)
        return true;
    if (!buf_grow(b, len))
        return false;
    memcpy(b->p + b->n, data, len);
    b->n += len;
    return true;
}

uint8_t *pdf_buf_finish(pdf_buf_t *b, size_t *len)
{
    if (b->oom) {
        free(b->p);
        b->p = NULL;
        b->n = 0;
        return NULL;
    }
    *len = b->n;
    uint8_t *p = b->p;
    b->p = NULL;
    b->n = b->cap = 0;
    return p;
}

// --- map ------------------------------------------------------------------

static uint32_t map_hash(uint32_t key, size_t cap)
{
    return (key * 2654435761u) & (uint32_t)(cap - 1);
}

bool pdf_map_get(const pdf_map_t *m, uint32_t key, pdf_map_slot_t *out)
{
    if (!m->cap)
        return false;
    for (size_t i = map_hash(key, m->cap);; i = (i + 1) & (m->cap - 1)) {
        const pdf_map_slot_t *s = &m->slots[i];
        if (!s->used)
            return false;
        if (s->key == key) {
            if (out)
                *out = *s;
            return true;
        }
    }
}

bool pdf_map_put(pdf_map_t *m, uint32_t key, uint32_t a, uint32_t b, uint32_t c, void *val)
{
    if (!m->cap || (m->count + 1) * 2 > m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 64;
        pdf_map_slot_t *slots = calloc(cap, sizeof(*slots));
        if (!slots)
            return false;
        for (size_t i = 0; i < m->cap; i++) {
            if (!m->slots[i].used)
                continue;
            size_t j = map_hash(m->slots[i].key, cap);
            while (slots[j].used)
                j = (j + 1) & (cap - 1);
            slots[j] = m->slots[i];
        }
        free(m->slots);
        m->slots = slots;
        m->cap = cap;
    }
    size_t i = map_hash(key, m->cap);
    while (m->slots[i].used && m->slots[i].key != key)
        i = (i + 1) & (m->cap - 1);
    if (!m->slots[i].used)
        m->count++;
    m->slots[i].key = key;
    m->slots[i].a = a;
    m->slots[i].b = b;
    m->slots[i].c = c;
    m->slots[i].val = val;
    m->slots[i].used = true;
    return true;
}

void pdf_map_free(pdf_map_t *m)
{
    free(m->slots);
    m->slots = NULL;
    m->cap = m->count = 0;
}

// --- lexer ----------------------------------------------------------------

bool pdf_is_ws(uint8_t c)
{
    return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

bool pdf_is_delim(uint8_t c)
{
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
           c == '{' || c == '}' || c == '/' || c == '%';
}

void pdf_lex_init(pdf_lex_t *lx, pdf_doc_t *doc, const uint8_t *buf, size_t len, size_t pos)
{
    lx->buf = buf;
    lx->len = len;
    lx->pos = pos < len ? pos : len;
    lx->doc = doc;
    lx->depth = 0;
}

void pdf_lex_skip_ws(pdf_lex_t *lx)
{
    for (;;) {
        while (lx->pos < lx->len && pdf_is_ws(lx->buf[lx->pos]))
            lx->pos++;
        if (lx->pos < lx->len && lx->buf[lx->pos] == '%') {
            while (lx->pos < lx->len && lx->buf[lx->pos] != '\n' && lx->buf[lx->pos] != '\r')
                lx->pos++;
        } else {
            return;
        }
    }
}

static bool token_end(const pdf_lex_t *lx, size_t at)
{
    return at >= lx->len || pdf_is_ws(lx->buf[at]) || pdf_is_delim(lx->buf[at]);
}

bool pdf_lex_kw(pdf_lex_t *lx, const char *kw)
{
    size_t n = strlen(kw);
    if (lx->pos + n > lx->len || memcmp(lx->buf + lx->pos, kw, n))
        return false;
    if (!token_end(lx, lx->pos + n))
        return false;
    lx->pos += n;
    return true;
}

// Reads a number. is_int is set for a plain integer, which is what makes a
// "N G R" reference recognisable.
bool pdf_lex_number(pdf_lex_t *lx, double *out, bool *is_int)
{
    size_t i = lx->pos;
    bool neg = false, any = false, integral = true;
    double val = 0;

    if (i < lx->len && (lx->buf[i] == '+' || lx->buf[i] == '-'))
        neg = lx->buf[i++] == '-';
    while (i < lx->len && lx->buf[i] >= '0' && lx->buf[i] <= '9') {
        val = val * 10 + (lx->buf[i++] - '0');
        any = true;
    }
    if (i < lx->len && lx->buf[i] == '.') {
        i++;
        integral = false;
        double scale = 0.1;
        while (i < lx->len && lx->buf[i] >= '0' && lx->buf[i] <= '9') {
            val += (lx->buf[i++] - '0') * scale;
            scale /= 10;
            any = true;
        }
    }
    if (!any)
        return false;
    if (i < lx->len && (lx->buf[i] == 'e' || lx->buf[i] == 'E')) {
        size_t save = i;
        i++;
        bool eneg = false;
        if (i < lx->len && (lx->buf[i] == '+' || lx->buf[i] == '-'))
            eneg = lx->buf[i++] == '-';
        if (i < lx->len && lx->buf[i] >= '0' && lx->buf[i] <= '9') {
            int exp = 0;
            while (i < lx->len && lx->buf[i] >= '0' && lx->buf[i] <= '9')
                exp = exp * 10 + (lx->buf[i++] - '0');
            for (int k = 0; k < exp && k < 64; k++)
                val = eneg ? val / 10 : val * 10;
            integral = false;
        } else {
            i = save;
        }
    }
    if (!token_end(lx, i))
        return false;
    lx->pos = i;
    *out = neg ? -val : val;
    if (is_int)
        *is_int = integral;
    return true;
}

static int hex_val(uint8_t c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Reads /Name into a fresh buffer (the caller owns it).
static char *lex_name(pdf_lex_t *lx, size_t *out_len, size_t *out_alloc)
{
    lx->pos++;                                   // '/'
    size_t start = lx->pos;
    while (lx->pos < lx->len && !pdf_is_ws(lx->buf[lx->pos]) && !pdf_is_delim(lx->buf[lx->pos]))
        lx->pos++;
    size_t raw = lx->pos - start;
    char *out = pdf_alloc(lx->doc, raw + 1);
    if (!out)
        return NULL;
    size_t n = 0;
    for (size_t i = 0; i < raw; i++) {
        uint8_t c = lx->buf[start + i];
        if (c == '#' && i + 2 < raw) {
            int h1 = hex_val(lx->buf[start + i + 1]), h2 = hex_val(lx->buf[start + i + 2]);
            if (h1 >= 0 && h2 >= 0) {
                out[n++] = (char)((h1 << 4) | h2);
                i += 2;
                continue;
            }
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
    *out_len = n;
    if (out_alloc)
        *out_alloc = raw + 1;
    return out;
}

static pdf_obj_t *parse_name(pdf_lex_t *lx)
{
    size_t len = 0, alloc = 0;
    char *p = lex_name(lx, &len, &alloc);
    if (!p)
        return NULL;
    pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_NAME);
    if (!o) {
        pdf_free(lx->doc, p, alloc);
        return NULL;
    }
    o->u.name.p = p;
    o->u.name.len = len;
    return o;
}

// Takes ownership of a finished buffer, charging it to the document budget.
static uint8_t *take_buf(pdf_doc_t *doc, pdf_buf_t *b, size_t *len)
{
    uint8_t *p = pdf_buf_finish(b, len);
    if (!p)
        return NULL;
    if (*len > doc->mem_limit || doc->mem_used > doc->mem_limit - *len) {
        free(p);
        return NULL;
    }
    doc->mem_used += *len;
    return p;
}

static pdf_obj_t *parse_literal_string(pdf_lex_t *lx)
{
    pdf_buf_t b;
    pdf_buf_init(&b, lx->doc->mem_limit);
    lx->pos++;                                   // '('
    int depth = 1;
    while (lx->pos < lx->len) {
        uint8_t c = lx->buf[lx->pos++];
        if (c == '\\') {
            if (lx->pos >= lx->len)
                break;
            uint8_t e = lx->buf[lx->pos++];
            switch (e) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case '(': case ')': case '\\': c = e; break;
            case '\r':
                if (lx->pos < lx->len && lx->buf[lx->pos] == '\n')
                    lx->pos++;
                continue;
            case '\n':
                continue;
            default:
                if (e >= '0' && e <= '7') {
                    int v = e - '0';
                    for (int k = 0; k < 2 && lx->pos < lx->len; k++) {
                        uint8_t d = lx->buf[lx->pos];
                        if (d < '0' || d > '7')
                            break;
                        v = v * 8 + (d - '0');
                        lx->pos++;
                    }
                    c = (uint8_t)v;
                } else {
                    c = e;
                }
                break;
            }
        } else if (c == '(') {
            depth++;
        } else if (c == ')') {
            if (--depth == 0)
                break;
        }
        if (!pdf_buf_put(&b, c))
            break;
    }
    size_t len = 0;
    uint8_t *p = take_buf(lx->doc, &b, &len);
    if (!p)
        return NULL;
    pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_STRING);
    if (!o) {
        pdf_free(lx->doc, p, len);
        return NULL;
    }
    o->u.str.p = p;
    o->u.str.len = len;
    return o;
}

static pdf_obj_t *parse_hex_string(pdf_lex_t *lx)
{
    pdf_buf_t b;
    pdf_buf_init(&b, lx->doc->mem_limit);
    lx->pos++;                                   // '<'
    int hi = -1;
    while (lx->pos < lx->len) {
        uint8_t c = lx->buf[lx->pos++];
        if (c == '>')
            break;
        int v = hex_val(c);
        if (v < 0)
            continue;                            // whitespace inside the string
        if (hi < 0) {
            hi = v;
        } else {
            if (!pdf_buf_put(&b, (uint8_t)((hi << 4) | v)))
                break;
            hi = -1;
        }
    }
    if (hi >= 0 && !pdf_buf_put(&b, (uint8_t)(hi << 4))) {
        free(b.p);
        return NULL;
    }
    size_t len = 0;
    uint8_t *p = take_buf(lx->doc, &b, &len);
    if (!p)
        return NULL;
    pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_STRING);
    if (!o) {
        pdf_free(lx->doc, p, len);
        return NULL;
    }
    o->u.str.p = p;
    o->u.str.len = len;
    return o;
}

static pdf_obj_t *parse_array(pdf_lex_t *lx)
{
    pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_ARRAY);
    if (!o)
        return NULL;
    lx->pos++;                                   // '['
    lx->depth++;
    int cap = 8, n = 0;
    pdf_obj_t **v = pdf_alloc(lx->doc, (size_t)cap * sizeof(*v));
    if (!v) {
        lx->depth--;
        return o;
    }
    for (;;) {
        pdf_lex_skip_ws(lx);
        if (lx->pos >= lx->len)
            break;
        if (lx->buf[lx->pos] == ']') {
            lx->pos++;
            break;
        }
        size_t before = lx->pos;
        pdf_obj_t *item = pdf_parse_obj(lx);
        if (!item) {
            if (lx->pos == before)
                break;                           // no progress: malformed
            continue;                            // a stray token was consumed
        }
        if (n == cap) {
            pdf_obj_t **nv = pdf_realloc(lx->doc, v, (size_t)cap * sizeof(*v), (size_t)cap * 2 * sizeof(*v));
            if (!nv)
                break;
            v = nv;
            cap *= 2;
        }
        v[n++] = item;
    }
    lx->depth--;
    o->u.arr.v = v;
    o->u.arr.n = n;
    return o;
}

static bool at_endstream(const pdf_lex_t *lx, size_t at)
{
    pdf_lex_t tmp = *lx;
    tmp.pos = at;
    pdf_lex_skip_ws(&tmp);
    return pdf_lex_kw(&tmp, "endstream");
}

static size_t find_bytes(const uint8_t *buf, size_t from, size_t to, const char *needle)
{
    size_t n = strlen(needle);
    if (n == 0 || to < from || to - from < n)
        return (size_t)-1;
    for (size_t i = from; i + n <= to; i++)
        if (buf[i] == (uint8_t)needle[0] && !memcmp(buf + i, needle, n))
            return i;
    return (size_t)-1;
}

// A dictionary, or a stream when the "stream" keyword follows it.
static pdf_obj_t *parse_dict(pdf_lex_t *lx)
{
    pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_DICT);
    if (!o)
        return NULL;
    lx->pos += 2;                                // '<<'
    lx->depth++;
    int cap = 8, n = 0;
    pdf_kv_t *kv = pdf_alloc(lx->doc, (size_t)cap * sizeof(*kv));
    if (!kv) {
        lx->depth--;
        return o;
    }
    for (;;) {
        pdf_lex_skip_ws(lx);
        if (lx->pos >= lx->len)
            break;
        if (lx->pos + 1 < lx->len && lx->buf[lx->pos] == '>' && lx->buf[lx->pos + 1] == '>') {
            lx->pos += 2;
            break;
        }
        if (lx->buf[lx->pos] != '/') {
            size_t before = lx->pos;
            pdf_obj_t *junk = pdf_parse_obj(lx);
            (void)junk;
            if (lx->pos == before)
                lx->pos++;
            continue;
        }
        size_t key_len = 0, key_alloc = 0;
        char *key = lex_name(lx, &key_len, &key_alloc);
        if (!key)
            break;
        size_t before = lx->pos;
        pdf_obj_t *val = pdf_parse_obj(lx);
        if (!val) {
            if (lx->pos == before) {
                pdf_free(lx->doc, key, key_alloc);
                break;
            }
            val = lx->doc->null_obj;
        }
        if (n == cap) {
            pdf_kv_t *nkv = pdf_realloc(lx->doc, kv, (size_t)cap * sizeof(*kv), (size_t)cap * 2 * sizeof(*kv));
            if (!nkv) {
                pdf_free(lx->doc, key, key_alloc);
                break;
            }
            kv = nkv;
            cap *= 2;
        }
        kv[n].key = key;
        kv[n].key_len = key_len;
        kv[n].key_alloc = key_alloc;
        kv[n].val = val;
        n++;
    }
    lx->depth--;
    o->u.dict.kv = kv;
    o->u.dict.n = n;

    // stream?
    size_t save = lx->pos;
    pdf_lex_skip_ws(lx);
    if (!pdf_lex_kw(lx, "stream")) {
        lx->pos = save;
        return o;
    }
    size_t start = lx->pos;
    if (start < lx->len && lx->buf[start] == '\r')
        start++;
    if (start < lx->len && lx->buf[start] == '\n')
        start++;

    size_t dlen = 0;
    bool have = false;
    pdf_obj_t *len_obj = pdf_dict_get(lx->doc, o, "Length");
    if (len_obj && len_obj->type == PDF_T_NUM && len_obj->u.num >= 0) {
        dlen = (size_t)len_obj->u.num;
        have = true;
    }
    if (have && (start + dlen > lx->len || !at_endstream(lx, start + dlen)))
        have = false;
    if (!have) {
        size_t end = find_bytes(lx->buf, start, lx->len, "endstream");
        if (end == (size_t)-1)
            end = lx->len;
        dlen = end - start;
        while (dlen > 0 && (lx->buf[start + dlen - 1] == '\n' || lx->buf[start + dlen - 1] == '\r'))
            dlen--;
        lx->pos = end;
    } else {
        lx->pos = start + dlen;
    }
    pdf_lex_skip_ws(lx);
    if (!pdf_lex_kw(lx, "endstream")) {
        size_t end = find_bytes(lx->buf, lx->pos, lx->len, "endstream");
        lx->pos = end == (size_t)-1 ? lx->len : end;
    }

    pdf_obj_t *s = pdf_obj_new(lx->doc, PDF_T_STREAM);
    if (!s)
        return o;
    s->u.stream.dict = o;
    s->u.stream.raw = lx->buf + start;
    s->u.stream.raw_len = dlen;
    return s;
}

pdf_obj_t *pdf_parse_obj(pdf_lex_t *lx)
{
    if (lx->depth > PDF_MAX_DEPTH)
        return NULL;
    pdf_lex_skip_ws(lx);
    if (lx->pos >= lx->len)
        return NULL;
    uint8_t c = lx->buf[lx->pos];

    if (c == '/')
        return parse_name(lx);
    if (c == '(')
        return parse_literal_string(lx);
    if (c == '<')
        return (lx->pos + 1 < lx->len && lx->buf[lx->pos + 1] == '<') ? parse_dict(lx) : parse_hex_string(lx);
    if (c == '[')
        return parse_array(lx);
    if (c == ']' || c == '>' || c == ')' || c == '}') {
        lx->pos++;
        return NULL;
    }

    if (c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
        size_t save = lx->pos;
        double v = 0;
        bool is_int = false;
        if (!pdf_lex_number(lx, &v, &is_int)) {
            lx->pos = save;
            return NULL;
        }
        if (is_int && v >= 0) {
            size_t save2 = lx->pos;
            pdf_lex_skip_ws(lx);
            double gen = 0;
            bool gen_int = false;
            if (pdf_lex_number(lx, &gen, &gen_int) && gen_int && gen >= 0) {
                pdf_lex_skip_ws(lx);
                if (pdf_lex_kw(lx, "R")) {
                    pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_REF);
                    if (!o)
                        return NULL;
                    o->u.ref.num = (int)v;
                    o->u.ref.gen = (int)gen;
                    return o;
                }
            }
            lx->pos = save2;
        }
        pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_NUM);
        if (!o)
            return NULL;
        o->u.num = v;
        return o;
    }

    bool kw_true = pdf_lex_kw(lx, "true");
    if (kw_true || pdf_lex_kw(lx, "false")) {
        pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_BOOL);
        if (o)
            o->u.b = kw_true;
        return o;
    }
    if (pdf_lex_kw(lx, "null")) {
        pdf_obj_t *o = pdf_obj_new(lx->doc, PDF_T_NULL);
        return o ? o : lx->doc->null_obj;
    }

    // an unknown keyword: consume it so the caller can make progress
    while (lx->pos < lx->len && !pdf_is_ws(lx->buf[lx->pos]) && !pdf_is_delim(lx->buf[lx->pos]))
        lx->pos++;
    return NULL;
}

// Parses the object at a byte offset, skipping an "N G obj" header when present.
pdf_obj_t *pdf_parse_indirect(pdf_doc_t *doc, size_t off)
{
    if (off >= doc->len)
        return NULL;
    pdf_lex_t lx;
    pdf_lex_init(&lx, doc, doc->data, doc->len, off);
    pdf_lex_skip_ws(&lx);
    size_t save = lx.pos;
    double num = 0, gen = 0;
    bool i1 = false, i2 = false;
    if (pdf_lex_number(&lx, &num, &i1) && i1) {
        pdf_lex_skip_ws(&lx);
        if (pdf_lex_number(&lx, &gen, &i2) && i2) {
            pdf_lex_skip_ws(&lx);
            if (!pdf_lex_kw(&lx, "obj"))
                lx.pos = save;
        } else {
            lx.pos = save;
        }
    } else {
        lx.pos = save;
    }
    return pdf_parse_obj(&lx);
}

// --- object access --------------------------------------------------------

pdf_obj_t *pdf_get_obj(pdf_doc_t *doc, int num)
{
    if (num < 0 || !doc)
        return doc ? doc->null_obj : NULL;
    pdf_map_slot_t slot;
    if (pdf_map_get(&doc->cache, (uint32_t)num, &slot))
        return slot.val ? (pdf_obj_t *)slot.val : doc->null_obj;
    if (doc->fetch_depth > 8)
        return doc->null_obj;

    doc->fetch_depth++;
    pdf_obj_t *o = NULL;
    if (pdf_map_get(&doc->xref, (uint32_t)num, &slot)) {
        if (slot.a == PDF_XREF_OFFSET)
            o = pdf_parse_indirect(doc, slot.b);
        else if (slot.a == PDF_XREF_OBJSTM)
            o = pdf_parse_from_objstm(doc, (int)slot.b, (int)slot.c);
    }
    doc->fetch_depth--;

    if (!o)
        o = doc->null_obj;
    pdf_map_put(&doc->cache, (uint32_t)num, 0, 0, 0, o);
    return o;
}

pdf_obj_t *pdf_resolve(pdf_doc_t *doc, pdf_obj_t *o)
{
    for (int i = 0; i < 8 && o && o->type == PDF_T_REF; i++)
        o = pdf_get_obj(doc, o->u.ref.num);
    return o ? o : doc->null_obj;
}

pdf_obj_t *pdf_dict_get(pdf_doc_t *doc, pdf_obj_t *dict, const char *key)
{
    (void)doc;
    if (!dict)
        return NULL;
    if (dict->type == PDF_T_STREAM)
        dict = dict->u.stream.dict;
    if (!dict || dict->type != PDF_T_DICT)
        return NULL;
    size_t n = strlen(key);
    for (int i = 0; i < dict->u.dict.n; i++)
        if (dict->u.dict.kv[i].key_len == n && !memcmp(dict->u.dict.kv[i].key, key, n))
            return dict->u.dict.kv[i].val;
    return NULL;
}

const char *pdf_obj_name(pdf_obj_t *o)
{
    return (o && o->type == PDF_T_NAME) ? o->u.name.p : "";
}

bool pdf_name_is(pdf_obj_t *o, const char *name)
{
    return o && o->type == PDF_T_NAME && !strcmp(o->u.name.p, name);
}

double pdf_obj_num(pdf_doc_t *doc, pdf_obj_t *o, double def)
{
    o = pdf_resolve(doc, o);
    return (o && o->type == PDF_T_NUM) ? o->u.num : def;
}

// Objects stored inside an /ObjStm: the stream starts with N pairs of
// "object number, offset" and the objects themselves follow at /First.
pdf_obj_t *pdf_parse_from_objstm(pdf_doc_t *doc, int stm_num, int index)
{
    pdf_obj_t *stm = pdf_get_obj(doc, stm_num);
    if (!stm || stm->type != PDF_T_STREAM)
        return NULL;
    pdf_obj_t *d = stm->u.stream.dict;
    int n = (int)pdf_obj_num(doc, pdf_dict_get(doc, d, "N"), 0);
    int first = (int)pdf_obj_num(doc, pdf_dict_get(doc, d, "First"), 0);
    if (n <= 0 || index < 0 || index >= n || first < 0)
        return NULL;

    const uint8_t *data = NULL;
    size_t len = 0;
    if (pdf_stream_data(doc, stm, &data, &len) != PDF_OK)
        return NULL;
    if ((size_t)first > len)
        return NULL;

    pdf_lex_t lx;
    pdf_lex_init(&lx, doc, data, len, 0);
    int off = -1;
    for (int i = 0; i <= index; i++) {
        double num = 0, ofs = 0;
        bool i1 = false, i2 = false;
        pdf_lex_skip_ws(&lx);
        if (!pdf_lex_number(&lx, &num, &i1))
            return NULL;
        pdf_lex_skip_ws(&lx);
        if (!pdf_lex_number(&lx, &ofs, &i2))
            return NULL;
        if (i == index)
            off = (int)ofs;
    }
    if (off < 0 || (size_t)first + (size_t)off >= len)
        return NULL;

    pdf_lex_init(&lx, doc, data, len, (size_t)first + (size_t)off);
    return pdf_parse_obj(&lx);
}