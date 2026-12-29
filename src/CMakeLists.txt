set(SRC_COMMON "main.c" "log_capture.c" "cloud_control.c" "status_led.c" "print_job.c" "printer_target_store.c" "printer_queues.c" "scan_target_store.c" "wifi.c" "wifi_ipv4.c" "access_control.c" "access_neighbor.c" "management.c" "admin_auth.c" "wifi_portal.c" "web_ota.c" "ota_signature.c" "wifi_setup_form.c" "setup_serial.c" "setup_adapter.c" "wifi_setup_store.c" "airprint_esp.c" "debug.c" "symtab.c" "oled.c" "qemu_selftest.c" "raw9100.c" "raw9100_session.c" "recovery.c" "pthread_diag.c" "heap_diag.c")
set(REQ_COMMON canon_bjl airprint printers logring scanner webui oled esp_driver_uart esp_driver_gpio esp_driver_i2c esp_timer esp_wifi esp_netif esp_hw_support nvs_flash mdns lwip esp_http_server esp_http_client app_update mbedtls espcoredump esp_partition bootloader_support)

if(IDF_TARGET STREQUAL "esp32")
    idf_component_register(SRCS ${SRC_COMMON} "usb_stub.c"
                           INCLUDE_DIRS "."
                           REQUIRES ${REQ_COMMON})
else()
    idf_component_register(SRCS ${SRC_COMMON} "usb_printer.c" "usb_ipp.c" "usb_job_gate.c" "usbip_server.c" "usbip_client.c" "usbip_printer.c" "usbip_wire.c" "usb_diag.c" "printer_fw_store.c" "printer_fw_policy.c" "printer_fw_format.c" "printer_fw_manifest.c" "printer_fw_online.c"
                           INCLUDE_DIRS "."
                           REQUIRES usb esp_driver_rmt esp_eth ${REQ_COMMON})
endif()

# One HTTP document: OTA must keep working when the ESP32 cannot accept
# a browser's parallel asset requests (or the Svelte bundle cannot load).
idf_build_get_property(build_dir BUILD_DIR)
set(picker "${CMAKE_CURRENT_LIST_DIR}/wifi_picker.html")
target_add_binary_data(${COMPONENT_LIB} "${picker}" TEXT)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${picker}")
execute_process(COMMAND "${CMAKE_COMMAND}" -D "DATA_FILE=${picker}"
    -D "SOURCE_FILE=${build_dir}/wifi_picker.html.S" -D FILE_TYPE=TEXT
    -P "$ENV{IDF_PATH}/tools/cmake/scripts/data_file_embed_asm.cmake"
    COMMAND_ERROR_IS_FATAL ANY)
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

# PlatformIO's SCons build can skip ESP-IDF's generated binary-data assembly
# rule. Generate it during configure so clean PlatformIO builds are reliable.
execute_process(COMMAND "${CMAKE_COMMAND}" -D "DATA_FILE=${ota_dir}/ota_page.html"
    -D "SOURCE_FILE=${build_dir}/ota_page.html.S" -D FILE_TYPE=BINARY
    -P "$ENV{IDF_PATH}/tools/cmake/scripts/data_file_embed_asm.cmake"
    COMMAND_ERROR_IS_FATAL ANY)

# Optional: link a reviewed HP LaserJet 1020 printer firmware into the image and
# seed an empty printer-firmware slot with it at boot. The blob stays out of the
# source tree; point this at a local file. Without it the build is unchanged.
set(PRINTSERVER_EMBED_HP1020_FW "" CACHE FILEPATH "Reviewed HP LaserJet 1020 firmware blob to embed (empty: none)")
if(PRINTSERVER_EMBED_HP1020_FW)
    if(NOT EXISTS "${PRINTSERVER_EMBED_HP1020_FW}")
        message(FATAL_ERROR "PRINTSERVER_EMBED_HP1020_FW not found: ${PRINTSERVER_EMBED_HP1020_FW}")
    endif()
    # A fixed name keeps the linker symbols (_binary_hp1020_builtin_dl_start/end)
    # independent of where the blob came from.
    set(builtin_fw "${build_dir}/hp1020_builtin.dl")
    configure_file("${PRINTSERVER_EMBED_HP1020_FW}" "${builtin_fw}" COPYONLY)
    target_add_binary_data(${COMPONENT_LIB} "${builtin_fw}" BINARY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PRINTSERVER_EMBED_HP1020_FW=1)
    message(STATUS "Embedding HP 1020 firmware: ${PRINTSERVER_EMBED_HP1020_FW}")
endif()

# Diagnostic only: name every pthread_create caller, including the ones inside
# ESP-IDF, so a failed task creation can be attributed. Off by default.
option(PRINTSERVER_PTHREAD_DIAG "Log every pthread_create with entry, caller and heap state" OFF)
if(PRINTSERVER_PTHREAD_DIAG)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PRINTSERVER_PTHREAD_DIAG=1)
    idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=pthread_create" APPEND)
endif()

# Diagnostic only: attribute internal-heap pressure to a code phase. Off by default.
option(PRINTSERVER_HEAP_DIAG "Log internal heap state at cloud poll and worker phases" OFF)
if(PRINTSERVER_HEAP_DIAG)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PRINTSERVER_HEAP_DIAG=1)
endif()
