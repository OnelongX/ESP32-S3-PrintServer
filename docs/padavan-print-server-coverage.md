# Padavan-Print-Server printer coverage cross-check

Reviewed local reference:
`C:\Users\GYKJ\Desktop\星闪\Padavan-Print-Server` at commit `b088439`
(overlay `overlay/trunk/user/printbridge/printers`).

## Actual driver differences

The Padavan tree is a port/overlay of the OnePrint driver code, not a
superset of it.

| Family | OnePrint main | Padavan overlay |
| --- | ---: | ---: |
| Canon driver entries | 29 | 27 |
| All driver entries | 64 | 49 |

- Canon PIXMA profiles are the same 23 regular profiles in both trees.
  OnePrint main additionally has `canon-g3010-ivec` and the experimental
  `canon-g1010`; Padavan has neither.
- The four Canon CAPT entries are the same family set in both trees.
- Therefore Padavan has **no additional Canon printer driver** to migrate.
- Padavan does have three drivers absent from main:
  - `hp-deskjet-2700` (implemented in `generic_ipp_pwg.c`)
  - `hp-laserjet-tank-260x` (implemented in `hp_pclms.c`)
  - `brother-dcp-l2548dw` (implemented in `generic_pclxl.c`)
- Those three are not in the project-owner-confirmed physical-validation
  list recorded in `docs/physical-validation-status.md`; their presence in
  the Padavan tree is not physical validation.

Main has newer Canon CAPT diagnostics/timing changes and additional generic
and HP/Brother entries beyond Padavan. No Canon source code from Padavan
was migrated because it would be an older subset.
