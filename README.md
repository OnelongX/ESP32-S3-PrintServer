<div align="center">

<img src="docs/banner.svg" alt="OnePrint Print &amp; Scan Server Banner" width="100%" />

<br/>

[![Target](https://img.shields.io/badge/Target-ESP32--S3--N16R8-E7352C?style=for-the-badge&logo=espressif&logoColor=white)](sdkconfig.defaults)
[![Version](https://img.shields.io/badge/Firmware-v0.3.21--workbench-0EA5E9?style=for-the-badge)](CMakeLists.txt)
[![CI](https://img.shields.io/github/actions/workflow/status/OnelongX/ESP32-S3-PrintServer/ci.yml?branch=main&style=for-the-badge&label=CI)](https://github.com/OnelongX/ESP32-S3-PrintServer/actions/workflows/ci.yml)
[![Protocols](https://img.shields.io/badge/Protocols-AirPrint%20%7C%20AirScan%20%7C%20RAW%209100-14B8A6?style=for-the-badge)](#protocol--feature-matrix)
[![OTA](https://img.shields.io/badge/OTA-ECDSA%20P--256%20Signed-8B5CF6?style=for-the-badge)](#firmware-updates-ota)
[![Web UI](https://img.shields.io/badge/Web%20UI-Svelte%20%2B%20PDF.js-F59E0B?style=for-the-badge)](web)
[![License](https://img.shields.io/badge/License-MIT-22C55E?style=for-the-badge)](LICENSE)

**Turn supported USB-only printers and MFPs into wireless AirPrint, TCP 9100, and browser-scan network devices using an ESP32-S3.**

English | **[简体中文完整指南（N16R8 构建 / 实机状态 / 签名 OTA）](README.zh-CN.md)**

[Features](#protocol--feature-matrix) · [Supported Printers](#supported-printers) · [Hardware & Controls](#hardware--controls) · [Setup & Wi-Fi](#setup--wi-fi-provisioning) · [Signed OTA](#firmware-updates-ota) · [Dev & Testing](#development-emulator--qemu-verification) · [Adding a Printer](#adding-a-printer)

</div>

---

A fork of [ngxson/esp32-usb-to-airprint](https://github.com/ngxson/esp32-usb-to-airprint) (base commit in [`UPSTREAM_REVISION`](UPSTREAM_REVISION)). On top of Canon **AirPrint (IPP)** and **AirScan (eSCL)**, this fork adds **TCP 9100 (RAW/JetDirect)**, **browser-based WPA2 Wi-Fi provisioning**, a **Simplified Chinese Svelte + PDF.js Web Workbench**, **read-only USB diagnostics**, **ECDSA P-256 signed LAN OTA**, and **Brother MFC-7360 / MFC-7470D** support.

> [!IMPORTANT]
> **Before flashing**, check the honest [hardware validation status and known issues](README.zh-CN.md#当前状态与已知问题). This project welcomes PRs for additional printers—every new driver should be verified on **real printer hardware**, not only in emulation (see [Adding a printer](#adding-a-printer)).

---


## OnePrint naming and upgrades

New default builds advertise **OnePrint**, resolve as **`oneprint.local`**, and offer a **`OnePrint-Setup-XXXXXX`** setup hotspot. Saved discovery names/hostnames and custom `.env` build overrides are preserved; upgrading does not automatically rename a configured device. Use its existing IP/address, or edit its name/hostname in Device Settings (or setup portal). Blank saved name fields use the firmware defaults.

Customer-facing OTA artifacts use the `OnePrint-esp32s3-n16r8-<version>-ota-unsigned.bin` / `-ota-manual.zip` naming convention. A ZIP must be extracted; upload only its app `.bin`, using physical authorization. Internal build names such as `usb_host_probe.bin`, image profile markers, signing trust, API/authentication identifiers and stored settings remain unchanged for upgrade compatibility. The rename does not change printer compatibility or resolve outstanding validation issues. Previously generated test packages are unchanged.

## Gallery

Plug an ESP32-S3-N16R8 board into your printer's USB port, join Wi-Fi, and print or scan without installing vendor cloud bloat:

<p align="center">
  <img src="docs/IMG_3577.jpeg" alt="ESP32-S3 wired to printer in 3D-printed case" width="84%" />
</p>

| Workbench Home (`#/`) | Printer & Job Control (`#/printer`) |
| :---: | :---: |
| <img src="docs/screenshot-workbench.png" alt="Web Workbench Home View" width="100%" /> | <img src="docs/screenshot-printer.png" alt="Web Workbench Printer View" width="100%" /> |
| **Browser Web Scan (`#/scanner`)** | **Local Browser File Library (`#/files`)** |
| <img src="docs/screenshot-scanned.png" alt="Web Workbench Scanner View" width="100%" /> | <img src="docs/screenshot-files.png" alt="Web Workbench Files View" width="100%" /> |
| **Document & ID Card Composer (`#/process`)** | **Read-Only USB Diagnostics (`/usb-diagnostics.html`)** |
| <img src="docs/screenshot-process.png" alt="Web Workbench Document Processing" width="100%" /> | <img src="docs/screenshot-usb-diag.png" alt="USB Diagnostics Standalone Page" width="100%" /> |

---

## Protocol & Feature Matrix

| Capability | Client Usage | USB Printer / MFP Requirements |
| :--- | :--- | :--- |
| **AirPrint / Mopria (IPP)** | Zero-driver printing from iPhone, iPad, Mac, Android, and Linux (IPv4 + IPv6 link-local dual-stack mDNS + `URF` / `pwg-raster`) | Firmware matches USB OTG printers automatically **or** forwards via LAN TCP `9100` (`generic-pcl5e`, `generic-ps`, Brother/Canon drivers) |
| **Web Target Switching (`#/printer`, `#/scanner`)** | Independently switch **Printing** (**USB Direct** or **LAN TCP `9100`**) and **Scanning** (**USB Scan** or **LAN HTTP eSCL / AirScan**) live in the Web Workbench with port probing and NVS persistence | Printing and scanning run on independent backends unless both target the same physical USB device (tested 🧪 in host loopback & concurrent tests; HTTP eSCL only, no HTTPS) |
| **TCP 9100 (RAW / JetDirect)** | Add a Windows Standard TCP/IP port (`RAW`, port `9100`, SNMP status disabled) with the vendor's native driver | Requires USB Printer Class `7/1/1` or `7/1/2` (unidirectional output; `7/1/3`-only interfaces are not supported for RAW) |
| **AirScan (eSCL) & Web Scan** | Color or 1-channel Grayscale JPEG (`cs=color,grayscale`) plus optional paper-whitening document enhancement, or scan via macOS **Image Capture / Preview** | Supported Canon PIXMA flatbed (`eSCL` + Web Scan) or supported Brother flatbed (Web Scan only; no ADF / no Brother `eSCL`) |
| **Web Workbench (`/`)** | Print PDFs & images, batch multi-page scan-to-PDF, save scans in IndexedDB, rotate/crop/whiten/compose ID card layouts into PDFs | Runs natively in the browser using bundled Svelte + `pdf.js`; tolerates `/events` SSE disconnects with automatic polling fallback |
| **Read-Only USB Diagnostics** | Open `/usb-diagnostics.html` or `GET /api/usb-diagnostics` on a trusted LAN | Records the last 32 USB enumeration, claimed interface, matched driver, and failure stage/endpoint events (never exposes secrets or documents) |
| **ECDSA Signed OTA (`/update`)** | Upload `.espota` bundles zero-touch from the browser, `curl`, or `tools/signed_ota.py` | Verifies ESPSIGN1 header + P-256 signature + anti-downgrade version before switching OTA slots (plus 20 s health confirmation / 180 s rollback) |

> [!WARNING]
> **Trusted LAN Only**: TCP 9100, IPP, eSCL, USB diagnostics, and `/update` have no per-client authentication on your home/office Wi-Fi. **Never expose or port-forward this device to the public internet.**

---

## Supported printers

The firmware defaults to **USB direct mode** (attaching to **one USB printer at a time** via `USB OTG` and auto-matching by `VID:PID` / IEEE-1284 `MFG`/`MDL`), and can also be switched in **`#/printer`** to **LAN TCP 9100 bridge mode** (`generic-pcl5e` monochrome laser, `generic-ps` Level 2 PostScript color/gray, or model-specific drivers) without rebooting:

| Series | Models | Printing | Scan | Real-Hardware Status |
| :--- | :--- | :--- | :--- | :--- |
| **Canon MG2500** | **MG2550S** | Color, AirPrint/IPP + RAW | Flatbed (eSCL + Web) | 🟢 Validated upstream on real hardware |
| **Canon MG2500** | MG2510–MG2590 (**MG2580S** alias) | Maps to MG2500 (`RAW` needs USB `7/1/1` or `7/1/2`) | Flatbed (eSCL + Web) | 🟡 Unverified on ESP32; MG2580S currently fails at `StartJob` scan init |
| **Canon PIXMA (Flatbed Scan)** | MG2400 (`MG2410–2490`), MG2900 (`MG2910–2990`), MG3000 (`MG3010–3090`), E460 (`E460–468`), E470 (`E470–478`), E3100 (`E3170–3195`), TS3100 (`TS3110–3195`), MP230 (`MP230–237`), MP250/270/280 (`MP250–288`), MP490/493/495 (`MP490–499`), MX340/350/360/410/420 (`MX340–428`, glass only) | Canon BJL raster | Yes (glass/flatbed) | 🟡 Expected to work upstream; not physically validated here |
| **Canon PIXMA (Print Only)** | P200, iP2700 (`iP2700–2788`), iP2800 (`iP2810–2899`) | Canon BJL raster | No scanner | 🟡 Expected to work upstream; not physically validated here |
| **Canon G1010 / G1810 (experimental)** | Reported G1810 `04a9:183c`; `canon-g1010` | G1000-based plain-paper BJL candidate, 300/600 dpi | No scanner | 🧪 Reference-stream tested; **G1810 physical compatibility unverified** ([scope and limitations](docs/canon-g1010-experimental.md)) |
| **Brother MFC-7360** | **MFC-7360**, MFC-7360N ([print notes](docs/brother-mfc7360.md)) | Monochrome single-sided (`HBP`), A4/Letter, 300/600 dpi | Flatbed JPEG Web Scan only (no eSCL; [scan notes](docs/brother-web-scan.md)) | 🧪 MFC-7360 physically passed **A4 / 150 dpi** flatbed streaming scan (`0.3.18`), signed LAN OTA (`0.3.20`), and one iPhone AirPrint job (`0.3.19`); 300/600 dpi scan, Windows 9100 output, and `7360N` still need validation |
| **Brother MFC-7470D** | **MFC-7470D** | Monochrome single-sided (`BR-Script3` / PostScript Level 2), A4/Letter, 300/600 dpi | Flatbed JPEG Web Scan only (no eSCL; [notes](docs/brother-web-scan.md)) | 🧪 Verified in native host tests + QEMU emulation; pending real hardware output, USB, and scan testing |
| **Generic USB / LAN Printers (`CMD:` / SNMP v1 / TCP `9100` / IPP `:631`)** | Lasers, MFPs, InkTank, and Thermal labels supporting **PCL5e** (`generic-pcl5e`), **PCL 6 / PCL-XL** (`generic-pclxl` / `generic-pclxl-color`), **PostScript Level 2** (`generic-ps`), **PCLm** (`generic-pclm`), **IPP / PWG Raster** (`generic-ipp-pwg` + USB `7/1/4`), **Brother HBP** (`generic-brlaser`), **Epson ESC/P-R** (`epson-escpr`), **Samsung/Xerox SPL2** (`generic-spl2`), **HP ZjStream** (`hp-zjstream` for LaserJet 1020/1018/1005/1022/M1319f via clean-room ITU-T T.82 JBIG1 + user-uploaded cold-boot `prn_fw` Flash slot), **HP ZjStream Pro** (`hp-zjstream-pro` for LaserJet Pro P1102/P1102w/P1106/P1108/P1566/P1606dn/M1132/M1136; disable HP Smart Install on PC first so USB enumerates as class `7`), **HP XQX** (`hp-xqx` for LaserJet P1005/P1006/P1007/P1008/P1505/M1005/M1212nf via clean-room ITU-T T.82 JBIG1 + `prn_fw` cold-boot slot), **Canon CAPT v2/v3** (`canon-capt` LBP2900, `canon-capt-lbp3000` LBP3000, `canon-capt-v3` LBP3010/3018/3100, `canon-capt-lbp6000` LBP6000/6018 via bidirectional USB Bulk IN/OUT + clean-room Hi-SCoA), **ESC/POS**, **TSPL**, and **ZPL II** | Auto-matched over USB via `VID:PID`, IEEE 1284 `CMD:`, or `7/1/4` interface, or probed on LAN via SNMP v1 (`161`) + TCP (`9100`/`631`) | N/A in generic/network mode | 🧪 Verified in native host unit + loopback/bidirectional CAPT + `jbgtopbm` oracle CI tests; pending real hardware acceptance per model |

- 🟢 Validated on real printer
- 🟡 Expected to work upstream; not physically tested on this board yet
- 🧪 Experimental: host/QEMU covered (`MFC-7360` has partial real-hardware scan/OTA/AirPrint verification as noted above; full print/DPI matrix still pending)

---

## Hardware & Controls

### Board & USB Wiring

You need an **ESP32-S3-N16R8** (16 MB Flash, 8 MB Octal PSRAM) development board with **two USB-C ports**:

<p align="center">
  <img src="docs/amazon.png" alt="Dual USB-C ESP32-S3 board" width="46%" />
  &nbsp;&nbsp;
  <img src="docs/IMG_3538.jpeg" alt="Connecting to the COM UART port" width="46%" />
</p>

1. **Computer / Flashing (`COM`)**: Connect your PC to the port labeled **`COM`** (UART) for flashing and 115200-baud serial logs.
2. **Printer (`USB`)**: Plug the USB printer/MFP into the port labeled **`USB`** (native USB OTG).
3. **OTG 5 V VBUS**: Many ESP32-S3 dev boards require bridging the **`USB-OTG`** solder jumper (or supplying VBUS per your board's schematic) so the printer detects 5 V plug presence. Follow your board's schematic—do not blindly short pads.

### Button Gestures (`BOOT` / `GPIO4`)

| Gesture | Device State | Action |
| :--- | :--- | :--- |
| **Single press** | Normal (OLED sleeping) | Wakes the optional OLED screen without triggering an action |
| **Single press** | Idle (OLED awake / none) | Starts a scan |
| **Double press** | Idle | Prints the built-in test page |
| **Hold ~2 s** | Printing or scanning | Cancels the active job |
| **Hold 3–5 s & release** | Idle | Unlocks legacy bare-`.bin` OTA for 2 minutes and prints an 8-digit one-time code to UART |
| **Hold ≥ 6 s & release** | Idle | Reboots into the Wi-Fi setup hotspot (keeps saved Wi-Fi unless a new one succeeds) |

### Onboard Status LED (`GPIO48` WS2812 RGB)

The RGB LED on `GPIO48` is independent of the board's red power LED:

| Color & Pattern | Meaning |
| :--- | :--- |
| 🔵 **Slow blue blink** | Connecting to saved Wi-Fi or waiting for network services |
| 🔵 **Solid blue** | Setup hotspot (`OnePrint-Setup-XXXXXX`) is active |
| 🟡 **Solid yellow** | Online on Wi-Fi, no supported USB printer attached |
| 🟢 **Solid green** | Online and USB printer ready |
| 🟢 **Green blink** | Actively printing (IPP, TCP 9100, or test page) |
| 🩵 **Cyan blink** | Actively scanning (Web, eSCL, or button) |
| 🟣 **Slow purple blink** | Legacy bare-`.bin` OTA armed — waiting for upload |
| 🟣 **Fast purple blink** | Writing OTA partition or verifying new boot — **do not power off** |
| 🔴 **Fast red blink** | Recent job or OTA failure (auto-clears after ~3 s) |
| ⚪ **White flash** | Idle AirPrint "Identify Printer" request received |

### Optional SSD1315 OLED & External Buttons

Connect an SSD1315 I2C OLED **before powering on** (detected at boot only) and optional momentary buttons wired to `GND`:

| Peripheral | Pin Mapping | Function |
| :--- | :--- | :--- |
| **SSD1315 OLED** | `VCC -> 3V3`, `GND -> GND`, `SCL -> GPIO41`, `SDA -> GPIO42` | Displays IP, setup portal URL, and printer/scan status |
| **Button 1** | `GPIO4 <-> GND` | Mirrors `BOOT` gestures (scan, test page, cancel) |
| **Button 2** | `GPIO5 <-> GND` | User hook in `on_user_button()` (`src/main.c`) |

<p align="center">
  <img src="docs/IMG_3568.jpeg" alt="Optional SSD1315 OLED wiring and status screen" width="76%" />
</p>

---

## Device Settings

After provisioning, open **设备设置 (Device Settings)** (`/#/settings`) in the normal LAN workbench. Set the AirPrint discovery name, `.local` hostname, DHCP/static IPv4, or the print/scan IP/MAC allowlist without entering the setup hotspot. Network changes restart the bridge; allowlist changes apply to new requests immediately and remain disabled by default. Mix up to 12 IP (IPv4/IPv6) and MAC rules, with separate print/scan permissions. Enter a MAC manually or add the current device when its MAC is available. A MAC rule uses the connection interface's exact, on-link ARP/NDP neighbor entry; it does not follow routed clients, guess a gateway MAC, or grant access on an unresolved entry. MACs may rotate or be spoofed; this is not authentication. Remove stale IP rules when replacing them with a MAC rule. BOOT and the setup hotspot are still available for recovery. There is no administrator authentication yet: anyone on the reachable LAN can change these settings. Use only on a trusted LAN.

## Workbench printer destinations

Under **File Printing → Workbench printers**, keep one supported USB printer and up to four RAW TCP network printers (usually port 9100) configured at once. Select a destination for each file print. The workbench processes one IPP job at a time; AirPrint keeps the legacy default destination, and incoming TCP 9100 still passes through to USB. Network destinations require a matching RAW driver, do not add DNS-SD announcements or scanning, and remain subject to the device print allowlist.

## Experimental virtual USB (USB/IP)

Set `USBIP=1` and `MODE=normal` in the local build configuration and rebuild to export a directly attached USB printer over TCP 3240. This is an **exclusive USB mode**: the local USB AirPrint, RAW 9100 and web scan backends cannot use the exported device. Network printer/scanner targets, settings and OTA remain available. USB/IP is off by default. A client on the station IPv4 subnet must match an enabled allowlist rule granting **both print and scan**; change those rules in the physical setup hotspot, not the LAN workbench. Do not forward the port to the Internet. See [the USB/IP guide](docs/usbip.zh-CN.md) for the client commands and validation limits.

## Setup & Wi-Fi Provisioning

### Step 1: Optional Configuration (`.env`)

On first build, `.env.example` is copied to `.env` (git-ignored) and baked into `src/local_config.h`. Leave `WIFI_SSID` / `WIFI_PASSWORD` blank to configure Wi-Fi from your phone:

```ini
WIFI_SSID=
WIFI_PASSWORD=
PRINTER_NAME=OnePrint
HOSTNAME=oneprint
MODE=normal   # normal | debug | dev
RAW9100=1     # 1 = enable TCP 9100, 0 = disable
LAN_TOKEN=    # optional token protecting /update* and scan actions
```

### Step 2: Build & Flash

- **Windows ESP-IDF (`ESP32-S3-N16R8`)**:
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-n16r8.ps1
  ```
  Outputs app binary `build/usb_host_probe.bin`, `build/flash_args`, and full merged image `build/esp32-print-bridge-n16r8.bin`.
- **PlatformIO**:
  ```bash
  pio run -t upload
  # If multiple serial devices are attached:
  pio run -t upload --upload-port /dev/cu.usbmodem...
  ```

> [!CAUTION]
> Flashing the `0x0` merged image (`build/esp32-print-bridge-n16r8.bin`) overwrites the **NVS** partition (erasing saved Wi-Fi & hotspot passwords). For upgrades on already-configured boards, use **OTA** or flash only the app/bootloader offsets from `build/flash_args`.

### Step 3: Browser Wi-Fi Provisioning (`http://192.168.4.1/`)

1. On a fresh board (or after holding `BOOT` for ≥ 6 s while idle, or ~30 s Wi-Fi failure), connect your phone/PC to the **`OnePrint-Setup-XXXXXX`** hotspot using the initial WPA2 password **`12345678`**.
2. Open **`http://192.168.4.1/`** (plain HTTP). Pick your **2.4 GHz** Wi-Fi network (or enter hidden network credentials) and submit. The bridge validates DHCP IPv4 before saving to NVS, then closes the setup hotspot and launches print/scan services.
3. Click **`/manage`** at the bottom of the portal to change the default `12345678` hotspot password immediately after initial setup.
4. Rejoin your main Wi-Fi and open **`http://oneprint.local/`** (or the board's IP).

---

## Firmware Updates (OTA)

### Option A: Zero-Touch Signed LAN OTA (`.espota`, Recommended)

Starting from `0.3.13-ota-base`, firmware signed with the maintainer's **ECDSA P-256** key (`tools/sign_ota.ps1`) updates seamlessly over Wi-Fi—no `BOOT` button or UART cable needed, and NVS credentials are preserved:

- **Browser UI**: Open **`/update`** on the device workbench and upload `next.espota`.
- **CLI (`tools/signed_ota.py` or `curl`)**:
  ```powershell
  python tools/signed_ota.py oneprint.local next.espota
  # Or directly:
  curl.exe --fail-with-body -H "Content-Type: application/octet-stream" --data-binary "@next.espota" "http://oneprint.local/update/signed"
  curl.exe "http://oneprint.local/update/status"
  ```
- Firmware enforces strictly higher `MAJOR.MINOR.PATCH` versions (anti-rollback), writes the inactive OTA slot, and confirms boot once Wi-Fi, IPP, and HTTP stay healthy for 20 s (auto-rolling back after 180 s on crash).

### Option B: Legacy Bare `.bin` OTA (UART One-Time Code)

1. Connect the UART monitor (`115200` baud). With the bridge idle, hold **`BOOT` for 3–5 s** and release (LED blinks slow purple).
2. Copy the 8-digit code from UART (valid for 120 s, max 5 tries) and upload **`build/usb_host_probe.bin`** at `/update` (**never** upload a merged flash image or QEMU binary).

---

## Development, Emulator & QEMU Verification

```bash
# 1. Run native host unit/protocol emulator tests & launch mock printer/scanner on :8631
make -C host && cd host && ./airprint_host

# 2. Develop Svelte Web Workbench with hot reload against mock host or real board
cd web && npm install && npm run dev
# Or target real hardware:
DEVICE=http://<board-ip> npm run dev

# 3. Flash with MODE=dev (simulates printing & returns built-in scan test page without hardware)
```

For full QEMU integration tests (`ESP32-S3` emulated Ethernet, provisioning, signed OTA rollback, and Brother MFC-7470D checks):

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-n16r8.ps1 -Qemu
python tools/qemu_bridge_smoke.py <path-to-qemu-system-xtensa> --check-timeout
```

See [`AGENTS.md`](AGENTS.md) for the complete architecture, protocol internals, host tests (`tools/run_tests.sh`), and QEMU test flags (`-Provisioning`, `-Brother`, `-Brother7470D`, `--ota`).

<details>
<summary><b>Repository Layout</b></summary>

```text
ESP32-S3-PrintServer/
├── components/
│   ├── airprint/      # IPP / AirPrint & eSCL / AirScan protocol core
│   ├── canon_bjl/     # Canon BJL command encoding & test-page renderer
│   ├── oled/          # Optional SSD1315 I2C status UI
│   ├── printers/      # Model drivers (Canon PIXMA series, Brother MFC-7360/7470D)
│   ├── scanner/       # Canon & Brother USB scan drivers, JPEG encoder, scan service
│   └── webui/         # Embedded static web server asset wrapper
├── docs/              # Hardware photos, UI screenshots, banner, Brother notes
├── host/              # Native POSIX/host unit tests & local AirPrint/eSCL simulator
├── src/               # ESP-IDF application: USB host, Wi-Fi/AP portal, 9100, OTA, LED, OLED
├── tools/             # N16R8 build scripts, QEMU smoke suite, P-256 OTA signing & checks
├── web/               # Svelte + PDF.js Web Workbench source & Playwright/Node tests
├── AGENTS.md          # Engineering record & strict verification rules
├── platformio.ini     # PlatformIO build configuration
└── sdkconfig.defaults # ESP32-S3-N16R8 PSRAM, cache, LwIP, rollback & coredump defaults
```

</details>

---

## Adding a printer

Each printer profile lives in `components/printers/` and is registered in `components/printers/printers.c` (`printer_drivers[]`, matched automatically via `VID:PID` and USB `MFG`/`MDL`).

- A **Canon PIXMA** whose BJL stream matches the MG2500 series is typically one entry in `components/printers/canon_pixma.c`.
- Other protocols/vendors (such as HBP or BR-Script3) add a new driver file under `components/printers/` plus `CMakeLists.txt` and `host/Makefile` entries, backed by native host tests and real-printer verification. See [`AGENTS.md`](AGENTS.md) for full details.

---

## License

MIT License — see [`LICENSE`](LICENSE).

- Printer and scanner protocols reference [Gutenprint](https://gimp-print.sourceforge.io/) and [SANE](http://www.sane-project.org/) (`pixma` backend).
- Embedded JPEG DCT is adapted from Independent JPEG Group's `jfdctint.c`.
- Web Workbench bundles [Svelte](https://svelte.dev/) (MIT) and [pdf.js](https://mozilla.github.io/pdf.js/) (Apache-2.0).
