#include "catalog.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}

typedef struct {
    const char *p;
    size_t len;
} span_t;

// Same ';' separated KEY:value shape as the USB printer matcher's
// device_id_field, returning a trimmed zero-copy slice into id so >40-byte raw
// IEEE-1284 fields (commonly CMD) neither abort catalog matching on wildcard
// rules nor truncate into false 40-byte prefix matches.
static span_t field_span(const char *id, const char *key, const char *long_key)
{
    span_t empty = {NULL, 0};
    if (!id)
        return empty;
    size_t klen_want = strlen(key), llen_want = strlen(long_key);
    for (const char *p = id; *p;) {
        const char *end = strchr(p, ';');
        if (!end)
            end = p + strlen(p);
        const char *colon = memchr(p, ':', (size_t)(end - p));
        if (colon) {
            const char *k = p;
            while (k < colon && isspace((unsigned char)*k))
                k++;
            const char *ke = colon;
            while (ke > k && isspace((unsigned char)ke[-1]))
                ke--;
            size_t klen = (size_t)(ke - k);
            if ((klen == klen_want && !strncasecmp(k, key, klen)) ||
                (klen == llen_want && !strncasecmp(k, long_key, klen))) {
                const char *v = colon + 1;
                while (v < end && isspace((unsigned char)*v))
                    v++;
                while (end > v && isspace((unsigned char)end[-1]))
                    end--;
                return (span_t){v, (size_t)(end - v)};
            }
        }
        p = *end ? end + 1 : end;
    }
    return empty;
}

static bool span_ok(size_t len, size_t max)
{
    return len <= max;
}

bool printer_catalog_parse(const uint8_t *blob, size_t len, printer_catalog_t *out)
{
    if (!blob || !out || len < PRINTER_CATALOG_HEADER + PRINTER_CATALOG_SIGNATURE)
        return false;
    if (memcmp(blob, "OPC1", 4) != 0)
        return false;
    uint32_t version = le32(blob + 4);
    uint32_t count = le32(blob + 8);
    uint32_t body = le32(blob + 12);
    if (version == 0 || count == 0 || count > PRINTER_CATALOG_MAX_ENTRIES)
        return false;
    if (body < PRINTER_CATALOG_HEADER || len != (size_t)body + PRINTER_CATALOG_SIGNATURE)
        return false;
    size_t at = PRINTER_CATALOG_HEADER;
    for (uint32_t i = 0; i < count; i++) {
        if (at + 8 > body)
            return false;
        uint8_t id_len = blob[at + 4], mfg_len = blob[at + 5], mdl_len = blob[at + 6], cmd_len = blob[at + 7];
        if (id_len == 0 || !span_ok(id_len, PRINTER_CATALOG_MAX_ID) ||
            !span_ok(mfg_len, PRINTER_CATALOG_MAX_FIELD) || !span_ok(mdl_len, PRINTER_CATALOG_MAX_FIELD) ||
            !span_ok(cmd_len, PRINTER_CATALOG_MAX_FIELD))
            return false;
        size_t entry = 8u + id_len + mfg_len + mdl_len + cmd_len;
        if (at + entry > body)
            return false;
        // A model-only entry (vid:pid 0:0) is useless without a model name.
        if (!le16(blob + at) && !le16(blob + at + 2) && cmd_len == 0 && mdl_len == 0)
            return false;
        at += entry;
    }
    if (at != body)
        return false;
    out->blob = blob;
    out->length = (uint32_t)len;
    out->version = version;
    out->count = count;
    out->body = body;
    return true;
}

static bool span_eq(const char *a, size_t la, const char *b, size_t lb)
{
    return a && b && la && la == lb && !strncasecmp(a, b, la);
}

bool printer_catalog_match(const printer_catalog_t *cat, uint16_t vid, uint16_t pid, const char *device_id,
                           const char *product, char *id_out, size_t id_cap)
{
    if (!cat || !cat->blob || !id_out || id_cap == 0)
        return false;
    span_t mfg = field_span(device_id, "MFG", "MANUFACTURER");
    span_t mdl = field_span(device_id, "MDL", "MODEL");
    span_t cmd = field_span(device_id, "CMD", "COMMAND SET");
    span_t model = mdl.len ? mdl : (span_t){product, product ? strlen(product) : 0};

    size_t at = PRINTER_CATALOG_HEADER;
    for (uint32_t i = 0; i < cat->count; i++) {
        if (at + 8u > cat->body)
            return false;
        uint16_t evid = le16(cat->blob + at);
        uint16_t epid = le16(cat->blob + at + 2);
        uint8_t id_len = cat->blob[at + 4], mfg_len = cat->blob[at + 5], mdl_len = cat->blob[at + 6],
                cmd_len = cat->blob[at + 7];
        size_t step = 8u + id_len + mfg_len + mdl_len + cmd_len;
        if (at + step > cat->body)
            return false;
        const char *id = (const char *)(cat->blob + at + 8);
        const char *emfg = id + id_len;
        const char *emdl = emfg + mfg_len;
        const char *ecmd = emdl + mdl_len;
        at += step;

        if (evid || epid) {
            if (evid != vid || epid != pid)
                continue;
        } else if (!mdl_len || !model.len) {
            continue;
        }
        if (mfg_len) {
            if (mfg_len > PRINTER_CATALOG_MAX_FIELD || !span_eq(emfg, mfg_len, mfg.p, mfg.len))
                continue;
        }
        if (mdl_len) {
            if (mdl_len > PRINTER_CATALOG_MAX_FIELD || !span_eq(emdl, mdl_len, model.p, model.len))
                continue;
        }
        if (cmd_len) {
            if (cmd_len > PRINTER_CATALOG_MAX_FIELD || !span_eq(ecmd, cmd_len, cmd.p, cmd.len))
                continue;
        }
        if (id_len == 0 || (size_t)id_len >= id_cap)
            return false;
        memcpy(id_out, id, id_len);
        id_out[id_len] = 0;
        return true;
    }
    return false;
}
