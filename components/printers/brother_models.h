#pragma once
#include <stdbool.h>

// Monochrome Brother/re-badged models from Owl-Maintain/brlaser's model table.
// The trailing " series" suffix is ignored when comparing a device's MDL.
bool brother_brlaser_model(const char *name);

// Gutenprint's model=6 (LaserJet 4/5/6-class PCL) Brother entries. Used only
// after the device's own command-set matching fails, so a PCL-XL or
// PostScript advertisement keeps its more specific driver.
bool brother_gutenprint_pcl6_model(const char *name);
bool brother_gutenprint_pcl2_model(const char *name);
bool brother_gutenprint_pcl3_model(const char *name);

// Ghostscript gdevhl7x models (Brother HL-720 / HL-730).
bool brother_hl7x0_model(const char *name);

// Gutenprint 5.3.6 PCL color-laser entries (model 50001/50002).
bool brother_gutenprint_pcl_color_model(const char *name);
