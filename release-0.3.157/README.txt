OnePrint 0.3.157 release
========================

Firmware (ESP32-S3, 16MB flash / 8MB PSRAM, MODE=normal + USBIP=1)
  firmware/OnePrint-0.3.157-full.bin   16MB full image (0x0), first install / recovery
  firmware/OnePrint-0.3.157.app.bin    app-only image (0x20000), serial app update
  ota/OnePrint-0.3.157.espota          signed OTA package (LAN web OTA and cloud OTA)

Flash the full image:
  esptool --chip esp32s3 -p COMx -b 460800 write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB 0x0 OnePrint-0.3.157-full.bin

LAN OTA:
  python tools/signed_ota.py <device-ip> ota/OnePrint-0.3.157.espota
  or upload it from the web UI.

Windows client:
  windows/OnePrintTray.exe             tray (USB/IP attach, AirUSB discovery)
  windows/install-oneprint-usbip.ps1   installer (elevated PowerShell)

Changes since 0.3.156:
  - Cloud link now starts in USB/IP builds: cloud OTA, catalog, diagnostics and
    registration work with the same image; cloud CUPS conversion and printer
    probes stay disabled while USB/IP owns the device.
  - Cloud printer catalog: a device ahead of the server is not asked to
    downgrade; a version identifies exactly one blob (same version + same
    bytes is idempotent, different bytes or a lower version is rejected).
  - Catalog is only activated after the NVS commit succeeds.
  - Diagnostic uploads accept only queued/dispatched, unexpired tasks; the
    device checks the HTTP result and logs a failure.
  - Admin page shows the latest diagnostic time and its JSON.
  - OTA_HOST lets the firmware download OTA images from a CDN host.

Tests in this build:
  - web unit tests 52/52, svelte-check 0 errors / 0 warnings
  - cloud control server 23 passed, 2 skipped (real CUPS fixtures)
  - firmware builds: MODE=normal and MODE=normal + USBIP=1
  - release consistency check: passed

Known limitations:
  - Windows WIA/TWAIN scanning through USB/IP is not supported: the vendor
    minidriver rejects the UDE device (Transfer 0x80004005). Direct USB works.
  - Canon MG2580S must not be attached through usbip-win2: the Windows UDE
    driver can bugcheck 0x50. The tray blocks automatic attach; do not run
    usbip.exe attach manually.
  - USB/IP is plaintext and has no ACL; trusted LAN only.
  - Local scanning: Brother MFC-7470D verified; Canon MG2580S still fails the
    scan StartJob/read_image USB transfer and is not a supported scan target.
  - Printer catalog and cloud features require the cloud to be enabled and
    approved on the device.

Build: main 6cb8a66 + version bump.