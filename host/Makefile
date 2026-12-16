# Native build of the portable printing code for testing on the development machine.
CFLAGS ?= -O2 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined
# same float evaluation as the firmware build, so the test page CRC matches
CFLAGS += -ffp-contract=off
BJL = ../components/canon_bjl/canon_bjl.c ../components/canon_bjl/testpage.c ../components/canon_bjl/bjl_render.c
AIRPRINT = ../components/airprint/airprint.c ../components/airprint/ipp.c ../components/airprint/raster.c \
           ../components/airprint/events.c ../components/airprint/printer_driver.c ../components/airprint/printer_target.c
PRINTERS = ../components/printers/printers.c ../components/printers/canon_pixma.c ../components/printers/canon_g3010.c ../components/printers/canon_capt.c ../components/printers/brother_7360.c ../components/printers/brother_7470d.c ../components/printers/brother_hl7x0.c ../components/printers/brother_models.c ../components/printers/generic_pcl5e.c ../components/printers/generic_pcl_legacy.c ../components/printers/generic_pcl_color.c ../components/printers/generic_pclxl.c ../components/printers/generic_ps.c ../components/printers/generic_pclm.c ../components/printers/hp_m125_m126.c ../components/printers/hp_deskjet1110.c ../components/printers/generic_ipp_pwg.c ../components/printers/epson_escpr.c ../components/printers/epson_lq630k.c ../components/printers/generic_spl2.c ../components/printers/jbig1_enc.c ../components/printers/hp_zjstream.c ../components/printers/hp_xqx.c ../components/printers/thermal_escpos.c ../components/printers/thermal_tspl.c ../components/printers/thermal_zpl.c ../components/printers/catalog.c
JPEG_ENC = ../components/scanner/jpeg_enc.c
WEBUI = ../components/webui/webui.c ../components/webui/web_assets.c
SCAN_CORE = ../components/scanner/pixma_scan.c $(JPEG_ENC) ../components/scanner/fake_scanner.c
SCANNER = $(SCAN_CORE) ../components/scanner/shared_buf.c ../components/scanner/scan_service.c ../components/scanner/scan_target.c
OLED = ../components/oled/oled_ui.c
INC = -I../components/canon_bjl/include -I../components/airprint/include -I../components/airprint \
      -I../components/scanner/include -I../components/scanner -I../components/webui/include \
      -I../components/oled/include

all: ipp_out_host printer_fw_manifest_host printer_fw_online_host printer_fw_host usbip_wire_host usbip_session_host usb_share_host mfc7360_shared_host log_ring_host catalog_host capt_host capt_sim bjl_host airprint_host scan_host oled_host raw9100_host net_printer_host brother_host brother_7470d_host brother_scan_host wifi_setup_host status_led_host ml1915_qpdl_host hp1110_host

bjl_host: bjl_host.c $(BJL) $(PRINTERS) $(JPEG_ENC) ../components/airprint/printer_driver.c ../components/canon_bjl/include/*.h \
          ../components/airprint/include/printer_driver.h
	$(CC) $(CFLAGS) $(INC) bjl_host.c $(BJL) $(PRINTERS) $(JPEG_ENC) ../components/airprint/printer_driver.c -lm -o $@

# Redirect allocations only in this test object, not production or other drivers.
# Compiler renaming also works with Apple ld, unlike GNU --wrap.
log_ring_host: log_ring_host.c ../components/logring/log_ring.c ../components/logring/include/log_ring.h
	$(CC) $(CFLAGS) $(INC) -I../components/logring/include log_ring_host.c ../components/logring/log_ring.c -o $@

# Offline QPDL fixture: renders selected SPL2 profiles to a raw stream for
# tools/ml1915_qpdl_verify.py (no printer and no USB involved).
ml1915_qpdl_host: ml1915_qpdl_host.c ../components/printers/generic_spl2.c ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) ml1915_qpdl_host.c ../components/printers/generic_spl2.c ../components/airprint/printer_driver.c -lm -o $@

# Offline PCL3GUI2 colour fixture for the HP DeskJet 1110 encoder.
hp1110_host: hp1110_host.c ../components/printers/hp_deskjet1110.c ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) hp1110_host.c ../components/printers/hp_deskjet1110.c ../components/airprint/printer_driver.c -lm -o $@
catalog_host: catalog_host.c ../components/printers/catalog.c ../components/printers/catalog.h
	$(CC) $(CFLAGS) $(INC) -I../components/printers catalog_host.c ../components/printers/catalog.c -o $@

capt_alloc.o: ../components/printers/canon_capt.c ../components/airprint/include/printer_driver.h
	$(CC) $(CFLAGS) $(INC) -DCAPT_POLL_SLEEP_MS=0 -Dmalloc=capt_test_malloc -Dcalloc=capt_test_calloc -Dfree=capt_test_free -c $< -o $@

capt_host: capt_host.c capt_alloc.o $(BJL) $(filter-out ../components/printers/canon_capt.c,$(PRINTERS)) $(JPEG_ENC) ../components/airprint/printer_driver.c ../components/airprint/include/printer_driver.h
	$(CC) $(CFLAGS) $(INC) capt_host.c capt_alloc.o $(BJL) $(filter-out ../components/printers/canon_capt.c,$(PRINTERS)) $(JPEG_ENC) ../components/airprint/printer_driver.c -lm -o $@

capt_sim: capt_sim.c capt_host.c capt_alloc.o $(BJL) $(filter-out ../components/printers/canon_capt.c,$(PRINTERS)) $(JPEG_ENC) ../components/airprint/printer_driver.c ../components/airprint/include/printer_driver.h
	$(CC) $(CFLAGS) $(INC) capt_sim.c capt_alloc.o $(BJL) $(filter-out ../components/printers/canon_capt.c,$(PRINTERS)) $(JPEG_ENC) ../components/airprint/printer_driver.c -lm -o $@

airprint_host: airprint_host.c $(BJL) $(AIRPRINT) $(PRINTERS) $(SCANNER) $(WEBUI) $(OLED) ../components/airprint/include/*.h \
               ../components/airprint/*.h ../components/scanner/include/*.h ../components/webui/include/*.h \
               ../components/oled/include/*.h
	$(CC) $(CFLAGS) $(INC) airprint_host.c $(BJL) $(AIRPRINT) $(PRINTERS) $(SCANNER) $(WEBUI) $(OLED) -lm -lpthread -o $@

# the web UI (web/), built and packed when its sources changed
../components/webui/web_assets.c: FORCE
	@python3 ../tools/gen_web.py
FORCE:
.PHONY: all clean FORCE

ipp_out_host: ipp_out_host.c ../components/airprint/ipp.c ../components/airprint/include/ipp.h
	$(CC) $(CFLAGS) -I../components/airprint/include $(filter %.c,$^) -o $@

scan_host: scan_host.c $(SCAN_CORE) ../components/scanner/include/*.h ../src/usb_scan_wait.h
	$(CC) $(CFLAGS) $(INC) scan_host.c $(SCAN_CORE) -lm -o $@

oled_host: oled_host.c $(OLED) ../components/oled/include/*.h ../components/airprint/include/*.h \
           ../components/scanner/include/*.h
	$(CC) $(CFLAGS) $(INC) oled_host.c $(OLED) -o $@

usbip_wire_host: usbip_wire_host.c ../src/usbip_wire.c ../src/usbip_wire.h
	$(CC) $(CFLAGS) -I../src usbip_wire_host.c ../src/usbip_wire.c -o $@

usb_share_host: usb_share_host.c usb_share_test_hal.h ../src/usb_printer.c
	$(CC) $(CFLAGS) -I. usb_share_host.c -o $@

# This target compiles the whole server in proxy mode; the physical-export
# helpers (claim/import/worker) are intentionally not exercised here.
usbip_session_host: usbip_session_host.c usbip_test_hal.h ../src/usbip_server.c ../src/usbip_wire.c ../src/usbip_wire.h
	$(CC) $(CFLAGS) -Wno-unused-function -Wno-unused-variable -I. -I../src usbip_session_host.c ../src/usbip_wire.c -o $@

mfc7360_shared_host: mfc7360_shared_host.c ../src/mfc7360_boundary.c ../src/mfc7360_share.c ../src/mfc7360_boundary.h ../src/mfc7360_share.h
	$(CC) $(CFLAGS) -I../src $(filter %.c,$^) -o $@

raw9100_host: raw9100_host.c ../src/raw9100_session.c ../src/raw9100_session.h
	$(CC) $(CFLAGS) -I../src raw9100_host.c ../src/raw9100_session.c -o $@

net_printer_host: net_printer_host.c $(AIRPRINT) $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/scanner/scan_target.c ../components/airprint/include/*.h \
                  ../components/airprint/*.h ../components/canon_bjl/include/*.h ../components/scanner/include/*.h
	$(CC) $(CFLAGS) $(INC) net_printer_host.c $(AIRPRINT) $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/scanner/scan_target.c -lm -lpthread -o $@

brother_host: brother_host.c $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

brother_7470d_host: brother_7470d_host.c $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

brother_scan_host: brother_scan_host.c ../components/scanner/brother_scan.c ../components/scanner/fake_brother_scanner.c
	$(CC) $(CFLAGS) $(INC) $^ -o $@

wifi_setup_host: wifi_setup_host.c ../src/wifi_setup_form.c ../src/wifi_setup_form.h
	$(CC) $(CFLAGS) -I../src wifi_setup_host.c ../src/wifi_setup_form.c -o $@

# Host crypto adapter uses OpenSSL, firmware uses ESP-IDF mbedTLS.
CRYPTO_CFLAGS ?= $(shell pkg-config --cflags libcrypto 2>/dev/null)
CRYPTO_LIBS ?= $(shell pkg-config --libs libcrypto 2>/dev/null || echo -lcrypto)
printer_fw_manifest_host: printer_fw_manifest_host.c ../src/printer_fw_manifest.c ../src/printer_fw_policy.c
	$(CC) $(CFLAGS) $^ -o $@

printer_fw_online_host: printer_fw_online_host.c ../src/printer_fw_manifest.c ../src/printer_fw_manifest.h printer_fw_online_platform.h ../src/printer_fw_online.c ../src/printer_fw_online.h ../src/printer_fw_policy.c ../src/printer_fw_policy.h
	$(CC) $(CFLAGS) $(CRYPTO_CFLAGS) -I. printer_fw_online_host.c ../src/printer_fw_policy.c ../src/printer_fw_manifest.c $(CRYPTO_LIBS) -o $@

printer_fw_host: printer_fw_host.c printer_fw_test_platform.h ../src/printer_fw_store.c ../src/printer_fw_policy.c ../src/printer_fw_policy.h
	$(CC) $(CFLAGS) -Wno-deprecated-declarations $(CRYPTO_CFLAGS) -I. printer_fw_host.c ../src/printer_fw_policy.c $(CRYPTO_LIBS) -o $@

status_led_host: status_led_host.c ../src/led_state.h
	$(CC) $(CFLAGS) -I../src status_led_host.c -o $@

clean:
	rm -rf ipp_out_host printer_fw_manifest_host printer_fw_online_host printer_fw_host usbip_wire_host usbip_session_host usb_share_host mfc7360_shared_host log_ring_host catalog_host capt_host capt_sim capt_alloc.o bjl_host airprint_host scan_host oled_host raw9100_host net_printer_host brother_host brother_7470d_host brother_scan_host wifi_setup_host status_led_host ml1915_qpdl_host out *.prn *.png *.raw
