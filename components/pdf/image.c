// Image XObjects: sample expansion for the plain filters, JPEG for DCTDecode,
// soft masks and 1-bit image masks.
#include "render.h"

#include <math.h>

// Decodes the samples of an image XObject into 8-bit gray or RGB.
static int expand_samples(pdf_render_t *r, pdf_obj_t *d, const uint8_t *data, size_t len,
                          int width, int height, int step, pdf_image_t *out, bool *stencil)
{
    pdf_doc_t *doc = r->doc;
    int bpc = (int)pdf_obj_num(doc, pdf_dict_get(doc, d, "BitsPerComponent"), 8);
    pdf_obj_t *cs = pdf_resolve(doc, pdf_dict_get(doc, d, "ColorSpace"));
    pdf_obj_t *im = pdf_resolve(doc, pdf_dict_get(doc, d, "ImageMask"));
    bool mask = im && im->type == PDF_T_BOOL && im->u.b;

    int comps = 1;
    const uint8_t *palette = NULL;
    size_t palette_len = 0;
    int palette_comps = 3;

    if (!mask && cs) {
        if (cs->type == PDF_T_NAME) {
            const char *n = pdf_obj_name(cs);
            if (!strcmp(n, "DeviceRGB") || !strcmp(n, "CalRGB") || !strcmp(n, "RGB"))
                comps = 3;
            else if (!strcmp(n, "DeviceCMYK") || !strcmp(n, "CMYK"))
                comps = 4;
        } else if (cs->type == PDF_T_ARRAY && cs->u.arr.n >= 1) {
            pdf_obj_t *base = pdf_resolve(doc, cs->u.arr.v[0]);
            const char *n = pdf_obj_name(base);
            if (!strcmp(n, "ICCBased")) {
                pdf_obj_t *s = cs->u.arr.n > 1 ? pdf_resolve(doc, cs->u.arr.v[1]) : NULL;
                comps = (s && s->type == PDF_T_STREAM)
                            ? (int)pdf_obj_num(doc, pdf_dict_get(doc, s->u.stream.dict, "N"), 3)
                            : 3;
            } else if (!strcmp(n, "Indexed")) {
                comps = 1;
                if (cs->u.arr.n >= 4) {
                    pdf_obj_t *lookup = pdf_resolve(doc, cs->u.arr.v[3]);
                    if (lookup && lookup->type == PDF_T_STRING) {
                        palette = lookup->u.str.p;
                        palette_len = lookup->u.str.len;
                    } else if (lookup && lookup->type == PDF_T_STREAM) {
                        const uint8_t *pd = NULL;
                        size_t pl = 0;
                        if (pdf_stream_data(doc, lookup, &pd, &pl) == PDF_OK) {
                            palette = pd;
                            palette_len = pl;
                        }
                    }
                    pdf_obj_t *basecs = cs->u.arr.n >= 2 ? pdf_resolve(doc, cs->u.arr.v[1]) : NULL;
                    const char *bn = pdf_obj_name(basecs);
                    palette_comps = (!strcmp(bn, "DeviceCMYK") || !strcmp(bn, "CMYK")) ? 4 : 3;
                    if (!strcmp(bn, "DeviceGray") || !strcmp(bn, "CalGray") || !strcmp(bn, "G"))
                        palette_comps = 1;
                }
            } else if (!strcmp(n, "CalRGB") || !strcmp(n, "Lab")) {
                comps = 3;
            } else if (!strcmp(n, "DeviceN")) {
                comps = cs->u.arr.n >= 2 ? (int)pdf_obj_num(doc, cs->u.arr.v[1], 1) : 1;
                if (comps < 1 || comps > 4)
                    comps = 1;
            }
        }
    }
    if (mask) {
        comps = 1;
        bpc = 1;
    }
    if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16)
        return PDF_ERR_UNSUPPORTED;

    size_t row_bits = (size_t)width * (size_t)comps * (size_t)bpc;
    size_t row_bytes = (row_bits + 7) / 8;
    if (row_bytes * (size_t)height > len)
        return PDF_ERR_FORMAT;

    int out_w = (width + step - 1) / step;
    int out_h = (height + step - 1) / step;
    int out_c = mask ? 1 : (comps >= 3 ? 3 : 1);
    uint8_t *px = malloc((size_t)out_w * (size_t)out_h * (size_t)out_c);
    if (!px)
        return PDF_ERR_MEMORY;

    double maxval = (double)((1 << (bpc > 8 ? 8 : bpc)) - 1);

    for (int y = 0; y < out_h; y++) {
        const uint8_t *src = data + (size_t)(y * step) * row_bytes;
        for (int x = 0; x < out_w; x++) {
            int sx = x * step;
            uint8_t *o = px + ((size_t)y * out_w + x) * out_c;
            uint32_t sample[4] = {0, 0, 0, 0};
            for (int c = 0; c < comps; c++) {
                size_t bit = ((size_t)sx * comps + c) * bpc;
                uint32_t v = 0;
                if (bpc == 8) {
                    v = src[bit / 8];
                } else if (bpc == 16) {
                    v = src[bit / 8];
                } else {
                    size_t byte = bit / 8;
                    int shift = 8 - (int)(bit % 8) - bpc;
                    v = (src[byte] >> shift) & ((1u << bpc) - 1);
                }
                sample[c] = v;
            }

            if (mask) {
                o[0] = sample[0] ? 255 : 0;
                continue;
            }
            if (palette) {
                size_t idx = (size_t)sample[0] * (size_t)palette_comps;
                if (idx + (size_t)palette_comps <= palette_len) {
                    const uint8_t *e = palette + idx;
                    if (palette_comps == 1) {
                        o[0] = e[0];
                    } else if (palette_comps == 4) {
                        double k = e[3] / 255.0;
                        o[0] = (uint8_t)(255.0 * (1 - e[0] / 255.0) * (1 - k) + 0.5);
                        o[1] = (uint8_t)(255.0 * (1 - e[1] / 255.0) * (1 - k) + 0.5);
                        o[2] = (uint8_t)(255.0 * (1 - e[2] / 255.0) * (1 - k) + 0.5);
                    } else {
                        o[0] = e[0];
                        o[1] = e[1];
                        o[2] = e[2];
                    }
                } else {
                    o[0] = o[1] = o[2] = 0;
                }
                continue;
            }

            if (bpc == 16) {
                // 16-bit samples are reduced to their high byte
                if (comps >= 3) {
                    o[0] = (uint8_t)sample[0];
                    o[1] = (uint8_t)sample[1];
                    o[2] = (uint8_t)sample[2];
                } else {
                    o[0] = (uint8_t)sample[0];
                }
            } else if (comps == 1) {
                o[0] = (uint8_t)(sample[0] * 255.0 / maxval + 0.5);
            } else if (comps == 3) {
                for (int c = 0; c < 3; c++)
                    o[c] = (uint8_t)(sample[c] * 255.0 / maxval + 0.5);
            } else {
                double k = sample[3] / maxval;
                for (int c = 0; c < 3; c++)
                    o[c] = (uint8_t)(255.0 * (1.0 - sample[c] / maxval) * (1.0 - k) + 0.5);
            }
        }
    }

    out->width = out_w;
    out->height = out_h;
    out->comps = out_c;
    out->data = px;
    *stencil = mask;
    return PDF_OK;
}

int pdf_image_prepare(pdf_render_t *r, pdf_obj_t *xobj, const float dev[6], int need_w, int need_h,
                      pdf_op_t *op)
{
    pdf_doc_t *doc = r->doc;
    if (!xobj || xobj->type != PDF_T_STREAM)
        return PDF_ERR_FORMAT;
    pdf_obj_t *d = xobj->u.stream.dict;

    int width = (int)pdf_obj_num(doc, pdf_dict_get(doc, d, "Width"), 0);
    int height = (int)pdf_obj_num(doc, pdf_dict_get(doc, d, "Height"), 0);
    if (width <= 0 || height <= 0 || width > 32767 || height > 32767)
        return PDF_ERR_FORMAT;

    if (!pdf_mat_invert(dev, op->m))
        return PDF_ERR_FORMAT;

    // which filter ends the chain?
    pdf_obj_t *f = pdf_resolve(doc, pdf_dict_get(doc, d, "Filter"));
    const char *last = NULL;
    if (f && f->type == PDF_T_NAME) {
        last = pdf_obj_name(f);
    } else if (f && f->type == PDF_T_ARRAY && f->u.arr.n > 0) {
        last = pdf_obj_name(pdf_resolve(doc, f->u.arr.v[f->u.arr.n - 1]));
    }
    bool jpeg = last && (!strcmp(last, "DCTDecode") || !strcmp(last, "DCT"));
    bool image_filter = jpeg || (last && (!strcmp(last, "JPXDecode") || !strcmp(last, "CCITTFaxDecode") ||
                                          !strcmp(last, "JBIG2Decode")));

    const uint8_t *data = NULL;
    size_t len = 0;
    bool owned = false;
    int st = pdf_stream_data_ex(doc, xobj, &data, &len, &owned, image_filter);
    if (st != PDF_OK)
        return st;

    // op->m maps a device pixel to a pixel of the image as it is stored, so a
    // decoder that produces fewer pixels needs the mapping rescaled.
    float sx = 1.0f, sy = 1.0f;

    // Decoded image bytes are not kept in the document: a page with many
    // images would otherwise hold all of them until pdf_close().
    if (jpeg) {
        // Keep the decoded image below the largest reliable PSRAM block on
        // N16R8 boards. The decoder will choose a lower JPEG scale when the
        // source photo is larger than the printable page.
        st = pdf_jpeg_decode(data, len, need_w, need_h, 3u << 20, &op->img);
        if (owned)
            pdf_stream_buf_free(doc, data, len);
        else
            pdf_stream_release(doc, xobj);
        if (st != PDF_OK)
            return st;
        if (op->img.width > 0 && op->img.height > 0) {
            sx = (float)op->img.width / (float)width;
            sy = (float)op->img.height / (float)height;
        }
    } else if (image_filter) {
        if (owned)
            pdf_stream_buf_free(doc, data, len);
        else
            pdf_stream_release(doc, xobj);
        return PDF_ERR_UNSUPPORTED;
    } else {
        // very large raw images are decimated to roughly the printed size
        int step = 1;
        while (step < 8 && (width / step > need_w * 2 + 8 || height / step > need_h * 2 + 8))
            step++;

        bool stencil = false;
        st = expand_samples(r, d, data, len, width, height, step, &op->img, &stencil);
        if (owned)
            pdf_stream_buf_free(doc, data, len);
        else
            pdf_stream_release(doc, xobj);
        if (st != PDF_OK)
            return st;
        op->stencil = stencil;
        sx = sy = 1.0f / (float)step;
    }

    if (sx != 1.0f || sy != 1.0f) {
        float s[6] = {sx, 0, 0, sy, 0, 0};
        float m[6];
        pdf_mat_mul(s, op->m, m);
        memcpy(op->m, m, sizeof(m));
    }

    // an /SMask supplies per-pixel coverage
    pdf_obj_t *sm = pdf_resolve(doc, pdf_dict_get(doc, d, "SMask"));
    if (sm && sm->type == PDF_T_STREAM) {
        pdf_image_t mask_img;
        memset(&mask_img, 0, sizeof(mask_img));
        bool dummy = false;
        pdf_obj_t *md = sm->u.stream.dict;
        int mw = (int)pdf_obj_num(doc, pdf_dict_get(doc, md, "Width"), 0);
        int mh = (int)pdf_obj_num(doc, pdf_dict_get(doc, md, "Height"), 0);
        const uint8_t *mdata = NULL;
        size_t mlen = 0;
        if (mw > 0 && mh > 0 && pdf_stream_data_ex(doc, sm, &mdata, &mlen, NULL, false) == PDF_OK &&
            expand_samples(r, md, mdata, mlen, mw, mh, 1, &mask_img, &dummy) == PDF_OK) {
            if (mask_img.width == op->img.width && mask_img.height == op->img.height) {
                op->alpha = mask_img.data;
                mask_img.data = NULL;
            }
        }
        pdf_stream_release(doc, sm);
        free(mask_img.data);
    }
    return PDF_OK;
}
