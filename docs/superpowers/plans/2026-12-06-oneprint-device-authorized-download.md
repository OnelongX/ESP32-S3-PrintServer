# OnePrint Device-Authorized Download Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [x]`) syntax for tracking.

**Goal:** Add revocable per-device authorization for private printer adapter manifests and `.dl` payloads without exposing them through the public API.

**Architecture:** The ESP32-S3 generates and persists a random 32-byte device token, exposes only its SHA-256 enrollment ID through the LAN management route, and sends it as an HTTPS Bearer token to device-scoped OnePrint routes. The Node service authorizes each request against a private registry containing only token hashes, model allowlists, and no user-defined paths; public routes remain unchanged. An offline enrollment CLI creates/updates registry entries without placing tokens in the repository.

**Tech Stack:** C, ESP-IDF HTTPS client/NVS/PSA; Node.js 24; Node test runner; Python signing utility; Docker/Nginx.

## Global Constraints

- Keep private firmware outside the public web root and public Docker data mount.
- Never log, URL-encode, cache, or commit device Bearer tokens.
- Return indistinguishable 404 responses for unauthorized private requests.
- Preserve exact model/length/SHA-256/signature/revision checks.
- Do not change OTA, 9100, USB/IP, or reboot/flash behavior.

### Task 1: Server private registry and routes

**Files:**
- Modify: `server/oneprint-api/server.js`
- Modify: `server/oneprint-api/compose.yml`
- Modify: `server/oneprint-api/nginx-locations.inc`
- Test: `server/oneprint-api/test/private.test.js`

- [x] Add `PRIVATE_DIR` and route exact matchers for `/api/v1/device/adapters/03f0-(4117|2b17).json` and `/api/v1/device/firmware/v1/<64hex>.dl`.
- [x] Read `devices.json` per request, hash a strict 64-hex Bearer token with SHA-256, compare in constant time, and authorize the requested PID/digest from the same device record.
- [x] Use fixed paths below `PRIVATE_DIR`, read bounded files, verify signed manifests at staging and firmware digest/size on delivery, and return `Cache-Control: private, no-store`, `Vary: Authorization` without CORS.
- [x] Add tests for success, missing/wrong/revoked token, cross-model, private cache isolation, and public artifact-null behavior.
- [x] Keep the Docker private directory unmounted until a deployment explicitly supplies it; add the path and read-only semantics to Compose comments/config.

### Task 2: Offline enrollment and signing support

**Files:**
- Modify: `tools/oneprint_adapter.py`
- Create: `server/oneprint-api/enroll.js`
- Create: `server/oneprint-api/test/enroll.test.js`
- Modify: `server/oneprint-api/README.md`

- [x] Allow the signer to issue an artifact URL with the private device route while retaining the exact pin checks.
- [x] Add an enrollment CLI accepting the enrollment hash and writing only it and fixed model metadata to a registry atomically; reject path traversal, nonapproved PID, altered artifact and conflicting token/device entries.
- [x] Document the enrollment code retrieval and server enrollment sequence, including revoke/rotate and the fact that authorization does not grant redistribution rights.

### Task 3: Device token persistence and authenticated download

**Files:**
- Modify: `src/printer_fw_online.h`
- Modify: `src/printer_fw_online.c`
- Modify: `src/printer_fw_manifest.c`
- Modify: `src/printer_fw_manifest.h`
- Modify: `host/printer_fw_online_platform.h`
- Modify: `host/printer_fw_online_host.c`
- Modify: `src/printer_fw_store.c`
- Test: `host/printer_fw_online_host.c`

- [x] Generate/persist one random 32-byte token in a dedicated NVS namespace and expose a bounded getter; never print it in firmware logs.
- [x] Add an authenticated local authorization response behind existing LAN management authorization and required settings content type; return only the enrollment hash to the operator.
- [x] Add `Authorization: Bearer` to manifest and artifact requests, switch to private fixed paths, and allow the manifest parser to accept only the exact private path for the pinned digest.
- [x] Extend host seams and tests to assert the header, persistence, missing-token failure, and that cached operation avoids network access.

### Task 4: Verify and deploy without hardware changes

**Files:**
- Modify: `server/oneprint-api/README.md`
- Create: `docs/device-authorized-download-validation-2026-12-06.md`

- [x] Run Node tests, Python tests, host tests, `tools/run_tests.sh` relevant firmware tests, and available ESP32 builds.
- [x] Stage private server directory with the two existing exact files only; do not copy it into public data.
- [x] Deploy API/private directory via pinned SSH, run Nginx/Docker/API checks and public non-leak tests; do not enroll an unknown device, flash or reboot hardware.
- [x] Record exact commands and any limitations in the validation record.
