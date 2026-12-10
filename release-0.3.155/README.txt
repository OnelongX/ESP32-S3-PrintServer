OnePrint 0.3.155 release
========================

Firmware (ESP32-S3, 16MB flash / 8MB PSRAM, MODE=normal + USBIP=1)
  firmware/OnePrint-0.3.155-full.bin   16MB full image (0x0), first install / recovery
  firmware/OnePrint-0.3.155.app.bin    app-only image (0x20000), serial app update
  ota/OnePrint-0.3.155.espota          signed OTA package for /update/signed

Flash the full image:
  esptool --chip esp32s3 -p COMx -b 460800 write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB 0x0 OnePrint-0.3.155-full.bin

OTA (device on the LAN, web OTA authorization required):
  python tools/signed_ota.py <device-ip> ota/OnePrint-0.3.155.espota
  or upload ota/OnePrint-0.3.155.espota from the web UI.

Windows client:
  windows/OnePrintTray.exe             OnePrint tray (USB/IP attach, AirUSB discovery)
  windows/install-oneprint-usbip.ps1   installer (run from an elevated PowerShell)

Changes since 0.3.153:
  - Web USB/IP card: disabled state is parsed and shown correctly; state parser strict
    again for disabled/start_failed listening flags
  - Web unit tests aligned with the current firmware-delivery messages (38/38 pass)
  - Release artifacts (zips, bins, espota) no longer tracked in git
  - Same USB/IP scanner 0x86/0x81, port status 0x18, AirUSB mDNS discovery as 0.3.153

Known limitations:
  - Windows Brother WIA/TWAIN through USB/IP is NOT verified: the vendor WIA
    minidriver still reports a scan item with 0 properties and Transfer fails.
    Direct USB on the PC works (WIA 34 properties, TWAIN PDF/BMP OK).
  - USB/IP is plaintext and deliberately has no ACL (per deployment decision);
    use only on a trusted LAN.
  - Local web/phone scanning, printing, AirPrint and the USB/IP printer work.
  - Canon MG2580S local print/scan is not re-verified in this build.

Build: main 02168d4 + version bump, preflight 7/7 (including QEMU boot smoke).