// Unit tests for PDF stream filters (RunLengthDecode, ASCII85Decode,
// ASCIIHexDecode), predictor integer-overflow bounds, and pdf_buf_t budgets.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pdf_internal.h"
#include "render.h"

static int checks;
static int failures;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

static void test_runlength_high_compression_and_budget(void)
{
    // Two 128-byte runs (4 encoded bytes + EOD -> 256 decoded bytes, 51:1 ratio).
    const uint8_t rle[] = {129, 0xA5, 129, 0x5A, 128};
    uint8_t *out = NULL;
    size_t out_len = 0;
    CHECK(pdf_runlength_decode(rle, sizeof(rle), &out, &out_len, 1024) == PDF_OK);
    CHECK(out != NULL && out_len == 256);
    if (out && out_len == 256) {
        for (size_t i = 0; i < 128; i++) CHECK(out[i] == 0xA5);
        for (size_t i = 128; i < 256; i++) CHECK(out[i] == 0x5A);
    }
    free(out);

    // Budget smaller than decoded output must fail closed with PDF_ERR_MEMORY.
    out = NULL;
    out_len = 0;
    CHECK(pdf_runlength_decode(rle, sizeof(rle), &out, &out_len, 200) == PDF_ERR_MEMORY);
    CHECK(out == NULL);

    // Zero budget must fail closed rather than treating 0 as unlimited.
    out = NULL;
    out_len = 0;
    CHECK(pdf_runlength_decode(rle, sizeof(rle), &out, &out_len, 0) == PDF_ERR_MEMORY);
    CHECK(out == NULL);
}

static void test_ascii85_z_expansion_and_overflow(void)
{
    // 32 'z' characters (32 bytes + "~>") expand 4:1 to 128 zero bytes.
    const char *z32 = "<~zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz~>";
    uint8_t *out = NULL;
    size_t out_len = 0;
    CHECK(pdf_ascii85_decode((const uint8_t *)z32, strlen(z32), &out, &out_len, 512) == PDF_OK);
    CHECK(out != NULL && out_len == 128);
    if (out && out_len == 128) {
        for (size_t i = 0; i < 128; i++) CHECK(out[i] == 0);
    }
    free(out);

    // Budget enforcement on 'z' expansion.
    out = NULL;
    out_len = 0;
    CHECK(pdf_ascii85_decode((const uint8_t *)z32, strlen(z32), &out, &out_len, 64) == PDF_ERR_MEMORY);
    CHECK(out == NULL);

    // Maximum valid 5-tuple "s8W-!" == 0xFFFFFFFF must succeed.
    const char *max_ok = "s8W-!~>";
    out = NULL;
    out_len = 0;
    CHECK(pdf_ascii85_decode((const uint8_t *)max_ok, strlen(max_ok), &out, &out_len, 64) == PDF_OK);
    CHECK(out != NULL && out_len == 4);
    if (out && out_len == 4) {
        CHECK(out[0] == 0xFF && out[1] == 0xFF && out[2] == 0xFF && out[3] == 0xFF);
    }
    free(out);

    // Out-of-range 5-tuple "s8W-\"" (0x100000000) and "uuuuu"/"uuuu"/"s8W-" must return PDF_ERR_FORMAT.
    const char *over1 = "s8W-\"~>";
    const char *over2 = "uuuuu~>";
    const char *over_partial = "uuuu~>";
    const char *over_partial2 = "s8W-~>";
    CHECK(pdf_ascii85_decode((const uint8_t *)over1, strlen(over1), &out, &out_len, 64) == PDF_ERR_FORMAT);
    CHECK(pdf_ascii85_decode((const uint8_t *)over2, strlen(over2), &out, &out_len, 64) == PDF_ERR_FORMAT);
    CHECK(pdf_ascii85_decode((const uint8_t *)over_partial, strlen(over_partial), &out, &out_len, 64) == PDF_ERR_FORMAT);
    CHECK(pdf_ascii85_decode((const uint8_t *)over_partial2, strlen(over_partial2), &out, &out_len, 64) == PDF_ERR_FORMAT);

    // Valid maximum partial final group [0xFF, 0xFF, 0xFF] ("s8W*") must decode cleanly.
    const char *partial_ok = "s8W*~>";
    out = NULL;
    out_len = 0;
    CHECK(pdf_ascii85_decode((const uint8_t *)partial_ok, strlen(partial_ok), &out, &out_len, 64) == PDF_OK);
    CHECK(out != NULL && out_len == 3 && out[0] == 0xFF && out[1] == 0xFF && out[2] == 0xFF);
    free(out);
}

static void test_asciihex_and_predictor_bounds(void)
{
    const char *hex = "48 65 6c 6c 6f 3>";
    uint8_t *out = NULL;
    size_t out_len = 0;
    CHECK(pdf_asciihex_decode((const uint8_t *)hex, strlen(hex), &out, &out_len, 64) == PDF_OK);
    CHECK(out != NULL && out_len == 6 && !memcmp(out, "Hello\x30", 6));
    free(out);

    out = NULL;
    out_len = 0;
    CHECK(pdf_asciihex_decode((const uint8_t *)hex, strlen(hex), &out, &out_len, 3) == PDF_ERR_MEMORY);
    CHECK(out == NULL);

    // Huge columns that would wrap 32-bit size_t ((0x20000001 * 1 * 8) == 8 mod 2^32)
    // must never decode into bogus 1-byte rows on short PNG-predicted data.
    uint8_t sample[16] = {0};
    size_t plen = 0;
    CHECK(pdf_apply_predictor(sample, sizeof(sample), &plen, 12, 1, 8, 0x20000001) == PDF_ERR_FORMAT);
}

static void test_doc_filter_chain_end_to_end(void)
{
    // Minimal valid 1-page PDF whose content stream uses /Filter /RunLengthDecode
    // with >10x compression ("BT ET" padded with 120 spaces via a 2-byte run).
    uint8_t pdf[1024];
    const uint8_t stream_bytes[] = {
        4, 'B', 'T', ' ', 'E', 'T',
        137, ' ', // 257 - 137 = 120 spaces from 2 bytes
        128
    };
    int off1, off2, off3, off4, off_xref;
    int n = snprintf((char *)pdf, sizeof(pdf), "%%PDF-1.4\n");
    off1 = n;
    n += snprintf((char *)pdf + n, sizeof(pdf) - (size_t)n, "1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n");
    off2 = n;
    n += snprintf((char *)pdf + n, sizeof(pdf) - (size_t)n, "2 0 obj << /Type /Pages /Kids [3 0 R] /Count 1 >> endobj\n");
    off3 = n;
    n += snprintf((char *)pdf + n, sizeof(pdf) - (size_t)n,
                  "3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 4 0 R >> endobj\n");
    off4 = n;
    n += snprintf((char *)pdf + n, sizeof(pdf) - (size_t)n,
                  "4 0 obj << /Length %u /Filter /RunLengthDecode >>\nstream\n",
                  (unsigned)sizeof(stream_bytes));
    memcpy(pdf + n, stream_bytes, sizeof(stream_bytes));
    n += (int)sizeof(stream_bytes);
    n += snprintf((char *)pdf + n, sizeof(pdf) - (size_t)n, "\nendstream\nendobj\n");
    off_xref = n;
    n += snprintf((char *)pdf + n, sizeof(pdf) - (size_t)n,
                  "xref\n0 5\n"
                  "0000000000 65535 f \n"
                  "%010d 00000 n \n"
                  "%010d 00000 n \n"
                  "%010d 00000 n \n"
                  "%010d 00000 n \n"
                  "trailer << /Size 5 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n",
                  off1, off2, off3, off4, off_xref);

    pdf_doc_t *doc = NULL;
    CHECK(pdf_open(&doc, pdf, (size_t)n, NULL) == PDF_OK);
    if (doc) {
        const uint8_t *content = NULL;
        size_t clen = 0;
        CHECK(pdf_page_content(doc, 0, &content, &clen) == PDF_OK);
        CHECK(clen == 125 && content && !memcmp(content, "BT ET", 5));
        pdf_close(doc);
    }
}

static int build_content_pdf(uint8_t *pdf, size_t cap, const uint8_t *cs_bytes, size_t cs_len)
{
    int off1, off2, off3, off4, off_xref;
    int n = snprintf((char *)pdf, cap, "%%PDF-1.4\n");
    off1 = n;
    n += snprintf((char *)pdf + n, cap - (size_t)n, "1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n");
    off2 = n;
    n += snprintf((char *)pdf + n, cap - (size_t)n, "2 0 obj << /Type /Pages /Kids [3 0 R] /Count 1 >> endobj\n");
    off3 = n;
    n += snprintf((char *)pdf + n, cap - (size_t)n,
                  "3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Contents 4 0 R >> endobj\n");
    off4 = n;
    n += snprintf((char *)pdf + n, cap - (size_t)n,
                  "4 0 obj << /Length %u >>\nstream\n", (unsigned)cs_len);
    memcpy(pdf + n, cs_bytes, cs_len);
    n += (int)cs_len;
    n += snprintf((char *)pdf + n, cap - (size_t)n, "\nendstream\nendobj\n");
    off_xref = n;
    n += snprintf((char *)pdf + n, cap - (size_t)n,
                  "xref\n0 5\n"
                  "0000000000 65535 f \n"
                  "%010d 00000 n \n"
                  "%010d 00000 n \n"
                  "%010d 00000 n \n"
                  "%010d 00000 n \n"
                  "trailer << /Size 5 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n",
                  off1, off2, off3, off4, off_xref);
    return n;
}

static void test_cid_to_gid_map_bounds(void)
{
    // Exact 6-byte heap buffer (3 CIDs): ASan traps any >6 byte stride read.
    uint8_t *raw = malloc(6);
    CHECK(raw != NULL);
    if (!raw)
        return;
    const uint8_t init[6] = {0x01, 0x02, 0x03, 0x04, 0xFE, 0xDC};
    memcpy(raw, init, sizeof(init));
    CHECK(pdf_cid_to_gid(raw, 3, 0) == 0x0102u);
    CHECK(pdf_cid_to_gid(raw, 3, 1) == 0x0304u);
    CHECK(pdf_cid_to_gid(raw, 3, 2) == 0xFEDCu);
    CHECK(pdf_cid_to_gid(raw, 3, 3) == 3u);
    CHECK(pdf_cid_to_gid(NULL, 0, 99) == 99u);
    free(raw);
}

static void test_inline_image_bounds_and_bpc(void)
{
    uint8_t pdf[2048];
    pdf_doc_t *doc = NULL;
    pdf_render_t r;

    // 1. Valid 1-bit /IM true stencil inline image (8x1: 0x0F -> first 4 bits=0 painted, last 4 bits=1 transparent)
    const uint8_t cs_mask[] = "0.2 0.4 0.6 rg 72 0 0 72 0 0 cm BI /W 8 /H 1 /IM true ID \x0f\nEI";
    int n = build_content_pdf(pdf, sizeof(pdf), cs_mask, sizeof(cs_mask) - 1);
    CHECK(pdf_open(&doc, pdf, (size_t)n, NULL) == PDF_OK);
    if (doc) {
        CHECK(pdf_render_build(doc, 0, 72, &r) == PDF_OK);
        CHECK(r.nops == 1 && r.ops[0].stencil && r.ops[0].img.width == 8 && r.ops[0].img.comps == 1 && r.mem == 8);
        if (r.nops == 1 && r.ops[0].img.data) {
            for (int x = 0; x < 4; x++) CHECK(r.ops[0].img.data[x] == 255);
            for (int x = 4; x < 8; x++) CHECK(r.ops[0].img.data[x] == 0);
        }
        pdf_render_free(&r);
        pdf_close(doc);
        doc = NULL;
    }

    // 2. Valid 8-bit /CS /CMYK inline image (1x1 pure cyan: C=255, M=0, Y=0, K=0 -> R=0, G=255, B=255)
    const uint8_t cs_cmyk[] = {'7','2',' ','0',' ','0',' ','7','2',' ','0',' ','0',' ','c','m',' ',
                               'B','I',' ','/','W',' ','1',' ','/','H',' ','1',' ','/','B','P','C',' ','8',' ',
                               '/','C','S',' ','/','C','M','Y','K',' ','I','D',' ', 255, 0, 0, 0, '\n','E','I'};
    n = build_content_pdf(pdf, sizeof(pdf), cs_cmyk, sizeof(cs_cmyk));
    CHECK(pdf_open(&doc, pdf, (size_t)n, NULL) == PDF_OK);
    if (doc) {
        CHECK(pdf_render_build(doc, 0, 72, &r) == PDF_OK);
        CHECK(r.nops == 1 && r.ops[0].img.comps == 3 && r.mem == 3);
        if (r.nops == 1 && r.ops[0].img.data) {
            CHECK(r.ops[0].img.data[0] == 0 && r.ops[0].img.data[1] == 255 && r.ops[0].img.data[2] == 255);
        }
        pdf_render_free(&r);
        pdf_close(doc);
        doc = NULL;
    }

    // The raw grayscale samples contain " EI " and end in CR before the LF separator.
    const uint8_t cs_raw[] = "BI /W 5 /H 1 /BPC 8 /CS /G ID  EI \r\nEI";
    const uint8_t expected[] = " EI \r";
    n = build_content_pdf(pdf, sizeof(pdf), cs_raw, sizeof(cs_raw) - 1);
    CHECK(pdf_open(&doc, pdf, (size_t)n, NULL) == PDF_OK);
    if (doc) {
        CHECK(pdf_render_build(doc, 0, 72, &r) == PDF_OK);
        CHECK(r.nops == 1 && r.ops[0].img.width == 5 && r.ops[0].img.comps == 1 && r.mem == 5);
        if (r.nops == 1 && r.ops[0].img.data && r.mem == 5)
            CHECK(!memcmp(r.ops[0].img.data, expected, sizeof(expected) - 1));
        pdf_render_free(&r);
        pdf_close(doc);
        doc = NULL;
    }

    // Each one-bit scanline is independently byte-aligned. The second sample
    // byte is whitespace, followed by the actual CRLF separator.
    const uint8_t packed[] = "BI /W 3 /H 2 /BPC 1 /CS /G ID \xa0\x20\r\nEI";
    n = build_content_pdf(pdf, sizeof(pdf), packed, sizeof(packed) - 1);
    CHECK(pdf_open(&doc, pdf, (size_t)n, NULL) == PDF_OK);
    if (doc) {
        const uint8_t bits[] = {255, 0, 255, 0, 0, 255};
        CHECK(pdf_render_build(doc, 0, 72, &r) == PDF_OK);
        CHECK(r.nops == 1 && r.mem == sizeof(bits) && r.ops[0].img.data &&
              !memcmp(r.ops[0].img.data, bits, sizeof(bits)));
        pdf_render_free(&r);
        pdf_close(doc);
        doc = NULL;
    }

    const uint8_t short_raw[] = "BI /W 8 /H 1 /BPC 8 /CS /G ID abc\nEI";
    n = build_content_pdf(pdf, sizeof(pdf), short_raw, sizeof(short_raw) - 1);
    CHECK(pdf_open(&doc, pdf, (size_t)n, NULL) == PDF_OK);
    if (doc) {
        CHECK(pdf_render_build(doc, 0, 72, &r) == PDF_ERR_FORMAT);
        pdf_render_free(&r);
        pdf_close(doc);
        doc = NULL;
    }

    // 3. Oversized dimensions (65536x65536 that wrapped 32-bit size_t) must fail closed with PDF_ERR_FORMAT.
    const uint8_t cs_wrap[] = "BI /W 65536 /H 65536 /BPC 8 /CS /RGB ID \x11\x22\x33\nEI";
    n = build_content_pdf(pdf, sizeof(pdf), cs_wrap, sizeof(cs_wrap) - 1);
    CHECK(pdf_open(&doc, pdf, (size_t)n, NULL) == PDF_OK);
    if (doc) {
        CHECK(pdf_render_build(doc, 0, 72, &r) == PDF_ERR_FORMAT);
        pdf_render_free(&r);
        pdf_close(doc);
        doc = NULL;
    }

    // 4. Unsupported /BPC 16 inline image must fail closed with PDF_ERR_UNSUPPORTED.
    const uint8_t cs_bpc16[] = "BI /W 1 /H 1 /BPC 16 /CS /G ID \x11\x22\nEI";
    n = build_content_pdf(pdf, sizeof(pdf), cs_bpc16, sizeof(cs_bpc16) - 1);
    CHECK(pdf_open(&doc, pdf, (size_t)n, NULL) == PDF_OK);
    if (doc) {
        CHECK(pdf_render_build(doc, 0, 72, &r) == PDF_ERR_UNSUPPORTED);
        pdf_render_free(&r);
        pdf_close(doc);
        doc = NULL;
    }
}

static void test_hex_string_limit_and_cid_widths_bounds(void)
{
    // 1. Oversized odd-nibble hex string hitting max_memory must not leak or crash.
    size_t hex_n = 10001; // odd count -> triggers trailing nibble path on limit
    size_t cap = hex_n + 512;
    uint8_t *pdf = malloc(cap);
    CHECK(pdf != NULL);
    if (pdf) {
        size_t pos = 0;
        pos += (size_t)snprintf((char *)pdf + pos, cap - pos,
                                "%%PDF-1.4\n1 0 obj << /Type /Catalog /Pages 2 0 R /Hex <");
        memset(pdf + pos, '4', hex_n);
        pos += hex_n;
        pos += (size_t)snprintf((char *)pdf + pos, cap - pos,
                                "> >> endobj\n2 0 obj << /Type /Pages /Count 0 /Kids [] >> endobj\n"
                                "trailer << /Root 1 0 R >>\n%%%%EOF\n");
        pdf_limits_t opts = {.max_memory = 4096};
        pdf_doc_t *doc = NULL;
        (void)pdf_open(&doc, pdf, pos, &opts);
        if (doc)
            pdf_close(doc);
        free(pdf);
    }

    // 2. CIDFont /W array with extreme negative / huge numbers must finish immediately.
    static const char cid_pdf[] =
        "%PDF-1.4\n"
        "1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n"
        "2 0 obj << /Type /Pages /Kids [3 0 R] /Count 1 >> endobj\n"
        "3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100]"
        " /Resources << /Font << /F1 4 0 R >> >> /Contents 6 0 R >> endobj\n"
        "4 0 obj << /Type /Font /Subtype /Type0 /BaseFont /Test /Encoding /Identity-H"
        " /DescendantFonts [5 0 R] >> endobj\n"
        "5 0 obj << /Type /Font /Subtype /CIDFontType2 /BaseFont /Test /DW 500"
        " /W [-2147483648 10 500 1e30 20 500 -5 [100 200] 1 3 600] >> endobj\n"
        "6 0 obj << /Length 21 >> stream\nBT /F1 12 Tf <0001> Tj ET\nendstream endobj\n"
        "trailer << /Root 1 0 R >>\n%%EOF\n";
    pdf_doc_t *doc = NULL;
    CHECK(pdf_open(&doc, (const uint8_t *)cid_pdf, sizeof(cid_pdf) - 1, NULL) == PDF_OK);
    if (doc) {
        pdf_render_t r;
        CHECK(pdf_render_build(doc, 0, 72, &r) == PDF_OK);
        pdf_render_free(&r);
        pdf_close(doc);
    }
}

int main(void)
{
    test_runlength_high_compression_and_budget();
    test_ascii85_z_expansion_and_overflow();
    test_asciihex_and_predictor_bounds();
    test_doc_filter_chain_end_to_end();
    test_cid_to_gid_map_bounds();
    test_inline_image_bounds_and_bpc();
    test_hex_string_limit_and_cid_widths_bounds();
    printf("pdf_filters_host: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
