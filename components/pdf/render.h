// Page rendering: the content stream interpreter, the display list it builds
// and the banded scanline rasteriser. Portable C.
#pragma once

#include "jpeg.h"
#include "pdf_internal.h"

// How many content stream tokens pass between two calls of the optional
// tick hook (pdf_sink_t.tick).
#define PDF_TICK_TOKENS 2048

#define PDF_MAX_OPS 20000
#define PDF_MAX_EDGES 60000
#define PDF_SUBLINES 4
// Display list budget. A dense page of text needs about 2 MB at any
// resolution (the flattening step count is capped), so this is sized for a
// real document rather than for a minimal page.
#ifndef PDF_DISPLAY_MEM
#define PDF_DISPLAY_MEM ((size_t)1536 * 1024)
#endif

typedef struct {
    float x, y;
} pdf_pt_t;

typedef struct {
    pdf_pt_t *pts;      // device space, one subpath after another
    int npts, cap;
    int *sub;           // point count of each subpath
    int nsub, sub_cap;
} pdf_path_t;

typedef enum {
    PDF_OP_FILL = 1,
    PDF_OP_IMAGE = 2,
} pdf_op_type_t;

typedef struct {
    uint8_t type;
    uint8_t evenodd;
    uint8_t r, g, b;        // fill colour, or the paint of a stencil mask
    bool stencil;           // image mask: paint where the sample is set
    float clip[4];          // x0, y0, x1, y1 in device pixels
    float bbox[4];          // device bounds of the op
    float m[6];             // device -> image space
    pdf_path_t path;
    pdf_image_t img;
    uint8_t *alpha;         // soft mask, img.width * img.height, or NULL
} pdf_op_t;

typedef struct {
    float ctm[6];
    float clip[4];
    uint8_t fill[3], stroke[3];
    float line_width;
    int line_cap, line_join;
    float dash[16];
    int ndash;
    float dash_phase;
    // text state
    float tc, tw, tz, tl, ts;
    float tfs;
    int tmode;
    pdf_obj_t *font;
    pdf_obj_t *resources;
} pdf_gstate_t;

typedef struct {
    pdf_doc_t *doc;
    pdf_gstate_t gs;
    pdf_gstate_t stack[32];
    int depth;

    pdf_op_t *ops;
    int nops, cap;
    size_t mem;

    float text_tm[6], text_tlm[6];
    int fill_comps, stroke_comps;
    int page, dpi;

    pdf_path_t cur;         // path under construction
    pdf_pt_t start, last;
    bool open;              // a subpath is open
    int clip_rule;          // 0 none, 1 nonzero, 2 evenodd

    int width, height;      // device size
    float scale;            // device pixels per point

    int (*tick)(void *user); // optional progress / cancel hook, see pdf_sink_t
    void *tick_user;
    unsigned tick_count;
    bool color;
    const char *error_stage;
} pdf_render_t;

// --- path helpers ---------------------------------------------------------

void pdf_path_free(pdf_path_t *p);
bool pdf_path_subpath(pdf_path_t *p);
bool pdf_path_point(pdf_path_t *p, float x, float y);
void pdf_path_clear(pdf_path_t *p);

// --- matrix helpers -------------------------------------------------------

void pdf_mat_identity(float m[6]);
void pdf_mat_mul(const float a[6], const float b[6], float out[6]);
void pdf_mat_apply(const float m[6], float x, float y, float *ox, float *oy);
bool pdf_mat_invert(const float m[6], float out[6]);

// --- interpreter ----------------------------------------------------------

// Interprets the page's content stream into a display list.
int pdf_render_build(pdf_doc_t *doc, int page, int dpi, pdf_render_t *r);
// The same, with the optional progress / cancel hook of pdf_sink_t.tick.
int pdf_render_build_ex(pdf_doc_t *doc, int page, int dpi, bool color, pdf_render_t *r, int (*tick)(void *), void *tick_user);
// Calls that hook every PDF_TICK_TOKENS tokens; true when it asked to stop.
bool pdf_render_ticked(pdf_render_t *r);
void pdf_render_free(pdf_render_t *r);
// Rasterises the display list band by band into the sink.
int pdf_render_run(pdf_render_t *r, int bytes_pp, const pdf_sink_t *sink, void *user);

// Appends an op to the display list; takes ownership of its buffers.
pdf_op_t *pdf_render_push(pdf_render_t *r, uint8_t type);
// Emits an already built path as a filled op in device space.
int pdf_render_emit_fill(pdf_render_t *r, const pdf_path_t *path, const uint8_t colour[3], bool evenodd);
// The same, but the display list takes the path buffers over; the caller's
// path is left empty and must not be freed.
int pdf_render_take_fill(pdf_render_t *r, pdf_path_t *path, const uint8_t colour[3], bool evenodd);

// --- images and fonts (image.c, font.c) ------------------------------------

// Fills op->img / op->m / op->bbox for an image XObject whose device matrix is
// dev (image space -> device). need_w/need_h bound the useful resolution.
int pdf_image_prepare(pdf_render_t *r, pdf_obj_t *xobj, const float dev[6], int need_w, int need_h,
                      pdf_op_t *op);
// Draws a text run: the glyph outlines of the whole run become one filled op.
// Returns PDF_OK and the advance in text space units, or PDF_ERR_MEMORY when
// the display list cannot take the outlines (the page then fails, it is never
// printed with missing text).
int pdf_font_show(pdf_render_t *r, const uint8_t *text, size_t len, double *advance_out);
// Big-endian CIDToGIDMap stream lookup (2 bytes per CID entry).
unsigned pdf_cid_to_gid(const uint8_t *cid_gid, size_t cid_gid_len, unsigned code);
