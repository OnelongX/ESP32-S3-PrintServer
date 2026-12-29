if(IDF_TARGET STREQUAL "esp32")
    idf_component_register(SRCS "airprint.c" "ipp.c" "raster.c" "events.c" "printer_driver.c" "printer_target.c"
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "."
                           REQUIRES pthread lwip log)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE AIRPRINT_NO_PDF=1 PRINTSERVER_NO_USB=1)
else()
    idf_component_register(SRCS "airprint.c" "ipp.c" "raster.c" "events.c" "printer_driver.c" "printer_target.c"
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "."
                           REQUIRES pthread lwip log
                           PRIV_REQUIRES pdf)
endif()
