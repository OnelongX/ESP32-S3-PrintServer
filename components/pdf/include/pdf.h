// PDF reader for the firmware print path. It parses a PDF that is already in
// memory (the print server spools the document first) and hands its pages to
// a raster sink, one line at a time. Portable C, no platform dependencies.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PDF_OK = 0,
    PDF_ERR_MEMORY = -1,        // out of memory, or over the configured budget
    PDF_ERR_FORMAT = -2,        // not a PDF, or structurally broken
    PDF_ERR_ENCRYPTED = -3,     // /Encrypt: not supported
    PDF_ERR_UNSUPPORTED = -4,   // valid, but uses a feature this build lacks
    PDF_ERR_RANGE = -5,         // no such page
    PDF_ERR_STOPPED = -6,       // the sink asked to stop
    PDF_ERR_LIMIT = -7,         // more pages than the configured maximum
} pdf_status_t;

const char *pdf_strerror(int status);

typedef struct pdf_doc pdf_doc_t;

typedef struct {
    size_t max_memory;      // parsed objects and decoded streams; 0 = 3 MB
    int max_pages;          // 0 = 1024
} pdf_limits_t;

// data must stay valid and unchanged until pdf_close().
int pdf_open(pdf_doc_t **out, const uint8_t *data, size_t len, const pdf_limits_t *limits);
void pdf_close(pdf_doc_t *doc);
// Current accounted parser memory. The caller-owned PDF input and renderer
// allocations are excluded. This is used for device diagnostics.
size_t pdf_memory_used(const pdf_doc_t *doc);
const char *pdf_error_stage(const pdf_doc_t *doc);

int pdf_page_count(const pdf_doc_t *doc);

// Page size in points (1/72 inch) with /Rotate applied.
int pdf_page_size(const pdf_doc_t *doc, int page, double *w_pt, double *h_pt);

// The decoded content stream of a page, all /Contents streams concatenated.
// The pointer stays valid until pdf_release_page_content() or pdf_close().
int pdf_page_content(pdf_doc_t *doc, int page, const uint8_t **data, size_t *len);
void pdf_release_page_content(pdf_doc_t *doc);

typedef struct {
    int page;               // 1-based
    int width, height;      // pixels
    int dpi;
    int bytes_pp;           // 1 = gray, 3 = sRGB (white is 0xff)
} pdf_page_raster_t;

typedef struct {
    // return 0 to continue, non-zero to stop
    int (*page_begin)(void *user, const pdf_page_raster_t *pg);
    // pixels == NULL: the line is entirely white
    int (*line)(void *user, int y, const uint8_t *pixels);
    int (*page_end)(void *user, const pdf_page_raster_t *pg);
    // Optional: called every few thousand content stream tokens and once per
    // raster band, and during large image decoding. Return non-zero to stop
    // (PDF_ERR_STOPPED). Lets a caller
    // yield to other tasks and honour a cancel while a page is interpreted.
    int (*tick)(void *user);
} pdf_sink_t;

// Renders one page at the given resolution, one line at a time.
int pdf_render_page(pdf_doc_t *doc, int page, int dpi, bool color, const pdf_sink_t *sink, void *user);

typedef int (*pdf_write_fn)(void *ctx, const uint8_t *data, size_t len);

// Writes the whole document as one PWG raster (RaS2) stream.
int pdf_render_pwg(pdf_doc_t *doc, int dpi, bool color, pdf_write_fn write, void *ctx);

// Zero-allocation bounded RFC 1951 raw DEFLATE decoder into a caller buffer.
// Returns PDF_OK iff the stream decodes cleanly to exactly expected_len bytes.
int pdf_inflate_raw_bound(const uint8_t *in, size_t in_len, uint8_t *out, size_t expected_len);

#ifdef __cplusplus
}
#endif
