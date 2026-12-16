// Model names from Owl-Maintain/brlaser brlaser.drv.in at commit
// edf2770c4573973d5b90ce57ec407e675348c196. pdewacht/brlaser's older list is
// a subset after the optional " series" suffix is removed.
#include "brother_models.h"

#include <string.h>

static const char *const models[] = {
    "DCP-1510", "DCP-1600", "DCP-1610W", "DCP-7010", "DCP-7020", "DCP-7030", "DCP-7040",
    "DCP-7055", "DCP-7055W", "DCP-7060D", "DCP-7065DN", "DCP-7070DW", "DCP-7080", "DCP-7080D",
    "DCP-8065DN", "DCP-B7500D", "DCP-L2500D", "DCP-L2510D", "DCP-L2520D", "DCP-L2520DW",
    "DCP-L2530DW", "DCP-L2537DW", "DCP-L2540DW", "DCP-L2550DW", "DCP-L2560DW", "DocuPrint P265 dw",
    "FAX-2820", "FAX-2840", "HL-1110", "HL-1200", "HL-1210W", "HL-1430", "HL-2030", "HL-2130",
    "HL-2140", "HL-2150N", "HL-2220", "HL-2230", "HL-2240", "HL-2240D", "HL-2250DN", "HL-2260",
    "HL-2260D", "HL-2270DW", "HL-2280DW", "HL-5030", "HL-5040", "HL-5140", "HL-5250DN",
    "HL-5350DN", "HL-5370DW", "HL-5450DN", "HL-L1232W", "HL-L2300D", "HL-L2305", "HL-L2310D",
    "HL-L2320D", "HL-L2325DW", "HL-L2335D", "HL-L2340D", "HL-L2350DW", "HL-L2360D",
    "HL-L2370DN", "HL-L2375DW", "HL-L2380DW", "HL-L2390DW", "HL-L2400D", "HL-L2400DW",
    "HL-L2400DWE", "HL-L2402D", "HL-L2405W", "HL-L2440DW", "HL-L2460DW", "HL-L2480DW",
    "HL-L5000D", "LJ2650DN", "MFC-1810", "MFC-1910W", "MFC-7240", "MFC-7320", "MFC-7340",
    "MFC-7360N", "MFC-7365DN", "MFC-7420", "MFC-7440N", "MFC-7460DN", "MFC-7860DW", "MFC-8440",
    "MFC-8710DW", "MFC-8860DN", "MFC-9160", "MFC-L2685DW", "MFC-L2690DW", "MFC-L2700DN",
    "MFC-L2700DW", "MFC-L2710DN", "MFC-L2710DW", "MFC-L2740DW", "MFC-L2750DW", "MFC-L2800DW",
    "MFC-L5800DW",
};

// Gutenprint src/xml/printers.xml (koenkooi/gutenprint
// 5d59f49f36307d1cb0896c261ead96858fa7206a) entries with manufacturer Brother and
// model="6" (the LaserJet 4/5/6 PCL capability class). Only the older models
// outside the brlaser table are useful as a fallback; keeping the complete
// list makes the source mapping auditable.
static const char *const gutenprint_pcl6_models[] = {
    "DCP-8045D", "HL-1050", "HL-1060", "HL-1070", "HL-10h", "HL-1250", "HL-1260", "HL-1270N",
    "HL-1430", "HL-1440", "HL-1450", "HL-1470N", "HL-1650", "HL-1660e", "HL-1670N", "HL-1850",
    "HL-1870N", "HL-2030", "HL-2035", "HL-2060", "HL-2460", "HL-2460N", "HL-5030", "HL-5040",
    "HL-5050", "HL-5070N", "HL-5140", "HL-5150D", "HL-5170DN", "HL-660", "HL-7050", "HL-7050N",
    "HL-760", "HL-960", "HL-5340D",
};

// Gutenprint model=2 (LaserJet II class: PCL2, no TIFF/blank-line removal),
// plus HL-1030 from Ghostscript gdevhl12 (HL-1030/1240 use the same PCL path).
static const char *const gutenprint_pcl2_models[] = {
    "DCP-1200", "HL-1030", "HL-1040", "HL-1240", "HL-4Ve", "HL-630", "MFC-6550MC", "MFC-9500",
    "MFC-9600",
};

// Gutenprint model=3 (LaserJet III class: TIFF/blank-line removal, old ERG end).
static const char *const gutenprint_pcl3_models[] = {
    "HL-10V", "MFC-8300",
};

// Ghostscript devices/gdevhl7x.c model names (HL-730 uses the same protocol).
static const char *const hl7x0_models[] = {
    "HL-720", "HL-730",
};

// Gutenprint 5.3.6 pcl.xml model=50001/50002 color PCL lasers.
static const char *const gutenprint_pcl_color_models[] = {
    "HL-2400CeN", "HL-2600CN", "HL-3400CN", "HL-3450CN", "HL-4040CN",
};

static bool same_model(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la > 7 && !strcasecmp(a + la - 7, " series"))
        la -= 7;
    if (lb > 7 && !strcasecmp(b + lb - 7, " series"))
        lb -= 7;
    return la && la == lb && !strncasecmp(a, b, la);
}

bool brother_brlaser_model(const char *name)
{
    if (!name)
        return false;
    for (size_t i = 0; i < sizeof models / sizeof *models; i++)
        if (same_model(name, models[i]))
            return true;
    return false;
}

bool brother_gutenprint_pcl6_model(const char *name)
{
    if (!name)
        return false;
    for (size_t i = 0; i < sizeof gutenprint_pcl6_models / sizeof *gutenprint_pcl6_models; i++)
        if (same_model(name, gutenprint_pcl6_models[i]))
            return true;
    return false;
}

static bool model_in_table(const char *name, const char *const *table, size_t count)
{
    for (size_t i = 0; i < count; i++)
        if (same_model(name, table[i]))
            return true;
    return false;
}

bool brother_gutenprint_pcl2_model(const char *name)
{
    return name && model_in_table(name, gutenprint_pcl2_models,
                                  sizeof gutenprint_pcl2_models / sizeof *gutenprint_pcl2_models);
}

bool brother_gutenprint_pcl3_model(const char *name)
{
    return name && model_in_table(name, gutenprint_pcl3_models,
                                  sizeof gutenprint_pcl3_models / sizeof *gutenprint_pcl3_models);
}

bool brother_hl7x0_model(const char *name)
{
    return name && model_in_table(name, hl7x0_models, sizeof hl7x0_models / sizeof *hl7x0_models);
}

bool brother_gutenprint_pcl_color_model(const char *name)
{
    return name && model_in_table(name, gutenprint_pcl_color_models,
                                  sizeof gutenprint_pcl_color_models / sizeof *gutenprint_pcl_color_models);
}
