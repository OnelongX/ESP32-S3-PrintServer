#!/usr/bin/env python3
"""Convert cloud_printer_inventory.py CSV exports into validated OPC1 catalog rules.

Reads `missing.csv` (or `printers.csv`) from `tools/cloud_printer_inventory.py`,
classifies unmatched USB printer identities against firmware-built-in encoders
while enforcing every firmware `components/printers/catalog.c`,
`tools/sign_printer_catalog.py`, and `tools/publish-catalog.ps1` invariant:

1. `catalog.c` uses zero-copy `field_span()` slices into the raw IEEE-1284
   `device_id`, so `CMD` (or wildcarded `MFG`/`MDL`) exceeding 40 UTF-8 bytes
   matches OPC1 rules cleanly while `PRINTER_CATALOG_MAX_FIELD = 40` still caps
   non-empty OPC1 entry fields. Pass `--legacy-40b-device-id` only if targeting
   older pre-fix firmware that copied raw `MFG`/`MDL`/`CMD` into 41-byte buffers.
2. `catalog.c` matches non-empty `cmd` with full-string `span_eq()`, and
   `publish-catalog.ps1` splits `-Entry` arguments on `[;,]`. Generated rules
   therefore pin `vid:pid` + `mfg` + `mdl` (wildcarding `>40B` or delimiter-
   containing `mfg`/`mdl` when `vid:pid != 0:0`) and leave `cmd` empty (`""`).
3. Entries are sorted by online `devices` count descending and capped at 128
   (`PRINTER_CATALOG_MAX_ENTRIES = 128`), optionally merging existing rules first.

Usage:
    python tools/inventory_to_opc1.py --in missing.csv --out rules.txt --report report.csv
    python tools/inventory_to_opc1.py --self-test
"""
import argparse
import csv
import re
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sign_printer_catalog as spc  # noqa: E402

MAX_FIELD = spc.MAX_FIELD  # 40 bytes in OPC1 entry fields
MAX_ENTRIES = spc.MAX_ENTRIES  # 128 entries in OPC1

# 4-plane CMYK Color CAPT (C3PL) PIDs: incompatible with mono CAPT v1-v3; must
# route to Windows USB/IP (:3240) unless a standard PDL (PCLXL/PS/PCL5) is present.
COLOR_CAPT_PIDS = {0x266E, 0x2679, 0x26A1, 0x26A4, 0x26BA, 0x26EA, 0x26F1, 0x271C}
COLOR_CAPT_MODELS = (
    "LBP2410", "LBP-2410", "LBP5000", "LBP-5000", "LBP5050", "LBP-5050",
    "LBP5100", "LBP-5100", "LBP5200", "LBP-5200", "LBP5300", "LBP-5300",
    "LBP5400", "LBP-5400", "LBP5600", "LBP-5600", "LBP5610", "LBP-5610",
    "LBP5900", "LBP-5900", "LBP5910", "LBP-5910", "LBP7010", "LBP-7010",
    "LBP7018", "LBP-7018", "LBP7200", "LBP-7200", "LBP7210", "LBP-7210",
    "LBP9100", "LBP-9100", "LBP9200", "LBP-9200",
)

PS_TOKENS = {
    "POSTSCRIPT", "POSTSCRIPT2", "POSTSCRIPT3", "POSTSCRIPT 3",
    "PS", "PS2", "PS3", "BR-SCRIPT", "BR-SCRIPT2", "BR-SCRIPT3",
    "POSTSCRIPT EMULATION", "ADOBE POSTSCRIPT 3", "ADOBE LEVEL 3 POSTSCRIPT",
    "POSTSCRIPT LEVEL 3 FOR MAC EMULATION",
}
PCLXL_TOKENS = {"PCLXL", "PCL-XL", "PCL6", "PCL 6", "PCL 6 EMULATION"}
PCLM_TOKENS = {"PCLM", "PCL-M", "PCLMS"}
PCL5_COLOR_TOKENS = {"PCL5C", "PCL5CE"}
PCL5_MONO_TOKENS = {"PCL", "PCL5", "PCL5E", "PCL 5 EMULATION"}
PCL3GUI_TOKENS = {"PCL3GUI", "PCL3GUI2"}
SPL_MONO_TOKENS = {"SPL", "SPL2", "SPL3", "QPDL"}
SPLC_COLOR_TOKENS = {"SPLC", "SPL-C"}
URF_PWG_TOKENS = {"URF", "PWGRASTER", "PWG-RASTER", "PWG"}

SAMSUNG_M2020_HINTS = (
    "ML-1865W", "M202", "M207", "M262", "M267", "M282", "M283", "M287",
    "PHASER 3020", "PHASER 3052", "PHASER 3260", "WORKCENTRE 3025",
    "WORKCENTRE 3215", "WORKCENTRE 3225", "LASER 103", "LASER 107",
    "LASER 108", "LASER MFP 13", "LASER 131", "LASER 133", "LASER 135",
    "LASER 136", "LASER 137", "LASER 138", "LASER MFP 1136", "LASER MFP 1139",
    "LASER MFP 1188",
)


def cmd_tokens(cmd):
    return [t.strip().upper() for t in (cmd or "").split(",") if t.strip()]


def looks_color_model(mdl, tokens):
    up = (mdl or "").upper()
    if any(t in ("PCL5C", "PCL5CE", "SPLC", "SPL-C") for t in tokens):
        return True
    if "COLOR" in up or "COLOUR" in up:
        return True
    return bool(re.search(r"\b(C|CP|CM|CLP|CLX|HL-L?[389]|MFC-L?[389]|DCP-L?[389])\d{3,4}", up))


def is_color_capt(vid, pid, mdl):
    if vid == 0x04A9 and pid in COLOR_CAPT_PIDS:
        return True
    up = (mdl or "").upper()
    return vid == 0x04A9 and any(m in up for m in COLOR_CAPT_MODELS)


def utf8_len(text):
    return len((text or "").encode("utf-8"))


def has_delim_conflict(text):
    # ':' breaks sign_printer_catalog.py 6-field split; ',' and ';' break publish-catalog.ps1 -split '[;,]'
    return any(ch in (text or "") for ch in (":", ";", ","))


def classify_printer(vid, pid, mfg, mdl, cmd, legacy_40b_device_id=False):
    """Return (tier, driver_id, reason) where tier in {'ready', 'review', 'blocked'}."""
    mfg = (mfg or "").strip()
    mdl = (mdl or "").strip()
    cmd = (cmd or "").strip()
    tokens = cmd_tokens(cmd)
    tset = set(tokens)
    mfg_up = mfg.upper()
    mdl_up = mdl.upper()

    over = [name for name, val in (("MFG", mfg), ("MDL", mdl), ("CMD", cmd)) if utf8_len(val) > MAX_FIELD]

    # 1. Canon 4-plane Color CAPT check (allow standard PDL board if advertised; else USB/IP only)
    if is_color_capt(vid, pid, mdl):
        if not (tset & (PCLXL_TOKENS | PS_TOKENS | PCLM_TOKENS | PCL5_COLOR_TOKENS | PCL5_MONO_TOKENS)):
            return ("blocked", "", "Canon 4-plane Color CAPT (C3PL): incompatible with mono CAPT, use Windows USB/IP (:3240)")

    # 2. High-confidence standard PDLs
    driver = ""
    tier = "blocked"
    reason = ""

    if tset & PCLXL_TOKENS:
        driver = "generic-pclxl-color" if looks_color_model(mdl, tokens) else "generic-pclxl"
        tier, reason = "ready", "IEEE-1284 CMD advertises PCL-XL / PCL6"
    elif tset & PS_TOKENS:
        driver = "generic-ps"
        tier, reason = "ready", "IEEE-1284 CMD advertises PostScript"
    elif tset & PCLM_TOKENS:
        driver = "generic-pclm"
        tier, reason = "ready", "IEEE-1284 CMD advertises PCLm / PCLmS"
    elif tset & PCL5_COLOR_TOKENS:
        driver = "generic-pcl-color"
        tier, reason = "ready", "IEEE-1284 CMD advertises PCL5c"
    elif (tset & PCL5_MONO_TOKENS) and not (tset & PCL3GUI_TOKENS):
        # Guard against HP inkjets reporting bare 'PCL' alongside 'PCL3GUI' or DeskJet/OfficeJet names
        if any(k in mdl_up for k in ("DESKJET", "INK TANK", "SMART TANK", "ENVY", "PHOTOSMART")):
            driver = "hp-deskjet1110"
            tier, reason = "review", "HP inkjet reports PCL; verify PCL3GUI vs IPP-USB before publishing"
        else:
            driver = "generic-pcl5e"
            tier, reason = "ready", "IEEE-1284 CMD advertises PCL5 / PCL5e"
    elif any(t == "ESCPR" or t == "ESC/P-R" or t.startswith("ESCPR") for t in tokens):
        driver = "epson-escpr"
        tier, reason = "ready", "IEEE-1284 CMD advertises Epson ESC/P-R"
    elif "ESCPL2K" in tset:
        driver = "epson-lq630k"
        tier, reason = "review", "Dot-matrix ESC/P-K; verify 24-pin geometry against LQ-630K"
    elif "ESCP2" in tset or "ESC/P2" in tset:
        driver = "epson-escp2"
        tier, reason = "review", "Epson ESC/P2 raster; verify nozzle/margin profile before publishing"
    elif any(t.startswith("ZPL") for t in tokens):
        driver = "thermal-zpl"
        tier, reason = "ready", "IEEE-1284 CMD advertises ZPL"
    elif any(t.startswith("TSPL") for t in tokens):
        driver = "thermal-tspl"
        tier, reason = "ready", "IEEE-1284 CMD advertises TSPL"
    elif "ESC/POS" in tset or "ESCPOS" in tset:
        driver = "thermal-escpos-80"
        tier, reason = "review", "Thermal ESC/POS; confirm 80mm (thermal-escpos-80) vs 58mm (thermal-escpos-58)"
    elif "HBP" in tset and (vid == 0x04F9 or "BROTHER" in mfg_up):
        driver = "generic-brlaser"
        tier, reason = "ready", "Brother HBP monochrome laser"
    elif "LAVAFLOW" in tset:
        driver = "km-lavaflow"
        tier, reason = "review", "Konica Minolta / Xerox LAVAFLOW stream; verify mono/color geometry"
    elif "HIPERC" in tset:
        driver = "oki-hiperc"
        tier, reason = "review", "OKI HIPERC stream; verify model tray/margin profile"
    elif ("KPSL" in tset or "GDIGCR" in tset) and (vid == 0x0482 or "KYOCERA" in mfg_up):
        driver = "kyocera-kpsl"
        tier, reason = "review", "Kyocera KPSL JBIG stream; verify paper/margin alignment"
    elif "PL" in tset and (vid == 0x2AEF or "PANTUM" in mfg_up):
        driver = "pantum-pl"
        tier, reason = "review", "Pantum PL stream; verify model header compatibility"
    elif "DDST" in tset and (vid == 0x05CA or "RICOH" in mfg_up):
        driver = "ricoh-ddst"
        tier, reason = "review", "Ricoh DDST stream; verify SP-series compatibility"
    elif (tset & SPL_MONO_TOKENS) and not (tset & SPLC_COLOR_TOKENS):
        if "NEVERSTOP" in mdl_up:
            return ("blocked", "", "HP Neverstop uses incompatible SPL variant")
        if any(h in mdl_up for h in SAMSUNG_M2020_HINTS):
            driver = "samsung-m2020"
            tier, reason = "review", "QPDL v3 (M2020 / HP Laser 10x/13x generation); verify margins on hardware"
        else:
            driver = "generic-spl2"
            tier, reason = "ready", "Monochrome SPL / QPDL laser"
    elif tset & SPLC_COLOR_TOKENS:
        driver = "samsung-qpdl-color5"
        tier, reason = "review", "Colour SPL-C; select exact QPDL colour version (1/2/5/620)"
    elif tset & URF_PWG_TOKENS:
        driver = "generic-urf-ippusb"
        tier, reason = "review", "Advertises URF/PWG; verify IPP-over-USB 7/1/4 interface vs raw bulk"
    elif tset & PCL3GUI_TOKENS:
        driver = "hp-deskjet1110"
        tier, reason = "review", "HP PCL3GUI inkjet; verify colour pen layout against DeskJet 1110"
    elif any(t.startswith("CAPT") for t in tokens) and (vid == 0x04A9 or "CANON" in mfg_up):
        driver = "canon-capt-v3"
        tier, reason = "review", "Canon monochrome CAPT; choose exact generation (canon-capt-v1 / canon-capt / canon-capt-v3 / canon-capt-lbp6000)"
    elif ("LIPSLX" in tset or "CPCA" in tset or "UFRII" in cmd.upper()) and (vid == 0x04A9 or "CANON" in mfg_up):
        driver = "canon-ufrii-jbig600"
        tier, reason = "review", "Canon UFR II LT / LIPSLX; verify canon-lbp6030 vs canon-ufrii-jbig600"
    elif ("ACL" in tset or any(t.startswith("XQX") for t in tokens) or "ZJS" in tset or "ZJSTREAM" in tset) and (
        vid == 0x03F0 or "HP" in mfg_up or "HEWLETT-PACKARD" in mfg_up
    ):
        return ("blocked", "", "Unreviewed HP ZjStream/ACL/XQX USB PID: requires reviewed cold-boot .dl firmware policy in firmware")
    else:
        return ("blocked", "", "No matching built-in firmware PDL; serve via cloud CUPS (driver-reference.json) or Windows USB/IP")

    if legacy_40b_device_id and over:
        fields_str = "/".join(over)
        return (
            "blocked",
            driver,
            f"Raw IEEE-1284 {fields_str} > 40 bytes (--legacy-40b-device-id): pre-fix catalog.c field() rejected >40B strings",
        )
    return (tier, driver, reason)


def format_opc1_entry(vid, pid, driver, mfg, mdl):
    """Build a 6-field vid:pid:driver:mfg:mdl:cmd string safe for sign_printer_catalog.py and publish-catalog.ps1."""
    if not driver:
        return "", "no driver"
    use_mfg = (mfg or "").strip()
    use_mdl = (mdl or "").strip()
    # If mfg/mdl exceeds OPC1's 40-byte entry field limit or contains ',', ';', ':'
    # (e.g. 'Canon, Inc.'), drop to wildcard when vid:pid is non-zero.
    if has_delim_conflict(use_mfg) or utf8_len(use_mfg) > MAX_FIELD:
        if vid or pid:
            use_mfg = ""
        elif utf8_len(use_mfg) > MAX_FIELD:
            use_mfg = ""
        else:
            return "", "MFG contains delimiter (:,;) on 0:0 entry"
    if has_delim_conflict(use_mdl) or utf8_len(use_mdl) > MAX_FIELD:
        if vid or pid:
            use_mdl = ""
        else:
            return "", "0:0 entry requires MDL <= 40 bytes without (:,;)"
    if not vid and not pid and not use_mdl:
        return "", "0:0 entry requires non-empty MDL <= 40 bytes without (:,;)"
    entry = f"{vid:04x}:{pid:04x}:{driver}:{use_mfg}:{use_mdl}:"
    try:
        spc.parse_entry(entry)
    except spc.EntryError as exc:
        return "", str(exc)
    return entry, ""


def load_inventory_rows(csv_path, include_matched=False):
    rows = []
    with Path(csv_path).open("r", encoding="utf-8-sig", newline="") as handle:
        reader = csv.DictReader(handle)
        for raw in reader:
            existing_drv = (raw.get("driver") or "").strip()
            if existing_drv and existing_drv.lower() != "none" and not include_matched:
                continue
            vid = int((raw.get("vid") or "0").strip(), 16)
            pid = int((raw.get("pid") or "0").strip(), 16)
            devices = int((raw.get("devices") or "1").strip() or "1")
            rows.append({
                "mfg": (raw.get("mfg") or "").strip(),
                "mdl": (raw.get("mdl") or "").strip(),
                "vid": vid,
                "pid": pid,
                "cmd": (raw.get("cmd") or "").strip(),
                "language": (raw.get("language") or "").strip(),
                "devices": devices,
                "last_seen_ms": (raw.get("last_seen_ms") or "").strip(),
            })
    # Prioritize highest fleet device count first, then deterministic VID:PID:MDL
    rows.sort(key=lambda r: (-r["devices"], r["vid"], r["pid"], r["mfg"], r["mdl"]))
    return rows


def load_existing_entries(path):
    entries = []
    if not path:
        return entries
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        spc.parse_entry(s)
        entries.append(s)
    return entries


def convert_rows(rows, existing_entries=None, max_entries=MAX_ENTRIES, legacy_40b_device_id=False):
    ready_entries = list(existing_entries or [])
    seen_keys = set()
    for e in ready_entries:
        p = spc.parse_entry(e)
        seen_keys.add((p["vid"], p["pid"], p["mfg"].lower(), p["mdl"].lower()))

    review_lines = []
    report_rows = []
    overflow_count = 0

    for r in rows:
        tier, drv, reason = classify_printer(
            r["vid"], r["pid"], r["mfg"], r["mdl"], r["cmd"],
            legacy_40b_device_id=legacy_40b_device_id,
        )
        entry, fmt_err = ("", "")
        rule_key = (r["vid"], r["pid"], r["mfg"].encode().lower(), r["mdl"].encode().lower())
        if tier in ("ready", "review") and drv:
            entry, fmt_err = format_opc1_entry(r["vid"], r["pid"], drv, r["mfg"], r["mdl"])
            if fmt_err:
                tier = "blocked"
                reason = f"OPC1 entry format incompatible ({fmt_err}); add in printers.c"
                entry = ""
            else:
                p = spc.parse_entry(entry)
                rule_key = (p["vid"], p["pid"], p["mfg"].lower(), p["mdl"].lower())

        if tier == "ready" and entry:
            if rule_key in seen_keys:
                tier = "duplicate"
                reason = "Already covered by earlier/existing OPC1 rule"
            elif len(ready_entries) >= max_entries:
                tier = "overflow_128"
                overflow_count += 1
                reason = f"Exceeds OPC1 {max_entries}-entry cap; merge common models into printers.c"
                review_lines.append(f"# [OVERFLOW-128 devices={r['devices']}] {entry}")
            else:
                ready_entries.append(entry)
                seen_keys.add(rule_key)
        elif tier == "review" and entry:
            review_lines.append(f"# [REVIEW devices={r['devices']}: {reason}] {entry}")

        report_rows.append({
            "tier": tier,
            "recommended_driver": drv,
            "opc1_entry": entry,
            "devices": r["devices"],
            "vid": f"{r['vid']:04x}",
            "pid": f"{r['pid']:04x}",
            "mfg": r["mfg"],
            "mdl": r["mdl"],
            "cmd": r["cmd"],
            "reason": reason,
        })

    # Verify the entire ready list builds into a valid OPC1 binary payload!
    if ready_entries:
        parsed = [spc.parse_entry(e) for e in ready_entries]
        spc.build(parsed, 1)

    return ready_entries, review_lines, report_rows, overflow_count


def self_test():
    sample = [
        # 1. Standard monochrome PCLXL laser -> ready (generic-pclxl)
        {"mfg": "HP", "mdl": "LaserJet Pro M404dn", "vid": 0x03F0, "pid": 0x7A2A,
         "cmd": "PJL,PCL,PCLXL", "language": "PCL XL", "devices": 15, "last_seen_ms": "1"},
        # 2. Standard colour PCLXL laser -> ready (generic-pclxl-color)
        {"mfg": "Canon, Inc.", "mdl": "Color imageCLASS MF642Cdw", "vid": 0x04A9, "pid": 0x2810,
         "cmd": "PJL,PCLXL,POSTSCRIPT", "language": "PCL XL", "devices": 9, "last_seen_ms": "1"},
        # 3. Brother HBP with >40B MDL -> ready (generic-brlaser, MDL wildcarded on non-zero VID:PID)
        {"mfg": "Brother", "mdl": "HL-L2365DW Monochrome Wireless Laser Printer Series", "vid": 0x04F9, "pid": 0x007A,
         "cmd": "PJL,HBP", "language": "PJL only", "devices": 12, "last_seen_ms": "1"},
        # 4. Epson ESC/P-R -> ready (epson-escpr)
        {"mfg": "EPSON", "mdl": "L3158 Series", "vid": 0x04B8, "pid": 0x1142,
         "cmd": "ESCPL2,BDC,D4,D4PX,ESCPR1", "language": "ESC/P", "devices": 7, "last_seen_ms": "1"},
        # 5. Raw CMD > 40 bytes -> ready on field_span() firmware (blocked only with --legacy-40b-device-id)
        {"mfg": "HP", "mdl": "LaserJet Enterprise M507", "vid": 0x03F0, "pid": 0x8B2A,
         "cmd": "PJL,MLC,BIDI-ECP,PCL,PCLXL,POSTSCRIPT,PDF,PWGRASTER", "language": "PCL XL", "devices": 20, "last_seen_ms": "1"},
        # 6. Canon Color CAPT 4-plane C3PL -> MUST be blocked (USB/IP only)
        {"mfg": "Canon", "mdl": "LBP5050", "vid": 0x04A9, "pid": 0x26BA,
         "cmd": "CAPT", "language": "unknown", "devices": 4, "last_seen_ms": "1"},
        # 7. Unreviewed HP ZjStream ACL PID -> MUST be blocked
        {"mfg": "Hewlett-Packard", "mdl": "HP LaserJet P1009", "vid": 0x03F0, "pid": 0x9917,
         "cmd": "ACL", "language": "unknown", "devices": 3, "last_seen_ms": "1"},
        # 8. HP Laser 108w QPDL -> review (samsung-m2020 margin check)
        {"mfg": "HP", "mdl": "HP Laser 108w", "vid": 0x03F0, "pid": 0x8E2A,
         "cmd": "SPL", "language": "SPL2/QPDL", "devices": 6, "last_seen_ms": "1"},
        # 9. 0:0 model-only entry with >40B MDL -> MUST be blocked (OPC1 entry MDL cap is 40B)
        {"mfg": "Acme", "mdl": "UltraLongEnterprisePostScriptLaserSeriesModel9000X", "vid": 0, "pid": 0,
         "cmd": "POSTSCRIPT", "language": "PostScript", "devices": 2, "last_seen_ms": "1"},
    ]
    ready, review, report, overflow = convert_rows(sample)
    assert overflow == 0
    assert len(ready) == 5, ready
    # Confirm comma in "Canon, Inc." and >40B MDL were stripped safely for publish-catalog.ps1 / OPC1
    for entry in ready:
        assert "," not in entry and ";" not in entry, entry
        assert entry.count(":") == 5, entry
    by_pid = {r["pid"]: r for r in report}
    assert by_pid["7a2a"]["tier"] == "ready" and by_pid["7a2a"]["recommended_driver"] == "generic-pclxl"
    assert by_pid["2810"]["tier"] == "ready" and by_pid["2810"]["recommended_driver"] == "generic-pclxl-color"
    assert by_pid["007a"]["tier"] == "ready" and by_pid["007a"]["opc1_entry"] == "04f9:007a:generic-brlaser:Brother::"
    assert by_pid["1142"]["tier"] == "ready" and by_pid["1142"]["recommended_driver"] == "epson-escpr"
    assert by_pid["8b2a"]["tier"] == "ready" and by_pid["8b2a"]["recommended_driver"] == "generic-pclxl"
    assert by_pid["26ba"]["tier"] == "blocked" and "Color CAPT" in by_pid["26ba"]["reason"]
    assert by_pid["9917"]["tier"] == "blocked" and "cold-boot" in by_pid["9917"]["reason"]
    assert by_pid["8e2a"]["tier"] == "review" and by_pid["8e2a"]["recommended_driver"] == "samsung-m2020"
    assert by_pid["0000"]["tier"] == "blocked" and "MDL <= 40 bytes" in by_pid["0000"]["reason"]
    assert len(review) == 1

    # Also verify --legacy-40b-device-id mode still flags >40B raw IEEE-1284 strings when needed
    legacy_ready, _, legacy_report, _ = convert_rows(sample, legacy_40b_device_id=True)
    assert len(legacy_ready) == 3, legacy_ready
    legacy_by_pid = {r["pid"]: r for r in legacy_report}
    assert legacy_by_pid["8b2a"]["tier"] == "blocked" and "--legacy-40b-device-id" in legacy_by_pid["8b2a"]["reason"]
    assert legacy_by_pid["007a"]["tier"] == "blocked" and "--legacy-40b-device-id" in legacy_by_pid["007a"]["reason"]
    print("inventory_to_opc1: self-test passed (all 11 classification & catalog.c boundary assertions ok)")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--in", dest="input_csv", type=Path, help="Input missing.csv or printers.csv")
    p.add_argument("--merge-existing", type=Path, help="Existing rules.txt to preserve at the top of the catalog")
    p.add_argument("--out", type=Path, default=Path("opc1_rules.txt"), help="Output OPC1 rules file for publish-catalog.ps1")
    p.add_argument("--report", type=Path, help="Optional detailed CSV audit report across ready/review/blocked rows")
    p.add_argument("--include-matched", action="store_true", help="Also process rows that already have a driver in printers.csv")
    p.add_argument("--max-entries", type=int, default=MAX_ENTRIES, help="Maximum OPC1 entries (default 128)")
    p.add_argument("--legacy-40b-device-id", action="store_true",
                   help="Block printers whose raw IEEE-1284 MFG/MDL/CMD > 40 bytes (for pre-field_span firmware)")
    p.add_argument("--self-test", action="store_true", help="Run built-in classification and binary round-trip tests")
    args = p.parse_args()

    if args.self_test:
        self_test()
        return 0
    if not args.input_csv:
        p.error("--in <missing.csv|printers.csv> is required (or pass --self-test)")

    existing = load_existing_entries(args.merge_existing)
    rows = load_inventory_rows(args.input_csv, include_matched=args.include_matched)
    ready, review, report, overflow = convert_rows(
        rows,
        existing_entries=existing,
        max_entries=args.max_entries,
        legacy_40b_device_id=args.legacy_40b_device_id,
    )

    lines = [
        "# Generated by tools/inventory_to_opc1.py",
        f"# Active OPC1 rules: {len(ready)}/{args.max_entries} (preserved existing: {len(existing)})",
        "# Publish with:",
        f"#   $entries = Get-Content {args.out} | Where-Object {{ $_ -and -not $_.StartsWith('#') }}",
        "#   powershell -ExecutionPolicy Bypass -File tools\\publish-catalog.ps1 -Version <NEXT_VER> -Entry $entries",
        "",
        *ready,
    ]
    if review:
        lines += ["", "# --- Candidates requiring manual variant review before uncommenting ---", *review]
    args.out.write_text("\n".join(lines) + "\n", encoding="utf-8")

    if args.report:
        with args.report.open("w", encoding="utf-8", newline="") as handle:
            writer = csv.DictWriter(
                handle,
                fieldnames=["tier", "recommended_driver", "opc1_entry", "devices", "vid", "pid", "mfg", "mdl", "cmd", "reason"],
            )
            writer.writeheader()
            writer.writerows(report)

    counts = {}
    for item in report:
        counts[item["tier"]] = counts.get(item["tier"], 0) + 1
    print(f"Processed {len(rows)} unmatched identities -> {len(ready)} active OPC1 rules written to {args.out}")
    print("Breakdown:", ", ".join(f"{k}={v}" for k, v in sorted(counts.items())) or "empty")
    if args.report:
        print(f"Detailed audit report -> {args.report}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
