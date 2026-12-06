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
