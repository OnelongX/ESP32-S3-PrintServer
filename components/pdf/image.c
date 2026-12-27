// Decode XObjects a row at a time. The display list owns only the final
// (possibly reduced) pixels and a matching alpha plane, never a full inflate.
#include "render.h"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

typedef struct {
    int bpc, channels, expanded;
    bool stencil, invert;
    const uint8_t *palette;
    size_t palette_len;
    int palette_channels;
} samples_t;

static int channels(pdf_doc_t *doc, pdf_obj_t *cs)
{
    if (cs && cs->type == PDF_T_ARRAY && cs->u.arr.n) {
        pdf_obj_t *base = pdf_resolve(doc, cs->u.arr.v[0]);
        if (pdf_name_is(base, "ICCBased") && cs->u.arr.n >= 2) {
            pdf_obj_t *profile = pdf_resolve(doc, cs->u.arr.v[1]);
            return (int)pdf_obj_num(doc, pdf_dict_get(doc, profile, "N"), 3);
        }
        if (pdf_name_is(base, "DeviceN") && cs->u.arr.n >= 2) {
            pdf_obj_t *names = pdf_resolve(doc, cs->u.arr.v[1]);
            return names && names->type == PDF_T_ARRAY && names->u.arr.n <= 4 ? names->u.arr.n : 0;
        }
        cs = base;
    }
    if (pdf_name_is(cs, "DeviceRGB") || pdf_name_is(cs, "CalRGB") ||
        pdf_name_is(cs, "RGB") || pdf_name_is(cs, "Lab"))
        return 3;
    if (pdf_name_is(cs, "DeviceCMYK") || pdf_name_is(cs, "CMYK"))
        return 4;
    if (!cs || pdf_name_is(cs, "DeviceGray") || pdf_name_is(cs, "CalGray") ||
        pdf_name_is(cs, "G") || pdf_name_is(cs, "Separation"))
        return 1;
    return 0;
}

static int sample_format(pdf_render_t *r, pdf_obj_t *obj, samples_t *fmt)
{
    pdf_doc_t *doc = r->doc;
    pdf_obj_t *im = pdf_resolve(doc, pdf_dict_get(doc, obj, "ImageMask"));
    fmt->stencil = im && im->type == PDF_T_BOOL && im->u.b;
    fmt->bpc = fmt->stencil ? 1 : (int)pdf_obj_num(doc, pdf_dict_get(doc, obj, "BitsPerComponent"), 8);
    if (fmt->bpc != 1 && fmt->bpc != 2 && fmt->bpc != 4 && fmt->bpc != 8 && fmt->bpc != 16)
        return PDF_ERR_UNSUPPORTED;
    pdf_obj_t *cs = pdf_resolve(doc, pdf_dict_get(doc, obj, "ColorSpace"));
    if (cs && cs->type == PDF_T_NAME && !channels(doc, cs)) {
        pdf_obj_t *dict = pdf_resolve(doc, pdf_dict_get(doc, r->gs.resources, "ColorSpace"));
        pdf_obj_t *named = pdf_resolve(doc, pdf_dict_get(doc, dict, pdf_obj_name(cs)));
        if (named)
            cs = named;
    }
    int nc = fmt->stencil ? 1 : channels(doc, cs);
    if (!fmt->stencil && cs && cs->type == PDF_T_ARRAY && cs->u.arr.n >= 4 &&
        pdf_name_is(pdf_resolve(doc, cs->u.arr.v[0]), "Indexed")) {
        pdf_obj_t *lookup = pdf_resolve(doc, cs->u.arr.v[3]);
        if (lookup && lookup->type == PDF_T_STRING) {
            fmt->palette = lookup->u.str.p;
            fmt->palette_len = lookup->u.str.len;
        } else {
            int st = pdf_stream_data(doc, lookup, &fmt->palette, &fmt->palette_len);
            if (st != PDF_OK)
                return st;
        }
        nc = channels(doc, pdf_resolve(doc, cs->u.arr.v[1]));
        if (!fmt->palette || !nc || fmt->palette_len < (size_t)nc || fmt->bpc > 8)
            return PDF_ERR_FORMAT;
        fmt->palette_channels = nc;
    }
    if (nc != 1 && nc != 3 && nc != 4)
        return PDF_ERR_UNSUPPORTED;
    fmt->channels = fmt->palette ? 1 : nc;
    fmt->expanded = nc == 1 ? 1 : 3;
    pdf_obj_t *decode = pdf_resolve(doc, pdf_dict_get(doc, obj, "Decode"));
    bool reverse = decode && decode->type == PDF_T_ARRAY && decode->u.arr.n == 2 &&
                   pdf_obj_num(doc, decode->u.arr.v[0], 0) == 1 &&
                   pdf_obj_num(doc, decode->u.arr.v[1], 1) == 0;
    // The rasterizer paints a nonzero stencil, opposite PDF's default.
    fmt->invert = !fmt->palette && nc == 1 && (reverse != fmt->stencil);
    return PDF_OK;
}

static void expand_row(const samples_t *fmt, const uint8_t *row, uint8_t *dst, int width)
{
    const int bpc = fmt->bpc;
    const unsigned maxval = (1u << (bpc > 8 ? 8 : bpc)) - 1;
    for (int x = 0; x < width; x++, dst += fmt->expanded) {
        uint8_t values[4] = {0};
        for (int c = 0; c < fmt->channels; c++) {
            size_t bit = ((size_t)x * fmt->channels + c) * bpc;
            unsigned v = row[bit / 8];
            if (bpc < 8)
                v = (v >> (8 - (bit & 7) - bpc)) & maxval;
            values[c] = (uint8_t)(fmt->palette ? v : v * 255 / maxval);
        }
        const uint8_t *src = values;
        int nc = fmt->channels;
        if (fmt->palette) {
            nc = fmt->palette_channels;
            size_t index = (size_t)values[0] * nc;
            if (index + nc > fmt->palette_len) {
                memset(dst, 0, fmt->expanded);
                continue;
            }
            src = fmt->palette + index;
        }
        if (nc == 4) {
            for (int c = 0; c < 3; c++)
                dst[c] = (uint8_t)(((255 - src[c]) * (255 - src[3]) + 127) / 255);
        } else if (nc == 3) {
            memcpy(dst, src, 3);
        } else {
            dst[0] = fmt->invert ? 255 - src[0] : src[0];
        }
    }
}

// Keep the encoded PDF seekable. Only a reduced bitmap must survive until
// rasterisation, because a PDF can rotate or revisit any part of the image.
static size_t image_budget(void)
{
    size_t limit = 3u << 20;
#ifdef ESP_PLATFORM
    size_t block = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t avail = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    const size_t reserve = 768u << 10; // raster band, driver, decoder scratch
    if (avail <= reserve)
        return 0;
    if (avail - reserve < limit)
        limit = avail - reserve;
    if (block < limit)
        limit = block;
#endif
    return limit;
}

typedef struct {
    pdf_render_t *render;
    pdf_image_t *img;
    int width, height, comps, step, predictor, y, chunks;
    const samples_t *fmt;
    uint8_t *row, *prev, *expanded;
    size_t bpp;
    size_t stride, used;
    uint32_t *sum;
} image_rows_t;

static void reduce_row(image_rows_t *s, const uint8_t *src)
{
    pdf_image_t *im = s->img;
    const int step = s->step, nc = im->comps;
    int rows = s->y % step + 1;
    bool flush = rows == step || s->y + 1 == s->height;
    uint8_t *dst = im->data + (size_t)(s->y / step) * im->width * nc;
    if (step == 1 && s->comps == nc) {
        memcpy(dst, src, (size_t)im->width * nc);
        return;
    }
    for (int x = 0, i = 0; x < s->width; x += step, i += nc) {
        int count = s->width - x < step ? s->width - x : step;
        for (int k = 0; k < count; k++, src += s->comps) {
            if (s->comps == 3 && nc == 1)
                s->sum[i] += (77u * src[0] + 150u * src[1] + 29u * src[2] + 128u) >> 8;
            else
                for (int c = 0; c < nc; c++)
                    s->sum[i+c] += src[c];
        }
        if (flush) {
            unsigned area = count * rows;
            for (int c = 0; c < nc; c++) {
                dst[i+c] = (uint8_t)((s->sum[i+c] + area / 2) / area);
                s->sum[i+c] = 0;
            }
        }
    }
}

// The inflater's 32 KiB window is read-only here, including when a row
// crosses a window boundary. PNG prediction needs the previous full row.
static int image_chunk(void *ctx, const uint8_t *data, size_t len)
{
    image_rows_t *s = ctx;
    if (s->stride * s->height >= 32768 && !(s->chunks++ % 8) && s->render->tick && s->render->tick(s->render->tick_user))
        return PDF_ERR_STOPPED;
    while (len) {
        size_t n = s->stride - s->used;
        if (n > len)
            n = len;
        memcpy(s->row + s->used, data, n);
        data += n;
        len -= n;
        s->used += n;
        if (s->used != s->stride)
            continue;
        int png = s->predictor >= 10;
        if (s->predictor > 1) {
            int st = pdf_png_predict_row(png ? s->row[0] : 1, s->row + png,
                                         s->prev + png, s->stride - png, s->bpp);
            if (st != PDF_OK)
                return st;
        }
        if (s->expanded)
            expand_row(s->fmt, s->row + png, s->expanded, s->width);
        reduce_row(s, s->expanded ? s->expanded : s->row + png);
        if (s->prev) {
            uint8_t *tmp = s->prev;
            s->prev = s->row;
            s->row = tmp;
        }
        s->used = 0;
        s->y++;
    }
    return PDF_OK;
}

// Filters preceding Flate (e.g. ASCII85) are removed by the document
// reader. Leave the final deflate stream intact for the row consumer.
static bool ends_in_flate(pdf_doc_t *doc, pdf_obj_t *obj, int *index)
{
    pdf_obj_t *f = pdf_resolve(doc, pdf_dict_get(doc, obj, "Filter"));
    *index = 0;
    if (f && f->type == PDF_T_ARRAY && f->u.arr.n) {
        *index = f->u.arr.n - 1;
        f = pdf_resolve(doc, f->u.arr.v[*index]);
    }
    return pdf_name_is(f, "FlateDecode") || pdf_name_is(f, "Fl");
}

static int read_samples(pdf_render_t *r, pdf_obj_t *obj, int w, int h, const samples_t *fmt,
                        int step, pdf_image_t *img)
{
    pdf_doc_t *doc = r->doc;
    int index;
    bool flate = ends_in_flate(doc, obj, &index);
    int pred = 1;
    // Very small images with a plain filter need no 32 KiB sliding window.
    // Keep the normal filter chain for them, including predictor handling.
    if (flate && (size_t)w * h < 4096)
        flate = false;
    if (flate) {
        pdf_obj_t *dp = pdf_resolve(doc, pdf_dict_get(doc, obj, "DecodeParms"));
        if (!dp)
            dp = pdf_resolve(doc, pdf_dict_get(doc, obj, "DP"));
        if (dp && dp->type == PDF_T_ARRAY)
            dp = index < dp->u.arr.n ? pdf_resolve(doc, dp->u.arr.v[index]) : NULL;
        pred = (int)pdf_obj_num(doc, pdf_dict_get(doc, dp, "Predictor"), 1);
        if (pred != 1 && pred != 2 && (pred < 10 || pred > 15))
            return PDF_ERR_UNSUPPORTED;
        if (pred == 2 && fmt->bpc != 8)
            return PDF_ERR_UNSUPPORTED;
        if (pred > 1 && (pdf_obj_num(doc, pdf_dict_get(doc, dp, "Colors"), 1) != fmt->channels ||
                         pdf_obj_num(doc, pdf_dict_get(doc, dp, "Columns"), 1) != w ||
                         pdf_obj_num(doc, pdf_dict_get(doc, dp, "BitsPerComponent"), 8) != fmt->bpc))
            return PDF_ERR_FORMAT;
    }
    size_t bits = fmt->channels * fmt->bpc;
    size_t stride = ((size_t)w * bits + 7) / 8 + (pred >= 10);
    if (stride > (128u << 20) / h)
        return PDF_ERR_LIMIT;
    size_t total = stride * h;
    const uint8_t *data = obj->u.stream.raw;
    size_t len = obj->u.stream.raw_len;
    bool owned = false;
    int st = PDF_OK;
    if (flate && index)
        st = pdf_stream_before_flate(doc, obj, &data, &len, &owned);
    else if (!flate)
        st = pdf_stream_data(doc, obj, &data, &len);
    if (st != PDF_OK)
        return st;

    image_rows_t s = {.render = r, .img = img, .width = w, .height = h, .step = step,
                      .stride = stride, .comps = fmt->expanded, .predictor = pred,
                      .fmt = fmt, .bpp = (bits + 7) / 8};
    bool convert = fmt->palette || fmt->bpc != 8 || fmt->channels == 4 || fmt->invert;
    if (convert)
        s.expanded = malloc((size_t)w * fmt->expanded);
    s.row = malloc(stride);
    if (pred > 1)
        s.prev = calloc(1, stride);
    s.sum = calloc((size_t)img->width * img->comps, sizeof(*s.sum));
    if (!s.row || (pred > 1 && !s.prev) || !s.sum || (convert && !s.expanded))
        st = PDF_ERR_MEMORY;
    else if (flate)
        st = pdf_inflate_zlib_stream(data, len, total, image_chunk, &s);
    else if (len < total)
        st = PDF_ERR_FORMAT;
    else
        for (size_t off = 0; off < total && st == PDF_OK; off += 32768)
            st = image_chunk(&s, data + off, total - off > 32768 ? 32768 : total - off);
    free(s.row);
    free(s.prev);
    free(s.expanded);
    free(s.sum);
    if (owned)
        pdf_stream_buf_free(doc, data, len);
    else if (!flate)
        pdf_stream_release(doc, obj);
    return st;
}

static int decode_image(pdf_render_t *r, pdf_obj_t *obj, int w, int h, int need_w, int need_h,
                        bool alpha, bool reserve_mask, pdf_image_t *img, bool *stencil)
{
    pdf_doc_t *doc = r->doc;
    pdf_obj_t *f = pdf_resolve(doc, pdf_dict_get(doc, obj, "Filter"));
    if (f && f->type == PDF_T_ARRAY && f->u.arr.n)
        f = pdf_resolve(doc, f->u.arr.v[f->u.arr.n - 1]);
    bool jpeg = pdf_name_is(f, "DCTDecode") || pdf_name_is(f, "DCT");
    size_t limit = image_budget();
#ifdef ESP_PLATFORM
    if ((size_t)w * h >= 65536)
        ESP_LOGI("pdf", "%s %dx%d bpc=%d filter=%.24s smask=%d encoded=%u budget=%u",
                 alpha ? "alpha" : "image", w, h,
                 (int)pdf_obj_num(doc, pdf_dict_get(doc, obj, "BitsPerComponent"), 8),
                 pdf_obj_name(f), reserve_mask, (unsigned)obj->u.stream.raw_len, (unsigned)limit);
#endif
    if (jpeg) {
        const uint8_t *data = NULL;
        size_t len = 0;
        bool owned = false;
        int st = pdf_stream_data_ex(doc, obj, &data, &len, &owned, true);
        if (st == PDF_OK) {
            st = pdf_jpeg_decode_ex(data, len, need_w, need_h, reserve_mask ? limit / 2 : limit,
                                    r->color && !alpha, r->tick, r->tick_user, img);
            if (owned)
                pdf_stream_buf_free(doc, data, len);
            else
                pdf_stream_release(doc, obj);
        }
        if (st != PDF_OK)
            r->error_stage = st == PDF_ERR_MEMORY ? "pdf-jpeg-memory" :
                             st == PDF_ERR_UNSUPPORTED ? "pdf-jpeg-unsupported" : "pdf-jpeg-image";
        return st;
    }

    samples_t fmt = {0};
    int st = sample_format(r, obj, &fmt);
    if (st != PDF_OK || (alpha && fmt.expanded != 1)) {
        r->error_stage = "pdf-sample-format";
        return st == PDF_OK ? PDF_ERR_FORMAT : st;
    }
    *stencil = fmt.stencil;
    img->comps = r->color || fmt.stencil ? fmt.expanded : 1;
    int step;
    for (step = 1; step <= 32; step++) {
        img->width = (w + step - 1) / step;
        img->height = (h + step - 1) / step;
        if (alpha && (img->width > need_w || img->height > need_h) && step < 32)
            continue;
        size_t pixels = (size_t)img->width * img->height;
        if (pixels <= limit / (img->comps + reserve_mask) &&
            (img->data = malloc(pixels * img->comps)) != NULL)
            break;
    }
    st = img->data ? read_samples(r, obj, w, h, &fmt, step, img) : PDF_ERR_MEMORY;
    if (st != PDF_OK) {
        int idx;
        bool flate = ends_in_flate(doc, obj, &idx);
        r->error_stage = flate ? (st == PDF_ERR_MEMORY ? "pdf-flate-memory" : "pdf-flate-image")
                               : (st == PDF_ERR_MEMORY ? "pdf-image-memory" : "pdf-image-stream");
    }
    return st;
}

static int attach_mask(pdf_render_t *r, pdf_obj_t *sm, pdf_op_t *op)
{
    int w = (int)pdf_obj_num(r->doc, pdf_dict_get(r->doc, sm, "Width"), 0);
    int h = (int)pdf_obj_num(r->doc, pdf_dict_get(r->doc, sm, "Height"), 0);
    if (w <= 0 || h <= 0 || w > 32767 || h > 32767)
        return PDF_ERR_FORMAT;
    int tw = op->img.width, th = op->img.height;
    bool stencil = false;
    pdf_image_t mask = {0};
    int st = decode_image(r, sm, w, h, tw, th, true, false, &mask, &stencil);
    if (st == PDF_OK && mask.comps != 1)
        st = PDF_ERR_FORMAT;
    if (st == PDF_OK && mask.width == tw && mask.height == th) {
        op->alpha = mask.data;
        return PDF_OK;
    }
    if (st == PDF_OK) {
        // PDF masks may have their own dimensions. Map pixel centres in
        // normalized image space so rotation and trimming stay aligned.
        op->alpha = malloc((size_t)tw * th);
        if (!op->alpha)
            st = PDF_ERR_MEMORY;
        for (int y = 0; y < th && st == PDF_OK; y++) {
            if (!(y % 128) && r->tick && r->tick(r->tick_user)) {
                st = PDF_ERR_STOPPED;
                break;
            }
            size_t row = (size_t)((2*y+1) * mask.height / (2*th)) * mask.width;
            for (int x = 0; x < tw; x++)
                op->alpha[(size_t)y * tw + x] = mask.data[row + (2*x+1) * mask.width / (2*tw)];
        }
    }
    free(mask.data);
    return st;
}

int pdf_image_prepare(pdf_render_t *r, pdf_obj_t *xobj, const float dev[6], int need_w, int need_h,
                      pdf_op_t *op)
{
    if (!xobj || xobj->type != PDF_T_STREAM)
        return PDF_ERR_FORMAT;
    int width = (int)pdf_obj_num(r->doc, pdf_dict_get(r->doc, xobj, "Width"), 0);
    int height = (int)pdf_obj_num(r->doc, pdf_dict_get(r->doc, xobj, "Height"), 0);
    if (width <= 0 || height <= 0 || width > 32767 || height > 32767 || !pdf_mat_invert(dev, op->m))
        return PDF_ERR_FORMAT;
    pdf_obj_t *sm = pdf_resolve(r->doc, pdf_dict_get(r->doc, xobj, "SMask"));
    bool has_mask = sm && sm->type == PDF_T_STREAM;
    int st = decode_image(r, xobj, width, height, need_w, need_h, false, has_mask, &op->img, &op->stencil);
    if (st == PDF_OK && has_mask) {
        st = attach_mask(r, sm, op);
        if (st != PDF_OK)
            r->error_stage = st == PDF_ERR_MEMORY ? "pdf-alpha-memory" : "pdf-alpha-image";
    }
    if (st != PDF_OK) {
        free(op->img.data);
        free(op->alpha);
        op->img.data = op->alpha = NULL;
        return st;
    }
    float s[6] = {(float)op->img.width / width, 0, 0, (float)op->img.height / height, 0, 0};
    float m[6];
    pdf_mat_mul(s, op->m, m);
    memcpy(op->m, m, sizeof(m));
    return PDF_OK;
}
