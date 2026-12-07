idf_component_register(SRCS "main.c" "status_led.c" "usb_printer.c" "usb_job_gate.c" "usbip_server.c" "usbip_wire.c" "usb_diag.c" "print_job.c" "printer_target_store.c" "printer_queues.c" "scan_target_store.c" "printer_fw_store.c" "printer_fw_policy.c" "printer_fw_manifest.c" "printer_fw_online.c" "wifi.c" "wifi_ipv4.c" "access_control.c" "access_neighbor.c" "management.c" "wifi_portal.c" "web_ota.c" "ota_signature.c" "wifi_setup_form.c" "wifi_setup_store.c" "airprint_esp.c" "debug.c" "symtab.c" "oled.c" "qemu_selftest.c" "raw9100.c" "raw9100_session.c"
                       EMBED_FILES "ota_ui/ota.html" "ota_ui/ota.js" "ota_ui/ota.css" "../web/src/app.css"
                       INCLUDE_DIRS "."
                       REQUIRES usb canon_bjl airprint printers scanner webui oled esp_driver_rmt esp_driver_gpio esp_driver_i2c esp_timer esp_wifi
                                esp_netif esp_hw_support esp_eth nvs_flash mdns lwip
                                esp_http_server esp_http_client app_update mbedtls espcoredump esp_partition bootloader_support)
