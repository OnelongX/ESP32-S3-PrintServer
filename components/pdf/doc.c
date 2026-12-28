// Document level: cross-reference tables, stream decoding, the page tree and
// the public entry points. Portable C.
#include "pdf_internal.h"

#define PDF_DEFAULT_MEMORY ((size_t)3 * 1024 * 1024)
#define PDF_DEFAULT_PAGES 1024

const char *pdf_strerror(int status)
{
    switch (status) {
    case PDF_OK: return "ok";
    case PDF_ERR_MEMORY: return "out of memory";
    case PDF_ERR_FORMAT: return "not a valid PDF";
    case PDF_ERR_ENCRYPTED: return "encrypted PDF";
    case PDF_ERR_UNSUPPORTED: return "unsupported PDF feature";
    case PDF_ERR_RANGE: return "no such page";
    case PDF_ERR_STOPPED: return "stopped";
    case PDF_ERR_LIMIT: return "too many pages";
    default: return "unknown error";
    }
}

// --- streams --------------------------------------------------------------

static pdf_obj_t *parms_for(pdf_doc_t *doc, pdf_obj_t *dp, int i)
{
    if (!dp)
        return NULL;
    if (dp->type == PDF_T_DICT)
        return i == 0 ? dp : NULL;
    if (dp->type == PDF_T_ARRAY && i < dp->u.arr.n) {
        pdf_obj_t *o = pdf_resolve(doc, dp->u.arr.v[i]);
        return (o && o->type == PDF_T_DICT) ? o : NULL;
    }
    return NULL;
}

static int apply_predictor_parms(pdf_doc_t *doc, pdf_obj_t *parms, uint8_t *buf, size_t *len)
{
    int predictor = (int)pdf_obj_num(doc, pdf_dict_get(doc, parms, "Predictor"), 1);
    if (predictor < 2)
        return PDF_OK;
    int colors = (int)pdf_obj_num(doc, pdf_dict_get(doc, parms, "Colors"), 1);
    int bpc = (int)pdf_obj_num(doc, pdf_dict_get(doc, parms, "BitsPerComponent"), 8);
    int columns = (int)pdf_obj_num(doc, pdf_dict_get(doc, parms, "Columns"), 1);
    size_t out = 0;
    int st = pdf_apply_predictor(buf, *len, &out, predictor, colors, bpc, columns);
    if (st == PDF_OK)
        *len = out;
    return st;
}

// Filters that carry image data. They are decoded by the image path, so the
// stream decoder stops in front of them when asked to.
static bool is_image_filter(const char *name)
{
    return !strcmp(name, "DCTDecode") || !strcmp(name, "DCT") || !strcmp(name, "JPXDecode") ||
           !strcmp(name, "CCITTFaxDecode") || !strcmp(name, "CCITTFax") ||
           !strcmp(name, "JBIG2Decode");
}

static int decode_chain(pdf_doc_t *doc, pdf_obj_t *stream, const uint8_t **data, size_t *len,
                        bool *owned_out, bool stop_before_image_filter, bool before_flate)
{
    pdf_obj_t *d = stream->u.stream.dict;
    pdf_obj_t *f = pdf_resolve(doc, pdf_dict_get(doc, d, "Filter"));
    pdf_obj_t *dp = pdf_resolve(doc, pdf_dict_get(doc, d, "DecodeParms"));
    if (!dp)
        dp = pdf_resolve(doc, pdf_dict_get(doc, d, "DP"));

    pdf_obj_t *filters[8];
    int nf = 0;
    if (f) {
        if (f->type == PDF_T_NAME) {
            filters[nf++] = f;
        } else if (f->type == PDF_T_ARRAY) {
            for (int i = 0; i < f->u.arr.n && nf < 8; i++) {
                pdf_obj_t *n = pdf_resolve(doc, f->u.arr.v[i]);
                if (n && n->type == PDF_T_NAME)
                    filters[nf++] = n;
            }
        }
    }

    if (before_flate) {
        if (!nf || (f->type == PDF_T_ARRAY && f->u.arr.n != nf) ||
            (!pdf_name_is(filters[nf-1], "FlateDecode") && !pdf_name_is(filters[nf-1], "Fl")))
            return PDF_ERR_UNSUPPORTED;
        nf--;
    }
    const uint8_t *cur = stream->u.stream.raw;
    size_t cur_len = stream->u.stream.raw_len;
    uint8_t *owned = NULL;

    for (int i = 0; i < nf; i++) {
        const char *name = pdf_obj_name(filters[i]);
        if (stop_before_image_filter && is_image_filter(name))
            break;                          // hand the encoded image bytes back
        pdf_obj_t *parms = parms_for(doc, dp, i);
        uint8_t *nb = NULL;
        size_t nl = 0;
        size_t budget = doc->mem_limit > doc->mem_used ? doc->mem_limit - doc->mem_used : 0;
        int st;

        if (!strcmp(name, "FlateDecode") || !strcmp(name, "Fl")) {
            st = pdf_inflate_zlib(cur, cur_len, &nb, &nl, budget);
            if (st == PDF_ERR_FORMAT)
                st = pdf_inflate_raw(cur, cur_len, &nb, &nl, budget);   // some files omit the zlib header
            if (st == PDF_OK && parms)
                st = apply_predictor_parms(doc, parms, nb, &nl);
        } else if (!strcmp(name, "LZWDecode") || !strcmp(name, "LZW")) {
            int early = parms ? (int)pdf_obj_num(doc, pdf_dict_get(doc, parms, "EarlyChange"), 1) : 1;
            st = pdf_lzw_decode(cur, cur_len, early, &nb, &nl, budget);
            if (st == PDF_OK && parms)
                st = apply_predictor_parms(doc, parms, nb, &nl);
        } else if (!strcmp(name, "ASCIIHexDecode") || !strcmp(name, "AHx")) {
            st = pdf_asciihex_decode(cur, cur_len, &nb, &nl, budget);
        } else if (!strcmp(name, "ASCII85Decode") || !strcmp(name, "A85")) {
            st = pdf_ascii85_decode(cur, cur_len, &nb, &nl, budget);
        } else if (!strcmp(name, "RunLengthDecode") || !strcmp(name, "RL")) {
            st = pdf_runlength_decode(cur, cur_len, &nb, &nl, budget);
        } else {
            // DCTDecode, JPXDecode, CCITTFaxDecode, JBIG2Decode and Crypt are
            // image or encryption filters; they are not decoded here.
            st = PDF_ERR_UNSUPPORTED;
        }

        if (st != PDF_OK) {
            free(nb);
            free(owned);
            return st;
        }
        free(owned);
        owned = nb;
        cur = owned;
        cur_len = nl;
    }

    if (owned) {
        if (cur_len > doc->mem_limit || doc->mem_used > doc->mem_limit - cur_len) {
            free(owned);
            return PDF_ERR_MEMORY;
        }
        doc->mem_used += cur_len;
    }
    *data = cur;
    *len = cur_len;
    if (owned_out)
        *owned_out = owned != NULL;
    return PDF_OK;
}

static int decode_stream(pdf_doc_t *doc, pdf_obj_t *stream, const uint8_t **data, size_t *len)
{
    return decode_chain(doc, stream, data, len, NULL, false, false);
}

int pdf_stream_data(pdf_doc_t *doc, pdf_obj_t *stream, const uint8_t **data, size_t *len)
{
    if (!stream || stream->type != PDF_T_STREAM)
        return PDF_ERR_FORMAT;
    if (!stream->u.stream.decode_tried) {
        stream->u.stream.decode_tried = true;
        const uint8_t *p = NULL;
        size_t n = 0;
        int st = decode_stream(doc, stream, &p, &n);
        stream->u.stream.decoded_status = st;
        if (st == PDF_OK) {
            stream->u.stream.decoded = (uint8_t *)p;
            stream->u.stream.decoded_len = n;
            stream->u.stream.decoded_owned = p != stream->u.stream.raw;
        }
    }
    if (stream->u.stream.decoded_status != PDF_OK)
        return stream->u.stream.decoded_status;
    *data = stream->u.stream.decoded;
    *len = stream->u.stream.decoded_len;
    return PDF_OK;
}

int pdf_stream_data_ex(pdf_doc_t *doc, pdf_obj_t *stream, const uint8_t **data, size_t *len,
                       bool *owned, bool stop_before_image_filter)
{
    if (owned)
        *owned = false;
    if (!stream || stream->type != PDF_T_STREAM)
        return PDF_ERR_FORMAT;
    if (!stop_before_image_filter)
        return pdf_stream_data(doc, stream, data, len);
    if (stream->u.stream.decode_tried && stream->u.stream.decoded_status == PDF_OK) {
        *data = stream->u.stream.decoded;       // already decoded in full
        *len = stream->u.stream.decoded_len;
        return PDF_OK;
    }
    return decode_chain(doc, stream, data, len, owned, true, false);
}

int pdf_stream_before_flate(pdf_doc_t *doc, pdf_obj_t *stream, const uint8_t **data, size_t *len, bool *owned)
{
    return decode_chain(doc, stream, data, len, owned, false, true);
}

void pdf_stream_buf_free(pdf_doc_t *doc, const uint8_t *data, size_t len)
{
    if (!data)
        return;
    free((void *)data);
    if (doc->mem_used >= len)
        doc->mem_used -= len;
    else
        doc->mem_used = 0;
}

void pdf_stream_pin(pdf_doc_t *doc, pdf_obj_t *stream)
{
    (void)doc;
    if (stream && stream->type == PDF_T_STREAM)
        stream->u.stream.pinned = true;
}

void pdf_stream_release(pdf_doc_t *doc, pdf_obj_t *stream)
{
    if (!stream || stream->type != PDF_T_STREAM)
        return;
    if (stream->u.stream.pinned)
        return;
    if (stream->u.stream.decoded_owned && stream->u.stream.decoded)
        pdf_free(doc, stream->u.stream.decoded, stream->u.stream.decoded_len);
    stream->u.stream.decoded = NULL;
    stream->u.stream.decoded_len = 0;
    stream->u.stream.decoded_owned = false;
    stream->u.stream.decode_tried = false;
    stream->u.stream.decoded_status = PDF_OK;
}

// --- cross-reference ------------------------------------------------------

static void read_xref_stream(pdf_doc_t *doc, pdf_obj_t *stm)
{
    pdf_obj_t *d = stm->u.stream.dict;
    pdf_obj_t *w = pdf_resolve(doc, pdf_dict_get(doc, d, "W"));
    pdf_obj_t *index = pdf_resolve(doc, pdf_dict_get(doc, d, "Index"));
    if (!w || w->type != PDF_T_ARRAY || w->u.arr.n < 3)
        return;

    int width[3];
    int total = 0;
    for (int i = 0; i < 3; i++) {
        width[i] = (int)pdf_obj_num(doc, w->u.arr.v[i], 0);
        if (width[i] < 0 || width[i] > 4)
            return;
        total += width[i];
    }
    if (total == 0 || width[1] + width[2] == 0)
        return;

    const uint8_t *data = NULL;
    size_t len = 0;
    if (pdf_stream_data(doc, stm, &data, &len) != PDF_OK)
        return;

    int size = (int)pdf_obj_num(doc, pdf_dict_get(doc, d, "Size"), 0);
    int npairs = (index && index->type == PDF_T_ARRAY && index->u.arr.n >= 2) ? index->u.arr.n / 2 : 1;
    size_t pos = 0;

    for (int p = 0; p < npairs; p++) {
        int first = (index && index->type == PDF_T_ARRAY) ? (int)pdf_obj_num(doc, index->u.arr.v[2 * p], 0) : 0;
        int count = (index && index->type == PDF_T_ARRAY) ? (int)pdf_obj_num(doc, index->u.arr.v[2 * p + 1], 0) : size;
        for (int i = 0; i < count; i++) {
            if (pos + (size_t)total > len)
                return;
            uint32_t field[3] = {0, 0, 0};
            for (int k = 0; k < 3; k++) {
                uint32_t v = 0;
                for (int b = 0; b < width[k]; b++)
                    v = (v << 8) | data[pos++];
                field[k] = v;
            }
            int num = first + i;
            if (num < 0 || pdf_map_get(&doc->xref, (uint32_t)num, NULL))
                continue;
            uint32_t type = width[0] ? field[0] : 1;
            if (type == PDF_XREF_OFFSET)
                pdf_map_put(&doc->xref, (uint32_t)num, PDF_XREF_OFFSET, field[1], 0, NULL);
            else if (type == PDF_XREF_OBJSTM)
                pdf_map_put(&doc->xref, (uint32_t)num, PDF_XREF_OBJSTM, field[1], field[2], NULL);
        }
    }
}

// Reads one cross-reference section at off and returns its trailer dictionary.
static pdf_obj_t *parse_xref_at(pdf_doc_t *doc, size_t off)
{
    if (off >= doc->len)
        return NULL;
    pdf_lex_t lx;
    pdf_lex_init(&lx, doc, doc->data, doc->len, off);
    pdf_lex_skip_ws(&lx);

    if (pdf_lex_kw(&lx, "xref")) {
        for (;;) {
            pdf_lex_skip_ws(&lx);
            if (pdf_lex_kw(&lx, "trailer"))
                break;
            double start = 0, count = 0;
            bool i1 = false, i2 = false;
            if (!pdf_lex_number(&lx, &start, &i1))
                break;
            pdf_lex_skip_ws(&lx);
            if (!pdf_lex_number(&lx, &count, &i2))
                break;
            if (count < 0 || count > 4000000)
                break;
            for (int i = 0; i < (int)count; i++) {
                pdf_lex_skip_ws(&lx);
                double ofs = 0, gen = 0;
                bool a = false, b = false;
                if (!pdf_lex_number(&lx, &ofs, &a))
                    return NULL;
                pdf_lex_skip_ws(&lx);
                if (!pdf_lex_number(&lx, &gen, &b))
                    return NULL;
                pdf_lex_skip_ws(&lx);
                if (lx.pos >= lx.len)
                    return NULL;
                uint8_t kind = lx.buf[lx.pos++];
                int num = (int)start + i;
                if (num < 0 || kind != 'n' || ofs < 0)
                    continue;
                if (!pdf_map_get(&doc->xref, (uint32_t)num, NULL))
                    pdf_map_put(&doc->xref, (uint32_t)num, PDF_XREF_OFFSET, (uint32_t)ofs, 0, NULL);
            }
        }
        return pdf_parse_obj(&lx);
    }

    pdf_obj_t *o = pdf_parse_indirect(doc, off);
    if (o && o->type == PDF_T_STREAM) {
        read_xref_stream(doc, o);
        return o->u.stream.dict;
    }
    return NULL;
}

static void load_xref_chain(pdf_doc_t *doc, pdf_obj_t **root_ref)
{
    size_t at = (size_t)-1;
    size_t from = doc->len > 4096 ? doc->len - 4096 : 0;
    for (size_t i = from; i + 9 <= doc->len; i++)
        if (!memcmp(doc->data + i, "startxref", 9))
            at = i;
    if (at == (size_t)-1)
        return;

    pdf_lex_t lx;
    pdf_lex_init(&lx, doc, doc->data, doc->len, at + 9);
    pdf_lex_skip_ws(&lx);
    double off = 0;
    bool is_int = false;
    if (!pdf_lex_number(&lx, &off, &is_int) || off < 0)
        return;

    size_t next = (size_t)off;
    for (int depth = 0; depth < 32 && next < doc->len; depth++) {
        pdf_obj_t *trailer = parse_xref_at(doc, next);
        if (!trailer)
            break;
        if (!*root_ref) {
            pdf_obj_t *r = pdf_dict_get(doc, trailer, "Root");
            if (r)
                *root_ref = r;
        }
        if (pdf_dict_get(doc, trailer, "Encrypt"))
            doc->encrypted = true;

        double xs = pdf_obj_num(doc, pdf_dict_get(doc, trailer, "XRefStm"), -1);
        if (xs >= 0 && (size_t)xs < doc->len && (size_t)xs != next)
            parse_xref_at(doc, (size_t)xs);

        double prev = pdf_obj_num(doc, pdf_dict_get(doc, trailer, "Prev"), -1);
        if (prev < 0 || (size_t)prev >= doc->len || (size_t)prev == next)
            break;
        next = (size_t)prev;
    }
}

// Last resort for files whose cross-reference table is missing or unusable:
// remember where each "N G obj" starts, later definitions winning.
static void rebuild_xref(pdf_doc_t *doc)
{
    const uint8_t *b = doc->data;
    size_t n = doc->len;
    for (size_t i = 0; i + 3 < n; i++) {
        if (b[i] != 'o' || b[i + 1] != 'b' || b[i + 2] != 'j')
            continue;
        if (i + 3 < n && !pdf_is_ws(b[i + 3]) && !pdf_is_delim(b[i + 3]))
            continue;
        size_t j = i;
        while (j > 0 && pdf_is_ws(b[j - 1]))
            j--;
        size_t gen_end = j;
        while (j > 0 && b[j - 1] >= '0' && b[j - 1] <= '9')
            j--;
        if (j == gen_end)
            continue;
        while (j > 0 && pdf_is_ws(b[j - 1]))
            j--;
        size_t num_end = j;
        while (j > 0 && b[j - 1] >= '0' && b[j - 1] <= '9')
            j--;
        if (j == num_end || num_end - j > 9)
            continue;
        int num = 0;
        for (size_t k = j; k < num_end; k++)
            num = num * 10 + (b[k] - '0');
        pdf_map_put(&doc->xref, (uint32_t)num, PDF_XREF_OFFSET, (uint32_t)j, 0, NULL);
    }
}

static pdf_obj_t *find_catalog(pdf_doc_t *doc)
{
    int scanned = 0;
    for (size_t i = 0; i < doc->xref.cap && scanned < 512; i++) {
        const pdf_map_slot_t *s = &doc->xref.slots[i];
        if (!s->used)
            continue;
        scanned++;
        pdf_obj_t *o = pdf_get_obj(doc, (int)s->key);
        if (!o || o->type != PDF_T_DICT)
            continue;
        if (pdf_name_is(pdf_resolve(doc, pdf_dict_get(doc, o, "Type")), "Catalog"))
            return o;
    }
    return NULL;
}

// --- page tree ------------------------------------------------------------

typedef struct {
    pdf_obj_t *resources;
    double box[4];
    int rotate;
} pdf_inherit_t;

static bool read_box(pdf_doc_t *doc, pdf_obj_t *box, double out[4])
{
    pdf_obj_t *a = pdf_resolve(doc, box);
    if (!a || a->type != PDF_T_ARRAY || a->u.arr.n < 4)
        return false;
    for (int i = 0; i < 4; i++) {
        pdf_obj_t *v = pdf_resolve(doc, a->u.arr.v[i]);
        if (!v || v->type != PDF_T_NUM)
            return false;
        out[i] = v->u.num;
    }
    if (out[0] > out[2]) {
        double t = out[0];
        out[0] = out[2];
        out[2] = t;
    }
    if (out[1] > out[3]) {
        double t = out[1];
        out[1] = out[3];
        out[3] = t;
    }
    return true;
}

static int walk_pages(pdf_doc_t *doc, pdf_obj_t *node, pdf_inherit_t inh, int depth)
{
    if (depth > 64)
        return PDF_ERR_FORMAT;
    pdf_obj_t *d = pdf_resolve(doc, node);
    if (!d || d->type != PDF_T_DICT)
        return PDF_OK;

    pdf_obj_t *res = pdf_dict_get(doc, d, "Resources");
    if (res)
        inh.resources = pdf_resolve(doc, res);
    read_box(doc, pdf_dict_get(doc, d, "MediaBox"), inh.box);
    read_box(doc, pdf_dict_get(doc, d, "CropBox"), inh.box);
    pdf_obj_t *rot = pdf_dict_get(doc, d, "Rotate");
    if (rot)
        inh.rotate = (((int)pdf_obj_num(doc, rot, 0) % 360) + 360) % 360;

    pdf_obj_t *kids = pdf_resolve(doc, pdf_dict_get(doc, d, "Kids"));
    if (kids && kids->type == PDF_T_ARRAY) {
        for (int i = 0; i < kids->u.arr.n; i++) {
            int st = walk_pages(doc, kids->u.arr.v[i], inh, depth + 1);
            if (st != PDF_OK)
                return st;
        }
        return PDF_OK;
    }
    if (pdf_name_is(pdf_resolve(doc, pdf_dict_get(doc, d, "Type")), "Pages"))
        return PDF_OK;                               // an empty intermediate node

    if (doc->npages >= doc->max_pages)
        return PDF_ERR_LIMIT;
    pdf_page_t *p = realloc(doc->pages, (size_t)(doc->npages + 1) * sizeof(*p));
    if (!p)
        return PDF_ERR_MEMORY;
    doc->pages = p;
    p = &doc->pages[doc->npages++];
    p->dict = d;
    p->resources = inh.resources;
    memcpy(p->box, inh.box, sizeof(p->box));
    p->rotate = inh.rotate;
    return PDF_OK;
}

// --- public API -----------------------------------------------------------

int pdf_open(pdf_doc_t **out, const uint8_t *data, size_t len, const pdf_limits_t *limits)
{
    *out = NULL;
    if (!data || len < 8)
        return PDF_ERR_FORMAT;

    size_t head = len < 1024 ? len : 1024;
    bool header = false;
    for (size_t i = 0; i + 5 <= head; i++) {
        if (!memcmp(data + i, "%PDF-", 5)) {
            header = true;
            break;
        }
    }
    if (!header)
        return PDF_ERR_FORMAT;

    pdf_doc_t *doc = calloc(1, sizeof(*doc));
    if (!doc)
        return PDF_ERR_MEMORY;
    doc->data = data;
    doc->len = len;
    doc->mem_limit = (limits && limits->max_memory) ? limits->max_memory : PDF_DEFAULT_MEMORY;
    doc->max_pages = (limits && limits->max_pages) ? limits->max_pages : PDF_DEFAULT_PAGES;
    doc->content_page = -1;

    doc->null_obj = pdf_obj_new(doc, PDF_T_NULL);
    if (!doc->null_obj) {
        pdf_close(doc);
        return PDF_ERR_MEMORY;
    }

    pdf_obj_t *root_ref = NULL;
    load_xref_chain(doc, &root_ref);
    if (doc->xref.count == 0)
        rebuild_xref(doc);
    if (doc->encrypted) {
        pdf_close(doc);
        return PDF_ERR_ENCRYPTED;
    }

    doc->root = root_ref ? pdf_resolve(doc, root_ref) : NULL;
    if (!doc->root || doc->root->type != PDF_T_DICT)
        doc->root = find_catalog(doc);
    if (!doc->root) {
        pdf_close(doc);
        return PDF_ERR_FORMAT;
    }

    pdf_inherit_t inh = {.resources = NULL, .box = {0, 0, 612, 792}, .rotate = 0};
    pdf_obj_t *pages = pdf_resolve(doc, pdf_dict_get(doc, doc->root, "Pages"));
    int st = walk_pages(doc, pages, inh, 0);
    if (st != PDF_OK) {
        pdf_close(doc);
        return st;
    }
    if (doc->npages == 0) {
        pdf_close(doc);
        return PDF_ERR_FORMAT;
    }

    *out = doc;
    return PDF_OK;
}

void pdf_close(pdf_doc_t *doc)
{
    if (!doc)
        return;
    pdf_font_close_all(doc);       // font faces read from the stream buffers below
    for (size_t i = 0; i < doc->nobjs; i++) {
        pdf_obj_t *o = doc->objs[i];
        switch (o->type) {
        case PDF_T_STRING:
            free(o->u.str.p);
            break;
        case PDF_T_NAME:
            free(o->u.name.p);
            break;
        case PDF_T_ARRAY:
            free(o->u.arr.v);
            break;
        case PDF_T_DICT:
            for (int k = 0; k < o->u.dict.n; k++)
                free(o->u.dict.kv[k].key);
            free(o->u.dict.kv);
            break;
        case PDF_T_STREAM:
            if (o->u.stream.decoded_owned)
                free(o->u.stream.decoded);
            break;
        default:
            break;
        }
        free(o);
    }
    free(doc->objs);
    free(doc->pages);
    free(doc->content);
    pdf_map_free(&doc->xref);
    pdf_map_free(&doc->cache);
    free(doc);
}

size_t pdf_memory_used(const pdf_doc_t *doc)
{
    return doc ? doc->mem_used : 0;
}

const char *pdf_error_stage(const pdf_doc_t *doc)
{
    return doc && doc->last_error_stage ? doc->last_error_stage : "pdf-render";
}

int pdf_page_count(const pdf_doc_t *doc)
{
    return doc ? doc->npages : 0;
}

int pdf_page_size(const pdf_doc_t *doc, int page, double *w_pt, double *h_pt)
{
    if (!doc || page < 0 || page >= doc->npages)
        return PDF_ERR_RANGE;
    const pdf_page_t *p = &doc->pages[page];
    double w = p->box[2] - p->box[0];
    double h = p->box[3] - p->box[1];
    if (w < 0)
        w = -w;
    if (h < 0)
        h = -h;
    if (p->rotate == 90 || p->rotate == 270) {
        double t = w;
        w = h;
        h = t;
    }
    if (w_pt)
        *w_pt = w;
    if (h_pt)
        *h_pt = h;
    return PDF_OK;
}

void pdf_release_page_content(pdf_doc_t *doc)
{
    if (!doc)
        return;
    if (doc->content_obj)
        pdf_stream_release(doc, doc->content_obj);
    doc->content_obj = NULL;
    if (doc->content)
        pdf_free(doc, doc->content, doc->content_len);
    doc->content = NULL;
    doc->content_len = 0;
    doc->content_page = -1;
}

int pdf_page_content(pdf_doc_t *doc, int page, const uint8_t **data, size_t *len)
{
    if (!doc || page < 0 || page >= doc->npages)
        return PDF_ERR_RANGE;
    if (doc->content_page != page)
        pdf_release_page_content(doc);

    if (doc->content_page == page) {
        if (doc->content_obj)
            return pdf_stream_data(doc, doc->content_obj, data, len);
        *data = doc->content;
        *len = doc->content_len;
        return PDF_OK;
    }

    pdf_obj_t *c = pdf_resolve(doc, pdf_dict_get(doc, doc->pages[page].dict, "Contents"));
    doc->content_page = page;
    if (!c || c->type == PDF_T_NULL) {
        *data = NULL;
        *len = 0;
        return PDF_OK;
    }
    if (c->type == PDF_T_STREAM) {
        doc->content_obj = c;
        return pdf_stream_data(doc, c, data, len);
    }
    if (c->type != PDF_T_ARRAY)
        return PDF_ERR_FORMAT;

    pdf_buf_t b;
    pdf_buf_init(&b, doc->mem_limit);
    for (int i = 0; i < c->u.arr.n; i++) {
        pdf_obj_t *s = pdf_resolve(doc, c->u.arr.v[i]);
        if (!s || s->type != PDF_T_STREAM)
            continue;
        const uint8_t *p = NULL;
        size_t n = 0;
        int st = pdf_stream_data(doc, s, &p, &n);
        if (st != PDF_OK) {
            free(b.p);
            return st;
        }
        bool ok = pdf_buf_write(&b, p, n) && pdf_buf_put(&b, '\n');
        pdf_stream_release(doc, s);
        if (!ok) {
            free(b.p);
            return PDF_ERR_MEMORY;
        }
    }

    size_t n = 0;
    uint8_t *buf = pdf_buf_finish(&b, &n);
    if (n > doc->mem_limit || doc->mem_used > doc->mem_limit - n) {
        free(buf);
        return PDF_ERR_MEMORY;
    }
    doc->mem_used += n;
    doc->content = buf;
    doc->content_len = n;
    *data = buf;
    *len = n;
    return PDF_OK;
}
