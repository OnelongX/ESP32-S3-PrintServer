# OnePrint OTA Dual-Anchor Key Rotation (`K1` → `K2`)

## Background

- **`K1` (`src/ota_public_key.inc`)**: Original ECDSA P-256 OTA key stored in Windows CNG (`Esp32PrintBridge.OTA.P256.v1`) as non-exportable on the original signing PC. Trusted by all existing field firmware (`<= 0.5.18`).
- **`K2` (`src/ota_next_public_key.inc`)**: Portable, exportable ECDSA P-256 PEM private key (`%USERPROFILE%\.oneprint\ota.pem` / `~/.oneprint/ota.pem`). Trusted by all dual-anchor firmware (`>= 0.5.19`) and newly USB-flashed devices.

## Transition Lifecycle

1. **Bridge Release (`0.5.19`)**:
   - `src/ota_signature.c` verifies both `ota_public_key.inc` (`K1`) and `ota_next_public_key.inc` (`K2`) for `ESPSIGN1` OTA packages and `OPCLD001` workbench grants.
   - Build and sign **`OnePrint-0.5.19.espota`** on the original CNG PC (where `sign_ota.ps1` automatically selects `K1`) so all `<= 0.5.18` devices accept it.
   - Upload `OnePrint-0.5.19.espota` to `oneprint.cloud` and upgrade existing field devices.
2. **All Subsequent Releases (`>= 0.5.20`)**:
   - Sign on any Windows / Linux / macOS machine holding the exportable `ota.pem` (`K2`):
     ```powershell
     powershell -ExecutionPolicy Bypass -File tools\sign_ota.ps1 -Image build\usb_host_probe.bin -Out OnePrint-0.5.20.espota
     # or cross-platform:
     python tools/sign_ota.py --image build/usb_host_probe.bin --out OnePrint-0.5.20.espota
     ```
   - `oneprint-control` automatically detects whether an uploaded `.espota` was signed by `K1` or `K2` and refuses to dispatch a `K2`-signed package to a device running `<= 0.5.18` (`409 ota_bridge_required`).
3. **Key Backup & Permissions**:
   - Keep `ota.pem` and `adapter.pem` strictly offline (never commit to Git, never place on the public server) with owner-only NTFS / `0600` permissions.
