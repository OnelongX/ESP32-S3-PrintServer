// OPD1 signed cloud-to-local driver & enhanced matching pack runtime.
// Portable C11: parses immutable OPD1 binary blobs into local printer_driver_t
// descriptors backed by verified built-in codecs, plus enhanced matching rules.
#include "driver_pack.h"
#include "opd_engines.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

extern const printer_driver_t brother_7360_driver;
extern const printer_driver_t brother_dcp7080_ref_driver;
extern const printer_driver_t epson_escp2_driver;
extern const printer_driver_t samsung_qpdl1_driver;
extern const printer_driver_t ricoh_ddst_driver;
extern const printer_driver_t hp_zjstream_driver;
extern const printer_driver_t pantum_pl_driver;

static const printer_paper_t opd_paper_table[5] = {
    {"A4",     "iso_a4_210x297mm",    21000, 29700},
    {"Letter", "na_letter_8.5x11in",  21590, 27940},
    {"A5",     "iso_a5_148x210mm",    14800, 21000},
    {"B5",     "jis_b5_182x257mm",    18200, 25700},
    {"4x6",    "na_index-4x6_4x6in",  10160, 15240},
};

typedef struct {
    const printer_driver_t *base;
    uint16_t target_dpi;
    int16_t default_x_shift_hmm;
    int8_t paper_map[5];
} opd_alias_model_t;

typedef struct {
    printer_driver_t drv;
    printer_paper_t papers[5];
    union {
        opd_alias_model_t alias;
        brother_family_t hbp_delta;
        hbp_jbig1_profile_t hbp_jbig1;
        escp2_profile_t escp2;
        qpdl_model_t qpdl;
        opd_gdi_jbig_t gdi;
        opd_zjstream_t zjstream;
        opd_pantum_pl_t pantum_pl;
    } cfg;
} opd_driver_slot_t;

typedef struct {
    uint16_t vid, pid, flags;
    const char *target_id;
    const char *mfg;
    const char *mdl;
    const char *cmd_all;
    const char *cmd_any;
    const char *cmd_none;
    const uint8_t *identity_sha256;
    const printer_driver_t *target_drv; // NULL when target_id == "none"
} opd_rule_t;

typedef struct {
    opd_pack_info_t info;
    opd_driver_slot_t drivers[OPD_MAX_DRIVERS];
    opd_rule_t rules[OPD_MAX_RULES];
} opd_pack_t;

// Double-buffered pack storage per scope (lazily allocated, PSRAM-preferred on ESP32).
static opd_pack_t *s_slots[2][2];
static atomic_uint s_active_idx[2];
static atomic_bool s_has_active[2];

static opd_pack_t *alloc_pack_slot(void)
{
#ifdef ESP_PLATFORM
    opd_pack_t *p = heap_caps_calloc(1, sizeof(opd_pack_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)
        return p;
#endif
    return calloc(1, sizeof(opd_pack_t));
}

// ---------------------------------------------------------------------------
// Wire readers
// ---------------------------------------------------------------------------

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool valid_id_str(const char *s, size_t len)
{
    if (len < 1 || len > 31)
        return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    return true;
}

static bool read_wire_str(const uint8_t *blob, size_t limit, size_t *pos,
                          size_t min_len, size_t max_len, bool is_id, const char **out)
{
    if (*pos >= limit)
        return false;
    size_t slen = blob[*pos];
    (*pos)++;
    if (slen < min_len || slen > max_len || *pos + slen + 1 > limit)
        return false;
    const char *s = (const char *)(blob + *pos);
    if (blob[*pos + slen] != 0)
        return false;
    for (size_t i = 0; i < slen; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7e || c == '"' || c == '\\')
            return false;
    }
    if (is_id && !valid_id_str(s, slen))
        return false;
    *pos += slen + 1;
    *out = s;
    return true;
}

static const printer_driver_t *find_builtin_driver(const char *id)
{
    for (int i = 0; printer_drivers[i]; i++)
        if (!strcmp(printer_drivers[i]->id, id))
            return printer_drivers[i];
    return NULL;
}

// ---------------------------------------------------------------------------
// OPD_ENG_ALIAS wrapper with optional streaming 2D nearest-neighbor resampler
// ---------------------------------------------------------------------------

typedef struct {
    const printer_driver_t *base;
    void *sub;
    int in_dpi, out_dpi;
    int src_w, src_h, dst_w, dst_h, bpp;
    int next_y, dst_y;
    bool open, failed;
    uint8_t *row_buf;
} alias_job_t;

static void *alias_job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!d || !d->model || !io || !io->write || !printer_driver_has_dpi(d, dpi) ||
        paper < 0 || paper >= d->npapers || paper >= 5)
        return NULL;
    const opd_alias_model_t *m = d->model;
    int base_paper = m->paper_map[paper];
    if (!m->base || !m->base->job_begin || base_paper < 0 || base_paper >= m->base->npapers)
        return NULL;
    int out_dpi = m->target_dpi ? (int)m->target_dpi : dpi;
    if (!printer_driver_has_dpi(m->base, out_dpi))
        return NULL;

    alias_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    printer_io_t io_adj = *io;
    io_adj.x_shift_hmm += (int)m->default_x_shift_hmm;
    j->base = m->base;
    j->in_dpi = dpi;
    j->out_dpi = out_dpi;
    j->sub = m->base->job_begin(m->base, &io_adj, out_dpi, base_paper);
    if (!j->sub) {
        free(j);
        return NULL;
    }
    return j;
}

static int alias_page_begin(void *job, int src_w, int src_h, int bpp)
{
    alias_job_t *j = job;
    if (!j || j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 ||
        (bpp != 1 && bpp != 3))
        return -1;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->dst_y = 0;
    if (j->in_dpi == j->out_dpi) {
        if (j->base->page_begin(j->sub, src_w, src_h, bpp) != 0) {
            j->failed = true;
            return -1;
        }
        j->open = true;
        return 0;
    }
    int64_t dw = ((int64_t)src_w * j->out_dpi + j->in_dpi - 1) / j->in_dpi;
    int64_t dh = ((int64_t)src_h * j->out_dpi + j->in_dpi - 1) / j->in_dpi;
    if (dw < 1 || dw > 20000 || dh < 1 || dh > 30000) {
        j->failed = true;
        return -1;
    }
    j->dst_w = (int)dw;
    j->dst_h = (int)dh;
    j->row_buf = malloc((size_t)j->dst_w * (size_t)bpp);
    if (!j->row_buf || j->base->page_begin(j->sub, j->dst_w, j->dst_h, bpp) != 0) {
        free(j->row_buf);
        j->row_buf = NULL;
        j->failed = true;
        return -1;
    }
    j->open = true;
    return 0;
}

static int alias_page_line(void *job, int y, const uint8_t *px)
{
    alias_job_t *j = job;
    if (!j || !j->open || j->failed)
        return -1;
    if (j->in_dpi == j->out_dpi) {
        int rc = j->base->page_line(j->sub, y, px);
        if (rc)
            j->failed = true;
        return rc;
    }
    if (y != j->next_y || y >= j->src_h) {
        j->failed = true;
        return -1;
    }
    j->next_y++;
    int dy_end = (y == j->src_h - 1) ? j->dst_h : (int)(((int64_t)(y + 1) * j->dst_h) / j->src_h);
    if (dy_end > j->dst_h)
        dy_end = j->dst_h;
    if (j->dst_y >= dy_end)
        return 0;
    const uint8_t *out_px = NULL;
    if (px) {
        if (j->bpp == 1) {
            for (int dx = 0; dx < j->dst_w; dx++) {
                int sx = (int)(((int64_t)dx * j->src_w) / j->dst_w);
                j->row_buf[dx] = px[sx];
            }
        } else {
            for (int dx = 0; dx < j->dst_w; dx++) {
                int sx = (int)(((int64_t)dx * j->src_w) / j->dst_w);
                j->row_buf[dx * 3 + 0] = px[sx * 3 + 0];
                j->row_buf[dx * 3 + 1] = px[sx * 3 + 1];
                j->row_buf[dx * 3 + 2] = px[sx * 3 + 2];
            }
        }
        out_px = j->row_buf;
    }
    while (j->dst_y < dy_end) {
        if (j->base->page_line(j->sub, j->dst_y, out_px) != 0) {
            j->failed = true;
            return -1;
        }
        j->dst_y++;
    }
    return 0;
}

static int alias_page_end(void *job)
{
    alias_job_t *j = job;
    if (!j || !j->open)
        return -1;
    int rc = j->base->page_end(j->sub);
    free(j->row_buf);
    j->row_buf = NULL;
    j->open = false;
    if (rc)
        j->failed = true;
    return rc;
}

static int alias_job_end(void *job)
{
    alias_job_t *j = job;
    if (!j)
        return -1;
    int rc = j->base->job_end(j->sub);
    free(j->row_buf);
    free(j);
    return rc;
}

static void alias_job_stats(void *job, char *buf, size_t n)
{
    alias_job_t *j = job;
    if (j && j->base && j->base->job_stats)
        j->base->job_stats(j->sub, buf, n);
}

static int alias_test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!d || !io || !printer_driver_has_dpi(d, dpi))
        return -1;
    int w = (d->papers[0].width * dpi + 1270) / 2540;
    int h = (d->papers[0].height * dpi + 1270) / 2540;
    int bpp = d->color ? 3 : 1;
    uint8_t *row = malloc((size_t)w * (size_t)bpp);
    if (!row)
        return -1;
    void *j = alias_job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = alias_page_begin(j, w, h, bpp);
    for (int y = 0; y < h && !rc; y++) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 0xff, (size_t)w * (size_t)bpp);
            for (int x = w / 8; x < w - w / 8; x++) {
                if (y < h / 4 + 8 || y >= 3 * h / 4 - 8 || x < w / 8 + 8 || x >= w - w / 8 - 8) {
                    if (bpp == 1)
                        row[x] = 0;
                    else
                        row[x * 3] = row[x * 3 + 1] = row[x * 3 + 2] = 0;
                }
            }
            px = row;
        }
        rc = alias_page_line(j, y, px);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = alias_page_end(j);
    int end = alias_job_end(j);
    free(row);
    return rc || end ? -1 : 0;
}

// ---------------------------------------------------------------------------
// OPD1 Parser
// ---------------------------------------------------------------------------

static bool parse_pack(const uint8_t *blob, size_t len, opd_pack_t *out)
{
    if (!blob || !out || len < OPD_HEADER_SIZE + OPD_SIGNATURE_SIZE || len > OPD_MAX_BLOB_SIZE)
        return false;
    if (memcmp(blob, OPD_MAGIC, 4) != 0)
        return false;
    uint32_t version = rd_le32(blob + 4);
    uint8_t driver_count = blob[8];
    uint8_t rule_count = blob[9];
    uint16_t hdr_flags = rd_le16(blob + 10);
    uint32_t body_len = rd_le32(blob + 12);

    if (version == 0 || hdr_flags != 0 || driver_count > OPD_MAX_DRIVERS || rule_count > OPD_MAX_RULES ||
        (driver_count == 0 && rule_count == 0))
        return false;
    if (body_len < OPD_HEADER_SIZE || (size_t)body_len + OPD_SIGNATURE_SIZE != len)
        return false;

    memset(out, 0, sizeof(*out));
    out->info.version = version;
    out->info.driver_count = driver_count;
    out->info.rule_count = rule_count;
    out->info.body_len = body_len;

    size_t pos = OPD_HEADER_SIZE;

    // 1. Parse parameterized drivers
    for (uint8_t i = 0; i < driver_count; i++) {
        opd_driver_slot_t *slot = &out->drivers[i];
        printer_driver_t *d = &slot->drv;

        if (!read_wire_str(blob, body_len, &pos, 1, 31, true, &d->id) ||
            !read_wire_str(blob, body_len, &pos, 1, 63, false, &d->make_model) ||
            !read_wire_str(blob, body_len, &pos, 1, 31, false, &d->usb_mfg) ||
            !read_wire_str(blob, body_len, &pos, 1, 47, false, &d->usb_mdl))
            return false;

        if (!strcmp(d->id, "none") || find_builtin_driver(d->id) != NULL)
            return false;
        for (uint8_t prev = 0; prev < i; prev++) {
            if (!strcmp(out->drivers[prev].drv.id, d->id))
                return false;
        }

        if (pos + 8 > body_len)
            return false;
        d->usb_vid = rd_le16(blob + pos); pos += 2;
        d->usb_pid = rd_le16(blob + pos); pos += 2;
        uint8_t engine = blob[pos++];
        uint8_t drv_flags = blob[pos++];
        uint8_t paper_mask = blob[pos++];
        uint8_t nres = blob[pos++];

        if ((drv_flags & ~0x3fu) != 0)
            return false;
        if ((drv_flags & OPD_DRV_DUPLEX_NORMAL) && (drv_flags & OPD_DRV_DUPLEX_ROTATED))
            return false;
        if ((paper_mask & ~0x1fu) != 0 || paper_mask == 0)
            return false;
        if (nres < 1 || nres > PRINTER_MAX_RESOLUTIONS)
            return false;
        if (pos + (size_t)nres * 2 + 9 > body_len)
            return false;

        d->color = (drv_flags & OPD_DRV_COLOR) != 0;
        d->duplex = (drv_flags & OPD_DRV_DUPLEX_NORMAL) ? DUPLEX_NORMAL
                  : (drv_flags & OPD_DRV_DUPLEX_ROTATED) ? DUPLEX_ROTATED : DUPLEX_NONE;
        d->landscape_raster = (drv_flags & OPD_DRV_LANDSCAPE) != 0;
        d->usb_ipp = (drv_flags & OPD_DRV_USB_IPP) != 0;
        d->scanner = (drv_flags & OPD_DRV_SCANNER) != 0;

        int np = 0;
        for (int b = 0; b < 5; b++) {
            if (paper_mask & (1u << b))
                slot->papers[np++] = opd_paper_table[b];
        }
        d->papers = slot->papers;
        d->npapers = np;

        d->nresolutions = nres;
        for (uint8_t r = 0; r < nres; r++) {
            uint16_t dpi = rd_le16(blob + pos);
            pos += 2;
            if (dpi < 100 || dpi > 2400 || (r > 0 && (int)dpi <= d->resolutions[r - 1]))
                return false;
            d->resolutions[r] = (int)dpi;
        }

        d->margin_left = (int)rd_le16(blob + pos); pos += 2;
        d->margin_right = (int)rd_le16(blob + pos); pos += 2;
        d->margin_top = (int)rd_le16(blob + pos); pos += 2;
        d->margin_bottom = (int)rd_le16(blob + pos); pos += 2;
        if (d->margin_left > 2500 || d->margin_right > 2500 ||
            d->margin_top > 2500 || d->margin_bottom > 2500)
            return false;

        uint8_t param_len = blob[pos++];
        if (pos + param_len > body_len)
            return false;
        const uint8_t *p = blob + pos;
        size_t p_end = pos + param_len;

        if (d->usb_ipp && engine != OPD_ENG_ALIAS)
            return false;

        switch (engine) {
        case OPD_ENG_ALIAS: {
            size_t ppos = pos;
            const char *base_id = NULL;
            if (!read_wire_str(blob, p_end, &ppos, 1, 31, true, &base_id) || ppos + 4 != p_end)
                return false;
            const printer_driver_t *base = find_builtin_driver(base_id);
            if (!base || !base->job_begin || !base->page_begin || !base->page_line ||
                !base->page_end || !base->job_end)
                return false;
            if (d->usb_ipp != base->usb_ipp)
                return false;
            uint16_t target_dpi = rd_le16(blob + ppos);
            int16_t x_shift = (int16_t)rd_le16(blob + ppos + 2);
            if (x_shift < -1000 || x_shift > 1000)
                return false;
            if (target_dpi == 0) {
                for (int r = 0; r < d->nresolutions; r++)
                    if (!printer_driver_has_dpi(base, d->resolutions[r]))
                        return false;
            } else {
                if (!printer_driver_has_dpi(base, (int)target_dpi))
                    return false;
            }
            slot->cfg.alias.base = base;
            slot->cfg.alias.target_dpi = target_dpi;
            slot->cfg.alias.default_x_shift_hmm = x_shift;
            for (int k = 0; k < np; k++) {
                int found = -1;
                for (int bk = 0; bk < base->npapers; bk++) {
                    if (!strcasecmp(slot->papers[k].name, base->papers[bk].name)) {
                        found = bk;
                        break;
                    }
                }
                if (found < 0)
                    return false;
                slot->cfg.alias.paper_map[k] = (int8_t)found;
            }
            d->model = &slot->cfg.alias;
            d->job_begin = alias_job_begin;
            d->page_begin = alias_page_begin;
            d->page_line = alias_page_line;
            d->page_end = alias_page_end;
            d->job_end = alias_job_end;
            d->job_stats = alias_job_stats;
            d->test_page = alias_test_page;
            d->status = base->status;
            break;
        }
        case OPD_ENG_HBP_DELTA: {
            if (param_len != 12 || paper_mask != (OPD_PAPER_A4 | OPD_PAPER_LETTER))
                return false;
            for (int r = 0; r < d->nresolutions; r++)
                if (d->resolutions[r] != 300 && d->resolutions[r] != 600)
                    return false;
            uint8_t wake = p[0];
            uint8_t pjl_paper = p[1];
            uint16_t left = rd_le16(p + 2);
            uint16_t w_a4 = rd_le16(p + 4), w_lt = rd_le16(p + 6);
            uint16_t h_a4 = rd_le16(p + 8), h_lt = rd_le16(p + 10);
            if (wake > 128 || pjl_paper > 1 || left > 1024 ||
                w_a4 < 8 || w_a4 > 5120 || (w_a4 + 7) / 8 > 640 ||
                w_lt < 8 || w_lt > 5120 || (w_lt + 7) / 8 > 640 ||
                h_a4 < 8 || h_a4 > 16384 || h_lt < 8 || h_lt > 16384)
                return false;
            slot->cfg.hbp_delta = (brother_family_t){
                .wake = wake,
                .pjl_paper = pjl_paper != 0,
                .left = (int)left,
                .width = {(int)w_a4, (int)w_lt},
                .height = {(int)h_a4, (int)h_lt},
            };
            d->model = &slot->cfg.hbp_delta;
            d->job_begin = brother_7360_driver.job_begin;
            d->page_begin = brother_7360_driver.page_begin;
            d->page_line = brother_7360_driver.page_line;
            d->page_end = brother_7360_driver.page_end;
            d->job_end = brother_7360_driver.job_end;
            d->test_page = brother_7360_driver.test_page;
            break;
        }
        case OPD_ENG_HBP_JBIG1: {
            if (param_len != 18 || paper_mask != (OPD_PAPER_A4 | OPD_PAPER_LETTER))
                return false;
            for (int r = 0; r < d->nresolutions; r++)
                if (d->resolutions[r] != 300 && d->resolutions[r] != 600)
                    return false;
            uint16_t wake = rd_le16(p + 0);
            uint8_t enter_hbp = p[2];
            uint8_t pjl_duplex = p[3];
            uint16_t l0 = rd_le16(p + 4);
            uint16_t left_600 = rd_le16(p + 6);
            uint16_t top_600 = rd_le16(p + 8);
            uint16_t w_a4 = rd_le16(p + 10), w_lt = rd_le16(p + 12);
            uint16_t h_a4 = rd_le16(p + 14), h_lt = rd_le16(p + 16);
            if (wake > 256 || enter_hbp > 1 || pjl_duplex > 1 ||
                l0 < 16 || l0 > 512 || left_600 > 1024 || top_600 > 1024)
                return false;
            bool z_a4 = (w_a4 == 0 && h_a4 == 0);
            bool z_lt = (w_lt == 0 && h_lt == 0);
            if (!z_a4 && (w_a4 < 64 || w_a4 > 8192 || h_a4 < 64 || h_a4 > 16384))
                return false;
            if (!z_lt && (w_lt < 64 || w_lt > 8192 || h_lt < 64 || h_lt > 16384))
                return false;
            slot->cfg.hbp_jbig1 = (hbp_jbig1_profile_t){
                .wake = wake,
                .enter_hbp = enter_hbp,
                .pjl_duplex = pjl_duplex,
                .l0 = l0,
                .left_600 = left_600,
                .top_600 = top_600,
                .w_600 = {w_a4, w_lt},
                .h_600 = {h_a4, h_lt},
            };
            d->model = &slot->cfg.hbp_jbig1;
            d->job_begin = brother_dcp7080_ref_driver.job_begin;
            d->page_begin = brother_dcp7080_ref_driver.page_begin;
            d->page_line = brother_dcp7080_ref_driver.page_line;
            d->page_end = brother_dcp7080_ref_driver.page_end;
            d->job_end = brother_dcp7080_ref_driver.job_end;
            d->test_page = brother_dcp7080_ref_driver.test_page;
            break;
        }
        case OPD_ENG_ESCP2: {
            if (param_len != 7)
                return false;
            for (int r = 0; r < d->nresolutions; r++) {
                int dpi = d->resolutions[r];
                if (dpi != 300 && dpi != 360 && dpi != 600 && dpi != 720)
                    return false;
            }
            uint8_t channels = p[0];
            uint8_t microweave = p[1];
            uint8_t dot_size = p[2];
            uint8_t esc_k_mode = p[3];
            uint8_t d4_exit = p[4];
            uint16_t margin_hmm = rd_le16(p + 5);
            if ((channels != 1 && channels != 4 && channels != 6) ||
                microweave > 1 || esc_k_mode > 2 || d4_exit > 1 || margin_hmm > 2500)
                return false;
            slot->cfg.escp2 = (escp2_profile_t){
                .channels = channels,
                .microweave = microweave,
                .dot_size = dot_size,
                .esc_k_mode = esc_k_mode,
                .d4_exit = d4_exit,
                .margin_hmm = margin_hmm,
            };
            d->model = &slot->cfg.escp2;
            d->job_begin = epson_escp2_driver.job_begin;
            d->page_begin = epson_escp2_driver.page_begin;
            d->page_line = epson_escp2_driver.page_line;
            d->page_end = epson_escp2_driver.page_end;
            d->job_end = epson_escp2_driver.job_end;
            d->test_page = epson_escp2_driver.test_page;
            break;
        }
        case OPD_ENG_QPDL: {
            if (param_len != 9 || paper_mask != (OPD_PAPER_A4 | OPD_PAPER_LETTER))
                return false;
            for (int r = 0; r < d->nresolutions; r++)
                if (d->resolutions[r] != 300 && d->resolutions[r] != 600)
                    return false;
            uint8_t ver = p[0], planes = p[1], comp = p[2], left = p[3], top = p[4];
            uint16_t ba4 = rd_le16(p + 5), blt = rd_le16(p + 7);
            if (ver < 1 || ver > 5 || planes > 1 ||
                (comp != 0x11 && comp != 0x0d && comp != 0x15) ||
                ba4 < 32 || ba4 > 1024 || blt < 32 || blt > 1024)
                return false;
            slot->cfg.qpdl = (qpdl_model_t){
                .version = ver,
                .planes = planes,
                .comp = comp,
                .left = left,
                .top = top,
                .bytes = {ba4, blt},
            };
            d->model = &slot->cfg.qpdl;
            d->job_begin = samsung_qpdl1_driver.job_begin;
            d->page_begin = samsung_qpdl1_driver.page_begin;
            d->page_line = samsung_qpdl1_driver.page_line;
            d->page_end = samsung_qpdl1_driver.page_end;
            d->job_end = samsung_qpdl1_driver.job_end;
            d->test_page = samsung_qpdl1_driver.test_page;
            break;
        }
        case OPD_ENG_GDI_JBIG: {
            if (param_len != 3 || paper_mask != (OPD_PAPER_A4 | OPD_PAPER_LETTER) ||
                d->nresolutions != 1 || d->resolutions[0] != 600)
                return false;
            uint8_t framing = p[0], left = p[1], top = p[2];
            if (framing > OPD_GDI_OPL)
                return false;
            slot->cfg.gdi = (opd_gdi_jbig_t){
                .framing = framing,
                .left = left,
                .top = top,
            };
            d->model = &slot->cfg.gdi;
            d->job_begin = ricoh_ddst_driver.job_begin;
            d->page_begin = ricoh_ddst_driver.page_begin;
            d->page_line = ricoh_ddst_driver.page_line;
            d->page_end = ricoh_ddst_driver.page_end;
            d->job_end = ricoh_ddst_driver.job_end;
            d->test_page = ricoh_ddst_driver.test_page;
            break;
        }
        case OPD_ENG_ZJSTREAM: {
            if (param_len != 6 || (paper_mask & ~0x0fu) != 0)
                return false;
            uint8_t pro = p[0];
            uint8_t allow_hd = p[1];
            uint16_t hd_clip = rd_le16(p + 2);
            uint16_t l0 = rd_le16(p + 4);
            if (pro > 1 || allow_hd > 1 || hd_clip > 512 || l0 < 16 || l0 > 512)
                return false;
            for (int r = 0; r < d->nresolutions; r++) {
                int dpi = d->resolutions[r];
                if (dpi != 300 && dpi != 600 && dpi != 1200)
                    return false;
                if (dpi == 1200 && !allow_hd)
                    return false;
            }
            slot->cfg.zjstream = (opd_zjstream_t){
                .pro = pro,
                .allow_hd = allow_hd,
                .hd_clip = hd_clip,
                .l0 = l0,
            };
            d->model = &slot->cfg.zjstream;
            d->job_begin = hp_zjstream_driver.job_begin;
            d->page_begin = hp_zjstream_driver.page_begin;
            d->page_line = hp_zjstream_driver.page_line;
            d->page_end = hp_zjstream_driver.page_end;
            d->job_end = hp_zjstream_driver.job_end;
            d->test_page = hp_zjstream_driver.test_page;
            break;
        }
        case OPD_ENG_PANTUM_PL: {
            if (param_len != 17 || paper_mask != (OPD_PAPER_A4 | OPD_PAPER_LETTER))
                return false;
            for (int r = 0; r < d->nresolutions; r++)
                if (d->resolutions[r] != 300 && d->resolutions[r] != 600)
                    return false;
            uint8_t density = p[0];
            uint16_t left0 = rd_le16(p + 1), left1 = rd_le16(p + 3);
            uint16_t top0 = rd_le16(p + 5), top1 = rd_le16(p + 7);
            uint16_t w0 = rd_le16(p + 9), w1 = rd_le16(p + 11);
            uint16_t h0 = rd_le16(p + 13), h1 = rd_le16(p + 15);
            if (density < 1 || density > 5 ||
                left0 > 1024 || left1 > 1024 || top0 > 1024 || top1 > 1024 ||
                w0 < 64 || w0 > 5120 || (w0 & 7u) != 0 ||
                w1 < 64 || w1 > 5120 || (w1 & 7u) != 0 ||
                h0 < 64 || h0 > 8192 || h1 < 64 || h1 > 8192)
                return false;
            slot->cfg.pantum_pl = (opd_pantum_pl_t){
                .density = density,
                .left = {left0, left1},
                .top = {top0, top1},
                .width = {w0, w1},
                .height = {h0, h1},
            };
            d->model = &slot->cfg.pantum_pl;
            d->job_begin = pantum_pl_driver.job_begin;
            d->page_begin = pantum_pl_driver.page_begin;
            d->page_line = pantum_pl_driver.page_line;
            d->page_end = pantum_pl_driver.page_end;
            d->job_end = pantum_pl_driver.job_end;
            d->test_page = pantum_pl_driver.test_page;
            break;
        }
        default:
            return false;
        }

        pos = p_end;
    }

    // 2. Parse enhanced matching rules
    for (uint8_t i = 0; i < rule_count; i++) {
        opd_rule_t *r = &out->rules[i];
        if (pos + 6 > body_len)
            return false;
        r->vid = rd_le16(blob + pos); pos += 2;
        r->pid = rd_le16(blob + pos); pos += 2;
        r->flags = rd_le16(blob + pos); pos += 2;

        if ((r->flags & ~0x003fu) != 0)
            return false;
        if ((r->flags & OPD_RULE_MDL_SUBSTR) && (r->flags & OPD_RULE_MDL_PREFIX))
            return false;

        if (!read_wire_str(blob, body_len, &pos, 1, 31, true, &r->target_id) ||
            !read_wire_str(blob, body_len, &pos, 0, 47, false, &r->mfg) ||
            !read_wire_str(blob, body_len, &pos, 0, 63, false, &r->mdl) ||
            !read_wire_str(blob, body_len, &pos, 0, 63, false, &r->cmd_all) ||
            !read_wire_str(blob, body_len, &pos, 0, 63, false, &r->cmd_any) ||
            !read_wire_str(blob, body_len, &pos, 0, 63, false, &r->cmd_none))
            return false;

        if (r->flags & OPD_RULE_HAS_IDENTITY) {
            if (pos + 32 > body_len)
                return false;
            r->identity_sha256 = blob + pos;
            pos += 32;
        }

        // Require at least one concrete anchor.
        if (!r->vid && !r->mdl[0] && !(r->flags & OPD_RULE_HAS_IDENTITY))
            return false;

        // Resolve target driver now (either "none", built-in, or defined in this pack).
        if (!strcmp(r->target_id, "none")) {
            r->target_drv = NULL;
        } else {
            const printer_driver_t *target = find_builtin_driver(r->target_id);
            if (!target) {
                for (uint8_t k = 0; k < driver_count; k++) {
                    if (!strcmp(out->drivers[k].drv.id, r->target_id)) {
                        target = &out->drivers[k].drv;
                        break;
                    }
                }
            }
            if (!target)
                return false;
            r->target_drv = target;
        }
    }

    return pos == body_len;
}

// ---------------------------------------------------------------------------
// Matching helpers
// ---------------------------------------------------------------------------

// Extract IEEE-1284 field value; returns false if malformed/duplicate/oversized.
static bool extract_1284(const char *id, const char *k1, const char *k2, char *out, size_t cap)
{
    out[0] = 0;
    if (!id || !*id)
        return true;
    size_t l1 = strlen(k1), l2 = k2 ? strlen(k2) : 0;
    bool seen = false;
    for (const char *p = id; *p; ) {
        while (*p == ' ' || *p == '\t')
            p++;
        const char *end = strchr(p, ';');
        if (!end)
            end = p + strlen(p);
        const char *v = NULL;
        if ((size_t)(end - p) >= l1 && !strncasecmp(p, k1, l1))
            v = p + l1;
        else if (k2 && (size_t)(end - p) >= l2 && !strncasecmp(p, k2, l2))
            v = p + l2;
        if (v) {
            if (seen) {
                out[0] = 0;
                return false;
            }
            seen = true;
            while (v < end && (*v == ' ' || *v == '\t'))
                v++;
            size_t n = (size_t)(end - v);
            while (n > 0 && (v[n - 1] == ' ' || v[n - 1] == '\t'))
                n--;
            if (n >= cap) {
                out[0] = 0;
                return false;
            }
            for (size_t i = 0; i < n; i++) {
                unsigned char c = (unsigned char)v[i];
                if (c < 0x20 || c > 0x7e) {
                    out[0] = 0;
                    return false;
                }
            }
            memcpy(out, v, n);
            out[n] = 0;
        }
        p = *end ? end + 1 : end;
    }
    return true;
}

static bool is_hp_mfg(const char *s)
{
    return !strcasecmp(s, "HP") || !strcasecmp(s, "Hewlett-Packard");
}

static bool match_mfg(const char *rule_mfg, const char *dev_mfg, uint16_t flags)
{
    if (!rule_mfg[0])
        return true;
    if (!dev_mfg[0])
        return false;
    if (!strcasecmp(rule_mfg, dev_mfg))
        return true;
    if ((flags & OPD_RULE_HP_MFG_ALIAS) && is_hp_mfg(rule_mfg) && is_hp_mfg(dev_mfg))
        return true;
    return false;
}

static const char *strip_leading_mfg(const char *mdl, const char *mfg, uint16_t flags)
{
    if (mfg && mfg[0]) {
        size_t ml = strlen(mfg);
        if (!strncasecmp(mdl, mfg, ml) && mdl[ml] == ' ')
            return mdl + ml + 1;
    }
    if (flags & OPD_RULE_HP_MFG_ALIAS) {
        if (!strncasecmp(mdl, "HP ", 3))
            return mdl + 3;
        if (!strncasecmp(mdl, "Hewlett-Packard ", 16))
            return mdl + 16;
    }
    return mdl;
}

static size_t trim_series_len(const char *s)
{
    size_t n = strlen(s);
    if (n > 7 && !strcasecmp(s + n - 7, " series"))
        n -= 7;
    while (n > 0 && s[n - 1] == ' ')
        n--;
    return n;
}

static bool match_mdl_substr_boundary(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    if (!nlen)
        return true;
    bool end_digit = isdigit((unsigned char)needle[nlen - 1]) != 0;
    for (const char *p = hay; *p; p++) {
        if (!strncasecmp(p, needle, nlen) && (!end_digit || !isdigit((unsigned char)p[nlen])))
            return true;
    }
    return false;
}

static bool match_mdl(const char *rule_mdl, const char *dev_mdl, const char *dev_mfg, uint16_t flags)
{
    if (!rule_mdl[0])
        return true;
    if (!dev_mdl[0])
        return false;
    const char *stripped = strip_leading_mfg(dev_mdl, dev_mfg, flags);
    if (flags & OPD_RULE_MDL_SUBSTR) {
        return match_mdl_substr_boundary(dev_mdl, rule_mdl) ||
               (stripped != dev_mdl && match_mdl_substr_boundary(stripped, rule_mdl));
    }
    if (flags & OPD_RULE_MDL_PREFIX) {
        size_t rl = strlen(rule_mdl);
        return !strncasecmp(dev_mdl, rule_mdl, rl) ||
               (stripped != dev_mdl && !strncasecmp(stripped, rule_mdl, rl));
    }
    size_t rl = trim_series_len(rule_mdl);
    size_t dl = trim_series_len(dev_mdl);
    if (rl == dl && !strncasecmp(rule_mdl, dev_mdl, rl))
        return true;
    if (stripped != dev_mdl) {
        size_t sl = trim_series_len(stripped);
        if (rl == sl && !strncasecmp(rule_mdl, stripped, rl))
            return true;
    }
    return false;
}

static bool cmd_has_token(const char *dev_cmd, const char *tok, size_t tok_len)
{
    if (!dev_cmd || !*dev_cmd || !tok_len)
        return false;
    for (const char *p = dev_cmd; *p; ) {
        while (*p == ',' || *p == ' ' || *p == '\t')
            p++;
        const char *start = p;
        while (*p && *p != ',')
            p++;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
            end--;
        if ((size_t)(end - start) == tok_len && !strncasecmp(start, tok, tok_len))
            return true;
    }
    return false;
}

static bool match_cmd_predicates(const char *dev_cmd, const char *cmd_all,
                                 const char *cmd_any, const char *cmd_none)
{
    // cmd_all: every comma-separated token must exist in dev_cmd
    if (cmd_all[0]) {
        for (const char *p = cmd_all; *p; ) {
            while (*p == ',' || *p == ' ')
                p++;
            const char *s = p;
            while (*p && *p != ',')
                p++;
            const char *e = p;
            while (e > s && e[-1] == ' ')
                e--;
            if (e > s && !cmd_has_token(dev_cmd, s, (size_t)(e - s)))
                return false;
        }
    }
    // cmd_any: at least one token must exist in dev_cmd
    if (cmd_any[0]) {
        bool any = false;
        for (const char *p = cmd_any; *p && !any; ) {
            while (*p == ',' || *p == ' ')
                p++;
            const char *s = p;
            while (*p && *p != ',')
                p++;
            const char *e = p;
            while (e > s && e[-1] == ' ')
                e--;
            if (e > s && cmd_has_token(dev_cmd, s, (size_t)(e - s)))
                any = true;
        }
        if (!any)
            return false;
    }
    // cmd_none: no listed token may exist in dev_cmd
    if (cmd_none[0]) {
        for (const char *p = cmd_none; *p; ) {
            while (*p == ',' || *p == ' ')
                p++;
            const char *s = p;
            while (*p && *p != ',')
                p++;
            const char *e = p;
            while (e > s && e[-1] == ' ')
                e--;
            if (e > s && cmd_has_token(dev_cmd, s, (size_t)(e - s)))
                return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool opd_pack_validate(const uint8_t *blob, size_t len, opd_pack_info_t *info_out)
{
    opd_pack_t *tmp = alloc_pack_slot();
    if (!tmp)
        return false;
    bool ok = parse_pack(blob, len, tmp);
    if (ok && info_out)
        *info_out = tmp->info;
    free(tmp);
    return ok;
}

bool opd_set_active_pack(opd_scope_t scope, const uint8_t *blob, size_t len)
{
    if (scope != OPD_SCOPE_FLEET && scope != OPD_SCOPE_DEVICE)
        return false;
    size_t max_len = (scope == OPD_SCOPE_DEVICE) ? OPD_MAX_DEV_BLOB_SIZE : OPD_MAX_BLOB_SIZE;
    if (!blob || len > max_len)
        return false;
    unsigned cur = atomic_load(&s_active_idx[scope]);
    unsigned next = 1u - cur;
    if (!s_slots[scope][next]) {
        s_slots[scope][next] = alloc_pack_slot();
        if (!s_slots[scope][next])
            return false;
    }
    if (!parse_pack(blob, len, s_slots[scope][next]))
        return false;
    atomic_store(&s_active_idx[scope], next);
    atomic_store(&s_has_active[scope], true);
    return true;
}

void opd_clear_active_pack(opd_scope_t scope)
{
    if (scope != OPD_SCOPE_FLEET && scope != OPD_SCOPE_DEVICE)
        return;
    // Leave slot memory intact so any concurrent status reader finishes safely.
    atomic_store(&s_has_active[scope], false);
}

static const opd_pack_t *active_pack(opd_scope_t scope)
{
    if ((scope != OPD_SCOPE_FLEET && scope != OPD_SCOPE_DEVICE) || !atomic_load(&s_has_active[scope]))
        return NULL;
    return s_slots[scope][atomic_load(&s_active_idx[scope])];
}

bool opd_get_active_info(opd_scope_t scope, opd_pack_info_t *info_out)
{
    const opd_pack_t *p = active_pack(scope);
    if (!p)
        return false;
    if (info_out)
        *info_out = p->info;
    return true;
}

uint32_t opd_active_version(opd_scope_t scope)
{
    const opd_pack_t *p = active_pack(scope);
    return p ? p->info.version : 0;
}

const printer_driver_t *opd_find_driver(const char *id)
{
    if (!id || !*id)
        return NULL;
    const opd_scope_t order[2] = {OPD_SCOPE_DEVICE, OPD_SCOPE_FLEET};
    for (int s = 0; s < 2; s++) {
        const opd_pack_t *p = active_pack(order[s]);
        if (!p)
            continue;
        for (uint8_t i = 0; i < p->info.driver_count; i++) {
            if (!strcmp(p->drivers[i].drv.id, id))
                return &p->drivers[i].drv;
        }
    }
    return NULL;
}

size_t opd_list_active_drivers(const printer_driver_t **out, size_t cap)
{
    const printer_driver_t *seen[OPD_MAX_DRIVERS * 2];
    size_t count = 0;
    const opd_scope_t order[2] = {OPD_SCOPE_DEVICE, OPD_SCOPE_FLEET};
    for (int s = 0; s < 2; s++) {
        const opd_pack_t *p = active_pack(order[s]);
        if (!p)
            continue;
        for (uint8_t i = 0; i < p->info.driver_count; i++) {
            const printer_driver_t *d = &p->drivers[i].drv;
            bool dup = false;
            for (size_t k = 0; k < count; k++) {
                if (!strcmp(seen[k]->id, d->id)) {
                    dup = true;
                    break;
                }
            }
            if (dup)
                continue;
            seen[count] = d;
            if (out && count < cap)
                out[count] = d;
            count++;
        }
    }
    return count;
}

bool opd_is_pack_driver(const printer_driver_t *d)
{
    if (!d)
        return false;
    for (int s = 0; s < 2; s++) {
        for (int slot = 0; slot < 2; slot++) {
            const opd_pack_t *p = s_slots[s][slot];
            if (!p)
                continue;
            for (uint8_t i = 0; i < p->info.driver_count; i++) {
                if (&p->drivers[i].drv == d)
                    return true;
            }
        }
    }
    return false;
}

bool opd_match_scope(opd_scope_t scope, uint16_t vid, uint16_t pid,
                     const char *device_id, const char *usb_product,
                     const uint8_t identity_sha256[32],
                     const printer_driver_t *builtin_base,
                     const printer_driver_t **out_driver)
{
    const opd_pack_t *p = active_pack(scope);
    if (!p || !out_driver)
        return false;

    char mfg[96] = "", mdl[96] = "", cmd[128] = "";
    bool id_ok = extract_1284(device_id, "MFG:", "MANUFACTURER:", mfg, sizeof(mfg)) &&
                 extract_1284(device_id, "MDL:", "MODEL:", mdl, sizeof(mdl)) &&
                 extract_1284(device_id, "CMD:", "COMMAND SET:", cmd, sizeof(cmd));

    // Only fall back to usb_product when device_id had no MDL and was not malformed.
    if (id_ok && !mdl[0] && vid != 0 && usb_product && usb_product[0]) {
        snprintf(mdl, sizeof(mdl), "%s", usb_product);
    }

    for (uint8_t i = 0; i < p->info.rule_count; i++) {
        const opd_rule_t *r = &p->rules[i];
        if (builtin_base && !(r->flags & OPD_RULE_OVERRIDE_BUILTIN))
            continue;
        if (r->vid && r->vid != vid)
            continue;
        if (r->pid && r->pid != pid)
            continue;
        if (r->flags & OPD_RULE_HAS_IDENTITY) {
            if (!identity_sha256 || !r->identity_sha256 ||
                memcmp(identity_sha256, r->identity_sha256, 32) != 0)
                continue;
        }
        if (!id_ok && !(r->vid && r->pid && (r->flags & OPD_RULE_ALLOW_EMPTY_CMD)))
            continue;
        if (!match_mfg(r->mfg, mfg, r->flags))
            continue;
        if (!match_mdl(r->mdl, mdl, mfg, r->flags))
            continue;
        if (!match_cmd_predicates(cmd, r->cmd_all, r->cmd_any, r->cmd_none))
            continue;
        if (!cmd[0] && !(r->flags & (OPD_RULE_ALLOW_EMPTY_CMD | OPD_RULE_HAS_IDENTITY))) {
            // Without ALLOW_EMPTY_CMD or HAS_IDENTITY, require either exact VID:PID or non-empty MDL.
            if (!(r->vid && r->pid) && !r->mdl[0])
                continue;
        }
        *out_driver = r->target_drv; // NULL if target_id == "none"
        return true;
    }
    return false;
}
