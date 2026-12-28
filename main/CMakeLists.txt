if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
    set(json_component espressif__cjson)
    set(usb_component espressif__usb)
else()
    set(json_component json)
    set(usb_component usb)
endif()
idf_component_register(SRCS "drivers/remote/brother_7470d.c" "ipp.c" "drivers/hp1020/raster.c" "drivers/hp1020/jbig_ar.c" "station.c" "cups.c" "wifi_setup_form.c" "setup_serial.c" "printer.c" "drivers/hp1020/storage.c" "driver_fetch.c" "ota_online.c" "tinf/tinfgzip.c" "tinf/tinflate.c" "tinf/crc32.c" "tinf/adler32.c" INCLUDE_DIRS "." "drivers/hp1020" "tinf" REQUIRES ${usb_component} esp_wifi esp_event esp_netif esp_http_server nvs_flash esp_timer ${json_component} mbedtls esp_partition esp_app_format mdns app_update bootloader_support esp_http_client lwip esp_driver_uart
 EMBED_FILES "pdf.gz" "worker.gz" "web.gz" EMBED_TXTFILES "release.pem" "setup.html")
target_compile_options(${COMPONENT_LIB} PRIVATE -O3)

if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
    target_include_directories(${COMPONENT_LIB} PRIVATE compat/idf6)
endif()
