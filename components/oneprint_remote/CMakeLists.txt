# OnePrint Remote Print v1 ESP-IDF Component
# Combines the pure-C11 OPR1/WSS/Raster core (pb_remote.c) with the ESP32-S3 PAL
# (pb_remote_esp32.c) and the native usb_printer.h / print_job.h slot bridge.

idf_component_register(
    SRCS
        "src/pb_remote.c"
        "src/pb_remote_esp32.c"
        "src/pb_remote_esp32_bridge.c"
    INCLUDE_DIRS
        "include"
        "src"
    REQUIRES
        esp-tls
        esp_http_client
        esp_timer
        mbedtls
        nvs_flash
        vfs
        lwip
        freertos
        airprint
        printers
        src
)

target_compile_definitions(${COMPONENT_LIB} PUBLIC
    PB_REMOTE=1
    # Uncomment for bare 512 KB internal-SRAM ESP32-S3 boards without Octal PSRAM:
    # PB_REMOTE_NO_PSRAM=1
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-format-truncation
)
