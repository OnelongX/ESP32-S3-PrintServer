#pragma once
#include "pixma_scan.h"

// The caller owns a dedicated HP ff/04/01 interface and the shared USB job gate.
int hp_usb_escl_scan(const pixma_io_t *io, const pixma_params_t *p, bool gray,
                     int (*emit)(void *, const uint8_t *, size_t), void *user,
                     volatile bool *cancel);
