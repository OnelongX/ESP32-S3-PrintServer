# OnePrint OTA Dual-Anchor Key Rotation (`K1` → `K2`)

## Background

- **`K1` (`src/ota_public_key.inc`)**: Original ECDSA P-256 OTA key stored in Windows CNG (`Esp32PrintBridge.OTA.P256.v1`) as non-exportable on the original signing PC. Trusted by the original stable firmware through 0.5.19 and by the bridge.
- **`K2` (`src/ota_next_public_key.inc`)**: Portable, exportable ECDSA P-256 PEM private key (`%USERPROFILE%\.oneprint\ota.pem` / `~/.oneprint/ota.pem`). Trusted by the 0.5.20 bridge and subsequent dual-anchor builds.

## Transition Lifecycle

1. **Bridge release (0.5.20)**
   - The original stable 0.5.19 package (SHA-256 `ff46d377371d55333e14ff564398d198836a122f2fb98cb8f27adfa1d70f2fe6`) contains only K1. The later dual-anchor source also carried version 0.5.19. Devices require a strictly newer version for an online update.
   - Sign the normal N16R8 0.5.20 image with K1 on the original Windows CNG host. Verify that the signed payload embeds both K1 and K2. The bridge accepts either key for `ESPSIGN1` packages and `OPCLD001` grants.
   - Retain the signed 0.5.20 package for older devices.

2. **Subsequent releases (0.5.21 and later)**
   - Use K1 for any channel serving pre-bridge devices until a tested upgrade path routes those devices through the bridge. Confirm the device is running dual-anchor firmware before using K2 for updates or grants.
   - The control service at `eed7261` uses a 0.5.18 cutoff for `ota_bridge_required`. That check misses the original 0.5.19. Ensure the dispatch guard covers 0.5.19 and the public online update path still offers the bridge before switching to K2.
   - For devices confirmed to support K2, the portable signer accepts the matching offline PEM.

     ```sh
     python tools/sign_ota.py --image build/usb_host_probe.bin --out OnePrint-0.5.21.espota
     ```

3. **Key Backup & Permissions**:
   - Keep `ota.pem` and `adapter.pem` strictly offline (never commit to Git, never place on the public server) with owner-only NTFS / `0600` permissions.
