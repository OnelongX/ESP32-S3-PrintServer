# Windows USB/IP virtual printer

OnePrint exposes the printer attached to the ESP32-S3 as a standard **USB
Printer Class** device over USB/IP (TCP 3240). Windows imports it with
[usbip-win2](https://github.com/vadimgrn/usbip-win2) (UDE driver). The firmware
keeps the physical printer on its local USB host and forwards the remote bulk
OUT stream into its own TCP 9100 pipeline, so the local 9100/631/web scan
services are not replaced.

## Why no custom printer INF is needed

`usbprint.sys` reads the IEEE 1284 device ID from the virtual printer and
derives the PnP hardware ID:

```
USBPRINT\<MFG><MDL(max 20 chars)><4-char checksum>
```

For this printer that is `USBPRINT\BrotherMFC-7470DA771`, which the already
installed Brother MFC-7470D INF matches. Windows PnP then installs the driver
and creates a queue on the auto-created `USBnnn` port. A custom INF would have
to ship (and sign) the vendor driver; it is not required and is not
redistributed here.

The two firmware requirements for this to work are:

1. `GET_DEVICE_ID` returns the two-byte IEEE 1284 **string length** followed by
   the string (`00 50` + 80 bytes for the MFC-7470D). A bare string, or the
   total transfer length (82), makes Windows create `USBPRINT\UnknownPrinter`.
2. A single bulk OUT URB from usbprint can be hundreds of KiB (261,114 bytes
   for the Windows test page); the firmware streams it instead of rejecting it
   above 64 KiB.

## Installer

Run from an elevated PowerShell when a printer queue has to be created or a
stale work-offline flag cleared; attach/detect/test-page work unelevated:

```powershell
.\install-oneprint-usbip.ps1 -Device 192.168.3.151
.\install-oneprint-usbip.ps1 -Device 192.168.3.151 -TestPage
.\install-oneprint-usbip.ps1 -Device 192.168.3.151 -Detach
.\install-oneprint-usbip.ps1 -Clean -WhatIf   # list stale USBIP queues
.\install-oneprint-usbip.ps1 -Clean           # remove them (elevated)
```

What it does:

- finds `usbip.exe` (Program Files\USBip or PATH) and attaches `1-1`;
- reads the USBPRINT nodes and picks the one whose `USB Monitor\Ports\<port>`
  device is **currently connected** (never hard-codes USB001/USB002/USB003);
- reuses the queue on that port or creates `OnePrint USB/IP` with the driver
  Windows selected (falls back to the inbox Microsoft PCL6 class driver);
- clears a stale work-offline flag via `Win32_Printer.WorkOffline`;
- optionally prints the Windows test page and detaches;
- `-Clean` removes queues named `USBIP *` on USBPRINT ports (use `-WhatIf` to
  list only); it does not remove PnP nodes or a working `OnePrint USB/IP`.

## OnePrint (single app)

Build on Windows with the system .NET Framework compiler (no ps2exe/Inno
needed):

```powershell
.\windows\build-tray.ps1
```

Run `windows\dist\OnePrintTray.exe`. It is the only OnePrint app: it embeds
`install-oneprint-usbip.ps1` and starts as a tray client. On start it attaches
the ESP32, reuses/creates the USBPRINT queue and shows a tray icon (green
ready, orange connecting, blue paused, red error). The menu has reconnect,
detach + pause auto-attach, test page, printers, clean preview/clean
(`USBIP *` queues), settings (IP, autostart), a log window, elevated restart
and exit; a 10 s timer reconnects when the device drops.

Headless modes:

```powershell
windows\dist\OnePrintTray.exe --no-attach       # manual mode, no auto attach
windows\dist\OnePrintTray.exe --selftest
windows\dist\OnePrintTray.exe --status
windows\dist\OnePrintTray.exe --clean-whatif    # list stale USBIP queues
```

usbip-win2 and the vendor printer driver are still required; the EXE is
unsigned.

## Driver fallback

If the vendor driver is not installed, install the inbox PCL6 class driver and
create the queue on the detected port:

```powershell
Add-PrinterDriver -Name 'Microsoft PCL6 Class Driver' -InfPath "$env:windir\INF\prnms005.inf"
Add-Printer -Name 'OnePrint USB/IP' -DriverName 'Microsoft PCL6 Class Driver' -PortName USB003
```

The MFC-7470D advertises `CMD:PJL,PCL,PCLXL`, so PCL6 output is accepted.

## Host tests

On Windows, with gcc in PATH:

```powershell
.\tools\run-usbip-tests.ps1
```

It builds and runs `host/usbip_wire_host` and `host/usbip_session_host` with no
board access. The session test covers the proxy path (Canon interface 1,
GET_DEVICE_ID prefix, string 0, control/cached status, reverse IN, UNLINK, ACL
revoke, abort EIO, IMPORT, backpressure and a 261 KB bulk OUT); the wire test
covers framing, the 1284 prefix, printer-only config, multi-page PJL EOJ and
the PS `%%EOF` gate.

## Verified on hardware (2026-12-10)

- Firmware `0.3.115-usbip-if` (Brother on interface 0) and the signed OTA chain
  `0.3.113` → `0.3.116-ota-test` were verified on hardware.
- Windows test page to the auto-created queue:
  `proxy OUT ep=1 len=261170 ok=1`, `proxy OUT ep=1 len=45 ok=1`,
  `proxy job end: PJL EOJ`, `raw9100: job sent to USB`; the USB/IP session
  stayed attached.
- Job boundary: the proxy closes the local 9100 job on `@PJL EOJ` (250 ms
  after the last byte) or PostScript `%%EOF` (after a `%!PS` magic), with a 5 s
  fallback for streams without a marker. The detector is host-tested for
  split chunks, case, a false `@PJL JOB` match, multi-page form feeds and a
  `%%EOF`-looking binary stream.
- Host-only 0.3.132 coverage (fake USB, no board): Canon interface 1 → 0
  rewrite, string 0 LANGID, any-endpoint UNLINK, ACL revoke, IMPORT, 261 KB
  streamed OUT and `proxy_write` backpressure; both host binaries build
  warning-free. This is not Canon hardware acceptance.
- Local TCP 9100 still accepts a PJL query (`raw9100: job sent to USB`), the
  web/API and 631 listeners stay up, and the scanner remains present.
- A usbip-win2 `attach` CLI process stays in the foreground while the session
  is mounted; end it (or use `--once`) before `usbip detach` if detach stalls.

## Known limitations

- Bulk IN forwards the printer's reverse data that the local driver queued
  (bounded 4 KB ring; empty returns 0), and `GET_PORT_STATUS` serves the last
  cached port status (default `0x18`). Both are host-tested but not yet
  validated with a real vendor driver; paper/error bits can lag.
- Canon MG2580S interface-1 binding is host-tested only; real acceptance was
  deferred because the parallel session repeatedly overwrote the 0.3.13x test
  build.
- One USB/IP client at a time; TCP 3240 is plaintext and restricted by the LAN
  ACL, not by administrator authentication.
- A raw PCL stream without `@PJL EOJ` still uses the 5 s idle fallback.
  `%%EOF` is honored only after `%!PS` to avoid closing on a chance match in
  binary data.
- The installer removes stale `USBIP *` queues only with `-Clean`; it does not
  remove PnP nodes or a working `OnePrint USB/IP` queue.

## Common failure modes

| Symptom | Cause |
| --- | --- |
| `USBPRINT\UnknownPrinter` | GET_DEVICE_ID missing/wrong two-byte length prefix |
| Session drops on the first print page | bulk OUT URB > firmware transfer cap |
| Queue shows `Work Offline` | the UDE port was detached; re-attach and clear it |
| Queue on the wrong `USBnnn` | use the installer's connected-port detection |

## AirUSB discovery

The firmware advertises the USB/IP listener as `_usbip._tcp` (and the optional
`_oneprint-usbip._tcp`) with TXT `model=OnePrint,v=1,busid=1-1`.

The tray discovers it with a small built-in mDNS client (`AirUsb.cs`):

1. multicast query on `224.0.0.251:5353` for both service types;
2. unicast QU query straight to the configured device IP on 5353, so a PC
   firewall that drops multicast still resolves the device;
3. parses PTR/SRV/TXT/A, takes `busid` from TXT, then attaches with
   `install-oneprint-usbip.ps1 -Device <ip> -BusId <busid>`.

Right-click -> "重新发现 AirUSB" re-runs discovery. The CLI prints the result
into `%LOCALAPPDATA%\OnePrint\discover.txt`:

```
OnePrintTray.exe --discover
```

If discovery stays empty, allow the tray through Windows Firewall for UDP 5353
inbound, and confirm the PC and the device are on the same L2 network
(no AP isolation / VLAN separation).
### One-click firewall repair

If discovery stays empty, right-click the tray icon and choose
"修复 AirUSB 发现（防火墙）" (one UAC prompt), or run the installer once from an
elevated PowerShell:

```
install-oneprint-usbip.ps1 -FixDiscovery
```

It adds an idempotent `OnePrint AirUSB mDNS` inbound UDP 5353 rule scoped to
`OnePrintTray.exe` and touches no other firewall rule. Manual USB/IP attach by
IP keeps working even when discovery is unavailable. Keep `pktmon`/Wireshark
out of the product; they are only for diagnosing why a network never answers.
## Windows WIA/TWAIN over USB/IP is not supported

The vendor WIA driver (`BrWi209d`) rejects the UDE virtual device: the WIA item
enumerates 34 properties, but `Item.Transfer` fails with `0x80004005` and the
firmware scan state never leaves `idle` (no request reaches USB/IP). Use the
local web/phone scan for scanning, or connect the scanner directly to the PC for
WIA/TWAIN. Details and evidence: `docs/usbip-wia-limitation.md`.