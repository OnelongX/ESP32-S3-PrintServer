// Helpers shared by every printer driver (printer_driver.h).
#include "printer_driver.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdatomic.h>

static atomic_int s_preferred_dpi = 600;

int printer_preferred_dpi(void)
{
    return atomic_load(&s_preferred_dpi);
}

void printer_set_preferred_dpi(int dpi)
{
    if (dpi == 300 || dpi == 600)
        atomic_store(&s_preferred_dpi, dpi);
}

int printer_driver_default_dpi(const printer_driver_t *d)
{
    int dpi = printer_preferred_dpi();
    if (!d || d->nresolutions <= 0)
        return 0;
    if (printer_driver_has_dpi(d, dpi))
        return dpi;
    int alternate = dpi == 300 ? 600 : 300;
    return printer_driver_has_dpi(d, alternate) ? alternate : d->resolutions[d->nresolutions - 1];
}

int printer_driver_paper_for(const printer_driver_t *d, int width_px, int height_px, int dpi)
{
    // 1/100 mm; e.g. a Letter page (279.4 mm) is closer to Letter than to A4 (297 mm)
    int edge = d->landscape_raster && width_px > height_px ? width_px : height_px;
    long h = (long)edge * 2540 / dpi;
    int best = 0;
    for (int i = 1; i < d->npapers; i++)
        if (labs(d->papers[i].height - h) < labs(d->papers[best].height - h))
            best = i;
    return best;
}

// Epson EcoTank, WorkForce and Expression inkjet duplexers do not carry a
// trailing 'D' letter in MDL (e.g. L4168, L4268, L6270, ET-2850, WF-2850,
// XP-4200, M2140). Match the upstream epson-inkjet-printer-escpr duplex families.
static bool epson_inkjet_duplex(const char *mdl, size_t len)
{
    char buf[64];
    if (len >= sizeof(buf))
        len = sizeof(buf) - 1;
    memcpy(buf, mdl, len);
    buf[len] = 0;
    const char *p = buf;
    while (*p == ' ')
        p++;
    if (!strncasecmp(p, "EPSON ", 6))
        p += 6;
    while (*p == ' ')
        p++;

    const char *num_s = NULL;
    enum { FAM_NONE, FAM_L, FAM_ET, FAM_M, FAM_WF, FAM_XP, FAM_ART } fam = FAM_NONE;
    if ((p[0] == 'L' || p[0] == 'l') && isdigit((unsigned char)p[1])) {
        fam = FAM_L;
        num_s = p + 1;
    } else if (!strncasecmp(p, "ET-", 3) && isdigit((unsigned char)p[3])) {
        fam = FAM_ET;
        num_s = p + 3;
    } else if ((p[0] == 'M' || p[0] == 'm') && isdigit((unsigned char)p[1])) {
        fam = FAM_M;
        num_s = p + 1;
    } else if (!strncasecmp(p, "WF-", 3) && isdigit((unsigned char)p[3])) {
        fam = FAM_WF;
        num_s = p + 3;
    } else if (!strncasecmp(p, "XP-", 3) && isdigit((unsigned char)p[3])) {
        fam = FAM_XP;
        num_s = p + 3;
    } else if (!strncasecmp(p, "Artisan ", 8) && isdigit((unsigned char)p[8])) {
        fam = FAM_ART;
        num_s = p + 8;
    }
    if (!num_s)
        return false;
    int num = 0;
    while (isdigit((unsigned char)*num_s) && num < 100000)
        num = num * 10 + (*num_s++ - '0');

    switch (fam) {
    case FAM_L:
        return (num >= 4160 && num <= 4169) || (num >= 4260 && num <= 4269) ||
               (num >= 4360 && num <= 4369) || (num >= 6160 && num <= 6599) ||
               num == 14150 || (num >= 15150 && num <= 15199);
    case FAM_ET:
        return (num >= 2750 && num <= 2769) || (num >= 2850 && num <= 2859) ||
               (num >= 2980 && num <= 2989) || (num >= 3700 && num <= 3999) ||
               (num >= 4750 && num <= 4999) || (num >= 5150 && num <= 5999) ||
               (num >= 8500 && num <= 8559) || (num >= 15000 && num <= 16699);
    case FAM_M:
        return (num >= 1140 && num <= 1199) || (num >= 2140 && num <= 2199) ||
               (num >= 3140 && num <= 3199) || (num >= 15140 && num <= 15199);
    case FAM_WF:
        return num >= 2650 && num != 2810 && num != 2910;
    case FAM_XP:
        return (num >= 600 && num <= 999) || (num >= 4100 && num <= 9999) || num == 15000;
    case FAM_ART:
        return num >= 700 && num <= 899;
    default:
        return false;
    }
}

// The model's duplexer is marked with a D after the model number (HL-2260D,
// DCP-7080D, MFC-7480D), directly or after other letters (M1536dnf). A driver
// shared by several models only claims two-sided printing for the ones that have it.
int printer_driver_duplex(const printer_driver_t *d, const char *device_id)
{
    if (!d || !d->duplex || !device_id)
        return DUPLEX_NONE;
    const char *m = device_id;
    while (m && strncasecmp(m, "MDL:", 4) && strncasecmp(m, "MODEL:", 6))
        m = (m = strchr(m, ';')) ? m + 1 : NULL;
    if (!m)
        return DUPLEX_NONE;
    const char *val = strchr(m, ':') + 1;
    bool digit = false;
    for (m = val; *m && *m != ';'; m++) {
        if (isdigit((unsigned char)*m))
            digit = true;
        else if (!isalpha((unsigned char)*m))
            digit = false;          // another word
        else if (digit && toupper((unsigned char)*m) == 'D')
            return d->duplex;
    }
    bool is_epson = d->usb_mfg && !strcasecmp(d->usb_mfg, "EPSON");
    if (!is_epson) {
        const char *g = device_id;
        while (g && strncasecmp(g, "MFG:", 4) && strncasecmp(g, "MANUFACTURER:", 13)) {
            const char *semi = strchr(g, ';');
            g = semi ? semi + 1 : NULL;
        }
        if (g) {
            const char *gv = strchr(g, ':') + 1;
            while (*gv == ' ')
                gv++;
            if (!strncasecmp(gv, "EPSON", 5) &&
                (gv[5] == '\0' || gv[5] == ';' || gv[5] == ' '))
                is_epson = true;
        }
    }
    if (is_epson && epson_inkjet_duplex(val, (size_t)(m - val)))
        return d->duplex;
    return DUPLEX_NONE;
}

void printer_driver_urf(const printer_driver_t *d, int duplex, char *buf, size_t n)
{
    // V1.4, one copy, 8-bit gray (+ sRGB), discrete resolutions joined with '-', plain paper, 3 qualities
    char rs[48] = "";
    size_t pos = 0;
    for (int i = 0; i < d->nresolutions && pos < sizeof(rs); i++) {
        int k = snprintf(rs + pos, sizeof(rs) - pos, "%s%d", i ? "-" : "", d->resolutions[i]);
        if (k < 0 || (size_t)k >= sizeof(rs) - pos)
            break;
        pos += (size_t)k;
    }
    snprintf(buf, n, "V1.4,CP1,W8%s,RS%s,MT1,PQ3-4-5%s", d->color ? ",SRGB24" : "", rs,
             duplex == DUPLEX_ROTATED ? ",DM3" : duplex ? ",DM1" : "");
}

bool printer_driver_has_dpi(const printer_driver_t *d, int dpi)
{
    if (!d)
        return false;
    for (int i = 0; i < d->nresolutions; i++)
        if (d->resolutions[i] == dpi)
            return true;
    return false;
}
