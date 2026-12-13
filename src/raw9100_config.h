// RAW 9100 switch. The listener is unauthenticated, so `.env`'s RAW9100 key
// (generated into local_config.h) may turn it off; an unset or older build keeps
// the historical default of "on".
#pragma once

#include <stdbool.h>
#include <string.h>

#ifndef RAW9100
#define RAW9100 "1"
#endif

static inline bool raw9100_configured(void)
{
    return strcmp(RAW9100, "0") != 0 && strcmp(RAW9100, "false") != 0;
}
