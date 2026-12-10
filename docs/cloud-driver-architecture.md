# OnePrint cloud driver architecture

## Goal

Move printer matching, driver artifacts, conversion and verification into the
cloud so adding a printer does not require a firmware release. The device stays
a thin edge agent: report identity/capabilities, run a known local driver, or
execute a reviewed cloud conversion.

## Control plane

- **Device registry**: enrollment, boot identity, latest bounded report.
- **Driver registry**: reviewed artifacts, tier, match rules, PPD/filter,
  reference hash, physical verdict.
- **Match engine**: pure function from a report to ordered candidate drivers.
- **Job orchestrator**: creates conversion jobs and owns their lifecycle.
- **Evidence/learning**: candidate records, conversion failures, paper verdicts.
- **Profile/OTA delivery**: signed artifacts only.

## Data plane

Conversion workers are isolated per driver family. A job receives a PDF over a
bounded stream and returns one PDL stream; it never gets a printer connection or
the Internet. Workers are read-only, non-root, have a temporary directory, and
drop the PDF when the job finishes.

## Matching tiers

| Tier | Name | Behavior |
|---|---|---|
| 0 | standard | IPP Everywhere / PWG Raster without CUPS conversion |
| 1 | vendor | exact vendor PPD/filter |
| 2 | open-source | brlaser / HPLIP / Gutenprint / foo2zjs family |
| 3 | generic | reviewed PCL5e / PCLXL / PS / PCLm fallback |
| 4 | observe | record `cups_candidate`; never print unverified data |

Exact `VID:PID` wins. Then IEEE1284 `MFG/MDL/CMD`. A missing reference or an
unreviewed entry is a candidate, not a route.

## Driver manifest

```json
{
  "id": "brother-mfc7470d-brscript",
  "tier": 1,
  "status": "reviewed",
  "match": {
    "vid": 1273,
    "pid": 625,
    "mfg": "Brother",
    "mdl": "MFC-7470D",
    "cmd": ["PJL", "PCL", "PCLXL"]
  },
  "protocol": "BR-Script3",
  "artifact": {
    "image": "oneprint-driver-brother:1",
    "ppd": "mfc7470d.ppd",
    "filter": "br7470d_ps",
    "ppdSha256": "...",
    "outputSha256": "..."
  },
  "physical": "passed",
  "revision": 1
}
```

The registry rejects a manifest whose artifact hash, reference signature or
revision is missing. A reviewed manifest is still not enough for
`physical=passed`; that requires a recorded print verdict.

## Current implementation

- `driver-registry.js` contains the data-driven registry and the pure
  `matchDrivers(report, references)` function.
- `server.js` seeds `driver_registry` and exposes
  `GET /api/v1/control/admin/drivers`.
- `/admin/devices` now includes `matches` for each device.
- `cups_candidate` remains the learning input; a candidate only becomes a route
  after an artifact and reference are reviewed.

## Next steps

1. Move `driverSpecs` from code into `drivers/*/manifest.json` and load it at
   startup.
2. Build one worker image per driver family; keep the socket protocol unchanged.
3. Add the Brother BR-Script3 filter using the proven local
   `components/printers/brother_7470d.c` encoder.
4. Add a candidate -> artifact -> reference -> paper verdict promotion workflow
   in the admin UI.
5. Split deployment into `control`, `match`, `converter`, `registry-storage`
   and `evidence-db`; keep the existing signed device/profile path.
