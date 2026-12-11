idf_component_register(SRCS "main.c" "log_capture.c" "cloud_control.c" "status_led.c" "usb_printer.c" "usb_job_gate.c" "usbip_server.c" "usbip_client.c" "usbip_printer.c" "usbip_wire.c" "usb_diag.c" "print_job.c" "printer_target_store.c" "printer_queues.c" "scan_target_store.c" "printer_fw_store.c" "printer_fw_policy.c" "printer_fw_manifest.c" "printer_fw_online.c" "wifi.c" "wifi_ipv4.c" "access_control.c" "access_neighbor.c" "management.c" "admin_auth.c" "wifi_portal.c" "web_ota.c" "ota_signature.c" "wifi_setup_form.c" "wifi_setup_store.c" "airprint_esp.c" "debug.c" "symtab.c" "oled.c" "qemu_selftest.c" "raw9100.c" "raw9100_session.c" "recovery.c"
                       INCLUDE_DIRS "."
                       REQUIRES usb canon_bjl airprint printers logring scanner webui oled esp_driver_rmt esp_driver_gpio esp_driver_i2c esp_timer esp_wifi
                                esp_netif esp_hw_support esp_eth nvs_flash mdns lwip
                                esp_http_server esp_http_client app_update mbedtls espcoredump esp_partition bootloader_support)

# One HTTP document: OTA must keep working when the ESP32 cannot accept
# a browser's parallel asset requests (or the Svelte bundle cannot load).
idf_build_get_property(build_dir BUILD_DIR)
idf_build_get_property(python PYTHON)
set(ota_dir "${build_dir}/ota_ui")
set(ota_generator "${CMAKE_CURRENT_LIST_DIR}/../tools/gen_ota_page.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${ota_generator}" "${CMAKE_CURRENT_LIST_DIR}/ota_ui/ota.html" "${CMAKE_CURRENT_LIST_DIR}/ota_ui/ota.css"
    "${CMAKE_CURRENT_LIST_DIR}/ota_ui/ota.js" "${CMAKE_CURRENT_LIST_DIR}/../web/src/app.css")
execute_process(COMMAND "${python}" "${ota_generator}" "${ota_dir}"
    RESULT_VARIABLE ota_result)
if(NOT ota_result STREQUAL "0")
    message(FATAL_ERROR "Standalone OTA page generation failed: ${ota_result}")
endif()
target_add_binary_data(${COMPONENT_LIB} "${ota_dir}/ota_page.html" BINARY)
target_include_directories(${COMPONENT_LIB} PRIVATE "${ota_dir}")
