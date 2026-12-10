# USB/IP optimization worktree

Isolated worktree for the USB/IP printer work, created 2026-12-10 because two
sessions were building/flashing the same checkout and board.

- Worktree: `C:\Users\GYKJ\Desktop\esp32\oneprint-usbip-opt`
- Branch: `usbip-opt`
- Base: `8aa6586` (main)
- Commits:
  - `60b3c9f` snapshot of the shared working tree at 2026-12-10 12:35
  - `3d20990` the optimization (PJL EOJ job boundary + device lock)
- Focused patch for the main worktree: `usbip-eoj.patch`
  (verified with `git apply --check` against `oneprint-main-integration`).

## What changed

1. **PJL end-of-job detection** (`src/usbip_wire.c/.h`):
   `usbip_eoj_feed()` streaming detector for `@PJL EOJ`, case-insensitive,
   split-chunk safe. Host tests cover a false `@PJL JOB`, cross-chunk match,
   lowercase and reset.
2. **Job close** (`src/usbip_server.c`): the proxy now closes the local 9100
   job 250 ms after the last byte once `@PJL EOJ` was seen, with a 5 s idle
   fallback for streams without PJL (raw PCL/PS). The old behavior was a blind
   1.5 s idle close, which could split a slow multi-page job and always held
   the local job for 1.5 s.
3. **Device lock** (`tools/device-lock.ps1`): cross-worktree lock at
   `<Desktop>\esp32\.device-lock`; `run` holds the lock while a command runs and
   refuses when another esptool/serial/COM6 process is active.
4. Version in this worktree: `0.3.114-usbip-eoj` (the focused patch excludes
   `CMakeLists.txt`, so bump the version when applying it to main).

## Verified on hardware

- Flashed app-only to `ota_0` under the device lock; `/update/status`:
  `0.3.114-usbip-eoj`, `ota_0`, `valid`.
- Windows test page to `USBIP Diag` (USB002), serial log:
  ```
  proxy connected to local 9100
  proxy OUT ep=1 len=261170 ok=1
  proxy OUT ep=1 len=45 ok=1
  proxy job end: PJL EOJ
  raw9100: job sent to USB
  ```
  `proxyBytes=261215`, `proxyUrbs=2`, session stayed attached.
- Local 9100/631/80 and the scanner came back after detach; USB/IP re-enabled
  and left ready without a client.

## Apply to the main worktree

```powershell
cd C:\Users\GYKJ\Desktop\esp32\oneprint-main-integration
git apply ..\oneprint-usbip-opt\usbip-eoj.patch
# then bump CMakeLists.txt PROJECT_VER if needed
```

The patch only touches the USB/IP source, the host test, the Windows README and
the new device lock. It does not include the unrelated cloud/CA snapshot or the
worktree version bump.

## Device lock

```powershell
.\tools\device-lock.ps1 status
.\tools\device-lock.ps1 run -Purpose "flash 0.3.114-usbip-eoj" -Command {
    & esptool --port COM6 --baud 460800 write-flash 0x20000 build-usbip\usb_host_probe.bin
}
```

A lock whose owner process is gone, or older than 120 minutes, is treated as
stale. The lock is a convention; the other session must also use it to be
effective.
