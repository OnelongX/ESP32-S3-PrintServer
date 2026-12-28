// Internal object model of the PDF reader. Portable C: the same sources build
// for the ESP32 firmware and for the native host harness.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "pdf.h"
#include "pdf_alloc.h"

#define PDF_MAX_DEPTH 32

typedef enum {
    PDF_T_NULL = 0,
    PDF_T_BOOL,
    PDF_T_NUM,
    PDF_T_STRING,
    PDF_T_NAME,
    PDF_T_ARRAY,
    PDF_T_DICT,
    PDF_T_STREAM,
    PDF_T_REF,
} pdf_type_t;

typedef struct pdf_obj pdf_obj_t;

typedef struct {
    char *key;
    size_t key_len;
    size_t key_alloc;
    pdf_obj_t *val;
} pdf_kv_t;

struct pdf_obj {
    uint8_t type;
    union {
        bool b;
        double num;
        struct {
            uint8_t *p;
            size_t len;
        } str;
        struct {
            char *p;
            size_t len;
        } name;
        struct {
            pdf_obj_t **v;
            int n;
        } arr;
        struct {
            pdf_kv_t *kv;
            int n;
        } dict;
        struct {
            int num, gen;
        } ref;
        struct {
            pdf_obj_t *dict;             // the stream dictionary
            const uint8_t *raw;          // encoded bytes, inside the document buffer
            size_t raw_len;
            uint8_t *decoded;            // result of the filter chain
            size_t decoded_len;
            bool decoded_owned;          // false: decoded aliases raw
            bool decode_tried;
            bool pinned;                 // kept alive for a font face; never released early
            int decoded_status;
        } stream;
    } u;
};

// cross-reference entry kinds
#define PDF_XREF_FREE 0
#define PDF_XREF_OFFSET 1      // b = byte offset in the file
#define PDF_XREF_OBJSTM 2      // b = object number of the stream, c = index

typedef struct {
    uint32_t key;
    uint32_t a, b, c;
    void *val;
    bool used;
} pdf_map_slot_t;

typedef struct {
    pdf_map_slot_t *slots;
    size_t cap, count;
} pdf_map_t;

typedef struct {
    pdf_obj_t *dict;
    pdf_obj_t *resources;
    double box[4];      // crop box, or the media box: x0 y0 x1 y1
    int rotate;         // 0, 90, 180, 270
} pdf_page_t;

struct pdf_doc {
    const uint8_t *data;
    size_t len;

    size_t mem_used, mem_limit;
    int max_pages;

    pdf_obj_t **objs;       // every allocated object, for pdf_close()
    size_t nobjs, objs_cap;

    pdf_map_t xref;
    pdf_map_t cache;        // object number -> pdf_obj_t *

    pdf_obj_t *root;
    pdf_obj_t *null_obj;
    bool encrypted;
    int fetch_depth;

    pdf_page_t *pages;
    int npages;

    // decoded content of pdf_page_content()
    pdf_obj_t *content_obj;
    uint8_t *content;
    size_t content_len;
    int content_page;
    const char *last_error_stage;

    // font faces opened by font.c, owned by the document
    void **fonts;
    int nfonts, fonts_cap;
};

// --- memory ---------------------------------------------------------------

void *pdf_alloc(pdf_doc_t *doc, size_t size);            // zeroed, accounted
void *pdf_realloc(pdf_doc_t *doc, void *p, size_t old_size, size_t size);
void pdf_free(pdf_doc_t *doc, void *p, size_t size);
pdf_obj_t *pdf_obj_new(pdf_doc_t *doc, pdf_type_t type);

// --- growable byte buffer (plain malloc; the caller accounts for it) ------

typedef struct {
    uint8_t *p;
    size_t n, cap, limit;
    bool oom;
} pdf_buf_t;

void pdf_buf_init(pdf_buf_t *b, size_t limit);
bool pdf_buf_put(pdf_buf_t *b, uint8_t c);
bool pdf_buf_write(pdf_buf_t *b, const uint8_t *data, size_t len);
uint8_t *pdf_buf_finish(pdf_buf_t *b, size_t *len);      // NULL when out of memory

// --- map ------------------------------------------------------------------

bool pdf_map_get(const pdf_map_t *m, uint32_t key, pdf_map_slot_t *out);
bool pdf_map_put(pdf_map_t *m, uint32_t key, uint32_t a, uint32_t b, uint32_t c, void *val);
void pdf_map_free(pdf_map_t *m);

// --- lexer ----------------------------------------------------------------

typedef struct {
    const uint8_t *buf;
    size_t len, pos;
    pdf_doc_t *doc;
    int depth;
} pdf_lex_t;

void pdf_lex_init(pdf_lex_t *lx, pdf_doc_t *doc, const uint8_t *buf, size_t len, size_t pos);
void pdf_lex_skip_ws(pdf_lex_t *lx);
bool pdf_lex_number(pdf_lex_t *lx, double *out, bool *is_int);
bool pdf_lex_kw(pdf_lex_t *lx, const char *kw);
bool pdf_is_ws(uint8_t c);
bool pdf_is_delim(uint8_t c);

pdf_obj_t *pdf_parse_obj(pdf_lex_t *lx);                 // NULL at end of input or on error
pdf_obj_t *pdf_parse_indirect(pdf_doc_t *doc, size_t off);
pdf_obj_t *pdf_parse_from_objstm(pdf_doc_t *doc, int stm_num, int index);

// --- objects --------------------------------------------------------------

pdf_obj_t *pdf_get_obj(pdf_doc_t *doc, int num);
pdf_obj_t *pdf_resolve(pdf_doc_t *doc, pdf_obj_t *o);
pdf_obj_t *pdf_dict_get(pdf_doc_t *doc, pdf_obj_t *dict, const char *key);
const char *pdf_obj_name(pdf_obj_t *o);
double pdf_obj_num(pdf_doc_t *doc, pdf_obj_t *o, double def);
bool pdf_name_is(pdf_obj_t *o, const char *name);

// --- streams --------------------------------------------------------------

int pdf_stream_data(pdf_doc_t *doc, pdf_obj_t *stream, const uint8_t **data, size_t *len);
void pdf_stream_release(pdf_doc_t *doc, pdf_obj_t *stream);

// Decodes the filter chain of a stream. With stop_before_image_filter the
// chain ends in front of DCTDecode/JPXDecode/CCITTFaxDecode/JBIG2Decode and
// the bytes of that filter are handed back instead of being rejected. When
// *owned is set the caller must release the buffer with pdf_stream_buf_free();
// otherwise it belongs to the document and must not be freed.
int pdf_stream_data_ex(pdf_doc_t *doc, pdf_obj_t *stream, const uint8_t **data, size_t *len,
                       bool *owned, bool stop_before_image_filter);
int pdf_stream_before_flate(pdf_doc_t *doc, pdf_obj_t *stream, const uint8_t **data, size_t *len, bool *owned);
void pdf_stream_buf_free(pdf_doc_t *doc, const uint8_t *data, size_t len);

// Keeps a decoded stream alive until pdf_close(): font programs are read by
// FreeType straight from the decoded buffer.
void pdf_stream_pin(pdf_doc_t *doc, pdf_obj_t *stream);

// font.c
void pdf_font_close_all(pdf_doc_t *doc);

// --- filters --------------------------------------------------------------

int pdf_inflate_raw(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit);
int pdf_inflate_zlib(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit);
typedef int (*pdf_inflate_sink_t)(void *ctx, const uint8_t *data, size_t len);
int pdf_inflate_zlib_stream(const uint8_t *in, size_t in_len, size_t limit, pdf_inflate_sink_t sink, void *ctx);
int pdf_lzw_decode(const uint8_t *in, size_t in_len, int early_change, uint8_t **out, size_t *out_len, size_t limit);
int pdf_ascii85_decode(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit);
int pdf_asciihex_decode(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit);
int pdf_runlength_decode(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len, size_t limit);
int pdf_apply_predictor(uint8_t *data, size_t len, size_t *out_len, int predictor, int colors, int bpc, int columns);
int pdf_png_predict_row(uint8_t filter, uint8_t *row, const uint8_t *prev, size_t len, size_t bpp);
