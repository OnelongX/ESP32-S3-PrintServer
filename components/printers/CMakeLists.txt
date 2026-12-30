# Printer drivers (printer_driver.h): one source file per printer family.
set(PRINTER_SRCS_COMMON
    "printers.c" "catalog.c" "canon_pixma.c" "brother_7360.c" "brother_7470d.c"
    "brother_hl7x0.c" "brother_models.c" "generic_pcl5e.c" "generic_pcl_legacy.c"
    "generic_pcl_color.c" "generic_pclxl.c" "generic_ps.c" "generic_pclm.c"
    "hp_m125_m126.c" "hp_deskjet1110.c" "generic_ipp_pwg.c" "epson_escpr.c"
    "epson_lq630k.c" "generic_spl2.c" "jbig1_enc.c" "hp_zjstream.c" "hp_xqx.c"
    "thermal_escpos.c" "thermal_tspl.c" "thermal_zpl.c" "canon_carps.c"
    "epson_escp2.c" "hp_pclms.c" "kyocera_kpsl.c"
)
# USB-only (IPP-over-USB / bidirectional CAPT), bench-reference (*-ref/*-jbig1),
# and >80 KB / whole-page PSRAM-only drivers excluded on zero-USB / 0-PSRAM ESP32.
set(PRINTER_SRCS_PSRAM_USB
    "canon_g3010.c" "canon_capt.c" "canon_capt_v1.c" "canon_ufriilt.c"
    "gdi_jbig.c" "generic_ipp_usb.c" "generic_urf_ippusb.c" "hp_cp1025_color.c"
    "hp_qpdl3_jbig1.c" "oki_hiperc.c" "pantum_pl.c" "samsung_m2070_ref.c"
    "samsung_qpdl_color.c" "brother_mode1030_ref.c"
)

if(IDF_TARGET STREQUAL "esp32")
    idf_component_register(SRCS ${PRINTER_SRCS_COMMON}
                           REQUIRES airprint canon_bjl scanner
                           INCLUDE_DIRS ".")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PRINTSERVER_NO_USB=1)
else()
    idf_component_register(SRCS ${PRINTER_SRCS_COMMON} ${PRINTER_SRCS_PSRAM_USB}
                           REQUIRES airprint canon_bjl scanner
                           INCLUDE_DIRS ".")
endif()
