# OnePrint cloud control (pilot)

This is a separate service from the read-only release API. Do not publish a test image as the stable release. Supported: one operator account, up to 1,000 independently enrolled devices, latest bounded diagnostic snapshot, one queued maintenance task per device, signed targeted OTA and the first exact-identity Samsung family profile. The optional CUPS fallback below is a bounded workbench conversion path, not a remote shell, USB tunnel, public print queue, generic driver loader or multi-tenant portal.

## Device authorization

From 0.3.46 the device automatically requests cloud registration when online and idle. Existing explicit off settings remain off. The HTTPS `POST /api/v1/control/register` accepts a random per-device bearer and exactly `{}`. It receives no printer, LAN address or diagnostic payload. The service retains only the credential hash, a separately derived public device reference and timing for each pending request. Pending requests are capped at 100. Each request expires 15 minutes after creation; a device that keeps polling automatically requests a new entry when it expires. After 90 seconds without contact the request remains visible, but an administrator can only approve it after the device contacts the service again. Use an edge rate limit for this public endpoint before deployment; a request is not proof of hardware or ownership.

In **设备概览 → 待确认登记**, match the reference shown in the local workbench and click **确认登记** once. The device starts reporting on its next successful check, with OTA and profile updates off unless enabled separately in **设置 → 云支持**. CUPS upload still requires per-job consent. Disabling cloud stops device traffic and persists across reboots; re-enabling with the same approved identity returns to diagnostics-only. Revocation blocks the same credential from re-registering. Existing enrolled devices keep their identity and permissions; older firmware still uses manual enrollment.

For legacy enrollment or credential rotation, use the old manual controls in **设置 → 云支持**. Select the desired permissions, generate the workbench authorization request and give the `OPCLD001:flags:nonce` request to a trusted release signer. On the signing PC only, after confirming which device and permissions the operator requested, run:

```powershell
.\tools\sign_cloud_grant.ps1 -Request '<workbench request>' -Approve
```

Paste the returned signature into the same workbench and authorize. No physical button, UART, or release private key on the server is needed for this path. Permissions 1/3/5/7 mean telemetry alone, telemetry + OTA, telemetry + profiles, or all three. A device generates a random 32-byte challenge kept only in RAM, accepted once and for at most 10 minutes, including across repeated page loads; successful authorization or turning cloud off invalidates it. The P-256 signature covers `OPCLD001 || nonce || flags_byte`, a separate domain from firmware manifests. Configured `LAN_TOKEN` is still required to apply a grant. Use a trusted LAN/VPN, not a public forwarding of the workbench; like physical codes, signatures should not go into logs or public tickets.

Physical fallback remains: hold BOOT roughly four seconds while idle, then use the one-time code shown on UART. The code is shared with local OTA and consumed once. Optionally grant signed OTA and profile permission independently. The device generates a random 256-bit bearer in NVS; only its SHA-256 enrollment ID is displayed, which the operator registers. To rotate, select **换发设备登记码**; the one-use signature must include the rotation bit (scope 9/11/13/15). After authorizing, open the cloud console, enter the original device name and new code, and select **使用新码替换同名设备的登记**. This invalidates the previous server credential, clears the old diagnostic snapshot, cancels queued tasks and marks dispatched tasks unconfirmed. Until that server step is completed, an old credential copied elsewhere would still authenticate against the old registration. Do not choose a short custom code. Existing HP firmware entitlement tokens are independent. Local off stops subsequent polls and downloads; approved cached profiles remain available offline. Revocation removes the current report and stops future polls/tasks; a previously downloaded accepted image/profile is not remotely erased. A task already dispatched cannot be reliably canceled; only queued tasks are cancelable by their exact task UUID. Revoking a dispatched task marks its result unconfirmed, not canceled. Local disable is serialized with final profile/OTA commit; if that commit has already started, retry after it finishes. Telemetry never includes print/scan content or a raw log stream. The separate workbench converter accepts only an explicitly approved job. IEEE ID fields MFG/MDL/CMD are extracted, not the complete ID or serial field. Use the workbench only via a trusted LAN/VPN. Local authorization uses a signed grant or the physical fallback; no general administrator auth exists for legacy settings.

From 0.3.50, outbound cloud installation allows ten minutes for download and sequential flash writes, with a bounded HTTP idle timeout. The current candidate raises that idle timeout to 45 seconds and the Nginx `/ota/v1/` read timeout to 60 seconds because a 2.2 MB package can cross a slow link; the ten-minute total remains the real limit. A failed task reports an allowlisted reason and received/total package byte counts through `X-OnePrint-OTA-Failure`, while retaining the legacy strict JSON receipt. A separate NVS record binds details to the receipt UUID without changing the old receipt layout. The service stores details only for a valid failed OTA transition from its enrolled device and matching package size. Duplicate terminal receipts preserve the first result. The console displays Chinese failure details, or explicitly indicates that older firmware supplied none. Existing historical failures cannot acquire details retrospectively.

The device polls the fixed HTTPS host every 30 seconds when idle and network time is available. It skips cloud access in USB/IP, dev and debug modes. The dashboard is a snapshot, not continuous real-time logging; prolonged print jobs may look offline. OTA uses the same hardware profile, version ordering, signed digest, alternate partition and confirmation as LAN OTA, plus exact package SHA-256. Boot result is persisted before boot slot selection; only the running confirmed target version counts as installed. Unconfirmed/older versions are not called successful. Queued tasks expire after one hour; a dispatched or rebooting task past that deadline becomes unconfirmed without further delivery. A subsequent valid receipt from its enrolled device may resolve the unconfirmed state. A receipt cannot complete a queued or canceled task, and duplicate terminal receipts are idempotent. Task transitions, report and audit are committed in one SQLite transaction. Device receipts are persisted in NVS and cleared after a successful cloud response. Old reports are cleared after seven days and terminal tasks after 30 days on an administrator refresh; do not assume an offline device rolled back. Test a single device first.

## Local tests

```
node --test server/oneprint-control/control.test.js
npm test --prefix server/oneprint-api
npm run check --prefix web
npm test --prefix web
```

## QEMU device-to-service regression

Build an isolated ESP32-S3 QEMU image with the usual provisioning SDK defaults
(`sdkconfig.defaults;sdkconfig.defaults.qemu`), plus
`-DPRINTSERVER_QEMU_SELFTEST=ON -DPRINTSERVER_QEMU_PROVISIONING=ON -DPRINTSERVER_QEMU_CLOUD_TEST=ON`.
Use a separate build directory and `sdkconfig` for this image. Do not flash it.

```
python tools/qemu_bridge_smoke.py PATH_TO_QEMU --build build-qemu-cloud --provisioning --cloud
python tools/qemu_bridge_smoke.py PATH_TO_QEMU --build build-qemu-cloud --provisioning --cloud --cloud-auto
python tools/qemu_bridge_smoke.py PATH_TO_QEMU --build build-qemu-cloud --provisioning --cloud --cloud-rollback
```

Requires the ESP-IDF Python environment (`esptool`, `cryptography`), Node.js 24,
and an available loopback port 18767. Each run uses fresh virtual flash,
temporary SQLite state, the actual control and release handlers, a synthetic
printer identity, and a public test signing key. The two runs share the port;
run them sequentially. The reboot check uses only a loopback port forwarded to
the guest. Production publication and control still require the N16R8 profile
and pinned production signing key; the fixture validator is injected only by
the local smoke harness.

Both runs check authenticated diagnostics (serial excluded), separate consent,
signed driver selection in the USB queue, downgrade rejection, restore and
revocation. The first also rejects a stale or untrusted package, interrupts a
real firmware download and checks that the old slot stays valid, then installs
an intact signed image. The second reboots the pending image and checks that
it rolls back. Both check that a pending boot is not reported as installed and that its
terminal device receipt produces exactly one terminal audit entry.
This exercises HTTP on loopback, not production HTTPS, physical flash or USB
transactions on a real printer.

## Deployment (review before use)

Use an independent container bound only to loopback. Provision a private state directory owned by UID 1000, and a root-only environment file with `CONTROL_ADMIN_HASH` set to the SHA-256 of a freshly generated 32-byte random hex token (hash the 64 ASCII hex characters without a newline). An existing installation keeps the same hash and existing state. On the trusted deployment machine, `node server/oneprint-control/generate-admin-password.js` can generate both values. Run it in a private terminal, not in CI logs, and keep the initial password separately. It does not change the running service. On `https://oneprint.cloud/control/`, sign in once as `admin` using that original token as the initial password; the initial session is restricted to account setup and logout. Save the generated password or replace it with your own (at least 12 characters; at most 256 UTF-8 bytes), then sign in again. To rotate it later, use Account Security; **随机生成密码** fills both new-password fields but never saves automatically. The old token no longer authenticates after setup. Do not set a shared or default password. This console has one administrator, not separate customer accounts.

The SQLite database holds a salted scrypt password verifier (never the password); server-side sessions expire after 30 minutes of inactivity or 8 hours maximum, and are also cleared by service restart. Password change requires the current password and invalidates all sessions. Store DB backups privately. Keep the password in a password manager; if it is lost, use the server-owner recovery process below. The production entrypoint does not accept bearer tokens for administrator access; device bearer enrollment is separate. There are no signing private keys on the server. Use the canonical HTTPS origin and do not log Authorization, Cookie, Set-Cookie, or request bodies.

```
docker build -f server/oneprint-control/Dockerfile -t oneprint-control:pilot .
docker run -d --name oneprint-control --restart unless-stopped --read-only --cap-drop ALL \
  --security-opt no-new-privileges --pids-limit 64 --memory 192m \
  --env-file /root/oneprint-control.env -p 127.0.0.1:18766:8080 \
  -v /srv/oneprint-control:/state:rw -v /opt/oneprint-api/data:/data:ro oneprint-control:pilot
```

Include `nginx-locations.inc` in the HTTPS OnePrint vhost only, validate Nginx configuration and reload. Test `/control/` and an unauthenticated `/api/v1/control/admin/devices` (401) before device onboarding. Retain the old vhost configuration; rollback by removing this include and stopping only the control container. Back up the SQLite database using SQLite online backup or stop the service before copying; do not copy only the main DB with live WAL. Keep backups private.

The OTA task uses only already approved signed packages available on the existing immutable `/ota/v1/esp32s3-n16r8/<sha256>.espota` path, not arbitrary URLs. The operator enters the artifact hash; the service verifies the signature and device verifies it again. A test artifact must be published separately from the stable index using `node server/oneprint-api/publish.js ota-test DATA SIGNED_PACKAGE BASELINE --approve`. The baseline must reflect the highest deployed numeric version; this command never replaces the stable index.

### Administrator recovery (server owner only)

No public reset endpoint or default password is provided. To recover a lost password, stop only the control service and take a private SQLite backup; then in a single-owner maintenance window delete the singleton row from `admin_account` in the real control SQLite database. Before starting it, configure a **new** `CONTROL_ADMIN_HASH` in the root-only environment file and recreate the control container with the same mounts and settings. Verify that HTTPS is live, then use the new bootstrap token once and set a new password immediately. Do not reset device, job or audit tables. Rolling back to a legacy bearer-based service after setting a new password can revive the old token and is not a normal recovery method.

## First cloud profile

The first dynamic profile is an exact-identity upgrade from built-in `generic-spl2` to `samsung-ml191x-252x` for USB `04e8:3297`. A reviewer must check the actual MFG/MDL/CMD evidence. This is not proof of physical compatibility. Signed payload `OPP1` + little-endian u32 revision + little-endian u32 selector 1 + 32-byte SHA-256 identity + raw 64-byte P-256 signature. Identity is SHA256 of ASCII `vvvv:pppp\nMFG\nMDL\nCMD` with lower-case hex IDs; values are the exact sanitized fields reported. Firmware rejects unknown selectors, unmatched identities, downgrade and nonmatching signatures, and changes the active driver only with the maintenance gate held. Existing reviewed local drivers have precedence. The cache holds one approved identity. Use `--restore-local` with a higher revision to restore built-in matching (selector 0). New protocols still require firmware development and OTA.

```
python tools/sign_cloud_profile.py --key /offline/adapter.pem --identity REPORT_IDENTITY --revision 1 --approve
```

Paste the returned 216 hex characters into the cloud console profile task. Do not create a replacement key if the existing adapter private key is unavailable. No universal driver mapping is implemented.

## CUPS driver self-check (G3010/G3810 and HP M125/M126)

The new diagnostic view separates USB claimed, reviewed family match, expected/selected
encoder, ESP32 synthetic output, independent CUPS reference, scan availability and
manual paper confirmation. Other models show no reviewed reference; no automatic driver
switch, customer file upload, queue, or production cloud conversion is exposed.
The device overview now includes a read-only `adaptation` summary (level, next,
fallback and verifiedAt). A stale or missing report cannot receive a current
paper verdict; the timestamp is shown only for evidence bound to the current
online connection. An unreviewed driver is not a failed driver. The CUPS
indicator describes eligibility from the latest snapshot and reviewed reference,
not worker health, upload consent or successful conversion. This summary does
not change driver selection, conversion authorization or signed maintenance.

The dry-run uses the selected USB driver against a hash sink while idle; only digest,
byte count and connection generation are reported, with existing cloud consent. A physical
operator verdict is scoped to the same enrolled device, boot, USB connection, firmware,
identity and fixture byte count/digest. The service exposes an acceptance proof only for
an online, claimed and software-checked connection. After switching/reconnecting the
printer, changing firmware or rebooting, record a fresh verdict. This revision intentionally
invalidates older verdict keys that did not explicitly include the enrolled device ID.

Build the separate worker on Linux (run in the repository root):

```sh
docker build -f server/oneprint-control/Dockerfile.cups -t oneprint-cups:hp .
# Optional Canon: download its official CN IJ Printer Driver 5.60 amd64 Debian
# archive and extract the exact cnijfilter2_5.60-1_amd64.deb to a private empty directory.
# The Dockerfile checks the specific release SHA-256 and extracts only required
# userspace filters, library, and PPD; never push this derivative image to a registry.
docker build --platform linux/amd64 -f server/oneprint-control/Dockerfile.cups-canon \
  -t oneprint-cups:canon /absolute/private/canon-package-dir

# Choose oneprint-cups:canon for both families or oneprint-cups:hp for HP only.
# Use a private staging file, inspect it, then atomically replace the live reference.
docker run --rm --network none --read-only --cap-drop ALL --security-opt no-new-privileges \
  --tmpfs /tmp:rw,nosuid,nodev,size=128m --tmpfs /var/tmp:rw,nosuid,nodev,size=128m \
  --memory 640m --cpus 1 --pids-limit 64 oneprint-cups:canon >driver-reference.new.json
```

Check that `drivers` contains the intended families, then place the verified JSON in the
control service's mounted state directory, e.g. `/state/driver-reference.json`. Set
`CONTROL_CUPS_REFERENCE` to that container path. This file is operator-controlled (never
writable by a device, web request or conversion subprocess). Missing and outdated entries
show “没有 CUPS 参考”, rather than “驱动错误”. No `cupsd`, printer port, Docker socket,
Internet access, or customer-document storage is needed while the reference generator runs.
Rerun it after changing the reviewed filter set. A CUPS success and matching ESP32 digest
mean **software verification of the fixed test fixture**, not that an arbitrary print job or
physical printer succeeded. Both filters were run in a bounded non-root Linux container.


## Optional CUPS job conversion and promotion to local configuration

Local USB auto-match does not require the cloud. For enrolled bridges the workbench
can offer reviewed CUPS conversion automatically, either when a claimed USB printer
has no matching local driver or when there is strong evidence of a generic-driver
mismatch. The user authorizes sending the selected pages for each job; the browser
rebuilds an A4 PDF without the original file, name, attachments or unselected pages.
Network queues, RAW 9100, AirPrint and scan never use this converter. Unreviewed USB
identities are inventoried, not guessed.

The mismatch path requires firmware with `mismatch-v1` capability, a raw USB print
interface, matching device and diagnostic evidence, an exact reviewed model family,
and a reviewed CUPS reference for the reported protocol. Initial routes are Canon
G3010/G3810 family `04a9:183b` with explicit `IVEC` and HP LaserJet Pro MFP M126a
`03f0:222a` with explicit `PCLMS`. It does not bypass IPP-over-USB or a model-specific
encoder, or proceed with missing or mixed command evidence. The previous unmatched
route (including reviewed Canon devices with missing `CMD`) remains compatible.
The fallback sends one job; it does not replace the local driver or auto-retry. A
family with no reviewed CUPS driver still needs compatibility work; a new printer
protocol cannot be installed as a model rule.

Run a separate instance of the reviewed CUPS image, using its socket-only entrypoint.
Create a private **dedicated directory** on the Linux server, owned by uid/gid 1000
with mode 0700. Mount this directory (not a Docker socket) writable into the CUPS
worker and read-only into the uid-1000 control service. Do not share the directory
with other services. Run only one worker for each socket directory:

```sh
docker run -d --name oneprint-cups-worker --restart unless-stopped --init \
  --network none --read-only --cap-drop ALL --security-opt no-new-privileges \
  --ulimit core=0 --tmpfs /tmp:rw,nosuid,nodev,size=128m --tmpfs /var/tmp:rw,nosuid,nodev,size=128m \
  --memory 640m --cpus 1 --pids-limit 64 \
  --mount type=bind,src=/srv/oneprint-cups-socket,dst=/run/oneprint-cups \
  --entrypoint node oneprint-cups:canon /app/cups-worker.js
```

Set `CONTROL_CUPS_SOCKET=/run/oneprint-cups/worker.sock` and `CONTROL_CUPS_REFERENCE`
in the control container; use the reference generated by the **same reviewed CUPS
image**. Install the exact `/api/v1/control/cups` Nginx location from
`nginx-locations.inc` in the HTTPS virtual host. Leave `CONTROL_CUPS_SOCKET` unset to
disable conversion. Neither browser requests nor ESP32 control messages can name a
PPD executable, command, or output destination. The worker validates the reviewed
PPD digest and has no printer network access. It uses temporary storage only; keep
`/tmp` and `/var/tmp` on tmpfs, do not persist request bodies, and do not enable core
dumps or request-body logging. The job/input bounds are 8 A4 pages in the UI,
2 MiB API bodies, 4 MiB raw output, one conversion in progress, 45 s filter runtime.

The bridge checks the response's length/digest and the captured USB identity, driver
and attach generation before writing, and uses the shared USB job gate. The workbench
submits a short-lived offer ticket; a reconnect, driver change or withdrawn offer
requires a fresh selection and approval. It never retries a possibly sent
job automatically. SQLite stores USB model evidence, converter ID, timestamp, outcomes
and associated device ID, **not** document contents, output bytes, file name or serial
number. Up to 2,000 jobs / 1,000 identities are retained; the admin listing prunes
jobs aged 30 days and identities last seen 90 days ago. Conversion, USB transfer and
paper outcome are shown separately. A missing USB receipt remains unconfirmed.

The administrator conversion list shows the job ID and a fixed failure reason
for conversion attempts accepted under an enrolled device's eligible snapshot.
Examples include an invalid PDF envelope or size, a changed USB snapshot or
reference, worker/socket trouble, a reference/PPD mismatch, and invalid output.
Rejected requests before admission (including no reviewed route or a busy
control service) do not create job history. Device-facing HTTP statuses and
success/receipt formats are unchanged. The service stores only enumerated
reasons, never exception messages, filter output, filenames, or request data.
On startup interrupted jobs are marked failed; older failed jobs may have no
reason. The reason accompanies its job and follows the same retention and
revocation rules. The original job table schema stays unchanged for rollback.

After confirming correct output on paper in the console, an operator can promote
an exact G3010 identity with a missing command set to the existing local IVEC
encoder. Generate the profile offline with the existing adapter key and a genuine
increasing revision (do not place the signing key on the control/worker host):

```sh
python tools/sign_cloud_profile.py --key /offline/adapter.pem \
  --identity REVIEWED_IDENTITY_SHA256 --revision NEXT_REVISION --canon-g3010 --approve
```

Publish the signed HEX from the CUPS candidate card. The server requires paper
verification and validates the signature, identity and revision before publication.
Devices running the new firmware that allow profile updates receive it automatically
on an idle poll for the exact identity. Applied rules are persisted in NVS and work
without the cloud. Already-matched drivers always win for this rule. In the first
implementation the bridge caches one approved identity, and physical Canon acceptance
is still required. No job documents are used to produce executable code or auto-sign
profiles. A bad paper verdict stops further promotion of that candidate; it does not
erase a previously cached rule. Use the candidate card to stop further delivery, then issue a higher-revision signed `--restore-local` profile to each affected device through the existing maintenance task form.

### CUPS fallback verification

```sh
node --test server/oneprint-control/*.test.js
# Existing cloud/provisioning QEMU image, built from this revision:
python tools/qemu_bridge_smoke.py /path/to/qemu-system-xtensa \
  --build build-qemu-provisioning --provisioning --cloud \
  --cloud-cups-fixture /path/to/g3810-A4.prn
```

The QEMU variant uses prior CUPS-generated bytes at the isolated worker boundary.
It checks LAN ACLs, digest failure, reconnect, raw CRC, receipts, profile apply,
and the mismatch route with missing, incorrect and stale offer tickets. It does
not run the Linux CUPS container, exercise electrical USB, or confirm output on paper. Test the worker image with a synthetic PDF and the same PPD reference first,
then a single opted-in physical device before rollout.
