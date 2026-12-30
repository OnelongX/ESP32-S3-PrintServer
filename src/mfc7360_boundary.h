#pragma once

#include <stddef.h>
#include <stdint.h>

/* Zero-initialize before a new job. These are framing states, not USB state. */
typedef struct {
    unsigned state, pos, line_len, digits, value, band_left, pcl_step;
    unsigned wake, pages_seen, bands_seen, row_count, rawtobr3;
    char line[160], name[81];
} mfc7360_boundary_t;

typedef enum { MFC7360_MORE, MFC7360_END, MFC7360_UNKNOWN } mfc7360_boundary_result_t;

/* Stops at the first complete job or first unknown byte; reports a prefix.
 * END and UNKNOWN are sticky. No USB delivery/print completion is implied. */
mfc7360_boundary_result_t mfc7360_boundary_feed(mfc7360_boundary_t *b,
    const uint8_t *data, size_t size, size_t *used);
