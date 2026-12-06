# OnePrint online API

`oneprint.cloud` serves two independent release APIs through Nginx and one read-only Node.js 24 container. The website is served separately. Public routes accept `GET` and `HEAD` only. Metadata has strong `ETag` and a 60-second cache lifetime; immutable packages are keyed by SHA-256. Unknown IDs and unpublished files return `404`.

| Path | Payload |
| --- | --- |
| `/api/v1/adapters/{vid}-{pid}.json` | Signed OnePrint adapter envelope. Currently `03f0-4117` (HP 1018) and `03f0-2b17` (HP 1020). `artifact: null` means the match is known but no file is published. |
| `/firmware/v1/{sha256}.dl` | Approved, pinned printer RAM firmware. Never an ESP32 OTA package. |
| `/api/v1/ota/esp32s3-n16r8/stable.json` | `{schema:1,target:"esp32s3-n16r8",channel:"stable",release:null}` when empty. A release includes `version`, `size`, `sha256`, and an exact content-addressed `url`. |
| `/ota/v1/esp32s3-n16r8/{sha256}.espota` | Approved, independently signed OnePrint ESP32-S3 application update. |
| `/healthz` | Container-local liveness probe, not proxied by the production vhost. |

The ESP32 uses a valid local printer cache first (no Internet request), and only requests a matched manifest when explicitly opted in, without a cache, and in need of cold-start firmware. An online attempt is limited to one manifest and at most one binary. The OTA page is separate: clicking **Check for official updates** fetches only the index. It downloads a package only after the user confirms; the browser sends it to the existing device `/update/signed` route on the LAN. The device still decides whether the image can be installed, using its OTA key, target/version checks, alternate slot and existing boot confirmation/rollback. The cloud never receives the LAN token; the API exposes CORS only for public OTA resources. There is no automatic reboot or cloud push.

## Local test and initial deployment

From the repository root:

```sh
npm test --prefix server/oneprint-api
cd server/oneprint-api
mkdir -p data/{adapters,firmware,ota/esp32s3-n16r8}
test -f data/ota/esp32s3-n16r8/stable.json || printf '%s\n' '{"schema":1,"target":"esp32s3-n16r8","channel":"stable","release":null}' > data/ota/esp32s3-n16r8/stable.json
docker build -t oneprint-api .
docker run -d --name oneprint-api --restart unless-stopped --read-only --cap-drop ALL \
  --security-opt no-new-privileges --pids-limit 64 --memory 192m \
  -p 127.0.0.1:18764:8080 -v "$PWD/data:/data:ro" oneprint-api
curl -fsS http://127.0.0.1:18764/healthz
```

If Compose is available, `docker compose up -d --build` is an alternative (do not run both). Install `nginx-proxy.inc` and `nginx-locations.inc` under `/etc/nginx/` with the names referenced in `nginx-locations.inc`, then include `oneprint-api-locations.inc` **inside the OnePrint HTTPS vhost only**. Save the old vhost first. Run `nginx -t` before reloading, then verify both OnePrint domains, the homepage, conditional GETs and missing-file responses. Roll back the vhost if verification fails. Disable gzip for these locations so the ESP32 and browser can use the original fixed Content-Length.

## Publishing releases

Run the following from the checkout on a trusted administration host with write access to the **public data directory only**. The service container has only a read-only mount of that directory. Never put binary archives, extracts, private signing keys or local-device configuration into it. Do not copy files directly into public paths: use the publisher, which writes verified artifacts before atomically replacing the index.

```sh
# Renew a signed match without a download. Use the next revision per model.
node server/oneprint-api/publish.js adapter "$DATA" 03f0-2b17 /private/staging/03f0-2b17.json

# Only if distribution is approved and the signed manifest carries the exact pin.
node server/oneprint-api/publish.js adapter "$DATA" 03f0-2b17 /private/staging/03f0-2b17.json /private/staging/approved.dl --approve

# Only after device acceptance, from a clean product build with no local secrets.
# Replace BASELINE with the highest deployed numeric release, not a guess.
node server/oneprint-api/publish.js ota "$DATA" /private/staging/approved.espota "$BASELINE" --approve
```

`tools/oneprint_adapter.py` signs adapter manifests with a different key from OTA. Issue and publish a strictly higher revision before expiry (including when renewing empty manifests); verify the new response and `304`. Do not rebuild a signed manifest from decoded JSON, or overwrite a used revision. `tools/sign_ota.ps1` uses the existing Windows production OTA trust anchor. The publisher accepts only a signed, newer, matching production image; approval and hardware verification are separate from signature validity. Removing an index entry does not remotely erase binaries already cached or installed by users.

On the December 6, 2026 deployment the service is under `/opt/oneprint-api` with data in `/opt/oneprint-api/data`; container `oneprint-api:initial` listens on loopback only. The host contains only the **public** verification anchors alongside the CLI. When using a one-shot publisher container, mount the CLI directory at `/repo/server/oneprint-api:ro`, its `src` public key directory at `/repo/src:ro` and the public volume separately as `/data:rw`; run with `--network none --read-only --user 0:0 --cap-drop ALL --security-opt no-new-privileges`, mounting only the specific reviewed input files read-only. Nothing requires a publish HTTP endpoint.


## Private device-authorized printer firmware

Private printer RAM firmware is stored outside the public `data/` directory. The device first calls the local LAN route `POST /api/printer-fw/authorization` with the LAN Bearer token if configured and `Content-Type: application/x-espprint-settings`; the response contains only `enrollment_id`, the SHA-256 hash of the device token. It does not reveal the token.

In the workbench, open the HP firmware card and click **获取设备登记码**. No internet request is needed to fetch this code. On a trusted administration host, enroll that hash into the private registry:

```sh
node server/oneprint-api/enroll.js /private/devices.json grant board-001 <enrollment_id> 03f0-4117
# A second model can be added explicitly:
node server/oneprint-api/enroll.js /private/devices.json grant board-001 <enrollment_id> 03f0-4117 03f0-2b17
# Revoke without touching the device:
node server/oneprint-api/enroll.js /private/devices.json revoke board-001
```

The device then requests `/api/v1/device/adapters/...` and `/api/v1/device/firmware/...` over HTTPS with its raw token. The service compares its hash, device model allowlist, exact file size and SHA-256. Unknown, revoked, missing, malformed, or cross-model requests return an empty `404` with `Cache-Control: private, no-store` and `Vary: Authorization`. The registry stores only hashes; never put the token in a URL, repository, log, public data directory, or public CDN. Authorization controls access; it does not grant redistribution rights for vendor/customer firmware.

The private tree contains `devices.json`, `adapters/03f0-<pid>.json`, and `firmware/<sha256>.dl`. Mount it separately, read-only for the service, with the directories and files readable by the service group (UID/GID 1000 in the production image). Keep the parent owned by the system administrator and not writable by the container. Update the registry atomically via the CLI; run it with the private tree's group so the `0640` registry remains readable after replacement. For an existing enrollment, revoke the old identity on the server; a configured LAN manager can rotate through `POST /api/printer-fw/authorization?rotate=1` and grant the new code. Revocation stops future network requests, not firmware already cached on a board. Unless the device is configured with encrypted flash/NVS, physical flash access is outside this authorization model.

For explicitly approved private distribution only, issue a private manifest with `tools/oneprint_adapter.py --private --artifact FILE --distribution-approved` along with the key, exact PID, higher revision and expiry arguments. Verify with `checkAdapter(wire, model, publicKey, now, { privateArtifact: true })`. The public publisher rejects private artifact URLs. Renew the private manifests before expiry with strictly increasing revisions; do not write them into public `data/`.

Production (December 6, 2026): the active container uses loopback `127.0.0.1:18765`, mounts `/opt/oneprint-api/data` as public data and `/srv/oneprint-device-api` separately as private data. The operator CLI is under `/opt/oneprint-device-api`. On a host without a Node installation, run it in the active service image without network access (replace `$IMAGE` with the deployed image tag):

```sh
docker run --rm --network none --read-only --user 0:1000 --cap-drop ALL \
  --security-opt no-new-privileges -v /opt/oneprint-device-api:/ops:ro \
  -v /srv/oneprint-device-api:/private:rw --entrypoint node "$IMAGE" \
  /ops/enroll.js /private/devices.json grant board-001 "$ENROLLMENT_ID" 03f0-2b17
```

To roll back this deployment, first start the retained previous `oneprint-api` container, verify its loopback health at port `18764`, then restore the two include backups from `/opt/oneprint-device-api` (the old `proxy.old` and `locations.old`), `nginx -t`, and reload. Verify the public API before stopping the replacement container. Do not remount private files on the old service.
