# Samsung ML-1915 offline compatibility probe

## Initial generic SPL2 probe (before the dedicated profile)

- The QEMU ESP32-S3 build injects a hypothetical Printer Class `GET_DEVICE_ID` reply with a big-endian length and `MFG:Samsung;MDL:ML-1915;CMD:SPL;CLS:PRINTER;`, then calls the same `print_job_set_printer()` path used after physical attachment. The shared `04e8:3297` family ID is listed as ML-191x / ML-252x in usb.ids; it is not a model-specific match. With the synthetic ID, diagnostics show `generic-spl2` and scanning is unavailable. Without the ID and with only the synthetic product string, no driver is matched. QEMU does not enumerate a physical or emulated ESP32 USB OTG peripheral here.
- The web USB queue (`/ipp/queues/1`, PWG Raster) and network IPP (`/ipp/print`, URF) each complete two synthetic A4 grayscale pages at 300 dpi. Their captured USB-write streams are identical: 17,592 bytes, CRC32 `c0f424e9`. The independent host parser checks 28 bands per page, checksums, and exactly 44,800 black pixels in the expected, different position on each page. This is not an iPhone discovery test.
- The same capture forwarded over RAW 9100 reaches the synthetic sink with unchanged length and CRC. This does not test the Windows spooler, the Samsung vendor driver, USB/IP attachment, or whether a physical printer accepts the data.
- At 600 dpi the QEMU profile aborts before output on this configuration (which runs without PSRAM); `generic-spl2` needs two roughly 80 KB contiguous band buffers as well as its error rows. The native encoder, with sufficient memory, emits 51,382 bytes (`920d1033`), 55 bands per page, and both rectangles decode at the expected positions. The test does not establish hardware RAM or timing behavior.

## Protocol findings

[SpliX's ML-1915 PPD](https://github.com/OpenPrinting/splix/blob/7a802180c7b50802aaa16bbd2b3e326237286730/ppd/ml1915.ppd) selects QPDL v3, document-header values `00 00 01`, compression 17 (`0x11`), 128-line bands, and 600 dpi by default. [SpliX writes](https://github.com/OpenPrinting/splix/blob/7a802180c7b50802aaa16bbd2b3e326237286730/src/qpdl.cpp) that last document-header value at page header byte 15. The OnePrint captures use `0x11` and 128-line bands, but set byte 14 to v2 and byte 15 to 0 even at 600 dpi. This is a concrete divergence from the model reference, not proof of rejection by the hardware. The 300 dpi smoke fixture isn't an advertised SpliX ML-1915 mode.

## Dedicated `0.3.35-ml1915-test` OTA candidate

- The new `samsung-ml1915` profile binds to the exact IEEE 1284 model or an exact Samsung USB product string. The common VID/PID or `ML-191x Series` alone does not claim this profile. Other SPL models continue on the generic driver. If the printer reports only a family name, a physical capture is needed before considering a new alias.
- A4/Letter, monochrome simplex, 600?600 dpi. Page header v3/plane byte 1, SpliX's 300-grid dimensions, byte-aligned 600 dpi 128-row `0x11` bands and its left/top hardware origin. Full-sheet input is clipped at the advertised borders; blank bands are omitted while retaining the original band indices. PJL selects normal mono settings without writing persistent defaults. No 1200?600 or duplex claim.
- The native UBSan fixture verified two A4 pages (`2136` bytes, CRC `bd77fe6e`), two Letter pages (`2176`, `79cfa4f9`), and two blank Letter pages (`272`, `af201f36`). The standalone parser checked headers, band checksums and both 44,800-pixel rectangles after margin placement. The generic output stayed exactly `51382` bytes/CRC `920d1033`.
- QEMU checks the exact-model selection, no scanner, both queues advertising `RS600`, zero output for unsupported 300 dpi, and RAW 9100 preserving the native 600 dpi fixture. 600 dpi encoding was verified natively, not on the QEMU board without PSRAM. Not verified: actual USB enumeration, a Samsung/Windows driver run, iPhone discovery, or paper output.
- The local package was built for ESP32-S3 N16R8 from the public provisioning defaults, not the local Wi-Fi configuration, and independently verified against the production ECDSA trust anchor. It has not been installed or published. Signed OTA requires an older numeric version; a future replacement for this test build needs a version greater than `0.3.35`.

## 0.3.36 family-selection candidate

Customer screenshot confirms USB VID/PID `04e8:3297`, claimed interface 0 and `generic-spl2`, but does not contain the raw IEEE 1284 identity. The USB ID registry lists this ID as ML-191x/ML-252x Laser Printer. SpliX ML-1910, ML-1915 and ML-2525 PPDs agree on QPDL version 3, header values 00 00 01, 128-row bands and compression 0x11. The family driver `samsung-ml191x-252x` now selects this transport for recognized family aliases, ML-1910/2525, or that VID/PID when no model/product is available and the manufacturer and command set do not contradict it. Exact ML-1915 keeps its existing profile. Unknown explicit models retain the existing fallback. The family candidate deliberately uses the ML-1915 margins (not exact ML-1910/2525 geometry); paper output and margin alignment still need real-machine verification.

The same family selection was extended on 2026-12-16 to the wider classic QPDL v3 model list (19 Samsung models plus the Xerox Phaser 3140/3155 and Dell B1160/B1163/B1165 rebadges); see [qpdl-v3-family.md](qpdl-v3-family.md). The margins and per-model physical validation above still apply.

- Native driver registry tests with UBSan pass, including family aliases, VID/PID fallback, conflicting model/vendor, and unrelated HP SPL. Two-page native family raster equals the exact ML-1915 fixture (2136 bytes, CRC `bd77fe6e`); generic remains `920d1033`. Independent decoder reconstructs both 44800-pixel rectangles.
- QEMU synthetic family ID enters the production driver selection path; web and IPP advertise 600 dpi only; 300 dpi rejects with zero output; RAW forwards the verified byte stream unchanged. This does not emulate a physical Samsung USB controller or acceptance of the stream. Svelte check and 28 web tests pass. Full shell suites cannot run on this Windows host (GNU make and PlatformIO absent).

## Reproduce

Build the native fixture first (`zig cc -target x86_64-windows-gnu` also works):

```sh
mkdir -p build-qemu-ml1915
cc -O2 -Wall -Wextra -Werror -fsanitize=undefined -Icomponents/airprint/include \
  host/ml1915_qpdl_host.c components/printers/generic_spl2.c components/airprint/printer_driver.c \
  -o build-qemu-ml1915/native-600
build-qemu-ml1915/native-600 build-qemu-ml1915/ml1915-native-600.prn
python -c 'import sys; from pathlib import Path; sys.path.insert(0,"tools"); from ml1915_qpdl_verify import inspect; print(inspect(Path(sys.argv[1]).read_bytes(), model=True))' build-qemu-ml1915/ml1915-native-600.prn
```

For ESP-IDF and an installed Espressif QEMU:

```sh
idf.py -B build-qemu-ml1915 -D SDKCONFIG=build-qemu-ml1915/sdkconfig \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.qemu' -D COMPONENTS=src \
  -D PRINTSERVER_QEMU_SELFTEST=ON -D PRINTSERVER_QEMU_ML1915=ON build
python tools/qemu_bridge_smoke.py "$QEMU_XTENSA" --build build-qemu-ml1915 --ml1915 \
  --ml1915-fixture build-qemu-ml1915/ml1915-native-600.prn
```
