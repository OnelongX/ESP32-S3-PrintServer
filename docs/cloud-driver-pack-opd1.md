# OPD1 Cloud-to-Local Signed Driver & Enhanced Matching Pack

`OPD1` lets `oneprint.cloud` (or an authenticated LAN administrator) push **both** enhanced printer matching rules and **parameterized local C printer drivers** down to ESP32-S3 NVS, where they run **100% locally at native speed** with zero cloud print-job latency and without flashing firmware OTA.

## Architecture Overview

1. **Two Scopes, Double-Buffered & Offline-Persistent (NVS `cloud_v1`)**:
   - **Fleet Pack (`drvpack`, max `4096` bytes)**: pushed automatically to all cloud-connected devices (`enabled(0)`), independent of `allowProfile`.
   - **Device Pack (`opd_dev`, max `2048` bytes)**: pushed to a single targeted device (`enabled(4)` / `allowProfile`) or uploaded locally via `POST /api/settings/driver-pack`.
   - Both live in NVS namespace `"cloud_v1"` (within the `24 KiB` `nvs` partition) and are wiped automatically by Recovery and Factory Reset.
   - Runtime memory: double-buffered in PSRAM (with heap fallback) and swapped only inside `enter_gate()` when no print/scan/CUPS job is active.

2. **Match Precedence (`cloud_profile_driver`)**:
   1. `OPD_SCOPE_DEVICE` (`opd_dev`)
   2. Legacy `OPP1` 108-byte per-device profile
   3. `OPD_SCOPE_FLEET` (`drvpack`)
   4. Built-in firmware `printer_driver_match_usb()`
   5. Legacy `OPC1` `catalog` (gap-fill only)

3. **Security Model**:
   - Every `OPD1` blob ends with a 64-byte raw ECDSA P-256 (`r||s`) signature verified against `src/adapter_public_key.inc` (both on download/upload and on every boot from NVS).
   - No arbitrary code or bytecode runs on the device: parameterized drivers instantiate verified, bounded C codecs (`brother_7360.c`, `brother_mode1030_ref.c`, `epson_escp2.c`, `generic_spl2.c`, `gdi_jbig.c`, or an alias + 2D streaming DPI resampler wrapping any built-in driver).

## Wire Format (`OPD1`, Little-Endian)

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | Magic `"OPD1"` |
| 4 | 4 | `uint32_t version` (`>= 1`, monotonic for fleet) |
| 8 | 1 | `uint8_t driver_count` (`0..12`) |
| 9 | 1 | `uint8_t rule_count` (`0..96`) |
| 10 | 2 | `uint16_t flags` (`0` in v1) |
| 12 | 4 | `uint32_t body_len` (`total_len == body_len + 64`) |
| 16 | ... | `driver_count` driver records, then `rule_count` rule records |
| `body_len` | 64 | Raw ECDSA P-256 signature (`r[32] || s[32]`) over `blob[0..body_len-1]` |

Strings use zero-copy NUL-terminated framing: `[uint8_t len][ASCII bytes[len]][0x00]`.

### Supported Parameterized Engines

| Engine ID | Name | Codec | Parameters |
| --- | --- | --- | --- |
| `0` | `alias` | Wraps any built-in driver | `base_id`, `target_dpi` (0 = direct, >0 = 2D nearest-neighbor resample), `default_x_shift_hmm` |
| `1` | `hbp_delta` | `brother_7360.c` | `wake (0..128)`, `pjl_paper`, `left`, `width[2]`, `height[2]` |
| `2` | `hbp_jbig1` | `brother_mode1030_ref.c` | `wake (0..256)`, `enter_hbp`, `pjl_duplex`, `l0 (16..512)`, `left_600`, `top_600`, `w_600[2]`, `h_600[2]` |
| `3` | `escp2` | `epson_escp2.c` | `channels (1/4/6 CcMmYK)`, `microweave`, `dot_size`, `esc_k_mode`, `d4_exit`, `margin_hmm` |
| `4` | `qpdl` | `generic_spl2.c` | `version (1..5)`, `planes`, `comp (0x11/0x0d/0x15)`, `left`, `top`, `bytes[2]` |
| `5` | `gdi_jbig` | `gdi_jbig.c` | `framing (0=DDST..4=OPL)`, `left`, `top` |
| `6` | `zjstream` | `hp_zjstream.c` | `pro (0/1)`, `allow_hd (0/1)`, `hd_clip (0..512)`, `l0 (16..512)`; papers subset of A4/Letter/A5/B5 |
| `7` | `pantum_pl` | `pantum_pl.c` | `density (1..5)`, `left[2]`, `top[2]`, `width[2]` (multiple of 8), `height[2]`; 300/600 dpi |

### Driver Flags (`drv_flags`)

- `0x01` (`color`): color rendering.
- `0x02` (`duplex = "normal"`) / `0x04` (`duplex = "rotated"`): mutually exclusive two-sided modes.
- `0x08` (`landscape_raster`): rotate landscape input onto portrait media.
- `0x10` (`usb_ipp`): IPP-over-USB transport (allowed only on `alias` engine matching a `usb_ipp` base).
- `0x20` (`scanner`): sets `printer_driver_t.scanner = true` so `printer_usb_scan_model()` exposes local flatbed scanning on MFP devices.

### Enhanced Rule Flags

- `0x0001` (`override_builtin`): rule may override a built-in firmware match (default is gap-fill only).
- `0x0002` (`mdl_substr`): digit-boundary-safe case-insensitive substring (`"L800"` matches `"EPSON L800 Series"`, not `"L8000"`).
- `0x0004` (`mdl_prefix`): case-insensitive prefix match (with optional leading manufacturer strip).
- `0x0008` (`has_identity`): appends 32-byte `identity_sha256` pin.
- `0x0010` (`allow_empty_cmd`): permits matching devices with empty/missing `CMD:`.
- `0x0020` (`hp_mfg_alias`): treats `"HP"` and `"Hewlett-Packard"` as equivalent.
- Target `"none"` explicitly blocks auto-match (e.g., force USB/IP fallback for an incompatible model).

## Cloud Poll Protocol (`oneprint.cloud`)

1. **Poll Request Header** (no JSON schema change, 100% compatible with existing `validReport(r)`):
   - `X-OnePrint-DrvPack: opd1-v1,<fleet_ver>,<dev_ver>`
2. **Poll Response Commands**:
   - Fleet auto-update: `drvpack <version> <sha256> <size>`
   - Targeted per-device task: `opd <task_uuid> <sha256> <size>` (reports `applied` / `failed` in `result`)
   - Remote per-device clear: `opd <task_uuid> clear` (erases `opd_dev` from NVS, clears `OPD_SCOPE_DEVICE`, and reports `applied`)
3. **Download Endpoint**:
   - `GET /catalog/v1/drvpack/<sha256>.bin` (static content-addressed signed blob).

## Local LAN Management API (`/api/settings/driver-pack`)

Protected by `local_authority`, LAN Admin session (when enabled), and `LAN_TOKEN` (when configured):
- `GET /api/settings/driver-pack`: JSON status of active `fleet` & `device` packs and `activeDriver`.
- `POST /api/settings/driver-pack[?scope=device|fleet]` (`Content-Type: application/octet-stream`): verifies ECDSA P-256 signature, persists to NVS, and hot-swaps active driver.
- `DELETE /api/settings/driver-pack[?scope=device|fleet]`: clears the NVS pack and re-evaluates the attached printer.

## Offline Signing & Publishing

```powershell
# Compile & sign fleet v1 pack (requires offline adapter.pem)
powershell -File tools/publish-driver-pack.ps1 `
    -Spec docs/driver-packs/fleet-v1.json `
    -Key C:\keys\adapter.pem `
    -Scope fleet `
    -OutDir .\out-drvpack
```
