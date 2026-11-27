#pragma once
#include "brother_scan.h"

// Deterministic scanner emulator for protocol and end-to-end tests. Every
// record can span several reads, including the reply and length bytes.
typedef struct {
    int dpi, native_dpi, bed_w, bed_h, bed_mm, tail_row, tail_plane;
    int left, top, right, bottom;
    int state, row, plane, errors, closes, cancels, fragment;
    bool pending_end, stall_payload, wrapped, malformed, short_page, no_end, no_data, busy, broad_bands, short_prefix;
    const uint8_t *trailer; // optional test stream in place of the full long trailer
    size_t trailer_size;
    uint8_t pending[5200 + 12];
    size_t pos, len;
} fake_brother_t;

brother_scan_io_t fake_brother_io(fake_brother_t *device);
