// The printer drivers built into the firmware. A new driver: add its
// declaration and its entry here, its source to CMakeLists.txt (and to
// host/Makefile for the host build). The firmware picks the one that matches
// the attached printer, else CONFIG_PRINTER_DRIVER.
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "brother_models.h"
#include "driver_pack.h"
#include "printer_driver.h"

extern const printer_driver_t canon_g3010_driver, canon_mg2500_driver, canon_mg2400_driver, canon_p200_driver, canon_mg2900_driver,
    canon_mg3000_driver, canon_e470_driver, canon_e460_driver, canon_ip2800_driver, canon_e3100_driver,
    canon_ts3100_driver, canon_mp230_driver, canon_ip2700_driver, canon_mp250_driver, canon_mp270_driver,
    canon_mp280_driver, canon_mp490_driver, canon_mp493_driver, canon_mp495_driver, canon_mx340_driver,
    canon_mx350_driver, canon_mx360_driver, canon_mx410_driver, canon_mx420_driver, canon_g1010_driver;

extern const printer_driver_t brother_7360_driver, brother_7380_driver, brother_hl2240_driver, brother_hl7x0_driver,
    brother_hbp2260_driver, generic_brlaser_driver, brother_7470d_driver,
    canon_capt_driver, canon_capt_lbp3000_driver, canon_capt_v3_driver, canon_capt_lbp6000_driver,
    generic_pcl2_driver, generic_pcl3_driver, generic_pcl5e_driver, generic_pcl6_driver, generic_pcl_color_driver,
    generic_pclxl_driver,
    generic_pclxl_color_driver, generic_ps_driver, generic_pclm_driver,
    hp_m153_m154_driver, hp_m125_m126_driver, generic_ipp_pwg_driver, epson_escpr_driver, epson_l1110_driver, epson_lq630k_driver, generic_spl2_driver,
    hp_laser_mfp_1136_driver, hp_deskjet1110_driver, hp_zjstream_driver, hp_zjstream_1018_driver, hp_zjstream_pro_driver,
    samsung_qpdl_color1_driver, samsung_qpdl_color2_driver, samsung_qpdl_color5_driver, samsung_qpdl_color620_driver,
    samsung_ml1915_driver, samsung_ml191x_252x_driver, dell_b1163_driver, xerox_phaser_3140_driver,
    hp_xqx_driver, thermal_escpos_80_driver, thermal_escpos_58_driver, thermal_tspl_driver, aiyin_t300_driver, thermal_zpl_driver;

extern const printer_driver_t canon_capt_v1_driver, canon_carps_driver, canon_lbp6030_driver, canon_ufrii_jbig_driver,
    canon_ufrii_jbig600_driver, epson_escp2_driver, kyocera_kpsl_driver, oki_hiperc_driver, pantum_pl_driver,
    ricoh_ddst_driver, xerox_hbpl2_driver, xerox_hbpl2_color_driver, hp_clj2600_driver, km_lavaflow_driver,
    km_opl_driver, hp_cp1025_color_driver, hp_qpdl3_jbig1_driver, hp_laserjet_tank_260x_driver, hp_m15w_driver,
    hp_m126a_urf_driver, brother_dcp7080_ref_driver, brother_dcp_l2548dw_driver, samsung_qpdl1_driver,
    samsung_qpdl3_driver, samsung_qpdl5_driver, samsung_m2020_driver, samsung_scx4000_driver,
    samsung_m2070_ref_driver, samsung_ml2160_ref_driver, samsung_scx3400_ref_driver, generic_ipp_usb_driver,
    generic_urf_ippusb_driver, epson_l3110_urf_driver, epson_l3150_urf_driver, epson_l3250_urf_driver,
    epson_l4168_urf_driver, epson_l4268_urf_driver, hp_deskjet_2700_driver;

const printer_driver_t *const printer_drivers[] = {
    &canon_mg2500_driver, &canon_g1010_driver, &canon_g3010_driver, &canon_mg2400_driver, &canon_p200_driver, &canon_mg2900_driver, &canon_mg3000_driver,
    &canon_e470_driver, &canon_e460_driver, &canon_ip2800_driver, &canon_e3100_driver, &canon_ts3100_driver,
    &canon_mp230_driver, &canon_ip2700_driver, &canon_mp250_driver, &canon_mp270_driver, &canon_mp280_driver,
    &canon_mp490_driver, &canon_mp493_driver, &canon_mp495_driver, &canon_mx340_driver, &canon_mx350_driver,
    &canon_mx360_driver, &canon_mx410_driver, &canon_mx420_driver, &canon_capt_driver, &canon_capt_lbp3000_driver,
    &canon_capt_v3_driver, &canon_capt_lbp6000_driver,
    &brother_7360_driver, &brother_7380_driver, &brother_hl2240_driver, &brother_hl7x0_driver,
    &brother_hbp2260_driver,
    &generic_brlaser_driver, &brother_7470d_driver,
    &generic_pcl2_driver, &generic_pcl3_driver, &generic_pcl5e_driver, &generic_pcl6_driver, &generic_pcl_color_driver,
    &generic_pclxl_driver,
    &generic_pclxl_color_driver, &generic_ps_driver,
    &generic_pclm_driver, &hp_m153_m154_driver, &hp_m125_m126_driver, &generic_ipp_pwg_driver, &epson_escpr_driver, &epson_l1110_driver, &epson_lq630k_driver, &generic_spl2_driver,
    &hp_laser_mfp_1136_driver, &hp_deskjet1110_driver,
    &samsung_ml1915_driver, &samsung_ml191x_252x_driver, &dell_b1163_driver, &xerox_phaser_3140_driver,
    &samsung_qpdl_color1_driver, &samsung_qpdl_color2_driver, &samsung_qpdl_color5_driver, &samsung_qpdl_color620_driver,
    &hp_zjstream_driver, &hp_zjstream_1018_driver, &hp_zjstream_pro_driver, &hp_xqx_driver, &thermal_escpos_80_driver,
    &thermal_escpos_58_driver, &thermal_tspl_driver, &aiyin_t300_driver, &thermal_zpl_driver,
    // New driver families merged from the reference bridge.
    &canon_capt_v1_driver, &canon_carps_driver, &canon_lbp6030_driver, &canon_ufrii_jbig_driver,
    &canon_ufrii_jbig600_driver, &epson_escp2_driver, &kyocera_kpsl_driver, &oki_hiperc_driver,
    &pantum_pl_driver, &ricoh_ddst_driver, &xerox_hbpl2_driver, &xerox_hbpl2_color_driver,
    &hp_clj2600_driver, &km_lavaflow_driver, &km_opl_driver, &hp_cp1025_color_driver,
    &hp_qpdl3_jbig1_driver, &hp_laserjet_tank_260x_driver, &hp_m15w_driver, &hp_m126a_urf_driver,
    &brother_dcp_l2548dw_driver, &brother_dcp7080_ref_driver,
    &samsung_qpdl1_driver, &samsung_qpdl3_driver, &samsung_qpdl5_driver, &samsung_m2020_driver,
    &samsung_scx4000_driver, &samsung_m2070_ref_driver, &samsung_ml2160_ref_driver,
    &samsung_scx3400_ref_driver,
    &generic_ipp_usb_driver, &generic_urf_ippusb_driver, &epson_l3110_urf_driver,
    &epson_l3150_urf_driver, &epson_l3250_urf_driver, &epson_l4168_urf_driver,
    &epson_l4268_urf_driver, &hp_deskjet_2700_driver,
    NULL,
};

const printer_driver_t *printer_driver_find(const char *id)
{
    for (int i = 0; printer_drivers[i]; i++)
        if (id && !strcmp(printer_drivers[i]->id, id))
            return printer_drivers[i];
    return opd_find_driver(id);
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
            // Brother HL-L1232W firmware reports "MMFG:Brother;" (brlaser v6.2.8).
            bool mmfg = !strcmp(key, "MFG") && klen == 5 && !strncasecmp(p, "MMFG", 5);
            if (mmfg ||
                (klen == strlen(key) && !strncasecmp(p, key, klen)) ||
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

// "HL-2260D series" is an "HL-2260": letters after the number are variants.
static bool brother_model(const char *name, const char *base)
{
    size_t n = strlen(base);
    if (strncasecmp(name, base, n))
        return false;
    while (isalpha((unsigned char)name[n]))
        n++;
    return !name[n] || !strcasecmp(name + n, " series");
}

// Brother's own Linux filter (rawtobr3) splits the monochrome HBP line into
// two page set-ups; the model picks one, not the command set.
static const char *const brother_y2014[] = {"DCP-7080", "DCP-7180", "DCP-7190", "DCP-7380", "HL-2260", "HL-2560",
                                            "MFC-7480", "MFC-7880"};
static const char *const brother_y2010[] = {"DCP-7055", "DCP-7057", "DCP-7060", "DCP-7065", "DCP-7070", "FAX-2840",
                                            "FAX-2890", "FAX-2940", "FAX-2990", "HL-2130", "HL-2132", "HL-2220",
                                            "HL-2230", "HL-2240", "HL-2270", "MFC-7240", "MFC-7290", "MFC-7360",
                                            "MFC-7362", "MFC-7365", "MFC-7460"};
static const char *const brother_hbp_only[] = {
    "DCP-1510", "DCP-1600", "DCP-1610", "DCP-7010", "DCP-7020", "DCP-7030", "DCP-7040",
    "DCP-L2500", "DCP-L2510", "DCP-L2520", "DCP-L2537", "DCP-L2540", "FAX-2820",
    "HL-1110", "HL-1200", "HL-1210", "HL-1430", "HL-2030", "HL-2140", "HL-2150",
    "HL-L1232", "HL-L2300", "HL-L2305", "HL-L2310", "HL-L2320", "HL-L2325", "HL-L2335",
    "HL-L2340", "HL-L2350", "HL-L2390", "HL-L2400", "HL-L2402", "HL-L2405", "HL-L2440",
    "MFC-1810", "MFC-1910", "MFC-7320", "MFC-7340", "MFC-7420", "MFC-7440",
    "MFC-L2685", "MFC-L2690", "MFC-L2700", "MFC-L2710", "MFC-L2800",
};

static bool brother_in_family(const char *name, const char *const *models, size_t count)
{
    for (size_t i = 0; i < count; i++)
        if (brother_model(name, models[i]))
            return true;
    return false;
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

// Like has_substr_ci, but when needle ends in a digit, prevents matching a longer
// model number (e.g. "C310" matches "C310dn", never "C3105"; "MF350" never "MF3500").
static bool has_model_ci(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    if (!hay || !nlen)
        return false;
    bool end_digit = isdigit((unsigned char)needle[nlen - 1]) != 0;
    for (const char *p = hay; *p; p++) {
        if (!strncasecmp(p, needle, nlen) && (!end_digit || !isdigit((unsigned char)p[nlen])))
            return true;
    }
    return false;
}

static bool any_model(const char *name, const char *const *list)
{
    for (; *list; list++)
        if (has_substr_ci(name, *list))
            return true;
    return false;
}

static bool any_exact_model(const char *name, const char *const *list)
{
    for (; *list; list++)
        if (has_model_ci(name, *list))
            return true;
    return false;
}

// 4-plane CMYK Color CAPT (C3PL) printers use a proprietary multi-plane raster
// stream incompatible with monochrome SCoA/Hi-SCoA CAPT v1-v3 drivers; return
// NULL (unless an optional PCL/PS board is advertised) so they route cleanly
// to USB/IP (:3240) or VirtualHere (:7575) instead of misbinding to mono CAPT.
static bool is_color_capt_pid(uint16_t pid)
{
    return pid == 0x266e || // LBP5200
           pid == 0x2679 || // LBP5000
           pid == 0x26a1 || // LBP5300
           pid == 0x26a4 || // LBP5100
           pid == 0x26ba || // LBP5050 / LBP5050N
           pid == 0x26ea || // LBP9100C / LBP9100Cdn
           pid == 0x26f1 || // LBP7200C / LBP7200Cd / LBP7200Cdn
           pid == 0x271c;   // LBP7010C / LBP7018C
}

static bool is_color_capt_model(const char *mdl)
{
    static const char *const color_capt[] = {
        "LBP2410", "LBP-2410",
        "LBP5000", "LBP-5000", "LBP5050", "LBP-5050",
        "LBP5100", "LBP-5100", "LBP5200", "LBP-5200", "LBP5300", "LBP-5300",
        "LBP5400", "LBP-5400", "LBP5600", "LBP-5600", "LBP5610", "LBP-5610",
        "LBP5900", "LBP-5900", "LBP5910", "LBP-5910",
        "LBP7010", "LBP-7010", "LBP7018", "LBP-7018",
        "LBP7200", "LBP-7200", "LBP7210", "LBP-7210",
        "LBP9100", "LBP-9100", "LBP9200", "LBP-9200",
        NULL,
    };
    if (!mdl || !mdl[0])
        return false;
    for (size_t i = 0; color_capt[i]; i++)
        if (has_model_ci(mdl, color_capt[i]))
            return true;
    return false;
}

static bool km_bizhub_color_model(const char *mdl) __attribute__((unused));
static bool km_bizhub_color_model(const char *mdl)
{
    if (!mdl || !mdl[0])
        return false;
    if (has_substr_ci(mdl, "bizhub C"))
        return true;
    const char *p = without_prefix(without_prefix(mdl, "KONICA MINOLTA "), "bizhub ");
    while (*p == ' ')
        p++;
    return (p[0] == 'C' || p[0] == 'c') &&
           isdigit((unsigned char)p[1]) && isdigit((unsigned char)p[2]) && isdigit((unsigned char)p[3]);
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

static bool is_escpr1_tok(const char *t, size_t len) { return tok_eq(t, len, "ESCPR1") || tok_eq(t, len, "ESCPR"); }
static bool is_lipslx_tok(const char *t, size_t len) { return tok_eq(t, len, "LIPSLX"); }
static bool is_cpca_tok(const char *t, size_t len) { return tok_eq(t, len, "CPCA"); }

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

static bool deskjet_2700_model(const char *name)
{
    name = without_prefix(without_prefix(name, "HP "), "Hewlett-Packard ");
    return same_model(name, "DeskJet 2722") || same_model(name, "DeskJet 2722 All-in-One Printer") ||
           same_model(name, "DeskJet 2700") || same_model(name, "DeskJet 2700 All-in-One Printer");
}

static bool is_dj_pwg_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "PWGRaster") || tok_eq(t, len, "PWG-Raster") || tok_eq(t, len, "IPP");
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

static bool is_dwpcl_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "DW-PCL");
}

static bool hp_lj1010_model(const char *name)
{
    name = without_prefix(without_prefix(name, "HP "), "Hewlett-Packard ");
    return same_model(name, "LaserJet 1010");
}

static bool is_escpl2k_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "ESCPL2K");
}

// ESCP2 / ESC/P2 only: ESCPL2 alone is also reported by inkjets whose
// URF/IPP-USB profile owns the identity (the L3110 family), and MAIN's
// existing non-match for an unreviewed PID must keep its behaviour.
static bool is_escp2_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "ESCP2") || tok_eq(t, len, "ESC/P2");
}

static bool is_lavaflow_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "LAVAFLOW");
}

static bool is_hiperc_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "HIPERC");
}

static bool is_pl_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "PL");
}

static bool is_kpsl_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "KPSL") || tok_eq(t, len, "GDIGCR");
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

// The classic HP ZjStream family (1018/1020/1022 and the 1000/1005 siblings)
// is bound to its reviewed USB product IDs. A model name, a product string or
// an ACL command set alone must never unlock this encoder: an unknown PID has
// no reviewed cold-boot firmware, so sending ZjStream to it would print blank
// or garbage pages instead of failing cleanly.
static bool hp_zjstream_1020_pid(uint16_t pid)
{
    return pid == 0x2b17; // LaserJet 1020 / 1020 Plus (supports 1200x600 bpp=2 HD)
}

static bool hp_zjstream_1018_pid(uint16_t pid)
{
    switch (pid) {
    case 0x4117: // LaserJet 1018
    case 0x0517: // LaserJet 1000
    case 0x1317: // LaserJet 1005
    case 0x2c17: // LaserJet 1022
    case 0x2d17: // LaserJet 1022n
    case 0x3017: // LaserJet 1022nw
    case 0x5817: // reviewed 600-dpi ZjStream variant
        return true;
    default:
        return false;
    }
}

// A caller that reports no USB identity at all (the LAN SNMP probe) has no PID
// to gate on and keeps the model-name path. Any reported USB identity must
// present a reviewed product ID, so an unknown PID stays locked out.
static bool hp_zjstream_1020_identity_ok(uint16_t vid, uint16_t pid)
{
    return (!vid && !pid) || hp_zjstream_1020_pid(pid);
}

static bool hp_zjstream_1018_identity_ok(uint16_t vid, uint16_t pid)
{
    return (!vid && !pid) || hp_zjstream_1018_pid(pid);
}

// The Pro (P1102/P1566/M1132) and XQX (P1005/P1505) encoders follow the same
// rule: a caller with no USB identity keeps the model-name path, any reported
// identity must present a reviewed product ID. XQX matters most: those models
// need cold-boot firmware that OnePrint cannot deliver, so an unknown PID
// would be fed XQX data it can never render.
static bool hp_zjstream_pro_pid(uint16_t pid)
{
    switch (pid) {
    case 0x002a: // LaserJet Professional P1102
    case 0x102a: // P1102w
    case 0x042a: // reviewed P1102 variant
        return true;
    default:
        return false;
    }
}

static bool hp_xqx_pid(uint16_t pid)
{
    switch (pid) {
    case 0x3d17: // LaserJet P1005
    case 0x3e17: // LaserJet P1006
    case 0x4817: // LaserJet P1007
    case 0x4917: // LaserJet P1008
    case 0x3f17: // LaserJet P1505
    case 0x4017: // LaserJet P1505n
    case 0x3b17: // reviewed XQX variant
    case 0x052a: // reviewed XQX variant
        return true;
    default:
        return false;
    }
}

static bool hp_zjstream_pro_identity_ok(uint16_t vid, uint16_t pid)
{
    return (!vid && !pid) || hp_zjstream_pro_pid(pid);
}

static bool hp_xqx_identity_ok(uint16_t vid, uint16_t pid)
{
    return (!vid && !pid) || hp_xqx_pid(pid);
}

static bool cmd_has_standard_pdl(const char *cmd)
{
    return cmd_has_token(cmd, is_pclxl_tok) || cmd_has_token(cmd, is_ps_tok) ||
           cmd_has_token(cmd, is_pclm_tok) || cmd_has_token(cmd, is_pcl5_tok);
}

// Host-based families by the upstream lists of foo2zjs (DDST, HBPL2, LAVAFLOW,
// OPL, HIPERC), Pantum PL, carps-cups (COMPRESS_CANON=15), Canon UFR II LT,
// and Kyocera KPSL. Only for models whose command set names nothing better.
// The reference's Pantum ZJS branch (hp_zjstream_pro) is deliberately not
// imported: that encoder is bound to MAIN's reviewed USB product IDs.
static const printer_driver_t *match_foo2(uint16_t vid, const char *mfg, const char *name, const char *cmd)
{
    static const char *const ricoh[] = {"SP 111", "SP 112", "SP 201", "SP111", "SP112", "SP201", NULL};
    static const char *const mono[] = {"DocuPrint P205", "DocuPrint M205", "DocuPrint M215", "DocuPrint P215",
        "Phaser 3010", "Phaser 3040", "WorkCentre 3045", "AcuLaser M1400", NULL};
    static const char *const color[] = {"DocuPrint CM205", "DocuPrint CM215", "WorkCentre 6015", "AcuLaser CX17",
        "C1765", NULL};
    static const char *const lava_km[] = {"1600", "1680", "1690", "2490", "2530", "4690", NULL};
    static const char *const lava_xerox[] = {"Phaser 6115", "Phaser 6121", NULL};
    static const char *const hiperc_oki[] = {
        "C301", "C310", "C511", "C810", "C3100", "C3200", "C3300", "C3400", "C3530",
        "C5100", "C5150", "C5200", "C5250", "C5500", "C5600", "C5650", "C5800", NULL,
    };
    static const char *const pantum_pl[] = {
        "P2206", "P2210", "P2506", "P2508", "P2510", "P2512", "P2516", "P2518",
        "M6206", "M6506", "M6508", "M6518", "M6556", "M6606", "M6608", NULL,
    };
    // carps-cups carps.drv COMPRESS_CANON (15) models; L120 and MF3200 use G4 (16) and stay excluded.
    static const char *const carps_canon[] = {
        "MF3110", "MF5630", "MF5650", "MF5730", "MF5750", "MF5770",
        "imageCLASS D300", "imageCLASS D320", "imageCLASS D340", "imageCLASS D383",
        "ICD300", "ICD320", "ICD340", "PC-D300", "PC-D320", "PC-D340", "FAX-L400",
        "LASERCLASS 500", "LC310", "FP-L170", "MF350",
        "L180", "L380", "L390", "L398", "L408S", NULL,
    };
    static const char *const ufrii_lbp6030[] = {
        "LBP6030", "LBP6040", "LBP6018L", "LBP6018W", "LBP6230", NULL,
    };
    static const char *const ufrii_jbig600[] = {
        "LBP151", "LBP161", "LBP162", "LBP251", "LBP252", "LBP253",
        "MF4320", "MF4330", "MF4340", "MF4350", "MF4360", "MF4370", "MF4380", "MF4390",
        "MF4410", "MF4420", "MF4430", "MF4450", "MF4550", "MF4570", "MF4580",
        "MF4710", "MF4720", "MF4730", "MF4750", "MF4770", "MF4780", "MF4870", "MF4880", "MF4890", NULL,
    };
    static const char *const kpsl_kyocera[] = {
        "FS-1040", "FS-1041", "FS-1060", "FS-1061",
        "FS-1020MFP", "FS-1025MFP", "FS-1120MFP", "FS-1125MFP",
        "FS-1220MFP", "FS-1320MFP", "FS-1325MFP", NULL,
    };
    const bool xerox = (!vid || vid == 0x0924 || vid == 0x0550) && (mfg[0] ? has_substr_ci(mfg, "Xerox") : vid);
    const bool epson = (!vid || vid == 0x04b8) && (mfg[0] ? !strncasecmp(mfg, "Epson", 5) : vid);
    const bool dell = (!vid || vid == 0x413c) && (mfg[0] ? !strncasecmp(mfg, "Dell", 4) : vid);
    const bool ric = (!vid || vid == 0x05ca) && (mfg[0] ? !strncasecmp(mfg, "Ricoh", 5) : vid);
    const bool km = (!vid || vid == 0x132b || vid == 0x0686) && (mfg[0] ? has_substr_ci(mfg, "MINOLTA") : vid);
    const bool oki = (!vid || vid == 0x06bc) && (mfg[0] ? !strncasecmp(mfg, "OKI", 3) : vid);
    const bool olivetti = (!vid || vid == 0x0b3c) && (mfg[0] ? !strncasecmp(mfg, "Olivetti", 8) : vid);
    const bool pantum = (!vid || vid == 0x2aef) && (mfg[0] ? !strncasecmp(mfg, "Pantum", 6) : vid);
    const bool canon = (!vid || vid == 0x04a9) && (mfg[0] ? !strncasecmp(mfg, "Canon", 5) : vid);
    const bool kyocera = (!vid || vid == 0x0482) && (mfg[0] ? !strncasecmp(mfg, "Kyocera", 7) : vid);
    if (ric && (any_model(name, ricoh) || has_substr_ci(cmd, "DDST")))
        return &ricoh_ddst_driver;
    if ((xerox || epson || dell) && (any_model(name, color) || (dell && has_substr_ci(name, "1355"))))
        return &xerox_hbpl2_color_driver;
    if ((xerox || epson) && any_model(name, mono))
        return &xerox_hbpl2_driver;
    if (km && has_model_ci(name, "2480"))
        return &km_opl_driver;
    if ((km && any_exact_model(name, lava_km)) || (oki && has_model_ci(name, "C110")) ||
        (xerox && any_exact_model(name, lava_xerox)))
        return &km_lavaflow_driver;
    if ((oki && any_exact_model(name, hiperc_oki)) || (olivetti && has_model_ci(name, "P160")))
        return &oki_hiperc_driver;
    if (pantum && any_exact_model(name, pantum_pl))
        return &pantum_pl_driver;
    if (canon && any_exact_model(name, carps_canon))
        return &canon_carps_driver;
    if (canon && any_exact_model(name, ufrii_lbp6030))
        return &canon_lbp6030_driver;
    if (canon && has_model_ci(name, "MF3010"))
        return &canon_ufrii_jbig_driver;
    if (canon && any_exact_model(name, ufrii_jbig600))
        return &canon_ufrii_jbig600_driver;
    if (kyocera && any_exact_model(name, kpsl_kyocera))
        return &kyocera_kpsl_driver;
    return NULL;
}

// Samsung engines under four brands; the lists are those of SpliX. True when
// the model is known: *out is then its driver. Only drivers MAIN does not
// already ship are selected here: reference branches that return generic-spl2
// or samsung-ml191x-252x are deliberately omitted.
static bool match_qpdl(uint16_t vid, const char *mfg, const char *name, const char *device_id,
                       const printer_driver_t **out)
{
    // SPLC/SPL-C is a separate colour language. Do not let a later model
    // alias select one of the monochrome or legacy QPDL profiles. A device
    // that also exposes IPP-over-USB is handled by the driverless transport
    // in usb_printer.c.
    if (device_id && (has_substr_ci(device_id, "SPLC") || has_substr_ci(device_id, "SPL-C")))
        return false;
    static const char *const v1[] = {"ML-1510", "ML-1520", "ML-1610", "ML-1710", "ML-1740", "ML-1750", "ML-2150",
        "ML-2250", "ML-2251", "ML-2550", "ML-2571", "ML-3471", "ML-3560", NULL};
    static const char *const v3[] = {"ML-166", "ML-1910", "ML-2160", "ML-2161", "ML-2162", "ML-2164", "ML-2166",
        "ML-2167", "ML-2168", "ML-2525", "ML-2580", "ML-3050", "ML-3051",
        "ML-3310", "SCX-320", "SCX-340", "SCX-4600", "SCX-4623", "SCX-5330", "SCX-5530", NULL};
    static const char *const v3_2020[] = {"ML-1865W", "M202", "M207", "M262", "M267", "M282", "M283", "M287", NULL};
    static const char *const scx[] = {"SCX-4100", "SCX-4200", "SCX-4216", "SCX-4300", "SCX-4500", "SCX-4521",
        "SF-565", NULL};
    static const char *const v5[] = {"ML-167", "ML-1860", "ML-1861", "ML-1862", "ML-1865", "ML-1866", NULL};
    static const char *const x1[] = {"Phaser 3115", "Phaser 3116", "Phaser 3120", "Phaser 3121", "Phaser 3130",
        "Phaser 3150", "Phaser 3160", "Phaser 3420", "Phaser 3425", "Phaser 5500", NULL};
    static const char *const x3[] = {"Phaser 3140", "Phaser 3155", NULL};
    static const char *const x2020[] = {"Phaser 3020", "Phaser 3052", "Phaser 3260", "WorkCentre 3025",
        "WorkCentre 3215", "WorkCentre 3225", NULL};
    static const char *const x_other[] = {"WorkCentre 3119", "WorkCentre PE16", "WorkCentre PE114", NULL};
    static const char *const d1[] = {"1100", "1110", NULL};
    static const char *const d3[] = {"B1160", "B1163", "B1165", NULL};
    static const char *const hp2020[] = {"Laser 103", "Laser 107", "Laser 108", "Laser 10x", "Laser MFP 13",
        "Laser 131", "Laser 133", "Laser 135", "Laser 136", "Laser 137", "Laser 138",
        "Laser 1003", "Laser 1008", "Laser MFP 1136", "Laser MFP 1139", "Laser MFP 1188", "LaserJet MFP M433",
        "LaserJet MFP M436", NULL};
    bool samsung = (!vid || vid == 0x04e8) && (mfg[0] ? !strncasecmp(mfg, "Samsung", 7) : vid);
    bool xerox = (!vid || vid == 0x0924) && (mfg[0] ? !strncasecmp(mfg, "Xerox", 5) : vid);
    static const char *const toshiba_lexmark[] = {"STUDIO180S", "STUDIO 180S", "X215", NULL};
    bool toshiba = (!vid || vid == 0x0930) && (mfg[0] ? !strncasecmp(mfg, "Toshiba", 7) : vid);
    bool lexmark = (!vid || vid == 0x043d) && (mfg[0] ? !strncasecmp(mfg, "Lexmark", 7) : vid);
    bool dell = (!vid || vid == 0x413c) && (mfg[0] ? !strncasecmp(mfg, "Dell", 4) : vid);
    bool hp = (!vid || vid == 0x03f0) &&
              (mfg[0] ? !strncasecmp(mfg, "HP", 2) || !strncasecmp(mfg, "Hewlett-Packard", 15) : vid);
    static const char *const color_v1[] = {"CLP-500", "CLP-510", "CLP-550", "Phaser 6100", NULL};
    static const char *const color_v2[] = {"CLP-200", "CLP-300", "CLP-600", "CLX-2160", "CLX-2170", "CLX-3160", "Phaser 6110", NULL};
    static const char *const color_v5[] = {"CLP-310", "CLP-315", "CLP-320", "CLP-325", "CLP-610", "CLX-3170", "CLX-3175", "CLX-3180", "CLX-3185", "1230c", "1235cn", NULL};
    static const char *const color_620[] = {"CLP-360", "CLP-365", "CLP-620", NULL};
    if ((samsung || xerox || dell) && any_model(name, color_620)) { *out = &samsung_qpdl_color620_driver; return true; }
    if ((samsung || xerox) && any_model(name, color_v1)) { *out = &samsung_qpdl_color1_driver; return true; }
    if ((samsung || xerox) && any_model(name, color_v2)) { *out = &samsung_qpdl_color2_driver; return true; }
    if ((samsung || dell) && any_model(name, color_v5)) { *out = &samsung_qpdl_color5_driver; return true; }
    if (hp && has_substr_ci(name, "Neverstop")) { *out = NULL; return true; }
    const printer_driver_t *d = NULL;
    if ((samsung && any_model(name, v3_2020)) || (xerox && any_model(name, x2020)) || (hp && any_model(name, hp2020)))
        d = &samsung_m2020_driver;
    else if ((samsung && any_model(name, scx)) || (xerox && any_model(name, x_other)) ||
             ((toshiba || lexmark) && any_model(name, toshiba_lexmark)))
        d = &samsung_scx4000_driver;
    else if (samsung && any_model(name, v5))
        d = &samsung_qpdl5_driver;
    else if ((samsung && any_model(name, v1)) || (xerox && any_model(name, x1)) || (dell && any_model(name, d1)))
        d = &samsung_qpdl1_driver;
    else if ((samsung && any_model(name, v3)) || (xerox && any_model(name, x3)) || (dell && any_model(name, d3)))
        d = &samsung_qpdl3_driver;
    else if (*out && device_id && has_substr_ci(device_id, "SPLV3"))  // CID:SA_SPLV3_BW of the M2020 generation
        d = &samsung_m2020_driver;
    else
        return false;
    *out = d;
    return true;
}

static const printer_driver_t *match_by_cmd(uint16_t vid, uint16_t pid, const char *mfg, const char *cmd)
{
    const printer_driver_t *brother = &brother_7360_driver;
    bool brother_mfg = mfg[0] && !strcasecmp(mfg, brother->usb_mfg);
    bool samsung_mfg = (vid == 0x04e8 && (!mfg[0] || !strncasecmp(mfg, "Samsung", 7))) ||
                       (!vid && mfg[0] && !strncasecmp(mfg, "Samsung", 7));
    bool hp_mfg = (vid == 0x03f0 && (!mfg[0] || !strncasecmp(mfg, "Hewlett-Packard", 15) || !strncasecmp(mfg, "HP", 2))) ||
                  (!vid && mfg[0] && (!strncasecmp(mfg, "Hewlett-Packard", 15) || !strncasecmp(mfg, "HP", 2)));
    bool canon_mfg = (vid == 0x04a9 && (!mfg[0] || !strncasecmp(mfg, "Canon", 5))) ||
                     (!vid && mfg[0] && !strncasecmp(mfg, "Canon", 5));
    bool pantum_mfg = (vid == 0x2aef && (!mfg[0] || !strncasecmp(mfg, "Pantum", 6))) ||
                      (!vid && mfg[0] && !strncasecmp(mfg, "Pantum", 6));
    bool kyocera_mfg = (vid == 0x0482 && (!mfg[0] || !strncasecmp(mfg, "Kyocera", 7))) ||
                       (!vid && mfg[0] && !strncasecmp(mfg, "Kyocera", 7));
    if (((vid == brother->usb_vid && (!mfg[0] || brother_mfg)) || (!vid && brother_mfg)) &&
        cmd_has_token(cmd, is_hbp_tok))
        return &generic_brlaser_driver;
    // Colour CAPT (4-plane C3PL) is not the mono CAPT stream. With a standard
    // PDL advertised, let the generic PDL branches below choose; without one
    // the printer stays unmatched (handled at the identity level as well).
    if (canon_mfg && cmd_has_token(cmd, is_capt_tok) && vid == 0x04a9 && is_color_capt_pid(pid)) {
        if (cmd_has_token(cmd, is_pclxl_tok))
            return &generic_pclxl_color_driver;
        if (cmd_has_token(cmd, is_ps_tok))
            return &generic_ps_driver;
        if (cmd_has_token(cmd, is_pclm_tok))
            return &generic_pclm_driver;
        if (cmd_has_token(cmd, is_pcl5_tok))
            return &generic_pcl5e_driver;
        return NULL;
    }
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
    if (cmd_has_token(cmd, is_escp2_tok))
        return &epson_escp2_driver;
    if (cmd_has_token(cmd, is_pclxl_tok))
        return &generic_pclxl_driver;
    if (cmd_has_token(cmd, is_ps_tok))
        return &generic_ps_driver;
    if (cmd_has_token(cmd, is_pclm_tok))
        return &generic_pclm_driver;
    if (cmd_has_token(cmd, is_pcl5_tok))
        return &generic_pcl5e_driver;
    if (cmd_has_token(cmd, is_lavaflow_tok))
        return &km_lavaflow_driver;
    if (cmd_has_token(cmd, is_hiperc_tok))
        return &oki_hiperc_driver;
    if (kyocera_mfg && cmd_has_token(cmd, is_kpsl_tok))
        return &kyocera_kpsl_driver;
    if (pantum_mfg && cmd_has_token(cmd, is_pl_tok))
        return &pantum_pl_driver;
    if (cmd_has_token(cmd, is_spl_tok) || (samsung_mfg && cmd_has_token(cmd, is_gdi_tok)))
        return &generic_spl2_driver;
    if (hp_mfg && hp_zjstream_1018_pid(pid) && cmd_has_token(cmd, is_acl_tok))
        return &hp_zjstream_1018_driver;
    if (hp_mfg && hp_zjstream_1020_identity_ok(vid, pid) && cmd_has_token(cmd, is_acl_tok))
        return &hp_zjstream_driver;
    if (hp_mfg && hp_xqx_identity_ok(vid, pid) && cmd_has_token(cmd, is_xqx_tok))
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
    if (vid == 0x04b8 && pid == 0x00a8) {
        char mfg[32], mdl[64], cmd[128];
        if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof mfg) ||
            !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof mdl) ||
            !device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
            return NULL;
        if (same_model(without_prefix(mdl, "EPSON "), "L1110"))
            return !strcasecmp(mfg, "EPSON") && cmd_has_token(cmd, is_escpr1_tok)
                       ? &epson_l1110_driver : NULL;
    }
    // The observed series strings are shared. TSP is not a global TSPL alias.
    if ((vid == 0x353d && pid == 0x121a) || (vid == 0x04a9 && pid == 0x2774)) {
        char mfg[32], mdl[64], cmd[128];
        if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof mfg) ||
            !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof mdl) ||
            !device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
            return NULL;
        if (vid == 0x353d)
            return !strcasecmp(mfg, "AiYin") && !strcasecmp(mdl, "T300") &&
                   (!strcasecmp(cmd, "TSP") || !strcasecmp(cmd, "TSPL") || !strcasecmp(cmd, "TSPL2"))
                       ? &aiyin_t300_driver : NULL;
        const char *mf4700 = without_prefix(mdl, "Canon ");
        if (same_model(mf4700, "MF4700") || !strcasecmp(mf4700, "MF4700 Series XPS"))
            return !strcasecmp(mfg, "Canon") && cmd_has_token(cmd, is_lipslx_tok) && cmd_has_token(cmd, is_cpca_tok)
                       ? &canon_ufrii_jbig600_driver : NULL;
        // Individual MF47xx model names retain their existing match below.
    }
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
    // PIDs 0330 and 0045 are each shared by several models of one HBP family.
    // As for the MFC-7380, a PID alone must never pick the page set-up: check
    // the identity and require the exact HBP command-set token.
    const printer_driver_t *hbp2260 = &brother_hbp2260_driver;
    const printer_driver_t *hl2240 = &brother_hl2240_driver;
    if (vid == hbp2260->usb_vid && (pid == hbp2260->usb_pid || pid == hl2240->usb_pid)) {
        bool y2014 = pid == hbp2260->usb_pid;
        char mfg[32], mdl[64], cmd[128];
        if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof mfg) ||
            !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof mdl) ||
            !device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
            return NULL;
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        if (mfg[0] && strcasecmp(mfg, "Brother"))
            return NULL;
        name = without_prefix(name, "Brother ");
        const char *const *models = y2014 ? brother_y2014 : brother_y2010;
        size_t count = y2014 ? sizeof brother_y2014 / sizeof *brother_y2014
                             : sizeof brother_y2010 / sizeof *brother_y2010;
        if (name[0] && !brother_in_family(name, models, count))
            return NULL;
        return cmd_has_token(cmd, is_hbp_tok) ? (y2014 ? hbp2260 : hl2240) : NULL;
    }
    // Shared Epson USB IDs alone cannot distinguish dot matrix from inkjet.
    const printer_driver_t *lq = &epson_lq630k_driver;
    if (vid == lq->usb_vid && (pid == lq->usb_pid || pid == 0x006a)) {
        char mfg[32], mdl[64], cmd[128];
        if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof mfg) ||
            !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof mdl) ||
            !device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
            return NULL;
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        const char *want_lq = pid == 0x006a ? "LQ-730KII" : lq->usb_mdl;
        if (same_model(without_prefix(name, "EPSON "), want_lq))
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
        // HP LaserJet 1020 (03f0:2b17) supports 1200x600 bpp=2 HD; 1018/1022
        // family PIDs stay on the 600-dpi 1-bpp ZjStream profile.
        if (hp_zjstream_1020_pid(pid))
            return &hp_zjstream_driver;
        if (hp_zjstream_1018_pid(pid))
            return &hp_zjstream_1018_driver;
        if (hp_zjstream_pro_pid(pid))
            return &hp_zjstream_pro_driver;
        if (hp_xqx_pid(pid))
            return &hp_xqx_driver;
    }
    // New driver families merged from the reference bridge. These lookups sit
    // after MAIN's reviewed VID/PID branches and before the table scan, so
    // they only claim identities MAIN did not already handle.
    if (vid == 0x04e8) {
        if (pid == 0x3469)
            return &samsung_m2020_driver;                    // M2070
        if (pid == 0x330f || pid == 0x344f)
            return &samsung_qpdl3_driver;                    // ML-2160, SCX-3400
    }
    if (vid == 0x0482) {
        if (pid == 0x0493 || pid == 0x0494 || pid == 0x0497 || pid == 0x0498 ||
            pid == 0x0499 || pid == 0x049a || pid == 0x04fd || pid == 0x04fe ||
            pid == 0x04ff || pid == 0x0500 || pid == 0x0501)
            return &kyocera_kpsl_driver;
    }
    if (vid == 0x04a9) {
        if (is_color_capt_pid(pid)) {
            char c_cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", c_cmd, sizeof(c_cmd)) ||
                !cmd_has_standard_pdl(c_cmd))
                return NULL;
        }
        if (pid == 0x10d3 || pid == 0x1840)
            return &generic_urf_ippusb_driver;
        if (pid == 0x260a || pid == 0x2617 || pid == 0x262b || pid == 0x2636) // CAPT v1 SCoA
            return &canon_capt_v1_driver;
        if (pid == 0x2795 || pid == 0x2796)
            return &canon_lbp6030_driver;
        if (pid == 0x2759)
            return &canon_ufrii_jbig_driver;
    }
    if (vid == 0x04b8) {
        if (pid == 0x0081) // Epson L805 Series, ESC/P-R
            return &epson_escpr_driver;
        if (pid == 0x1142)
            return &epson_l3110_urf_driver;
        if (pid == 0x1143)
            return &epson_l3150_urf_driver;
        if (pid == 0x118a)
            return &epson_l3250_urf_driver;
        if (pid == 0x1135)
            return &epson_l4168_urf_driver;
        if (pid == 0x118e)
            return &epson_l4268_urf_driver;
        if (pid == 0x08d1 || pid == 0x08d2)
            return &epson_escp2_driver;                      // L220/L360, L365 Series
    }
    if (vid == 0x03f0) {
        if (pid == 0x6417 || pid == 0x6617) // HP LaserJet 5200 / 5200L, PCL-XL
            return &generic_pclxl_driver;
        if (pid == 0x0b2a || pid == 0x112a || pid == 0x122a) // CP 1025 / CP1025 / CP1025nw
            return &hp_cp1025_color_driver;
        if (pid == 0x3a17 || pid == 0x2e17 || pid == 0x4717) // CLJ 1600, 2600n, CP1215
            return &hp_clj2600_driver;
        if (pid == 0x1853) {
            char vendor[32], model[80];
            if (!device_id_field(device_id, "MFG", "MANUFACTURER", vendor, sizeof vendor) ||
                !device_id_field(device_id, "MDL", "MODEL", model, sizeof model) ||
                (*model && !deskjet_2700_model(model)) ||
                (*vendor && strcasecmp(vendor, "HP") && strcasecmp(vendor, "Hewlett-Packard") &&
                 strcasecmp(vendor, "Hewlett Packard"))) return NULL;
            return &hp_deskjet_2700_driver;
        }
        if (pid == 0x0774)
            return &hp_laserjet_tank_260x_driver;
        if (pid == 0x8f2a)
            return &hp_m15w_driver;
        if (pid == 0x8c4a || pid == 0xe82a || pid == 0xf22a || pid == 0xf32a || pid == 0xc02a) {
            // HP Laser 103/107/108, MFP 131-138, MFP M433 share the Samsung
            // M2020 QPDL v3 engine; Neverstop stays unmatched.
            char h_mdl[64];
            if (!device_id_field(device_id, "MDL", "MODEL", h_mdl, sizeof(h_mdl)))
                return NULL;
            const char *h_name = h_mdl[0] ? h_mdl : usb_product ? usb_product : "";
            if (has_substr_ci(h_name, "Neverstop"))
                return NULL;
            // Laser 107 and MFP 136 have an explicit QPDL/SPL identity in
            // the reviewed profile. Select the dedicated JBIG1 framing for
            // those exact names. Other members retain the broader M2020
            // route until their model-specific stream is reviewed.
            char h_cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", h_cmd, sizeof(h_cmd)))
                return NULL;
            bool explicit_qpdl = has_substr_ci(h_cmd, "QPDL") || has_substr_ci(h_cmd, "SPL");
            if (explicit_qpdl &&
                (has_model_ci(h_name, "Laser 107") || has_model_ci(h_name, "Laser MFP 136")))
                return &hp_qpdl3_jbig1_driver;
            return &samsung_m2020_driver;
        }
    }
    for (int i = 0; printer_drivers[i]; i++)
        if (printer_drivers[i] != lq && printer_drivers[i] != &hp_m153_m154_driver && printer_drivers[i] != &hp_m125_m126_driver &&
            printer_drivers[i] != &hp_laser_mfp_1136_driver && printer_drivers[i] != &hp_deskjet1110_driver &&
            printer_drivers[i] != &hp_m126a_urf_driver &&
            // Bench-reference encoders are never auto-selected; the M126a URF
            // profile shares 03f0:222a and must not preempt MAIN's PCLm path.
            printer_drivers[i] != &samsung_m2070_ref_driver && printer_drivers[i] != &samsung_ml2160_ref_driver &&
            printer_drivers[i] != &samsung_scx3400_ref_driver && printer_drivers[i] != &hp_qpdl3_jbig1_driver &&
            printer_drivers[i] != &brother_dcp7080_ref_driver &&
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
        if (brother_model(name, "MFC-7380")) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd) ||
                !cmd_has_token(cmd, is_hbp_tok))
                return NULL;
            return &brother_7380_driver;
        }
        if (brother_model(name, "MFC-7360"))
            return brother;
        if (brother_in_family(name, brother_y2014, sizeof brother_y2014 / sizeof *brother_y2014)) {
            // The 2014 page set-up is claimed only for a device that declares
            // HBP itself: a GDI-only identity fails instead of being fed a
            // stream it cannot render.
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd) ||
                !cmd_has_token(cmd, is_hbp_tok))
                return NULL;
            return &brother_hbp2260_driver;
        }
        if (brother_in_family(name, brother_y2010, sizeof brother_y2010 / sizeof *brother_y2010))
            return &brother_hl2240_driver;
        if (brother_in_family(name, brother_hbp_only, sizeof brother_hbp_only / sizeof *brother_hbp_only))
            return &generic_brlaser_driver;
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
            return &generic_brlaser_driver;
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
            return &generic_brlaser_driver;
        }
        if (lenovo_mfg && (!vid || vid == 0x17ef || vid == 0x04f9) && same_model(name, "LJ2205")) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd) ||
                !cmd_has_token(cmd, is_hbp_tok))
                return NULL;
            return &generic_brlaser_driver;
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
        // Colour CAPT (C3PL) profiles are not the mono CAPT stream: accept
        // only a model that advertises a standard PDL instead.
        if (is_color_capt_model(lbp)) {
            char c_cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", c_cmd, sizeof(c_cmd)) ||
                !cmd_has_standard_pdl(c_cmd))
                return NULL;
            if (cmd_has_token(c_cmd, is_pclxl_tok))
                return &generic_pclxl_color_driver;
            if (cmd_has_token(c_cmd, is_ps_tok))
                return &generic_ps_driver;
            if (cmd_has_token(c_cmd, is_pclm_tok))
                return &generic_pclm_driver;
            if (cmd_has_token(c_cmd, is_pcl5_tok))
                return &generic_pcl5e_driver;
        }
        if (has_substr_ci(lbp, "LBP6030") || has_substr_ci(lbp, "LBP6040") ||
            has_substr_ci(lbp, "LBP6018L") || has_substr_ci(lbp, "LBP6018w") ||
            has_substr_ci(lbp, "LBP6230"))
            return &canon_lbp6030_driver;
        if (has_model_ci(lbp, "LBP-800") || has_model_ci(lbp, "LBP800") ||
            has_model_ci(lbp, "LBP-810") || has_model_ci(lbp, "LBP810") ||
            has_model_ci(lbp, "LBP-1120") || has_model_ci(lbp, "LBP1120") ||
            has_model_ci(lbp, "LBP-1210") || has_model_ci(lbp, "LBP1210") ||
            has_model_ci(lbp, "LBP-3200") || has_model_ci(lbp, "LBP3200"))
            return &canon_capt_v1_driver;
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
        if (hp_zjstream_pro_identity_ok(vid, pid) &&
            (has_substr_ci(name, "P1102") || has_substr_ci(name, "P1106") || has_substr_ci(name, "P1108") ||
             has_substr_ci(name, "P1566") || has_substr_ci(name, "P1606") ||
             has_substr_ci(name, "M1132") || has_substr_ci(name, "M1136")))
            return &hp_zjstream_pro_driver;
        // PID-bound like the branch above: a name alone cannot unlock it
        // unless the caller reports no USB identity at all.
        if (hp_zjstream_1020_identity_ok(vid, pid) && has_substr_ci(name, "LaserJet 1020"))
            return &hp_zjstream_driver;
        if (hp_zjstream_1018_identity_ok(vid, pid) &&
            (has_substr_ci(name, "LaserJet 1018") || has_substr_ci(name, "LaserJet 1022") ||
             has_substr_ci(name, "LaserJet 1000") || has_substr_ci(name, "LaserJet 1005") ||
             has_substr_ci(name, "M1319")))
            return &hp_zjstream_1018_driver;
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
    // Retail 2722 normally reports DeskJet 2700 series. Outside the known
    // PID, require both the exact HP identity and IPP/PWG language evidence.
    if ((vid == 0x03f0 || (!vid && !pid && *mfg)) &&
        (!*mfg || !strcasecmp(mfg, "HP") || !strcasecmp(mfg, "Hewlett-Packard") ||
         !strcasecmp(mfg, "Hewlett Packard"))) {
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        if (deskjet_2700_model(name)) {
            char cmd[128];
            return device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd) &&
                   cmd_has_token(cmd, is_dj_pwg_tok) ? &hp_deskjet_2700_driver : NULL;
        }
    }
    // HP DeskJet 1110 / 1210 family: PCL3GUI2 colour at 600 dpi. The 1210
    // USB PID varies by regional/revision build, so its HP model identity and
    // PCL3GUI command set are both required before reusing this encoder.
    static const char *const hp1110_models[] = {
        "DeskJet 1110", "DeskJet 1111", "DeskJet 1112",
        "DeskJet Ink Advantage 1110", "DeskJet Ink Advantage 1115", "DeskJet Ink Advantage 1118",
        "DeskJet 1200", "DeskJet 1210", "DeskJet 1211", "DeskJet 1212",
        "DeskJet Ink Advantage 1200", "DeskJet Ink Advantage 1210", "DeskJet Ink Advantage 1211", "DeskJet Ink Advantage 1212",
        // DeskJet 2130/2135 use the same PCL3GUI host-raster family. Keep
        // the model allow-list explicit because generic PCL3GUI identities
        // can describe other HP inkjets with different geometry.
        "DeskJet 2130", "DeskJet 2131", "DeskJet 2132", "DeskJet 2134", "DeskJet 2135",
        "DeskJet Ink Advantage 2130", "DeskJet Ink Advantage 2131", "DeskJet Ink Advantage 2132",
        "DeskJet Ink Advantage 2135", "DeskJet Ink Advantage 2136", "DeskJet Ink Advantage 2138",
    };
    bool hp_dj1110_pid = vid == hp_deskjet1110_driver.usb_vid && pid == hp_deskjet1110_driver.usb_pid;
    if ((vid == 0x03f0 && (!mfg[0] || hp_mfg)) || (!vid && !pid && hp_mfg)) {
        const char *name = mdl[0] ? mdl : vid == 0x03f0 && usb_product ? usb_product : "";
        name = without_prefix(without_prefix(name, "HP "), "Hewlett-Packard ");
        if ((hp_dj1110_pid && !name[0]) ||
            same_model_list(name, hp1110_models, sizeof(hp1110_models) / sizeof(*hp1110_models))) {
            char cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
                return NULL;
            if (!cmd[0] || cmd_has_token(cmd, is_pcl3gui_tok))
                return &hp_deskjet1110_driver;
        }
    }
    // Epson ESC/P2 inkjet family (reference table), only when the command set
    // does not already name ESCR-P and the model is one of the listed ones.
    bool epson_mfg = mfg[0] && !strncasecmp(mfg, "Epson", 5);
    if ((vid == 0x04b8 && (!mfg[0] || epson_mfg)) || (!vid && epson_mfg)) {
        char e_cmd[128];
        if (!device_id_field(device_id, "CMD", "COMMAND SET", e_cmd, sizeof(e_cmd)))
            return NULL;
        if (!e_cmd[0] || !cmd_has_token(e_cmd, is_escpr_tok)) {
            const char *ename = mdl[0] ? mdl : vid == 0x04b8 && usb_product ? usb_product : "";
            static const char *const escp2_l[] = {
                "L110", "L111", "L120", "L130", "L132", "L210", "L211", "L220", "L222",
                "L300", "L301", "L310", "L312", "L313", "L350", "L355", "L360", "L362", "L365", "L366",
                "L380", "L382", "L383", "L385", "L455", "L456", "L550", "L555", "L565", "L566", NULL,
            };
            if (any_exact_model(ename, escp2_l))
                return &epson_escp2_driver;
        }
    }
    // HP colour ZjStream / PCL-XL model names (reference list), only drivers
    // MAIN did not already ship.
    if ((vid == 0x03f0 && (!mfg[0] || hp_mfg)) || (!vid && hp_mfg)) {
        const char *name = mdl[0] ? mdl : vid == 0x03f0 && usb_product ? usb_product : "";
        if (has_substr_ci(name, "CP1025") || has_substr_ci(name, "CP 1025"))
            return &hp_cp1025_color_driver;
        if (has_substr_ci(name, "Color LaserJet 1600") || has_substr_ci(name, "Color LaserJet 2600") ||
            has_substr_ci(name, "CP1215") || has_substr_ci(name, "CP1217"))
            return &hp_clj2600_driver;
        if (has_substr_ci(name, "LaserJet Tank MFP 260"))
            return &hp_laserjet_tank_260x_driver;
    }
    if ((vid == 0x03f0 && pid == 0x0c17 && (!mfg[0] || hp_mfg)) ||
        (((vid == 0x03f0 && (!mfg[0] || hp_mfg)) || (!vid && !pid && hp_mfg)) &&
         hp_lj1010_model(mdl[0] ? mdl : (vid == 0x03f0 && usb_product ? usb_product : "")))) {
        const char *lj_name = mdl[0] ? mdl : (vid == 0x03f0 && usb_product ? usb_product : "");
        if ((!lj_name[0] && vid == 0x03f0 && pid == 0x0c17) || hp_lj1010_model(lj_name)) {
            char lj_cmd[128];
            if (!device_id_field(device_id, "CMD", "COMMAND SET", lj_cmd, sizeof(lj_cmd)))
                return NULL;
            if ((!lj_cmd[0] && vid == 0x03f0 && pid == 0x0c17) ||
                ((cmd_has_token(lj_cmd, is_dwpcl_tok) || cmd_has_token(lj_cmd, is_pclxl_tok)) &&
                 !cmd_has_token(lj_cmd, is_pcl3gui_tok)))
                return &generic_pclxl_driver;
        }
    }
    for (int i = 0; printer_drivers[i] && mdl[0]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        // Canon's model-only profiles have an unknown PID and thus usb_vid=0,
        // but their manufacturer's known VID must still constrain the match.
        uint16_t expected_vid = d->usb_vid;
        if (!expected_vid && d->usb_mfg && !strcasecmp(d->usb_mfg, canon->usb_mfg))
            expected_vid = canon->usb_vid;
        if (d != &hp_deskjet_2700_driver && d != &epson_l1110_driver && d != &aiyin_t300_driver && d != &brother_hbp2260_driver && d != &brother_hl2240_driver && d != m7380 && d != lq &&
            d != brother && d != brother_ps && d != canon && d != &canon_g1010_driver &&
            d != hp_color && d != hp_mono && d != &samsung_ml1915_driver && d != &samsung_ml191x_252x_driver &&
            d != &dell_b1163_driver && d != &xerox_phaser_3140_driver &&
            d != &hp_laser_mfp_1136_driver && d != &hp_deskjet1110_driver &&
            // Bench-reference encoders never match automatically.
            d != &samsung_m2070_ref_driver && d != &samsung_ml2160_ref_driver &&
            d != &samsung_scx3400_ref_driver && d != &hp_qpdl3_jbig1_driver &&
            d != &brother_dcp7080_ref_driver &&
            // New URF profiles keep MAIN's existing non-match when a different
            // PID is reported for the same model string.
            (d != &epson_l3110_urf_driver || !vid || !pid || pid == 0x1142) &&
            (d != &epson_l3150_urf_driver || !vid || !pid || pid == 0x1143) &&
            (d != &epson_l3250_urf_driver || !vid || !pid || pid == 0x118a) &&
            (d != &epson_l4168_urf_driver || !vid || !pid || pid == 0x1135) &&
            (d != &epson_l4268_urf_driver || !vid || !pid || pid == 0x118e) &&
            // usb_mdl names the classic, Pro and XQX families: keep all three
            // USB-identity bound unless the caller reports no USB identity at
            // all (LAN probe).
            (d != &hp_zjstream_driver || (!vid && !pid)) &&
            (d != &hp_zjstream_1018_driver || (!vid && !pid)) &&
            (d != &hp_zjstream_pro_driver || (!vid && !pid)) &&
            (d != &hp_xqx_driver || (!vid && !pid)) && d->usb_mdl &&
            (!vid || !expected_vid || expected_vid == vid) && same_model(d->usb_mdl, mdl) &&
            (!mfg[0] || !d->usb_mfg || !strcasecmp(d->usb_mfg, mfg)))
            return d;
    }
    char cmd[128];
    if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
        return NULL;
    const printer_driver_t *d = cmd[0] ? match_by_cmd(vid, pid, mfg, cmd) : NULL;
    // Brother inkjets also advertise HBP (e.g. DCP-J100: HBP,BRPJL).
    // Reject only the laser fallback. Keep independent IPP and RAW paths.
    if (d == &generic_brlaser_driver) {
        const char *name = without_prefix(mdl[0] ? mdl : usb_product ? usb_product : "", "Brother ");
        if ((vid == 0x04f9 && pid == 0x02fc) ||
            !strncasecmp(name, "DCP-J", 5) || !strncasecmp(name, "MFC-J", 5) ||
            // Brother DCP-T/MFC-T are host-rendered inkjets. They must stay
            // unmatched here so the signed server CUPS route can render them.
            !strncasecmp(name, "DCP-T", 5) || !strncasecmp(name, "MFC-T", 5))
            return NULL;
    }
    if (d == &generic_pclxl_driver) {
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        if (has_substr_ci(name, "color") || has_substr_ci(name, "colour"))
            d = &generic_pclxl_color_driver;
    }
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
    // HP 03f0:222a M126a URF profile, only when no PCLm M125/M126 path
    // claimed the identity above.
    if (vid == 0x03f0 && pid == 0x222a &&
        (!mfg[0] || !strncasecmp(mfg, "Hewlett-Packard", 15) || !strncasecmp(mfg, "HP", 2))) {
        const char *name = mdl[0] ? mdl : usb_product ? usb_product : "";
        if (!(has_model_ci(name, "M125") || has_substr_ci(name, "M126nw")))
            return &hp_m126a_urf_driver;
    }
    // Reference host-based/model fallbacks, only when MAIN's own command-set
    // matching and Gutenprint fallbacks selected nothing.
    const char *eff_name = mdl[0] ? mdl : vid && usb_product ? usb_product : "";
    const printer_driver_t *fallback = match_foo2(vid, mfg, eff_name, cmd);
    if (fallback)
        return fallback;
    if (match_qpdl(vid, mfg, eff_name, device_id, &fallback))
        return fallback;
    return NULL;
}

// IVEC alone does not imply IPP, PWG raster or an available scanner.
bool printer_g3030_ipp(uint16_t vid, uint16_t pid, const char *device_id)
{
    char mfg[32], mdl[64], cmd[128];
    return vid == 0x04a9 && pid == 0x1105 &&
           device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof mfg) &&
           device_id_field(device_id, "MDL", "MODEL", mdl, sizeof mdl) &&
           device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd) &&
           !strcasecmp(mfg, "Canon") && same_model(without_prefix(mdl, "Canon "), "G3030") &&
           !strcasecmp(cmd, "IVEC");
}

static bool is_ipp_raster_tok(const char *t, size_t len)
{
    return tok_eq(t, len, "PWG_RASTER") || tok_eq(t, len, "PWGRaster") ||
           tok_eq(t, len, "PWG-Raster") || tok_eq(t, len, "URF") ||
           tok_eq(t, len, "AppleRaster") || tok_eq(t, len, "IPP") ||
           is_pclm_tok(t, len);
}

static bool hp_m28_m31_model(const char *name)
{
    name = without_prefix(without_prefix(name, "HP "), "Hewlett-Packard ");
    name = without_prefix(without_prefix(name, "LaserJet Professional "), "LaserJet Pro ");
    name = without_prefix(name, "LaserJet ");
    name = without_prefix(name, "MFP ");
    static const char *const models[] = {
        "M28-M31", "M28/M31", "M28", "M29", "M30", "M31",
        "M28a", "M28w", "M29a", "M29w", "M30a", "M30w", "M31w",
    };
    return same_model_list(name, models, sizeof(models) / sizeof(models[0]));
}

// HP LaserJet MFP M28-M31 family (including M30a, USB 03f0:bf2a) exposes
// standard IPP-over-USB 7/1/4 and only accepts 300-dpi monochrome URF/PWG/PCLm
// rasters, so it must negotiate capabilities via generic-ipp-usb rather than
// sending unnegotiated 600-dpi sRGB PWG raster.
bool printer_hp_m28_m31_ipp(uint16_t vid, uint16_t pid, const char *device_id, const char *usb_product)
{
    if (vid != 0x03f0 || pid != 0xbf2a)
        return false;
    char mfg[32], mdl[64], cmd[128];
    if (!device_id_field(device_id, "MFG", "MANUFACTURER", mfg, sizeof mfg) ||
        !device_id_field(device_id, "MDL", "MODEL", mdl, sizeof mdl) ||
        !device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof cmd))
        return false;
    if (mfg[0] && strcasecmp(mfg, "HP") && strcasecmp(mfg, "Hewlett-Packard") &&
        strcasecmp(mfg, "Hewlett Packard"))
        return false;
    const char *name = mdl[0] ? mdl : (usb_product ? usb_product : "");
    if (!hp_m28_m31_model(name))
        return false;
    bool no_id = !device_id || !device_id[0];
    return no_id ? !cmd[0] : cmd_has_token(cmd, is_ipp_raster_tok);
}

const printer_driver_t *printer_driver_match(uint16_t vid, uint16_t pid, const char *device_id)
{
    return printer_driver_match_usb(vid, pid, device_id, NULL);
}

// True when the device's command set names GDI (a host-rendered printer).
bool printer_reports_gdi(const char *device_id)
{
    char cmd[128];
    // A truncated command set is not evidence of anything.
    if (!device_id_field(device_id, "CMD", "COMMAND SET", cmd, sizeof(cmd)))
        return false;
    return cmd_has_token(cmd, is_gdi_tok);
}

// How the chosen driver matched: "usb-id" (exact VID:PID), "device-id"
// (IEEE-1284 model), "protocol" (generic PDL token), "vendor-model", or "none".
const char *printer_driver_match_kind(const printer_driver_t *d, uint16_t vid, uint16_t pid,
                                      const char *device_id, const char *usb_product)
{
    if (!d)
        return "none";
    if (vid && d->usb_vid == vid && d->usb_pid == pid)
        return "usb-id";
    char mdl[64] = "";
    if (!device_id_field(device_id, "MDL", "MODEL", mdl, sizeof(mdl)))
        mdl[0] = 0;
    const char *name = mdl[0] ? mdl : (vid && vid == d->usb_vid && usb_product ? usb_product : "");
    if (d->usb_mdl && name[0] && same_model(d->usb_mdl, name))
        return "device-id";
    if (!d->usb_vid)
        return "protocol";
    return "vendor-model";
}
