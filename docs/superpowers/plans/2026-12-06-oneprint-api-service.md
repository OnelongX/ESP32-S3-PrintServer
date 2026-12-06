# OnePrint API service and online OTA

Use Node.js in a dedicated read-only Docker container behind the existing OnePrint HTTPS virtual host. Do not change the home page, other virtual hosts, private firmware intake, or trust anchors. An operator-only CLI verifies releases before atomically replacing the public index. No signing key is mounted in the container.

- [x] Test and implement fixed read routes for signed adapter manifests, printer blobs, OTA channel metadata and OTA package blobs. Bound file reads; keep mutable metadata revalidatable. Serve only the explicitly populated public volume.
- [x] Test and implement publication: verify manifest signature, exact printer pins and monotonic revision; verify real-board OTA package signature, build identity and newer version. Commit content-addressed bytes before the index. Require explicit publication acknowledgement for artifacts.
- [x] Let the board update page check stable on explicit click, download a bounded package directly from the fixed HTTPS URL and pass it to the existing LAN signed updater after confirmation. Never send the LAN token to the public API. Retain manual upload and boot confirmation.
- [x] Validate Node and board builds, then migrate only the known signed adapter manifests and an empty stable index behind the OnePrint HTTPS host. Probe both domains. Never publish unapproved firmware or install anything on hardware during this work.
