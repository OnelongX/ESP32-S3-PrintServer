# OnePrint 0.4.42 release notes

Published to oneprint.cloud on 2026-12-12.

## OTA

- Package: `72f03165a507ea5ce5fb93af051f93fa932be711eb124a180513d31866741321.espota`
  (2,247,420 bytes, signed ESPSIGN1 as usual).
- Version index: `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`
  (note the `/api/v1/ota/` prefix; `/ota/v1/` only serves the `.espota` package).
- The previous `stable.json` is kept as `stable.json.bak-*` on the server.

## Printer firmware slot (HP 1018 / 1020 cold boot)

- **A manual `.dl` upload now always re-arms the USB delivery.** Before this
  release, `handle_post` only reset the delivery bookkeeping when the one-shot
  gate `s_write_attempted` was already clear. After a first delivery that ended
  ambiguously, the gate stayed set, so uploading a new `.dl` wrote the slot but
  `fw_supervisor` never retried: the UI stayed on “waiting for firmware” until
  the USB cable was re-attached. The reset is now unconditional; the supervisor
  picks up the new payload on its next 2 s tick.
- The automatic (online) download path is unchanged: it still consults the
  cached readiness and refuses to re-download a cached, matching payload.

## Earlier in the 0.4.x line (context)

- 0.4.41: `generic-brlaser` (Brother HBP class, e.g. DCP-7080) uses a minimal
  PCL job header; the MFC-7360 profile is unchanged.
- 0.4.40: Dell B1163 QPDL v3 profile (`413c:523e`), observed from the cloud
  device report.
- 0.4.39: the admin printer inventory endpoint and console page.
- 0.4.38: unconditional cloud device enrollment.

## Known limits

- The HP 1020 delivery fix is verified in code and on the host policy tests,
  but the physical cold-boot download to a real HP 1020 still needs a printer
  attached for one page.
- The DCP-7080 minimal PCL header likewise still needs physical confirmation.
