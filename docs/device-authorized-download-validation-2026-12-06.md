# OnePrint device-authorized download — December 6, 2026 validation

## Deployment

- Production Nginx on `oneprint.cloud` and `www.oneprint.cloud` now routes `/api/v1/device/` to the local Node/Docker service. The private, read-only `/srv/oneprint-device-api` mount holds only the two reviewed HP 1018 / 1020 printer-RAM firmware files and their signed manifests, separate from `/opt/oneprint-api/data`. The previous container is retained stopped for rollback.
- Both private model envelopes were verified with the existing adapter trust anchor: revision 2, expiry `2027-01-05T09:12:48Z`. Both authorized binary GETs matched the exact model size and SHA-256 using temporary loopback-only test entries. Checked authorized `304`, an unauthenticated conditional request, wrong-model entitlement, and revoked access. Also checked both domains' real HTTPS vhosts with a short-lived test grant: authorized metadata and artifact HEAD, denial without a token or across models, and immediate denial after revoke. Both test registries were restored empty.
- From outside the server both domains returned an empty non-cacheable private `404` for unenrolled clients, and the public homepage, public metadata (`artifact:null`) and stable OTA (`release:null`) were unchanged. No public `.dl` or ESP32 OTA package was released.

## Tests

- `npm test --prefix server/oneprint-api`: 14 passed. Python signing tests: 3 passed. Strict focused native ASan/UBSan with and without `NDEBUG`: store 1599 checks / 0 failures, online 382 / 0, manifest parser 0 failures. Includes valid local cache with zero download calls, Authorization on both HTTPS requests, and NVS enrollment/rotation.
- `npm --prefix web test`: 28 passed. `npm --prefix web run check`: 0 errors, 0 warnings. Production web build and `web/tests/workbench.mjs` (mobile and desktop) passed.
- Isolated `pio run -e esp32s3` and `pio run -e qemu` both built using public defaults without copying the local configuration. Runtime QEMU print/web/scan subset exited 1: test-page CRCs and IPP 300 dpi matched, web and 150 dpi scan passed; the known IPP Everywhere JPEG requirement, zero-output IPP 600 dpi and 300 dpi scan/cleanup failures remain. It does not emulate the physical USB printer or test the production HTTPS path from S3.

- `GUTENPRINT=1 AIRPRINT=1 WEB=1 bash tools/run_tests.sh` exited 1. Focused tests, USB/IP tests, Gutenprint comparisons (with existing blank padding), IPP cancellation and live web endpoints ran. The run stopped before live browser tests because the installed CUPS `document-a4.pdf` is not gzip-compressed. It also reported pre-existing JPEG conformance/URF-PWG differences and scanner cleanup violations. The separate mocked workbench browser run passed.

## Rollout boundary

No real device was enrolled, rebooted, flashed or upgraded. No physical cold-start or print acceptance was performed. After a separately authorized device update, use the local workbench enrollment code and grant only the required printer model. Keep any client distribution subject to the applicable permissions for the vendor/user-provided files.
