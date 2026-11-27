# ESP32-S3 Print Server

[中文使用说明 / N16R8 构建](README.zh-CN.md)

A fork of [ngxson/esp32-usb-to-airprint](https://github.com/ngxson/esp32-usb-to-airprint) (base commit in `UPSTREAM_REVISION`). Adds TCP 9100 (RAW/JetDirect), Wi-Fi provisioning, a Chinese web workbench, signed OTA and Brother drivers alongside AirPrint and, on supported Canon devices, AirScan. See the [current hardware test status and known issues](README.zh-CN.md#当前状态与已知问题) before installing.

> [!IMPORTANT]
> This project is actively looking for contributors to add support for more printers. Most importantly, you need to really own the printer you add: every driver must be tested on the real hardware, not only in emulation. See [Adding a printer](#adding-a-printer) to get started.


Turns supported USB-only printers into a wireless printer and, where supported, a scanner. An ESP32-S3 board plugs into the printer's USB port and joins your WiFi:

- **Print** from iPhone, iPad and Mac (AirPrint), Android (Mopria) and Linux, with no drivers or apps.
- **Scan** from any browser, from Image Capture and Preview on a Mac, or with the button on the board.
- **A web app** on your phone or computer: print PDFs and pictures, scan, keep the files in the browser, and put pages together (rotate, crop, ID card copies) into a PDF.

![](./docs/IMG_3577.jpeg)

| | |
|---|---|
| ![](./docs/screenshot-printer.png) | ![](./docs/screenshot-scanned.png) |
| ![](./docs/screenshot-files.png) | ![](./docs/screenshot-process.png) |

## Supported printers

| Series | Models | Scan |
|---|---|---|
| 🟢 MG2500 | MG2550S | yes |
| 🟡 MG2400 | MG2410 to MG2490 | yes |
| 🟡 MG2500 | MG2510 to MG2590, including the PIXMA MG2580S alias | yes (flatbed) |
| 🟡 P200 | P200 | no scanner |
| 🟡 MG2900 | MG2910 to MG2990 | yes |
| 🟡 MG3000 | MG3010 to MG3090 | yes |
| 🟡 E470 | E470 to E478 | yes |
| 🟡 E460 | E460 to E468 | yes |
| 🟡 iP2800 | iP2810 to iP2899 | no scanner |
| 🟡 E3100 | E3170 to E3195 | yes |
| 🟡 TS3100 | TS3110 to TS3195 | yes |
| 🟡 MP230 | MP230 to MP237 | yes |
| 🟡 iP2700 | iP2700 to iP2788 | no scanner |
| 🟡 MP250, MP270, MP280 | MP250 to MP288 | yes |
| 🟡 MP490, MP493, MP495 | MP490 to MP499 | yes |
| 🟡 MX340, MX350 | MX340 to MX358 | yes (glass only) |
| 🟡 MX360, MX410, MX420 | MX360 to MX428 | yes (glass only) |
| 🧪 Brother MFC-7360 series | MFC-7360, MFC-7360N; experimental monochrome printing ([notes](docs/brother-mfc7360.md)) | experimental flatbed web scan ([notes](docs/brother-web-scan.md)); no eSCL |
| 🧪 Brother MFC-7470D | MFC-7470D; experimental monochrome single-sided printing via BR-Script3 | experimental flatbed web scan ([notes](docs/brother-web-scan.md)); no eSCL |

- 🟢 Validated on real printer
- 🟡 Expected to work, not tested on real hardware yet.
- 🧪 Experimental: printing and scanning paths tested without hardware; USB, Bonjour, paper output and real scans still need validation.

The same firmware recognizes one attached USB printer at a time. RAW 9100 requires USB printer protocol 1 or 2 and printer-ready data from the matching client driver. Check that interface on the MG2580S before relying on RAW; protocol 3 alone is not supported for RAW. Other printers? Please open an issue or a PR.

## What you need

Just one thing: An ESP32-S3 dev board with two USB-C ports:

![](./docs/amazon.png)

Optionally: a SSD1315 OLED screen and a 3D-printed case, see later in this tutorial

## Setup

**Step 1: Hardware.** Plug the ESP32-S3 into your computer via the COM port on the ESP32 board (NOT the port labelled "USB")

![](./docs/IMG_3538.jpeg)

**Step 2: Settings.** Build once (`pio run`): this creates the optional `.env`. To use browser setup, leave the Wi-Fi fields empty. Other settings can still be changed before building:
   ```
   PRINTER_NAME=Canon MG2500 (ESP32)
   HOSTNAME=canon-mg2500
   MODE=debug
   ```
   `MODE=debug` lets you update the board over WiFi later (see below); `MODE=normal` does without. Legacy Wi-Fi values in `.env` are still accepted as initial defaults; values saved by setup take priority.

**Step 3: Flash.** Connect the board's **COM** port to your computer and run `pio run -t upload`. PlatformIO finds the board's serial port; if several are connected, add `--upload-port /dev/cu.usbmodem…`.

**Step 4: Wi-Fi setup.** On an unconfigured board, join `ESPPrint-Setup-XXXXXX` using the initial WPA2 password `12345678` and open `http://192.168.4.1/`. Use the Hotspot Management link (`/manage`) to replace the initial password. The new password takes effect the next time the hotspot starts and does not change the router credentials. Enter your 2.4 GHz network credentials. The bridge only saves them after it obtains an IPv4 address, and starts printing services after closing the setup hotspot. To change the network, hold BOOT for six seconds and release while the device is idle. See [中文配网说明](README.zh-CN.md#手机热点配网).

## Using it

Plug the printer to the port labelled "USB"

NOTE: You may also need to bridge the "USB-OTG" solder join on the board, so that it supplies 5V to the printer. While the printer doesn't actively use 5V, it sense the USB plug using this signal.

- **The web app:** open `http://canon-mg2500.local/` (your `HOSTNAME`) on your phone or computer.
- **The button on the board** (BOOT, or one on GPIO4): press to scan, press twice for a test page, hold 2 s to cancel.
- **Print from a phone or a Mac:** on an iPhone, Share → Print and pick the printer. On a Mac, add it in System Settings → Printers & Scanners.
- **Scan on a Mac:** open Image Capture (or Preview → File → Import from Scanner) and pick the printer.

## RGB status and firmware updates

The GPIO48 RGB LED is independent of the board's power LED. Blue slow blink means connecting; solid blue is the setup hotspot. Solid yellow is online without a USB printer, solid green is ready, green blink is printing, and cyan blink is scanning. Red fast blink indicates a recent failure. Purple slow blink means OTA is unlocked; purple fast blink means updating or verifying the new boot. A white burst identifies the printer on request while idle.

Once this version is installed, open **固件更新 / OTA firmware update** (`/update`) on the device. With the bridge idle and the 115200-baud UART log open, hold BOOT for about 3–5 seconds and release (six seconds or more is Wi-Fi setup). Use the one-time code printed on UART within two minutes and upload the **real board application** `build/usb_host_probe.bin`, not a merged flash image or a QEMU binary. The update writes the inactive slot without changing NVS and rolls back if the new boot fails to confirm. Keep power connected until the page reports success. Use only on a trusted LAN: this is HTTP, not HTTPS or signed firmware. [中文步骤](README.zh-CN.md#网页固件更新ota)

## Adding OLED screen and buttons

This step is **optional**, you can connect a SSD1315 OLED screen with the pinout below:

| OLED | ESP32-S3 |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SCL | GPIO41 |
| SDA | GPIO42 |

Connect it before powering on: the board only looks for it at startup.

![](./docs/IMG_3568.jpeg)

For buttons, wire each one between a pin and GND:

| Button | ESP32-S3 | Action |
|---|---|---|
| 1 | GPIO4 | Same as BOOT (scan, test page, cancel) |
| 2 | GPIO5 | Not assigned: add your own in `on_user_button()` (`src/main.c`) |

While the screen is off, a press only wakes it up.

## Development

Set `MODE=dev` and flash: print jobs are processed but not printed, and scans show a built-in test page.

On the computer, without the board: `make -C host && cd host && ./airprint_host`, then open http://localhost:8631/ (an emulated printer and scanner). To work on the web app with live reloading: `cd web && npm run dev` (it talks to that server; `DEVICE=http://<board IP> npm run dev` talks to the board).

Technical details are in [AGENTS.md](AGENTS.md).

## Adding a printer

Each printer model is a driver in `components/printers/`, listed in `printers.c`; the firmware picks the one of the printer that is plugged in. A Canon PIXMA whose stream is close to the MG2500's is one line in `canon_pixma.c`; another printer is a new file in the same folder. See [AGENTS.md](AGENTS.md) for details.

## License

MIT, see [LICENSE](LICENSE).

The printer and scanner protocols follow [Gutenprint](https://gimp-print.sourceforge.io/) and [SANE](http://www.sane-project.org/)'s pixma backend. The JPEG encoder's DCT is a translation of libjpeg's `jfdctint.c`: this software is based in part on the work of the Independent JPEG Group. The web UI bundles [Svelte](https://svelte.dev/) (MIT) and [pdf.js](https://mozilla.github.io/pdf.js/) (Apache-2.0).
