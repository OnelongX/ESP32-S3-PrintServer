// Host tests for the cloud printer catalog parser and matcher.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "catalog.h"

static int checks;
static int failures;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        checks++;                                                                      \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            failures++;                                                                \
        }                                                                              \
    } while (0)

typedef struct {
    uint16_t vid, pid;
    const char *id, *mfg, *mdl, *cmd;
} entry_t;

static uint8_t blob[8192];

static size_t put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    return 2;
}

static size_t put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
    return 4;
}

static size_t build(const entry_t *es, size_t n, uint32_t version)
{
    size_t at = 0;
    memcpy(blob, "OPC1", 4);
    at = 4;
    at += put32(blob + at, version);
    at += put32(blob + at, (uint32_t)n);
    at += put32(blob + at, 0);  // body written after the entries
    for (size_t i = 0; i < n; i++) {
        const char *id = es[i].id, *mfg = es[i].mfg ? es[i].mfg : "", *mdl = es[i].mdl ? es[i].mdl : "",
                   *cmd = es[i].cmd ? es[i].cmd : "";
        size_t il = strlen(id), ml = strlen(mfg), dl = strlen(mdl), cl = strlen(cmd);
        at += put16(blob + at, es[i].vid);
        at += put16(blob + at, es[i].pid);
        blob[at++] = (uint8_t)il;
        blob[at++] = (uint8_t)ml;
        blob[at++] = (uint8_t)dl;
        blob[at++] = (uint8_t)cl;
        memcpy(blob + at, id, il);
        at += il;
        memcpy(blob + at, mfg, ml);
        at += ml;
        memcpy(blob + at, mdl, dl);
        at += dl;
        memcpy(blob + at, cmd, cl);
        at += cl;
    }
    put32(blob + 12, (uint32_t)at);  // body length: header + entries
    memset(blob + at, 0x5a, PRINTER_CATALOG_SIGNATURE);
    return at + PRINTER_CATALOG_SIGNATURE;
}

static const char *match(size_t len, uint16_t vid, uint16_t pid, const char *id, const char *product)
{
    static char out[PRINTER_CATALOG_MAX_ID + 1];
    printer_catalog_t cat;
    if (!printer_catalog_parse(blob, len, &cat))
        return NULL;
    return printer_catalog_match(&cat, vid, pid, id, product, out, sizeof(out)) ? out : NULL;
}

static void parse_cases(void)
{
    entry_t one = {0x04a9, 0x176d, "canon-mg2500", NULL, "MG2500 series", NULL};
    size_t len = build(&one, 1, 1);
    printer_catalog_t cat;

    CHECK(printer_catalog_parse(blob, len, &cat));
    CHECK(cat.version == 1 && cat.count == 1 && cat.length == len);
    CHECK(cat.body == len - PRINTER_CATALOG_SIGNATURE);

    CHECK(!printer_catalog_parse(blob, len - 1, &cat));
    CHECK(!printer_catalog_parse(blob, len + 1, &cat));
    CHECK(!printer_catalog_parse(blob, 8, &cat));

    uint8_t saved[8];
    memcpy(saved, blob, sizeof saved);
    memcpy(blob, "OPC2", 4);
    CHECK(!printer_catalog_parse(blob, len, &cat));
    memcpy(blob, saved, sizeof saved);

    put32(blob + 4, 0);
    CHECK(!printer_catalog_parse(blob, len, &cat));
    put32(blob + 4, 1);

    put32(blob + 8, 0);
    CHECK(!printer_catalog_parse(blob, len, &cat));
    put32(blob + 8, PRINTER_CATALOG_MAX_ENTRIES + 1);
    CHECK(!printer_catalog_parse(blob, len, &cat));

    size_t lens[] = {0, 1, PRINTER_CATALOG_MAX_ID + 1};
    for (size_t i = 0; i < 3; i++) {
        len = build(&one, 1, 1);
        blob[20] = (uint8_t)lens[i];  // id_len of the first entry
        CHECK(!printer_catalog_parse(blob, len, &cat));
    }

    // A model-only entry without a model name cannot match anything.
    entry_t empty = {0, 0, "generic-ps", NULL, NULL, NULL};
    len = build(&empty, 1, 1);
    CHECK(!printer_catalog_parse(blob, len, &cat));
}

static void match_cases(void)
{
    entry_t es[] = {
        {0x04a9, 0x176d, "canon-mg2500", NULL, "MG2500 series", NULL},
        {0x04e8, 0x3297, "samsung-ml191x-252x", "Samsung", NULL, "SPL"},
        {0, 0, "generic-ps", "Acme", "Laser 9", NULL},
        // Real Dell B1163 identity observed through the cloud device report.
        {0x413c, 0x523e, "dell-b1163", "Dell", "B1163 Mono MFP", NULL},
    };
    size_t len = build(es, sizeof es / sizeof es[0], 7);
    CHECK(match(len, 0x04a9, 0x176d, "MFG:Canon;MDL:MG2500 series;CMD:BJL;", NULL) != NULL);
    CHECK(!strcmp(match(len, 0x04a9, 0x176d, "MFG:Canon;MDL:MG2500 series;CMD:BJL;", NULL), "canon-mg2500"));

    // Case-insensitive and trimmed.
    CHECK(!strcmp(match(len, 0x04a9, 0x176d, "mfg: canon ; mdl: mg2500 SERIES ; cmd: BJL;", NULL), "canon-mg2500"));
    // Wrong PID: no match.
    CHECK(match(len, 0x04a9, 0x176e, "MFG:Canon;MDL:MG2500 series;", NULL) == NULL);
    // vid:pid entry also enforces its CMD when present.
    CHECK(!strcmp(match(len, 0x04e8, 0x3297, "MFG:Samsung;MDL:ML-1915;CMD:SPL;", NULL), "samsung-ml191x-252x"));
    CHECK(match(len, 0x04e8, 0x3297, "MFG:Samsung;MDL:ML-1915;CMD:PCL;", NULL) == NULL);
    // Model-only entry needs the manufacturer and model to match.
    CHECK(!strcmp(match(len, 0x1234, 0x5678, "MFG:Acme;MDL:Laser 9;", NULL), "generic-ps"));
    CHECK(match(len, 0x1234, 0x5678, "MFG:Other;MDL:Laser 9;", NULL) == NULL);
    // Dell B1163: USB pair plus the observed IEEE-1284 model.
    const char *b1163 = match(len, 0x413c, 0x523e, "MFG:Dell;MDL:B1163 Mono MFP;CMD:SPL,FWV,EXT;", NULL);
    CHECK(b1163 && !strcmp(b1163, "dell-b1163"));
    CHECK(match(len, 0x413c, 0x523e, "MFG:HP;MDL:Other;", NULL) == NULL);
    CHECK(match(len, 0x1234, 0x5678, "MFG:Acme;MDL:Laser 8;", NULL) == NULL);
    // A product string stands in when the IEEE-1284 MDL is absent.
    CHECK(!strcmp(match(len, 0x1234, 0x5678, "MFG:Acme;", "Laser 9"), "generic-ps"));
    // First entry wins when two entries could match.
    entry_t dup[] = {
        {0x1111, 0x2222, "first", NULL, NULL, NULL},
        {0x1111, 0x2222, "second", NULL, NULL, NULL},
    };
    size_t dlen = build(dup, 2, 1);
    CHECK(!strcmp(match(dlen, 0x1111, 0x2222, "MFG:X;", NULL), "first"));
}

static void long_device_id_cases(void)
{
    const char *exact40 = "1234567890123456789012345678901234567890";
    const char *over41 = "1234567890123456789012345678901234567890X";
    entry_t es[] = {
        {0x03f0, 0x8b2a, "generic-pclxl", "HP", "LaserJet Enterprise M507", NULL},
        {0x04f9, 0x007a, "generic-brlaser", "Brother", NULL, "PJL,HBP"},
        {0x04b8, 0x1142, "epson-escpr", NULL, NULL, NULL},
        {0x1234, 0x4040, "exact-40-check", exact40, exact40, exact40},
        {0, 0, "generic-ps", "Acme", "Laser 9", NULL},
    };
    size_t len = build(es, sizeof es / sizeof es[0], 9);

    // Raw CMD > 40 bytes (55 bytes) must not reject rules whose cmd is wildcard (empty).
    const char *hp = match(
        len, 0x03f0, 0x8b2a,
        "MFG:HP;MDL:LaserJet Enterprise M507;CMD:PJL,MLC,BIDI-ECP,PCL,PCLXL,POSTSCRIPT,PDF,PWGRASTER,URF;", NULL);
    CHECK(hp && !strcmp(hp, "generic-pclxl"));

    // Long COMMAND SET key > 40 bytes with leading/trailing spaces also matches wildcard cmd.
    const char *hp_long_key = match(
        len, 0x03f0, 0x8b2a,
        "MANUFACTURER: HP ; MODEL: LaserJet Enterprise M507 ; "
        "COMMAND SET:  PJL,MLC,BIDI-ECP,PCL,PCLXL,POSTSCRIPT,PDF,PWGRASTER,URF  ;",
        NULL);
    CHECK(hp_long_key && !strcmp(hp_long_key, "generic-pclxl"));

    // Model-only (0:0) rule with wildcard cmd still matches when raw CMD > 40 bytes.
    const char *ps = match(
        len, 0x9999, 0x8888,
        "MFG:Acme;MDL:Laser 9;CMD:PJL,POSTSCRIPT,POSTSCRIPT2,POSTSCRIPT3,PDF,TIFF,JPEG,URF,PWGRASTER;", NULL);
    CHECK(ps && !strcmp(ps, "generic-ps"));

    // Raw MDL > 40 bytes matches when rule mdl is wildcard, while still enforcing mfg and cmd.
    const char *br = match(
        len, 0x04f9, 0x007a,
        "MFG:Brother;MDL:HL-L2365DW Monochrome Wireless Laser Printer Series;CMD:PJL,HBP;", NULL);
    CHECK(br && !strcmp(br, "generic-brlaser"));
    CHECK(match(len, 0x04f9, 0x007a,
                "MFG:Brother;MDL:HL-L2365DW Monochrome Wireless Laser Printer Series;CMD:PJL,PCL;", NULL) == NULL);

    // Raw MFG, MDL, and CMD all > 40 bytes match a pure VID:PID wildcard rule (plus NULL device_id).
    const char *ep = match(
        len, 0x04b8, 0x1142,
        "MFG:SEIKO EPSON CORPORATION IMAGING PRODUCTS DIVISION;"
        "MDL:EPSON EcoTank L3158 All-in-One Ink Tank Printer Series;"
        "CMD:ESCPL2,BDC,D4,D4PX,ESCPR1,ESCPR7,END4,GENEP,URF,PWGRASTER;",
        NULL);
    CHECK(ep && !strcmp(ep, "epson-escpr"));
    CHECK(!strcmp(match(len, 0x04b8, 0x1142, NULL, NULL), "epson-escpr"));
    CHECK(match(len, 0x03f0, 0x8b2a, NULL, NULL) == NULL);

    // Exact 40-byte non-empty MFG/MDL/CMD matches, but 41-byte values sharing the same 40-byte
    // prefix must NEVER truncate into a false match.
    char ok_id[256], bad_mfg[256], bad_mdl[256], bad_cmd[256];
    snprintf(ok_id, sizeof ok_id, "MFG: %s ;MDL: %s ;CMD: %s ;", exact40, exact40, exact40);
    snprintf(bad_mfg, sizeof bad_mfg, "MFG:%s;MDL:%s;CMD:%s;", over41, exact40, exact40);
    snprintf(bad_mdl, sizeof bad_mdl, "MFG:%s;MDL:%s;CMD:%s;", exact40, over41, exact40);
    snprintf(bad_cmd, sizeof bad_cmd, "MFG:%s;MDL:%s;CMD:%s;", exact40, exact40, over41);
    CHECK(!strcmp(match(len, 0x1234, 0x4040, ok_id, NULL), "exact-40-check"));
    CHECK(match(len, 0x1234, 0x4040, bad_mfg, NULL) == NULL);
    CHECK(match(len, 0x1234, 0x4040, bad_mdl, NULL) == NULL);
    CHECK(match(len, 0x1234, 0x4040, bad_cmd, NULL) == NULL);
    // Product descriptor fallback also rejects 41-byte prefix collisions against 40-byte mdl.
    snprintf(ok_id, sizeof ok_id, "MFG:%s;CMD:%s;", exact40, exact40);
    CHECK(!strcmp(match(len, 0x1234, 0x4040, ok_id, exact40), "exact-40-check"));
    CHECK(match(len, 0x1234, 0x4040, ok_id, over41) == NULL);

    // Output buffer id_cap boundary: exact strlen(id) fails, strlen(id) + 1 succeeds.
    printer_catalog_t cat;
    CHECK(printer_catalog_parse(blob, len, &cat));
    char tight[12];
    CHECK(!printer_catalog_match(&cat, 0x04b8, 0x1142, NULL, NULL, tight, strlen("epson-escpr")));
    CHECK(printer_catalog_match(&cat, 0x04b8, 0x1142, NULL, NULL, tight, strlen("epson-escpr") + 1));
    CHECK(!strcmp(tight, "epson-escpr"));
}

static void malformed_entry(void)
{
    entry_t one = {0x04a9, 0x176d, "canon-mg2500", NULL, NULL, NULL};
    size_t len = build(&one, 1, 1);
    printer_catalog_t cat;
    // Claim one more byte of body than the entry provides.
    put32(blob + 12, (uint32_t)(len - PRINTER_CATALOG_SIGNATURE + 1));
    CHECK(!printer_catalog_parse(blob, len, &cat));
    // Claim a shorter body: the last entry then runs past it.
    put32(blob + 12, (uint32_t)(len - PRINTER_CATALOG_SIGNATURE - 1));
    CHECK(!printer_catalog_parse(blob, len, &cat));
}

int main(void)
{
    parse_cases();
    match_cases();
    long_device_id_cases();
    malformed_entry();
    if (failures) {
        fprintf(stderr, "catalog_host: %d failure(s) out of %d checks\n", failures, checks);
        return 1;
    }
    printf("catalog_host: all checks passed (%d checks)\n", checks);
    return 0;
}
