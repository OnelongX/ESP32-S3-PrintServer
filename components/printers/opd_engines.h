// Shared parameterized model configuration structs for built-in drivers
// and cloud-delivered OPD1 driver packs. Portable C11.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    unsigned wake;              // NUL bytes ahead of the job (0..128)
    bool pjl_paper;             // paper by PJL SET PAPER, else by PCL page size
    int left;                   // unprintable left dots at 600 dpi
    int width[2], height[2];    // raster size at 600 dpi: A4, Letter
} brother_family_t;

typedef struct {
    uint16_t wake;              // NUL bytes ahead of job (0..256)
    uint8_t enter_hbp;          // 1 = @PJL ENTER LANGUAGE = HBP, 0 = PCL (+ PCL 600dpi reset)
    uint8_t pjl_duplex;         // 1 = emit @PJL SET DUPLEX=ON/OFF from io.sides
    uint16_t l0;                // JBIG1 stripe height L0 (16..512, typically 128)
    uint16_t left_600, top_600; // unprintable left/top offset in 600 dpi dots
    uint16_t w_600[2], h_600[2];// target page raster width/height at 600 dpi (A4, Letter); 0 = use scaled src
} hbp_jbig1_profile_t;

typedef struct {
    uint8_t channels;           // 1 (mono K), 4 (CMYK: 0,1,2,4), or 6 (CcMmYK: 0,1,2,4,0x11,0x12)
    uint8_t microweave;         // ESC ( i arg (0 or 1)
    uint8_t dot_size;           // ESC ( e second byte (0x00 default, or 0x01/0x02/0x10..)
    uint8_t esc_k_mode;         // ESC ( K second byte (0x00 default/color, 0x01 mono, 0x02 color)
    uint8_t d4_exit;            // 1 = emit IEEE 1284.4 @EJL exit header, 0 = skip
    uint16_t margin_hmm;        // unprintable border in 1/100 mm (e.g. 300 or 0)
} escp2_profile_t;

typedef struct {
    uint8_t version, planes;    // QPDL header bytes 14 and 15
    uint8_t comp;               // band encoding: 0x11, 0x0d (with 0x0e fallback), 0x15
    uint8_t left, top;          // unprintable dots at 600 dpi
    uint16_t bytes[2];          // bytes per band row at 600 dpi: A4, Letter
} qpdl_model_t;

enum {
    OPD_GDI_DDST  = 0,
    OPD_GDI_HBPL2 = 1,
    OPD_GDI_CLJ   = 2,
    OPD_GDI_LAVA  = 3,
    OPD_GDI_OPL   = 4,
};

typedef struct {
    uint8_t framing;            // OPD_GDI_* (0..4)
    uint8_t left, top;          // unprintable dots at 600 dpi
} opd_gdi_jbig_t;

typedef struct {
    uint8_t pro;                // 1 = Pro framing (2 doc items, ZJI_RET), 0 = Classic
    uint8_t allow_hd;           // 1 = allow 1200 dpi half-dot modulation (ZJI_VIDEO_BPP=2)
    uint16_t hd_clip;           // unprintable border at 600 dpi for HD mode (0..512)
    uint16_t l0;                // JBIG1 stripe height L0 (16..512, default 128)
} opd_zjstream_t;

typedef struct {
    uint8_t density;            // 0x15 record density byte (1..5, default 2)
    uint16_t left[2], top[2];   // unprintable left/top dots at 600 dpi: A4, Letter
    uint16_t width[2], height[2]; // raster size at 600 dpi: A4, Letter (width multiple of 8)
} opd_pantum_pl_t;
