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
```

What it does:

- finds `usbip.exe` (Program Files\USBip or PATH) and attaches `1-1`;
- reads the USBPRINT nodes and picks the one whose `USB Monitor\Ports\<port>`
  device is **currently connected** (never hard-codes USB001/USB002/USB003);
- reuses the queue on that port or creates `OnePrint USB/IP` with the driver
  Windows selected (falls back to the inbox Microsoft PCL6 class driver);
- clears a stale work-offline flag via `Win32_Printer.WorkOffline`;
- optionally prints the Windows test page and detaches.

## Driver fallback

If the vendor driver is not installed, install the inbox PCL6 class driver and
create the queue on the detected port:

```powershell
Add-PrinterDriver -Name 'Microsoft PCL6 Class Driver' -InfPath "$env:windir\INF\prnms005.inf"
Add-Printer -Name 'OnePrint USB/IP' -DriverName 'Microsoft PCL6 Class Driver' -PortName USB003
```

The MFC-7470D advertises `CMD:PJL,PCL,PCLXL`, so PCL6 output is accepted.

## Verified on hardware (2026-12-10)

- Firmware `0.3.114-usbip-eoj` in `ota_0`, `valid`.
- Windows test page to the auto-created queue:
  `proxy OUT ep=1 len=261170 ok=1`, `proxy OUT ep=1 len=45 ok=1`,
  `proxy job end: PJL EOJ`, `raw9100: job sent to USB`; the USB/IP session
  stayed attached.
- Job boundary: the proxy closes the local 9100 job on `@PJL EOJ` (250 ms
  after the last byte) with a 5 s fallback for streams without PJL, instead of
  guessing from a 1.5 s idle timer. The end-of-job detector is host-tested for
  split chunks, case and a false `@PJL JOB` match.
- Local TCP 9100 still accepts a PJL query (`raw9100: job sent to USB`), the
  web/API and 631 listeners stay up, and the scanner remains present.
- A usbip-win2 `attach` CLI process stays in the foreground while the session
  is mounted; end it (or use `--once`) before `usbip detach` if detach stalls.

## Common failure modes

| Symptom | Cause |
| --- | --- |
| `USBPRINT\UnknownPrinter` | GET_DEVICE_ID missing/wrong two-byte length prefix |
| Session drops on the first print page | bulk OUT URB > firmware transfer cap |
| Queue shows `Work Offline` | the UDE port was detached; re-attach and clear it |
| Queue on the wrong `USBnnn` | use the installer's connected-port detection |
