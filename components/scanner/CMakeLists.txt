if(IDF_TARGET STREQUAL "esp32")
    idf_component_register(SRCS "jpeg_enc.c" "shared_buf.c" "scan_service.c" "scan_target.c"
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "."
                           REQUIRES airprint pthread log heap lwip esp_http_client esp-tls mbedtls)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PRINTSERVER_NO_USB=1)
else()
    idf_component_register(SRCS "hp_usb_escl.c" "pixma_scan.c" "brother_scan.c" "jpeg_enc.c" "fake_scanner.c" "fake_brother_scanner.c" "shared_buf.c" "scan_service.c" "scan_target.c"
                           INCLUDE_DIRS "include"
                           PRIV_INCLUDE_DIRS "."
                           REQUIRES airprint pthread log heap lwip esp_http_client esp-tls mbedtls)
endif()
