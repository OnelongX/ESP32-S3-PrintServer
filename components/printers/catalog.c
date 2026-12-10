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

// Same shape as the USB printer matcher's device_id_field: ';' separated
// KEY:value, trimmed, the value must fit without truncation.
static bool field(const char *id, const char *key, const char *long_key, char *out, size_t cap)
{
    out[0] = 0;
    if (!id)
        return true;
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
                size_t n = (size_t)(end - v);
                if (n >= cap)
                    return false;
                memcpy(out, v, n);
                out[n] = 0;
                return true;
            }
        }
        p = *end ? end + 1 : end;
    }
    return true;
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

static bool text_eq(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    return la && la == lb && !strncasecmp(a, b, la);
}

bool printer_catalog_match(const printer_catalog_t *cat, uint16_t vid, uint16_t pid, const char *device_id,
                           const char *product, char *id_out, size_t id_cap)
{
    if (!cat || !cat->blob || !id_out || id_cap == 0)
        return false;
    char mfg[PRINTER_CATALOG_MAX_FIELD + 1], mdl[PRINTER_CATALOG_MAX_FIELD + 1], cmd[PRINTER_CATALOG_MAX_FIELD + 1];
    if (!field(device_id, "MFG", "MANUFACTURER", mfg, sizeof(mfg)) ||
        !field(device_id, "MDL", "MODEL", mdl, sizeof(mdl)) || !field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
        return false;
    const char *model = mdl[0] ? mdl : product ? product : "";

    size_t at = PRINTER_CATALOG_HEADER;
    for (uint32_t i = 0; i < cat->count; i++) {
        uint16_t evid = le16(cat->blob + at);
        uint16_t epid = le16(cat->blob + at + 2);
        uint8_t id_len = cat->blob[at + 4], mfg_len = cat->blob[at + 5], mdl_len = cat->blob[at + 6],
                cmd_len = cat->blob[at + 7];
        const char *id = (const char *)(cat->blob + at + 8);
        const char *emfg = id + id_len;
        const char *emdl = emfg + mfg_len;
        const char *ecmd = emdl + mdl_len;
        at += 8u + id_len + mfg_len + mdl_len + cmd_len;

        char want[PRINTER_CATALOG_MAX_FIELD + 1];
        if (evid || epid) {
            if (evid != vid || epid != pid)
                continue;
        } else if (!mdl_len || !model[0]) {
            continue;
        }
        if (mfg_len) {
            if (mfg_len > PRINTER_CATALOG_MAX_FIELD)
                continue;
            memcpy(want, emfg, mfg_len);
            want[mfg_len] = 0;
            if (!mfg[0] || !text_eq(want, mfg))
                continue;
        }
        if (mdl_len) {
            if (mdl_len > PRINTER_CATALOG_MAX_FIELD)
                continue;
            memcpy(want, emdl, mdl_len);
            want[mdl_len] = 0;
            if (!model[0] || !text_eq(want, model))
                continue;
        }
        if (cmd_len) {
            if (cmd_len > PRINTER_CATALOG_MAX_FIELD)
                continue;
            memcpy(want, ecmd, cmd_len);
            want[cmd_len] = 0;
            if (!cmd[0] || !text_eq(want, cmd))
                continue;
        }
        if ((size_t)id_len >= id_cap)
            return false;
        memcpy(id_out, id, id_len);
        id_out[id_len] = 0;
        return true;
    }
    return false;
}
