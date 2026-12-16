# Printer drivers (printer_driver.h): one source file per printer family.
idf_component_register(SRCS "printers.c" "catalog.c" "canon_pixma.c" "canon_g3010.c" "canon_capt.c" "brother_7360.c" "brother_7470d.c" "brother_hl7x0.c" "brother_models.c" "generic_pcl5e.c" "generic_pcl_legacy.c" "generic_pcl_color.c" "generic_pclxl.c" "generic_ps.c" "generic_pclm.c" "hp_m125_m126.c" "hp_deskjet1110.c" "generic_ipp_pwg.c" "epson_escpr.c" "epson_lq630k.c" "generic_spl2.c" "jbig1_enc.c" "hp_zjstream.c" "hp_xqx.c" "thermal_escpos.c" "thermal_tspl.c" "thermal_zpl.c"
                       REQUIRES airprint canon_bjl scanner
                       INCLUDE_DIRS ".")
