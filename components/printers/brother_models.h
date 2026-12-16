#pragma once
#include <stdbool.h>

// Monochrome Brother/re-badged models from Owl-Maintain/brlaser's model table.
// The trailing " series" suffix is ignored when comparing a device's MDL.
bool brother_brlaser_model(const char *name);
