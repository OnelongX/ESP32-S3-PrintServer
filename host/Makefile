# Native build of the portable printing code for testing on the development machine.
CFLAGS ?= -O2 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined
# same float evaluation as the firmware build, so the test page CRC matches
CFLAGS += -ffp-contract=off
PYTHON ?= python3
BJL = ../components/canon_bjl/canon_bjl.c ../components/canon_bjl/testpage.c ../components/canon_bjl/bjl_render.c
AIRPRINT = ../components/airprint/airprint.c ../components/airprint/ipp.c ../components/airprint/raster.c \
           ../components/airprint/events.c ../components/airprint/printer_driver.c ../components/airprint/printer_target.c
PRINTERS = ../components/printers/printers.c ../components/printers/canon_pixma.c ../components/printers/canon_g3010.c ../components/printers/canon_capt.c ../components/printers/brother_7360.c ../components/printers/brother_7470d.c ../components/printers/brother_hl7x0.c ../components/printers/brother_models.c ../components/printers/generic_pcl5e.c ../components/printers/generic_pcl_legacy.c ../components/printers/generic_pcl_color.c ../components/printers/generic_pclxl.c ../components/printers/generic_ps.c ../components/printers/generic_pclm.c ../components/printers/hp_m125_m126.c ../components/printers/hp_deskjet1110.c ../components/printers/generic_ipp_pwg.c ../components/printers/epson_escpr.c ../components/printers/epson_lq630k.c ../components/printers/generic_spl2.c ../components/printers/jbig1_enc.c ../components/printers/hp_zjstream.c ../components/printers/hp_xqx.c ../components/printers/thermal_escpos.c ../components/printers/thermal_tspl.c ../components/printers/thermal_zpl.c ../components/printers/canon_capt_v1.c ../components/printers/canon_carps.c ../components/printers/canon_ufriilt.c ../components/printers/epson_escp2.c ../components/printers/gdi_jbig.c ../components/printers/generic_ipp_usb.c ../components/printers/generic_urf_ippusb.c ../components/printers/hp_cp1025_color.c ../components/printers/hp_pclms.c ../components/printers/hp_qpdl3_jbig1.c ../components/printers/kyocera_kpsl.c ../components/printers/oki_hiperc.c ../components/printers/pantum_pl.c ../components/printers/samsung_m2070_ref.c ../components/printers/samsung_qpdl_color.c ../components/printers/brother_mode1030_ref.c ../components/printers/catalog.c ../components/printers/driver_pack.c usb_ipp_transport_host.c
JPEG_ENC = ../components/scanner/jpeg_enc.c
PDF = ../components/pdf/objects.c ../components/pdf/doc.c ../components/pdf/filters.c ../components/pdf/inflate.c
# The whole renderer: the reader plus JPEG, display list, rasteriser, PWG, images and text.
PDF_RENDER = $(PDF) ../components/pdf/jpeg.c ../components/pdf/stb_image_impl.c ../components/pdf/render.c ../components/pdf/rasterize.c \
             ../components/pdf/pwg.c ../components/pdf/image.c ../components/pdf/font.c
# A native FreeType build (include/ + libfreetype.a) for the text path; empty = no glyphs drawn.
PDF_FREETYPE_DIR ?=
WEBUI = ../components/webui/webui.c ../components/webui/web_assets.c
SCAN_CORE = ../components/scanner/pixma_scan.c $(JPEG_ENC) ../components/scanner/fake_scanner.c
SCANNER = $(SCAN_CORE) ../components/scanner/shared_buf.c ../components/scanner/scan_service.c ../components/scanner/scan_target.c
OLED = ../components/oled/oled_ui.c
INC = -I../components/canon_bjl/include -I../components/airprint/include -I../components/airprint \
      -I../components/scanner/include -I../components/scanner -I../components/webui/include \
      -I../components/oled/include

all: shared_buf_host ipp_out_host pdf_filters_host pdf_render_host pdf_jpeg_host pdf_inflate_host pb_remote_host printer_fw_manifest_host printer_fw_online_host printer_fw_format_host printer_fw_host usbip_wire_host usbip_session_host usb_share_host mfc7360_shared_host log_ring_host catalog_host driver_pack_host jbig1_hd_host capt_host capt_sim bjl_host airprint_host scan_host oled_host raw9100_host net_printer_host brother_host brother_7470d_host brother_scan_host wifi_setup_host hp_usb_escl_host hp_usb_ipp_host status_led_host ml1915_qpdl_host hp1110_host drivers_host

bjl_host: bjl_host.c $(BJL) $(PRINTERS) $(JPEG_ENC) ../components/airprint/printer_driver.c ../components/canon_bjl/include/*.h \
          ../components/airprint/include/printer_driver.h
	$(CC) $(CFLAGS) $(INC) bjl_host.c $(BJL) $(PRINTERS) $(JPEG_ENC) ../components/airprint/printer_driver.c -lm -o $@

# Redirect allocations only in this test object, not production or other drivers.
# Compiler renaming also works with Apple ld, unlike GNU --wrap.
log_ring_host: log_ring_host.c ../components/logring/log_ring.c ../components/logring/include/log_ring.h
	$(CC) $(CFLAGS) $(INC) -I../components/logring/include log_ring_host.c ../components/logring/log_ring.c -o $@

# Offline QPDL fixture: renders selected SPL2 profiles to a raw stream for
# tools/ml1915_qpdl_verify.py (no printer and no USB involved).
ml1915_qpdl_host: ml1915_qpdl_host.c ../components/printers/generic_spl2.c ../components/printers/jbig1_enc.c ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) ml1915_qpdl_host.c ../components/printers/generic_spl2.c ../components/printers/jbig1_enc.c ../components/airprint/printer_driver.c -lm -o $@


# Every registered driver satisfies the struct invariants, and no bench
# reference encoder (*-ref / *-jbig1) is reachable through automatic matching.
drivers_host: drivers_host.c $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/airprint/printer_driver.c ../components/airprint/raster.c ../src/remote_print.h
	$(CC) $(CFLAGS) $(INC) $(filter %.c,$^) -lm -o $@

shared_buf_host: shared_buf_host.c ../components/scanner/shared_buf.c ../components/scanner/include/shared_buf.h
	$(CC) $(CFLAGS) $(INC) $(filter %.c,$^) -lpthread -o $@
# Offline PCL3GUI2 colour fixture for the HP DeskJet 1110 / 1210 encoder.
hp1110_host: hp1110_host.c ../components/printers/hp_deskjet1110.c ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) hp1110_host.c ../components/printers/hp_deskjet1110.c ../components/airprint/printer_driver.c -lm -o $@
catalog_host: catalog_host.c ../components/printers/catalog.c ../components/printers/catalog.h
	$(CC) $(CFLAGS) $(INC) -I../components/printers catalog_host.c ../components/printers/catalog.c -o $@

driver_pack_host: driver_pack_host.c $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/airprint/printer_driver.c ../components/airprint/raster.c
	$(CC) $(CFLAGS) $(INC) -I../components/printers $(filter %.c,$^) -lm -o $@

jbig1_hd_host: jbig1_hd_host.c ../components/printers/jbig1_enc.c ../components/printers/jbig1_enc.h ../components/printers/hp_zjstream.c ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) -I../components/printers jbig1_hd_host.c ../components/printers/jbig1_enc.c ../components/printers/hp_zjstream.c ../components/airprint/printer_driver.c -o $@

capt_alloc.o: ../components/printers/canon_capt.c ../components/airprint/include/printer_driver.h
	$(CC) $(CFLAGS) $(INC) -DCAPT_POLL_SLEEP_US=0 -Dmalloc=capt_test_malloc -Dcalloc=capt_test_calloc -Dfree=capt_test_free -c $< -o $@

capt_host: capt_host.c capt_alloc.o $(BJL) $(filter-out ../components/printers/canon_capt.c,$(PRINTERS)) $(JPEG_ENC) ../components/airprint/printer_driver.c ../components/airprint/include/printer_driver.h
	$(CC) $(CFLAGS) $(INC) capt_host.c capt_alloc.o $(BJL) $(filter-out ../components/printers/canon_capt.c,$(PRINTERS)) $(JPEG_ENC) ../components/airprint/printer_driver.c -lm -o $@

capt_sim: capt_sim.c capt_host.c capt_alloc.o $(BJL) $(filter-out ../components/printers/canon_capt.c,$(PRINTERS)) $(JPEG_ENC) ../components/airprint/printer_driver.c ../components/airprint/include/printer_driver.h
	$(CC) $(CFLAGS) $(INC) capt_sim.c capt_alloc.o $(BJL) $(filter-out ../components/printers/canon_capt.c,$(PRINTERS)) $(JPEG_ENC) ../components/airprint/printer_driver.c -lm -o $@

# airprint.c renders application/pdf through components/pdf. Text needs a native
# FreeType (PDF_FREETYPE_DIR); without it glyphs are laid out but not drawn.
AIRPRINT_PDF_CFLAGS = -I../components/pdf/include
AIRPRINT_PDF_LIBS =
ifneq ($(PDF_FREETYPE_DIR),)
AIRPRINT_PDF_CFLAGS += -DPDF_HAVE_FREETYPE -I$(PDF_FREETYPE_DIR)/include
AIRPRINT_PDF_LIBS = $(PDF_FREETYPE_DIR)/libfreetype.a
endif

airprint_host: airprint_host.c $(BJL) $(AIRPRINT) $(PDF_RENDER) $(PRINTERS) $(SCANNER) $(WEBUI) $(OLED) ../components/airprint/include/*.h \
               ../components/airprint/*.h ../components/scanner/include/*.h ../components/webui/include/*.h \
               ../components/oled/include/*.h ../components/pdf/include/*.h
	$(CC) $(CFLAGS) $(INC) $(AIRPRINT_PDF_CFLAGS) airprint_host.c $(BJL) $(AIRPRINT) $(PDF_RENDER) $(PRINTERS) $(SCANNER) $(WEBUI) $(OLED) $(AIRPRINT_PDF_LIBS) -lm -lpthread -o $@

# the web UI (web/), built and packed when its sources changed
../components/webui/web_assets.c: FORCE
	@$(PYTHON) ../tools/gen_web.py
FORCE:
.PHONY: all clean FORCE

ipp_out_host: ipp_out_host.c ../components/airprint/ipp.c ../components/airprint/include/ipp.h
	$(CC) $(CFLAGS) -I../components/airprint/include $(filter %.c,$^) -o $@

# PDF reader: page geometry and content streams of a document, or --fuzz.
pdf_host: pdf_host.c $(PDF_RENDER) $(JPEG_ENC) ../components/pdf/include/pdf.h ../components/pdf/pdf_internal.h
	$(CC) $(CFLAGS) -I../components/pdf/include -I../components/pdf -I../components/scanner/include $(filter %.c,$^) -lm -o $@

pdf_filters_host: pdf_filters_host.c $(PDF_RENDER) $(JPEG_ENC) ../components/pdf/include/pdf.h ../components/pdf/pdf_internal.h ../components/pdf/render.h
	$(CC) $(CFLAGS) -I../components/pdf/include -I../components/pdf -I../components/scanner/include $(filter %.c,$^) -lm -o $@

# PDF renderer: synthetic geometry with analytically known pixels, real
# documents, and the PWG round trip through components/airprint/raster.c.
# Set PDF_FREETYPE_DIR to a native FreeType build (include/ + libfreetype.a) to
# cover the text path; without it text is laid out but not drawn. The default
# CFLAGS carry -fsanitize=address,undefined, which not every host toolchain can
# link, so this target uses its own flags.
pdf_render_cflags = -std=c11 -O1 -g -Wall -Wextra -Wno-unused-parameter -ffp-contract=off \
                    -I../components/pdf/include -I../components/pdf -I../components/airprint/include \
                    -I../components/airprint -I../components/scanner/include
pdf_render_libs =
ifneq ($(PDF_FREETYPE_DIR),)
pdf_render_cflags += -DPDF_HAVE_FREETYPE -I$(PDF_FREETYPE_DIR)/include
pdf_render_libs = $(PDF_FREETYPE_DIR)/libfreetype.a
endif

pdf_render_host: pdf_render_host.c $(PDF_RENDER) ../components/airprint/raster.c $(JPEG_ENC) \
                 ../components/pdf/include/pdf.h ../components/pdf/render.h
	$(CC) $(pdf_render_cflags) pdf_render_host.c $(PDF_RENDER) ../components/airprint/raster.c $(JPEG_ENC) $(pdf_render_libs) -lm -o $@

pdf_jpeg_host: pdf_jpeg_host.c $(PDF_RENDER) $(JPEG_ENC) ../components/pdf/jpeg.h
	$(CC) $(pdf_render_cflags) $(filter %.c,$^) -lm -o $@

# DEFLATE round trip against vectors produced by Python's zlib.
pdf_inflate_host: pdf_inflate_host.c ../components/pdf/inflate.c ../components/pdf/include/pdf.h ../components/pdf/pdf_internal.h
	$(CC) $(CFLAGS) -I../components/pdf/include -I../components/pdf $(filter %.c,$^) -o $@

pb_remote_host: pb_remote_host.c ../components/oneprint_remote/src/pb_remote.c ../components/oneprint_remote/src/*.h ../components/oneprint_remote/include/*.h ../components/airprint/raster.c ../components/airprint/printer_driver.c ../components/printers/generic_pcl5e.c
	$(CC) $(CFLAGS) $(INC) -I../components/oneprint_remote/include -I../components/oneprint_remote/src pb_remote_host.c ../components/airprint/raster.c ../components/airprint/printer_driver.c ../components/printers/generic_pcl5e.c -o $@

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

net_printer_host: net_printer_host.c $(AIRPRINT) $(PDF_RENDER) $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/scanner/scan_target.c ../components/airprint/include/*.h \
                  ../components/airprint/*.h ../components/canon_bjl/include/*.h ../components/scanner/include/*.h \
                  ../components/pdf/include/*.h
	$(CC) $(CFLAGS) $(INC) $(AIRPRINT_PDF_CFLAGS) net_printer_host.c $(AIRPRINT) $(PDF_RENDER) $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/scanner/scan_target.c $(AIRPRINT_PDF_LIBS) -lm -lpthread -o $@

brother_host: brother_host.c $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

brother_7470d_host: brother_7470d_host.c $(PRINTERS) $(JPEG_ENC) $(BJL) ../components/airprint/printer_driver.c
	$(CC) $(CFLAGS) $(INC) $^ -lm -o $@

brother_scan_host: brother_scan_host.c ../components/scanner/brother_scan.c ../components/scanner/fake_brother_scanner.c
	$(CC) $(CFLAGS) $(INC) $^ -o $@

hp_usb_escl_host: hp_usb_escl_host.c ../components/scanner/hp_usb_escl.c ../components/scanner/include/hp_usb_escl.h
	$(CC) $(CFLAGS) $(INC) $(filter %.c,$^) -o $@

hp_usb_ipp_host: hp_usb_ipp_host.c ../src/remote_print.h ../components/printers/generic_ipp_pwg.c ../components/printers/generic_ipp_usb.c ../components/printers/generic_urf_ippusb.c ../components/airprint/printer_driver.c ../components/airprint/raster.c ../src/usb_ipp.c
	$(CC) $(CFLAGS) $(INC) $(filter-out ../src/usb_ipp.c,$(filter %.c,$^)) -o $@

wifi_setup_host: wifi_setup_host.c ../src/wifi_setup_form.c ../src/wifi_setup_form.h
	$(CC) $(CFLAGS) -I../src wifi_setup_host.c ../src/wifi_setup_form.c -o $@

# Host crypto adapter uses OpenSSL, firmware uses ESP-IDF mbedTLS.
CRYPTO_CFLAGS ?= $(shell pkg-config --cflags libcrypto 2>/dev/null)
CRYPTO_LIBS ?= $(shell pkg-config --libs libcrypto 2>/dev/null || echo -lcrypto)
printer_fw_manifest_host: printer_fw_manifest_host.c ../src/printer_fw_manifest.c ../src/printer_fw_policy.c
	$(CC) $(CFLAGS) $^ -o $@

printer_fw_online_host: printer_fw_online_host.c ../src/printer_fw_manifest.c ../src/printer_fw_manifest.h printer_fw_online_platform.h ../src/printer_fw_online.c ../src/printer_fw_online.h ../src/printer_fw_policy.c ../src/printer_fw_policy.h
	$(CC) $(CFLAGS) $(CRYPTO_CFLAGS) -I. printer_fw_online_host.c ../src/printer_fw_policy.c ../src/printer_fw_manifest.c $(CRYPTO_LIBS) -o $@

printer_fw_format_host: printer_fw_format_host.c ../src/printer_fw_format.c ../src/printer_fw_format.h ../src/printer_fw_policy.c ../src/printer_fw_policy.h
	$(CC) $(CFLAGS) -I. printer_fw_format_host.c ../src/printer_fw_format.c ../src/printer_fw_policy.c -o $@

printer_fw_host: printer_fw_host.c printer_fw_test_platform.h ../src/printer_fw_store.c ../src/printer_fw_policy.c ../src/printer_fw_policy.h ../src/printer_fw_format.c ../src/printer_fw_format.h
	$(CC) $(CFLAGS) -Wno-deprecated-declarations $(CRYPTO_CFLAGS) -I. printer_fw_host.c ../src/printer_fw_policy.c ../src/printer_fw_format.c $(CRYPTO_LIBS) -o $@

status_led_host: status_led_host.c ../src/led_state.h
	$(CC) $(CFLAGS) -I../src status_led_host.c -o $@

clean:
	rm -rf pdf_host pdf_filters_host pdf_render_host pdf_jpeg_host pdf_inflate_host pb_remote_host inflate_comp.bin inflate_raw.bin pdf_content.bin ipp_out_host printer_fw_manifest_host printer_fw_online_host printer_fw_format_host printer_fw_host usbip_wire_host usbip_session_host usb_share_host mfc7360_shared_host log_ring_host catalog_host driver_pack_host jbig1_hd_host capt_host capt_sim capt_alloc.o bjl_host airprint_host scan_host oled_host raw9100_host net_printer_host brother_host brother_7470d_host brother_scan_host wifi_setup_host hp_usb_escl_host hp_usb_ipp_host status_led_host ml1915_qpdl_host hp1110_host drivers_host out *.prn *.png *.raw
