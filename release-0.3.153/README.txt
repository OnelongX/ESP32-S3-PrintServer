OnePrint 0.3.153 release
========================

Firmware (ESP32-S3, 16MB flash / 8MB PSRAM, MODE=normal + USBIP=1)
  firmware/OnePrint-0.3.153-full.bin   16MB full image (0x0), first install / recovery
  firmware/OnePrint-0.3.153.app.bin    app-only image (0x20000), serial app update
  ota/OnePrint-0.3.153.espota          signed OTA package for /update/signed

Flash the full image:
  esptool --chip esp32s3 -p COMx -b 460800 write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB 0x0 OnePrint-0.3.153-full.bin

OTA (device on the LAN, web OTA authorization required):
  python tools/signed_ota.py <device-ip> ota/OnePrint-0.3.153.espota
  or upload ota/OnePrint-0.3.153.espota from the web UI.

Windows client:
  windows/OnePrintTray.exe             OnePrint tray (USB/IP attach, AirUSB discovery)
  windows/install-oneprint-usbip.ps1   installer (run from an elevated PowerShell)

What changed since 0.3.152-usbip:
  - USB/IP scanner: scanner interrupt 0x86 parsed/forwarded, printer interrupt 0x81
    parsed/forwarded, virtual port status reports 0x18 (selected/no error)
  - AirUSB _usbip._tcp mDNS discovery announced from airprint_esp_start
  - Windows OnePrint tray merged; web tests/tools from usbip-opt
  - tools/parse_usbpcap.py for direct-vs-virtual USB capture analysis
  - tools/fix-wia-registration.ps1 for the Brother WIA/STI registration

Known limitations:
  - Windows Brother WIA/TWAIN through USB/IP is NOT verified: the vendor WIA
    minidriver still reports a scan item with 0 properties and Transfer fails.
    Direct USB on the PC works (WIA 34 properties, TWAIN PDF/BMP OK).
  - Local web/phone scanning, printing, AirPrint and the USB/IP printer work.
  - USB/IP is plaintext; use only on a trusted LAN or enable the access allowlist.
  - Canon MG2580S local print/scan is not re-verified in this build.

Build: main 45e4b2d + version bump, preflight 6 passed / 1 skipped (QEMU by flag).