# OnePrint 0.4.41 release notes

Published to oneprint.cloud on 2026-12-12.

## OTA

- Package: `89eaf827ce7ad62b73370b6ff0b68b30fef7502ea13f35a54d7ba3559bf3c413.espota`
  (2,247,420 bytes, signed ESPSIGN1 as usual).
- Version index: `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`
  (note the `/api/v1/ota/` prefix; `/ota/v1/` only serves the `.espota` package).
- Previous `stable.json` is kept as `stable.json.bak-*` on the server.

## Printing

- **Generic brlaser profile now uses a minimal PCL job header.** The
  `generic-brlaser` profile (Brother HBP class, for example DCP-7080)
  no longer sends the MFC-7360 specific `@PJL SET` lines
  (`RAS1200MODE`, `RESOLUTION`, `ECONOMODE`, `SOURCETRAY`, `MEDIATYPE`,
  `DENSITY`, `DEVBIASADJUST`, `PAGEPROTECT`, `ORIENTATION`). Only
  `@PJL JOB` / `@PJL` / `@PJL SET PAPER` / `@PJL ENTER LANGUAGE = PCL`
  and the PCL raster setup are sent. The MFC-7360 path itself is unchanged.
- Dell B1163 profile (`dell-b1163`, QPDL v3) added earlier in this cycle;
  identity uses the observed `413c:523e` / `B1163 Mono MFP` from the cloud
  device report, plus a signed-catalog entry `413c:523e:dell-b1163:Dell:B1163 Mono MFP:`.
- The raster line buffer falls back to PSRAM when internal RAM is tight.
- Firmware page (`/api/printer-fw`) no longer crashes: raw flash reads stay
  on the internal stack; settings GETs no longer 503.

## Web / Wi-Fi

- The setup page is served from the main web on port 80 (`/setup`) in the
  original portal style, with an automatic Wi-Fi scan; submitting it on the
  LAN requests the setup boot for re-provisioning.
- The hotspot is always on with NAPT (Wi-Fi repeater) and accepts several
  clients; the AP, IPP, RAW, web and mDNS work on 192.168.4.1.
- HTTP connection cap raised to 12; mDNS task moved to PSRAM, internal
  malloc threshold lowered to 8 KB.

## Cloud control

- Devices are enrolled unconditionally on `/register` (no admin approval);
  revocation still returns 410.
- `GET /api/v1/control/admin/printers` returns every distinct reported
  printer identity; the admin console (驱动管理) shows the same list, with
  “（待兼容）” for rows without a driver.
- Daily inventory on the server writes `printers.csv` and
  `printers-missing.csv`.

## Known limits

- DCP-7080 acceptance of the minimal HBP/PCL header is not yet confirmed on
  hardware; it needs the printer attached for one page.
- The Dell B1163 profile is QPDL v3 with the ML-1915 wire geometry; physical
  acceptance of a real B1163 is still unproven (the 0.4.9 cloud firmware did
  print on one, with its own driver).
