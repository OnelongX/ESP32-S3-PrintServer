// The printer drivers built into the firmware. A new driver: add its
// declaration and its entry here, its source to CMakeLists.txt (and to
// host/Makefile for the host build). The firmware picks the one that matches
// the attached printer, else CONFIG_PRINTER_DRIVER.
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "brother_models.h"
#include "printer_driver.h"

extern const printer_driver_t canon_g3010_driver, canon_mg2500_driver, canon_mg2400_driver, canon_p200_driver, canon_mg2900_driver,
    canon_mg3000_driver, canon_e470_driver, canon_e460_driver, canon_ip2800_driver, canon_e3100_driver,
    canon_ts3100_driver, canon_mp230_driver, canon_ip2700_driver, canon_mp250_driver, canon_mp270_driver,
    canon_mp280_driver, canon_mp490_driver, canon_mp493_driver, canon_mp495_driver, canon_mx340_driver,
    canon_mx350_driver, canon_mx360_driver, canon_mx410_driver, canon_mx420_driver, canon_g1010_driver;

extern const printer_driver_t brother_7360_driver, brother_7380_driver, brother_7080_driver, brother_hl7x0_driver,
    brother_brlaser_driver, generic_brlaser_driver, brother_7470d_driver,
    canon_capt_driver, canon_capt_lbp3000_driver, canon_capt_v3_driver, canon_capt_lbp6000_driver,
    generic_pcl2_driver, generic_pcl3_driver, generic_pcl5e_driver, generic_pcl6_driver, generic_pcl_color_driver,
    generic_pclxl_driver,
    generic_pclxl_color_driver, generic_ps_driver, generic_pclm_driver,
    hp_m153_m154_driver, hp_m125_m126_driver, generic_ipp_pwg_driver, epson_escpr_driver, epson_lq630k_driver, generic_spl2_driver,
    hp_laser_mfp_1136_driver, hp_deskjet1110_driver, hp_zjstream_driver, hp_zjstream_pro_driver,
    samsung_ml1915_driver, samsung_ml191x_252x_driver, dell_b1163_driver, xerox_phaser_3140_driver,
    hp_xqx_driver, thermal_escpos_80_driver, thermal_escpos_58_driver, thermal_tspl_driver, thermal_zpl_driver;

const printer_driver_t *const printer_drivers[] = {
    &canon_mg2500_driver, &canon_g1010_driver, &canon_g3010_driver, &canon_mg2400_driver, &canon_p200_driver, &canon_mg2900_driver, &canon_mg3000_driver,
    &canon_e470_driver, &canon_e460_driver, &canon_ip2800_driver, &canon_e3100_driver, &canon_ts3100_driver,
    &canon_mp230_driver, &canon_ip2700_driver, &canon_mp250_driver, &canon_mp270_driver, &canon_mp280_driver,
    &canon_mp490_driver, &canon_mp493_driver, &canon_mp495_driver, &canon_mx340_driver, &canon_mx350_driver,
    &canon_mx360_driver, &canon_mx410_driver, &canon_mx420_driver, &canon_capt_driver, &canon_capt_lbp3000_driver,
    &canon_capt_v3_driver, &canon_capt_lbp6000_driver,
    &brother_7360_driver, &brother_7380_driver, &brother_7080_driver, &brother_hl7x0_driver,
    &brother_brlaser_driver,
    &generic_brlaser_driver, &brother_7470d_driver,
    &generic_pcl2_driver, &generic_pcl3_driver, &generic_pcl5e_driver, &generic_pcl6_driver, &generic_pcl_color_driver,
    &generic_pclxl_driver,
    &generic_pclxl_color_driver, &generic_ps_driver,
    &generic_pclm_driver, &hp_m153_m154_driver, &hp_m125_m126_driver, &generic_ipp_pwg_driver, &epson_escpr_driver, &epson_lq630k_driver, &generic_spl2_driver,
    &hp_laser_mfp_1136_driver, &hp_deskjet1110_driver,
    &samsung_ml1915_driver, &samsung_ml191x_252x_driver, &dell_b1163_driver, &xerox_phaser_3140_driver,
    &hp_zjstream_driver, &hp_zjstream_pro_driver, &hp_xqx_driver, &thermal_escpos_80_driver,
    &thermal_escpos_58_driver, &thermal_tspl_driver, &thermal_zpl_driver,
    NULL,
};

const printer_driver_t *printer_driver_find(const char *id)
{
    for (int i = 0; printer_drivers[i]; i++)
        if (id && !strcmp(printer_drivers[i]->id, id))
            return printer_drivers[i];
    return NULL;
}

// The value of a Device ID key into out; false means malformed/oversized,
// not absent. Never let a rejected identity turn into a USB product fallback.
static bool device_id_field(const char *id, const char *key, const char *long_key, char *out, size_t n)
{
    if (!n)
        return false;
    out[0] = 0;
    for (const char *p = id; p && *p;) {
        const char *end = strchr(p, ';');
        if (!end)
            end = p + strlen(p);
        const char *colon = memchr(p, ':', (size_t)(end - p));
        const char *next = *end ? end + 1 : NULL;
        if (colon) {
            while (p < colon && isspace((unsigned char)*p))
                p++;
            const char *key_end = colon;
            while (key_end > p && isspace((unsigned char)key_end[-1]))
                key_end--;
            size_t klen = (size_t)(key_end - p);
            if ((klen == strlen(key) && !strncasecmp(p, key, klen)) ||
                (klen == strlen(long_key) && !strncasecmp(p, long_key, klen))) {
                const char *value = colon + 1;
                while (value < end && isspace((unsigned char)*value))
                    value++;
                while (end > value && isspace((unsigned char)end[-1]))
                    end--;
                size_t len = (size_t)(end - value);
                // A truncated capability/model is not evidence of a match.
                if (len >= n)
                    return false;
                memcpy(out, value, len);
                out[len] = 0;
                return true;
            }
        }
        p = next;
    }
    return true;
}

// Model names compared without case and without a trailing " series"
static bool same_model(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la > 7 && !strcasecmp(a + la - 7, " series"))
        la -= 7;
    if (lb > 7 && !strcasecmp(b + lb - 7, " series"))
        lb -= 7;
    return la && la == lb && !strncasecmp(a, b, la);
}

static bool same_model_list(const char *name, const char *const *models, size_t count)
{
    for (size_t i = 0; i < count; i++)
        if (same_model(name, models[i]))
            return true;
    return false;
}

static bool model_starts_with(const char *name, const char *prefix)
{
    size_t n = strlen(prefix);
    return n && !strncasecmp(name, prefix, n);
}

// SpliX ppd/samsung.drv.in "QPDL Version 3" monochrome models. They share the
// QPDL v3 wire path used by the ML-191x / ML-252x family. The newer
// ML-2165/M2020/M2070/M26x/M28x group has different margins and band handling
// and is deliberately not in this list.
static const char *const samsung_qpdl_v3_models[] = {
    "ML-1660", "ML-1910", "ML-2525", "ML-2525W", "ML-2580", "ML-2580N", "ML-3050", "ML-3051",
    "ML-3051ND", "ML-3310", "ML-3310ND", "SCX-3200", "SCX-3400", "SCX-4600", "SCX-4623F",
    "SCX-4623FW", "SCX-5330N", "SCX-5530FN", "ML-2160",
};

// SpliX ppd/xerox.drv.in "QPDL Version 3" rebadges of the same engine.
static const char *const xerox_qpdl_v3_models[] = {"Phaser 3140", "Phaser 3155"};

static const char *without_prefix(const char *name, const char *prefix)
{
    size_t len = strlen(prefix);
    return !strncasecmp(name, prefix, len) ? name + len : name;
}

static bool has_substr_ci(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    if (!hay || !nlen)
        return false;
    for (const char *p = hay; *p; p++) {
        if (!strncasecmp(p, needle, nlen))
            return true;
    }
    return false;
}

static bool canon_mg2580s_model(const char *name)
{
    name = without_prefix(without_prefix(name, "Canon "), "PIXMA ");
    return same_model(name, "MG2580S") || same_model(name, "MG2500");
}

const char *printer_usb_scan_model(const printer_driver_t *print_driver, uint16_t vid, uint16_t pid,
                                  const char *device_id, const char *usb_product)
{
    // SANE pixma mp150: 04a9:183b is a generation-5 flatbed. Canon's
    // G3010 series manual lists these retail models. Keep scan matching
    // independent of the print protocol advertised by the USB interface.
    if (vid == 0x04a9 && pid == 0x183b) {
        static const char *const models[] = {
            "G3010", "G3012", "G3110", "G3111", "G3410", "G3510", "G3610", "G3810", "G3910", "G3915",
        };
        char mfg[32], mdl[64];
        if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof(mfg)) ||
            !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof(mdl)) ||
            (mfg[0] && strcasecmp(mfg, "Canon") && strcasecmp(mfg, "Canon Inc.")))
            return NULL;
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        name = without_prefix(without_prefix(name, "Canon "), "PIXMA ");
        if (!*name)
            return "Canon G3010 series";
        for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); ++i)
            if (same_model(name, models[i]))
                return "Canon G3010 series";
        return NULL;
    }
    return print_driver && print_driver->scanner ? print_driver->make_model : NULL;
}

static bool tok_eq(const char *t, size_t len, const char *want)
{
    return strlen(want) == len && !strncasecmp(t, want, len);
}

static bool tok_pfx(const char *t, size_t len, const char *want)
{
    size_t w = strlen(want);
    return len >= w && !strncasecmp(t, want, w);
}

static bool is_hbp_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "HBP");
}

static bool is_tspl_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "TSPL") || tok_eq(t, len, "TSPL2") || tok_eq(t, len, "TSPL-EZ") || tok_pfx(t, len, "TSPL");
}

static bool is_zpl_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "ZPL") || tok_eq(t, len, "ZPL2") || tok_eq(t, len, "ZPLII") || tok_eq(t, len, "ZPL-II") ||
           tok_pfx(t, len, "ZPL");
}

static bool is_escpos_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "ESC/POS") || tok_eq(t, len, "ESCPOS");
}

static bool is_pclxl_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "PCLXL") || tok_eq(t, len, "PCL-XL") || tok_eq(t, len, "PCL6") ||
           tok_eq(t, len, "PCL 6") || tok_eq(t, len, "PCL 6 Emulation");
}

static bool is_ps_tok(const char *t, size_t len)
{
    // Exact spellings, including OpenPrinting Foomatic commandset aliases.
    // Do not accept arbitrary POSTSCRIPT prefixes: truncated/unknown strings
    // such as "PostScript Le" must not become a working-driver claim.
    static const char *const names[] = {
        "POSTSCRIPT", "POSTSCRIPT2", "POSTSCRIPT3", "PostScript 3", "PS", "PS2", "PS3",
        "BR-SCRIPT", "BR-SCRIPT2", "BR-SCRIPT3", "PostScript Emulation",
        "Adobe PostScript 3", "Adobe Level 3 PostScript", "PostScript Level 3 For Mac Emulation",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (tok_eq(t, len, names[i]))
            return true;
    return false;
}

static bool is_pclm_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "PCLM") || tok_eq(t, len, "PCL-M") || tok_eq(t, len, "PCLMS");
}

static bool is_pcl3gui_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "PCL3GUI") || tok_eq(t, len, "PCL3GUI2");
}

static bool is_hp_pclms_tok(const char *t, size_t len)
{
    return is_pclm_tok(t, len) || tok_eq(t, len, "HBPL1");
}

static bool is_pcl5_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "PCL") || tok_eq(t, len, "PCL5") || tok_eq(t, len, "PCL5E") ||
           tok_eq(t, len, "PCL5C") || tok_eq(t, len, "PCL5CE") || tok_eq(t, len, "PCL 5 Emulation");
}

static bool is_escpl2k_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "ESCPL2K");
}

static bool is_escpr_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "ESCPR") || tok_eq(t, len, "ESC/P-R") || tok_pfx(t, len, "ESCPR");
}

static bool is_spl_tok(const char *t, size_t len)
{
    // SPL-C / SPLC are the color family and are not the monochrome QPDL
    // stream emitted by generic-spl2. Do not let the old SPL prefix rule
    // make a color SPLC printer claim the monochrome driver.
    return tok_eq(t, len, "SPL") || tok_eq(t, len, "SPL2") || tok_eq(t, len, "SPL3") || tok_eq(t, len, "QPDL");
}

static bool is_gdi_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "GDI");
}

static bool is_acl_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "ACL");
}

static bool is_capt_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "CAPT") || tok_pfx(t, len, "CAPT");
}

static bool is_xqx_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "XQX") || tok_pfx(t, len, "XQX");
}

static bool cmd_has_token(const char *cmd, bool (*pred)(const char *t, size_t len))
{
    for (const char *p = cmd; p && *p;) {
        const char *comma = strchr(p, ',');
        const char *end = comma ? comma : p + strlen(p);
        const char *s = p;
        while (s < end && isspace((unsigned char)*s))
            s++;
        while (end > s && isspace((unsigned char)end[-1]))
            end--;
        if (end > s && pred(s, (size_t)(end - s)))
            return true;
        p = comma ? comma + 1 : NULL;
    }
    return false;
}

static const printer_driver_t *match_by_cmd(uint16_t vid, const char *mfg, const char *cmd)
{
    const printer_driver_t *brother = &brother_7360_driver;
    bool brother_mfg = mfg[0] && !strcasecmp(mfg, brother->usb_mfg);
    bool samsung_mfg = (vid == 0x04e8 && (!mfg[0] || !strncasecmp(mfg, "Samsung", 7))) ||
                       (!vid && mfg[0] && !strncasecmp(mfg, "Samsung", 7));
    bool hp_mfg = (vid == 0x03f0 && (!mfg[0] || !strncasecmp(mfg, "Hewlett-Packard", 15) || !strncasecmp(mfg, "HP", 2))) ||
                  (!vid && mfg[0] && (!strncasecmp(mfg, "Hewlett-Packard", 15) || !strncasecmp(mfg, "HP", 2)));
    bool canon_mfg = (vid == 0x04a9 && (!mfg[0] || !strncasecmp(mfg, "Canon", 5))) ||
                     (!vid && mfg[0] && !strncasecmp(mfg, "Canon", 5));
    if (((vid == brother->usb_vid && (!mfg[0] || brother_mfg)) || (!vid && brother_mfg)) &&
        cmd_has_token(cmd, is_hbp_tok))
        return &generic_brlaser_driver;
    if (canon_mfg && cmd_has_token(cmd, is_capt_tok))
        return &canon_capt_driver;
    if (cmd_has_token(cmd, is_tspl_tok))
        return &thermal_tspl_driver;
    if (cmd_has_token(cmd, is_zpl_tok))
        return &thermal_zpl_driver;
    if (cmd_has_token(cmd, is_escpos_tok))
        return &thermal_escpos_80_driver;
    if (cmd_has_token(cmd, is_escpr_tok))
        return &epson_escpr_driver;
    if (cmd_has_token(cmd, is_pclxl_tok))
        return &generic_pclxl_driver;
    if (cmd_has_token(cmd, is_ps_tok))
        return &generic_ps_driver;
    if (cmd_has_token(cmd, is_pclm_tok))
        return &generic_pclm_driver;
    if (cmd_has_token(cmd, is_pcl5_tok))
        return &generic_pcl5e_driver;
    if (cmd_has_token(cmd, is_spl_tok) || (samsung_mfg && cmd_has_token(cmd, is_gdi_tok)))
        return &generic_spl2_driver;
    if (hp_mfg && cmd_has_token(cmd, is_acl_tok))
        return &hp_zjstream_driver;
    if (hp_mfg && cmd_has_token(cmd, is_xqx_tok))
        return &hp_xqx_driver;
    return NULL;
}

static bool hp_m125_m126_model(const char *name)
{
    name = without_prefix(without_prefix(name, "HP "), "Hewlett-Packard ");
    name = without_prefix(without_prefix(name, "LaserJet Professional "), "LaserJet Pro ");
    name = without_prefix(name, "LaserJet ");
    name = without_prefix(name, "MFP ");
    static const char *const models[] = {
        "M125", "M126", "M125-M126", "M125/M126", "M125a", "M125r", "M125s", "M125nw",
        "M125rnw", "M125nr", "M126a", "M126nw",
    };
    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); ++i)
        if (same_model(name, models[i]))
            return true;
    return false;
}

const printer_driver_t *printer_driver_match_usb(uint16_t vid, uint16_t pid, const char *device_id,
                                                const char *usb_product)
{
    // GDI describes host rendering, not the wire format. Require the exact
    // HBP token before switching from the generic to the full brlaser header.
    const printer_driver_t *m7380 = &brother_7380_driver;
    if (vid == m7380->usb_vid && pid == m7380->usb_pid) {
        char mfg[32], mdl[64], cmd[128];
        if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof mfg) ||
            !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof mdl) ||
            !device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
            return NULL;
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        if ((mfg[0] && strcasecmp(mfg, "Brother")) ||
            (name[0] && !same_model(without_prefix(name, "Brother "), m7380->usb_mdl)))
            return NULL;
        return cmd_has_token(cmd, is_hbp_tok) ? m7380 : NULL;
    }
    // Shared Epson USB IDs alone cannot distinguish dot matrix from inkjet.
    const printer_driver_t *lq = &epson_lq630k_driver;
    if (vid == lq->usb_vid && pid == lq->usb_pid) {
        char mfg[32], mdl[64], cmd[128];
        if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof mfg) ||
            !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof mdl) ||
            !device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
            return NULL;
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        if (same_model(without_prefix(name, "EPSON "), lq->usb_mdl))
            return (!mfg[0] || !strcasecmp(mfg, "EPSON")) && cmd_has_token(cmd, is_escpl2k_tok) ? lq : NULL;
    }
    const printer_driver_t *brother = &brother_7360_driver;
    const printer_driver_t *brother_ps = &brother_7470d_driver;
    const printer_driver_t *canon = &canon_mg2500_driver;
    if (vid == brother->usb_vid && pid == 0x0270)  // MFC-7360N uses the same print profile
        return brother;
    if (vid == 0x04a9 && pid == 0x183b) {
        char cmd[128];
        if (!printer_usb_scan_model(NULL, vid, pid, device_id, usb_product) ||
            !device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
            return NULL;
        bool ivec = false;
        for (const char *p = cmd; *p;) {
            const char *q = strchr(p, ',');
            const char *end = q ? q : p + strlen(p);
            while (p < end && isspace((unsigned char)*p)) ++p;
            while (end > p && isspace((unsigned char)end[-1])) --end;
            if (tok_eq(p, (size_t)(end - p), "IVEC")) ivec = true;
            if (!q) break;
            p = q + 1;
        }
        // Never select MG-series BJL or a generic encoder for this identity.
        return ivec ? &canon_g3010_driver : NULL;
    }
    if (vid == 0x04a9) {
        if (pid == 0x2676)
            return &canon_capt_driver;
        if (pid == 0x266a)
            return &canon_capt_lbp3000_driver;
        if (pid == 0x26da || pid == 0x26db)
            return &canon_capt_v3_driver;
        if (pid == 0x271a)
            return &canon_capt_lbp6000_driver;
    }
    if (vid == 0x03f0) {
        // HP LaserJet 1020-series PID fallback. The 1022n/nw share the
        // 1022 encoder and need no runtime firmware, but their USB PIDs
        // differ from the base 1022.
        if (pid == 0x2b17 || pid == 0x4117 || pid == 0x0517 || pid == 0x1317 ||
            pid == 0x2c17 || pid == 0x2d17 || pid == 0x3017 || pid == 0x5817)
            return &hp_zjstream_driver;
        if (pid == 0x002a || pid == 0x102a || pid == 0x042a)
            return &hp_zjstream_pro_driver;
        if (pid == 0x3d17 || pid == 0x3e17 || pid == 0x4817 || pid == 0x4917 ||
            pid == 0x3f17 || pid == 0x4017 || pid == 0x3b17 || pid == 0x052a)
            return &hp_xqx_driver;
    }
    for (int i = 0; printer_drivers[i]; i++)
        if (printer_drivers[i] != lq && printer_drivers[i] != &hp_m153_m154_driver && printer_drivers[i] != &hp_m125_m126_driver &&
            printer_drivers[i] != &hp_laser_mfp_1136_driver && printer_drivers[i] != &hp_deskjet1110_driver &&
            printer_drivers[i]->usb_vid &&
            printer_drivers[i]->usb_vid == vid && printer_drivers[i]->usb_pid == pid)
            return printer_drivers[i];
    char mfg[32], mdl[64];
    if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof(mfg)) ||
        !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof(mdl)))
        return NULL;
    bool brother_mfg = mfg[0] && !strcasecmp(mfg, brother->usb_mfg);
    if ((vid == brother->usb_vid && (!mfg[0] || brother_mfg)) || (!vid && brother_mfg)) {
        const char *name = mdl[0] ? mdl : vid == brother->usb_vid && usb_product ? usb_product : "";
        name = without_prefix(name, "Brother ");
        if (same_model(name, brother_7080_driver.usb_mdl)) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd) ||
                !cmd_has_token(cmd, is_hbp_tok))
                return NULL;
            return &brother_7080_driver;
        }
        if (same_model(name, "MFC-7360") || same_model(name, "MFC-7360N"))
            return brother;
        if (same_model(name, brother_ps->usb_mdl))
            return brother_ps;
        if (brother_hl7x0_model(name)) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
                return NULL;
            return &brother_hl7x0_driver;
        }
        if (brother_gutenprint_pcl_color_model(name)) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
                return NULL;
            return &generic_pcl_color_driver;
        }
        if (brother_brlaser_model(name)) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
                return NULL;
            return &brother_brlaser_driver;
        }
    }
    // brlaser also covers these two re-badged models with MFG:FX / MFG:Lenovo.
    bool fx_mfg = mfg[0] && (!strcasecmp(mfg, "FX") || !strcasecmp(mfg, "Fuji Xerox"));
    bool lenovo_mfg = mfg[0] && !strcasecmp(mfg, "Lenovo");
    if (fx_mfg || lenovo_mfg) {
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        name = without_prefix(name, "Fuji Xerox ");
        name = without_prefix(name, "FX ");
        name = without_prefix(name, "Lenovo ");
        if (brother_brlaser_model(name) &&
            ((fx_mfg && same_model(name, "DocuPrint P265 dw")) ||
             (lenovo_mfg && same_model(name, "LJ2650DN")))) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
                return NULL;
            return &brother_brlaser_driver;
        }
    }
    bool canon_mfg = mfg[0] && !strcasecmp(mfg, canon->usb_mfg);
    if ((vid == canon->usb_vid && (!mfg[0] || canon_mfg)) || (!vid && canon_mfg)) {
        const char *name = mdl[0] ? mdl : vid == canon->usb_vid && usb_product ? usb_product : "";
        if (canon_mg2580s_model(name))
            return canon;
        const char *inkjet = without_prefix(without_prefix(name, "Canon "), "PIXMA ");
        if (same_model(inkjet, "G1810") || same_model(inkjet, "G1010"))
            return &canon_g1010_driver;
        const char *lbp = without_prefix(name, "Canon ");
        if (same_model(lbp, "LBP2900") || same_model(lbp, "LBP2900+"))
            return &canon_capt_driver;
        if (same_model(lbp, "LBP3000"))
            return &canon_capt_lbp3000_driver;
        if (same_model(lbp, "LBP3010") || same_model(lbp, "LBP3018") || same_model(lbp, "LBP3050") ||
            same_model(lbp, "LBP3100") || same_model(lbp, "LBP3108") || same_model(lbp, "LBP3150"))
            return &canon_capt_v3_driver;
        if (same_model(lbp, "LBP6000") || same_model(lbp, "LBP6018"))
            return &canon_capt_lbp6000_driver;
    }
    // 04e8:3297 identifies the ML-191x / ML-252x family, not a specific model.
    // Both families use QPDL v3 (SpliX ML-1910/1915/2525 PPDs).
    bool samsung_mfg = mfg[0] && !strcasecmp(mfg, samsung_ml1915_driver.usb_mfg);
    if ((vid == 0x04e8 && (!mfg[0] || samsung_mfg)) || (!vid && samsung_mfg)) {
        const char *name = mdl[0] ? mdl : vid == 0x04e8 && usb_product ? usb_product : "";
        name = without_prefix(name, "Samsung ");
        char cmd[128];
        if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
            return NULL;
        bool spl = !cmd[0] || cmd_has_token(cmd, is_spl_tok) || cmd_has_token(cmd, is_gdi_tok);
        if (spl && same_model(name, "ML-1915"))
            return &samsung_ml1915_driver;
        if (spl && (same_model(name, "ML-1910") || same_model(name, "ML-2525") ||
                    same_model(name, "ML-191x") || same_model(name, "ML-252x") ||
                    same_model(name, "ML-191x 252x") || same_model(name, "ML-191x ML-252x") ||
                    same_model(name, "ML-191x/ML-252x") || same_model(name, "ML-191x / ML-252x") ||
                    same_model(name, "ML-191x/252x") || same_model(name, "ML-191x/ML-252x Laser Printer") ||
                    (vid == 0x04e8 && pid == 0x3297 && !mdl[0] && !*name)))
            return &samsung_ml191x_252x_driver;
        if (spl && same_model_list(name, samsung_qpdl_v3_models,
                                   sizeof samsung_qpdl_v3_models / sizeof *samsung_qpdl_v3_models))
            return &samsung_ml191x_252x_driver;
    }
    // Xerox Phaser 3140 / 3155 are Samsung QPDL v3 engines. Model name first;
    // the vendor guard keeps another maker's same model name out.
    bool xerox_mfg = mfg[0] && !strcasecmp(mfg, "Xerox");
    if ((vid == 0x0924 && (!mfg[0] || xerox_mfg)) || (!vid && xerox_mfg)) {
        const char *name = mdl[0] ? mdl : vid == 0x0924 && usb_product ? usb_product : "";
        name = without_prefix(name, "Xerox ");
        char cmd[128];
        if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
            return NULL;
        bool spl = !cmd[0] || cmd_has_token(cmd, is_spl_tok) || cmd_has_token(cmd, is_gdi_tok);
        if (spl && same_model_list(name, xerox_qpdl_v3_models,
                                   sizeof xerox_qpdl_v3_models / sizeof *xerox_qpdl_v3_models))
            return &xerox_phaser_3140_driver;
    }
    // Dell B1160 / B1163 / B1165 are Samsung ML-2160 / SCX-3400 engines.
    // The observed B1163 MDL is "B1163 Mono MFP", so accept the family prefix
    // instead of only the exact string.
    bool dell_mfg = mfg[0] && !strcasecmp(mfg, "Dell");
    if ((vid == 0x413c && (!mfg[0] || dell_mfg)) || (!vid && dell_mfg)) {
        const char *name = mdl[0] ? mdl : vid == 0x413c && usb_product ? usb_product : "";
        name = without_prefix(name, "Dell ");
        char cmd[128];
        if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
            return NULL;
        bool spl = !cmd[0] || cmd_has_token(cmd, is_spl_tok) || cmd_has_token(cmd, is_gdi_tok);
        if (spl && (model_starts_with(name, "B1160") || model_starts_with(name, "B1163") ||
                    model_starts_with(name, "B1165")))
            return &dell_b1163_driver;
    }
    // HP HPLIP maps 03f0:222a to eight M125/M126 variants. No retail
    // suffix inferred from PID; an explicit conflicting identity wins.
    const printer_driver_t *hp_mono = &hp_m125_m126_driver;
    bool hp_mono_usb = vid == hp_mono->usb_vid && pid == hp_mono->usb_pid;
    bool hp_mono_mfg = !strcasecmp(mfg, "HP") || !strcasecmp(mfg, "Hewlett-Packard");
    if ((hp_mono_usb && (!mfg[0] || hp_mono_mfg)) || (!vid && !pid && hp_mono_mfg)) {
        const char *name = mdl[0] ? mdl : hp_mono_usb && usb_product ? usb_product : "";
        if ((hp_mono_usb && !*name) || hp_m125_m126_model(name)) {
            char protocol[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", protocol, sizeof(protocol)))
                return NULL;
            if (!protocol[0] || cmd_has_token(protocol, is_hp_pclms_tok))
                return hp_mono;
        }
    }
    // HP HPLIP maps 03f0:ae2a to the print-only ColorLaserJet M153-M154
    // family. Do not infer the exact retail suffix from this shared PID.
    const printer_driver_t *hp_color = &hp_m153_m154_driver;
    bool hp_color_mfg = !strcasecmp(mfg, "HP") || !strcasecmp(mfg, "Hewlett-Packard");
    bool hp_color_pid = vid == hp_color->usb_vid && pid == hp_color->usb_pid;
    if ((vid == hp_color->usb_vid && (!mfg[0] || hp_color_mfg)) || (!vid && hp_color_mfg)) {
        const char *name = mdl[0] ? mdl : vid == hp_color->usb_vid && usb_product ? usb_product : "";
        name = without_prefix(without_prefix(name, "HP "), "Hewlett-Packard ");
        bool model = same_model(name, "ColorLaserJet M153-M154") ||
                     same_model(name, "Color LaserJet M153-M154") ||
                     same_model(name, "Color LaserJet Pro M154a");
        if (model || (hp_color_pid && !*name)) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
                return NULL;
            if (!cmd[0] || cmd_has_token(cmd, is_pclxl_tok))
                return hp_color;
        }
    }
    bool hp_mfg = mfg[0] && (!strncasecmp(mfg, "Hewlett-Packard", 15) || !strncasecmp(mfg, "HP", 2));
    if ((vid == 0x03f0 && (!mfg[0] || hp_mfg)) || (!vid && hp_mfg)) {
        const char *name = mdl[0] ? mdl : vid == 0x03f0 && usb_product ? usb_product : "";
        if (has_substr_ci(name, "P1102") || has_substr_ci(name, "P1106") || has_substr_ci(name, "P1108") ||
            has_substr_ci(name, "P1566") || has_substr_ci(name, "P1606") ||
            has_substr_ci(name, "M1132") || has_substr_ci(name, "M1136"))
            return &hp_zjstream_pro_driver;
        if (has_substr_ci(name, "LaserJet 1020") || has_substr_ci(name, "LaserJet 1018") ||
            has_substr_ci(name, "LaserJet 1022") || has_substr_ci(name, "LaserJet 1000") ||
            has_substr_ci(name, "LaserJet 1005") || has_substr_ci(name, "M1319"))
            return &hp_zjstream_driver;
    }
    // The newer SpliX hp.drv.in QPDL v3 special-bandwidth profile for the
    // observed HP Laser MFP 1136-1139 / 1188 series. Require the model name
    // and the declared QPDL/SPL command set; older generic-SPL2 matching is
    // wrong for this 1200 dpi, 12.5 pt special-margin family.
    if ((vid == 0x03f0 && pid == 0x079e && (!mfg[0] || hp_mfg)) || (!vid && hp_mfg)) {
        const char *name = mdl[0] ? mdl : vid == 0x03f0 && usb_product ? usb_product : "";
        name = without_prefix(without_prefix(name, "HP "), "Hewlett-Packard ");
        if (!name[0] || same_model(name, "Laser MFP 1136-1139 1188") ||
            same_model(name, "Laser MFP 1136-1139/1188")) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
                return NULL;
            if (!cmd[0] || cmd_has_token(cmd, is_spl_tok))
                return &hp_laser_mfp_1136_driver;
        }
    }
    // HP DeskJet 1110 series: HPLIP PyramidRefresh15, PCL3GUI2 colour at
    // 600 dpi, USB 03f0:df11. The six names share this PID in HPLIP models.dat.
    static const char *const hp1110_models[] = {
        "DeskJet 1110", "DeskJet 1111", "DeskJet 1112",
        "DeskJet Ink Advantage 1110", "DeskJet Ink Advantage 1115", "DeskJet Ink Advantage 1118",
    };
    if ((vid == 0x03f0 && pid == 0xdf11 && (!mfg[0] || hp_mfg)) || (!vid && !pid && hp_mfg)) {
        const char *name = mdl[0] ? mdl : vid == 0x03f0 && usb_product ? usb_product : "";
        name = without_prefix(without_prefix(name, "HP "), "Hewlett-Packard ");
        if (!name[0] || same_model_list(name, hp1110_models, sizeof(hp1110_models) / sizeof(*hp1110_models))) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
                return NULL;
            if (!cmd[0] || cmd_has_token(cmd, is_pcl3gui_tok))
                return &hp_deskjet1110_driver;
        }
    }
    for (int i = 0; printer_drivers[i] && mdl[0]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        // Canon's model-only profiles have an unknown PID and thus usb_vid=0,
        // but their manufacturer's known VID must still constrain the match.
        uint16_t expected_vid = d->usb_vid;
        if (!expected_vid && d->usb_mfg && !strcasecmp(d->usb_mfg, canon->usb_mfg))
            expected_vid = canon->usb_vid;
        if (d != &brother_brlaser_driver && d != &brother_7080_driver && d != m7380 && d != lq &&
            d != brother && d != brother_ps && d != canon && d != &canon_g1010_driver &&
            d != hp_color && d != hp_mono && d != &samsung_ml1915_driver && d != &samsung_ml191x_252x_driver &&
            d != &dell_b1163_driver && d != &xerox_phaser_3140_driver &&
            d != &hp_laser_mfp_1136_driver && d != &hp_deskjet1110_driver && d->usb_mdl &&
            (!vid || !expected_vid || expected_vid == vid) && same_model(d->usb_mdl, mdl) &&
            (!mfg[0] || !d->usb_mfg || !strcasecmp(d->usb_mfg, mfg)))
            return d;
    }
    char cmd[128];
    if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
        return NULL;
    const printer_driver_t *d = cmd[0] ? match_by_cmd(vid, mfg, cmd) : NULL;
    if (d)
        return d;
    // Older Gutenprint Brother entries: only after command-set matching fails.
    // Their capability classes are LaserJet II (PCL2), III (PCL3) and 4/5/6
    // (PCL5e).
    bool is_brother = (vid == 0x04f9 && (!mfg[0] || brother_mfg)) || (!vid && brother_mfg);
    if (is_brother) {
        const char *name = mdl[0] ? mdl : vid == 0x04f9 && usb_product ? usb_product : "";
        name = without_prefix(name, "Brother ");
        if (brother_gutenprint_pcl3_model(name))
            return &generic_pcl3_driver;
        if (brother_gutenprint_pcl2_model(name))
            return &generic_pcl2_driver;
        if (brother_gutenprint_pcl6_model(name))
            return &generic_pcl6_driver;
    }
    return NULL;
}

const printer_driver_t *printer_driver_match(uint16_t vid, uint16_t pid, const char *device_id)
{
    return printer_driver_match_usb(vid, pid, device_id, NULL);
}
