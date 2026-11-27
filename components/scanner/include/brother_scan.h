// USB flatbed scanner protocol shared by Brother MFC-7360, 7360N and 7470D.
// Transport is separate from the portable raster decoder and scan service.
#pragma once
#include "pixma_scan.h"

#define BROTHER_SCAN_VID 0x04f9
#define BROTHER_SCAN_INTERFACE 1

static inline bool brother_scan_model(uint16_t vid, uint16_t pid)
{
    return vid == BROTHER_SCAN_VID && (pid == 0x024d || pid == 0x0270 || pid == 0x0271);
}

// Numeric metadata only; no pointers to USB or image data.
typedef enum {
    BR_USB_SIZE, BR_RECORD_LIMIT, BR_WHITE_PLANES, BR_PACKET_SIZE, BR_KIND,
    BR_MIXED, BR_PACKBITS, BR_ROW_CAP, BR_RGB_SIZE, BR_WIDTH, BR_DUP_PLANE,
    BR_PLANE_WIDTH, BR_END_PLANES, BR_SHORT_PAGE, BR_WRAPPER_SIZE,
    BR_TRAILER_SIZE, BR_TRAILER_STATUS, BR_TRAILER_END, BR_REJECT_COUNT
} brother_reject_t;
typedef struct {
    brother_reject_t reason;
    int header, declared; // -1 when unavailable
    int row;              // completed wire rows, not output rows
    int actual, expected; // units depend on reason
} brother_rejection_t;
typedef void (*brother_reject_fn)(const brother_rejection_t *detail);

typedef enum {
    BR_HEADER, BR_LENGTH, BR_WRAPPER, BR_INNER_LENGTH, BR_PAYLOAD,
    BR_TRAILER_LENGTH, BR_TRAILER_STATUS_BYTES, BR_TRAILER_MARKER, BR_FIELD_COUNT
} brother_field_t;
// Last stalled field, metadata only.
typedef struct {
    brother_field_t field;
    int row, goal, bed_max, bed_mm, missing, planes, zlp, polls;
} brother_wait_t;
typedef void (*brother_wait_fn)(const brother_wait_t *detail);

typedef struct {
    pixma_io_t bulk;
    // Scanner vendor IN control 0xc0, wValue=2, wIndex=0, length=5.
    // request 1 = open, 2 = close. Returns response count or a scan error.
    int (*session)(void *ctx, uint8_t request, uint8_t reply[5]);
    brother_reject_fn rejected; // optional, synchronous, on terminal image protocol rejection only
    brother_wait_fn stalled; // one terminal read timeout, not every empty USB read
} brother_scan_io_t;

int brother_scan(const brother_scan_io_t *io, const pixma_params_t *p, pixma_line_fn line, void *user,
                 volatile bool *cancel);
