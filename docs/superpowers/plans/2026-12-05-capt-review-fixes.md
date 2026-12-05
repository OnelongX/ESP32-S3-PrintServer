# CAPT review fixes implementation plan

User approved the four bounded review corrections with “修复”. No commit, hardware access, runtime external conversion or unrelated fixes.

1. Extend `host/capt_host.c` with independently controlled receive/decode/output/completion progress, absent change flags, stale equal counters, delayed progress and bounded stalls. Run against the current driver and record failures before production edits.
2. Keep normal wire baselines unchanged. Force extended status only where counters are needed (including pre-page baseline); require receive/decode equality plus progress beyond the pre-page counter before FIRE, and tie output/completion to the confirmed FIRE sequence. Preserve no-read dry runs and existing variant handshake.
3. Replace all fixture `assert` uses with an always-on fatal requirement (not affected by NDEBUG). Run normal and NDEBUG builds and prove removal of each production guard is caught by temporary mutations.
4. Pin the two ledger-bound C files to LF in narrowly scoped `.gitattributes`; test actual Git checkout attributes, LF bytes and content hashes, refresh exact ledger hashes.
5. Run strict sanitizer CAPT/ledger tests, complete native suite, both firmware builds and isolated QEMU regression. Review diffs, record actual remaining diagnostics and boundaries. No scripts edited while running.

Acceptance: regressions red then green; old healthy FNV unchanged; receive/decode bypass and short-status-guard mutations fail even with NDEBUG; LF checkout stable; no physical or 6000-model claim.

## Execution outcome (2026-12-05)

- Steps 1-4 implemented; before-production progress tests reproduce the issue (166 failures with final fixture), fresh strict normal/NDEBUG tests both 1924/0, ledger 6/6. Narrow autocrlf checkout checks also pass on Windows.
- Independent read-only review found a missing combination: first-page nonzero initial counters plus delay/stall. Added all four variants, initial 0/7/65535 and delayed/permanently stale counters. Isolated subset is 120/0; removing the pre-page baseline produces 56 failures. Added page_begin short-status regressions to ensure progress gates do not mask removed length validation under NDEBUG (mutation 8 failures / 29 checks).
- All seven intentional production-guard regressions fail as expected; healthy FNV signatures unchanged. Firmware esp32s3/qemu builds succeed. Final complete native suite exits 0 but retains IPP/JPEG, URF/PWG, scanner-cleanup and ipp.c UBSAN diagnostics.
- Step 5 executed, not universally accepted: isolated general QEMU exits 1 on existing IPP 600 and scan 300/cleanup checks. No CAPT emulator, independent reference or physical acceptance. Full evidence and limits are appended to docs/capt-validation.md; no commit or hardware operation.
