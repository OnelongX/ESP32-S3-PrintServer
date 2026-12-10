#!/usr/bin/env python3
"""Classify the OpenPrinting Foomatic printer database against this firmware's drivers.

Input: a directory of db/source/printer/*.xml (local, no network).
Output: a CSV of make/model/identity/CMD and the driver that would encode it,
plus a summary on stdout. A "match" is a candidate for the cloud catalog, not
physical hardware acceptance.
"""
import csv
import sys
import xml.etree.ElementTree as ET
from collections import Counter
from pathlib import Path

CMD_TOKENS = {
    "generic-pclxl": {"PCLXL", "PCL 6", "PCL6"},
    "generic-ps": {"PS", "POSTSCRIPT", "POSTSCRIPT 3", "POSTSCRIPT LEVEL 3", "PCL 6 EMULATION"},
    "generic-pcl5e": {"PCL", "PCL5", "PCL5E", "PCL5C", "PCL 5 EMULATION"},
    "generic-pclm": {"PCLM", "PCL-M", "PCLMS", "HBPL1"},
    "epson-escpr": {"ESCPR", "ESC/P-R"},
    "generic-spl2": {"SPL", "SPL2", "SPL3", "QPDL", "SPL-C"},
    "thermal-tspl": {"TSPL", "TSPL2", "TSPL-EZ"},
    "thermal-zpl": {"ZPL", "ZPL2", "ZPLII", "ZPL-II"},
    "thermal-escpos-80": {"ESC/POS", "ESCPOS"},
    "hp-xqx": {"XQX"},
    "hp-zjstream": {"ACL"},
    "canon-capt": {"CAPT"},
}


def txt(root, path):
    node = root.find(path)
    return (node.text or "").strip() if node is not None and node.text else ""


def fields(ieee):
    out = {}
    for part in ieee.split(";"):
        if ":" in part:
            key, value = part.split(":", 1)
            out.setdefault(key.strip().upper(), value.strip())
    return out


def suggest(make, model, cmd):
    tokens = {t.strip().upper() for t in cmd.split(",")} if cmd else set()
    for driver, wanted in CMD_TOKENS.items():
        if tokens & wanted:
            if driver == "hp-zjstream" and "hp" not in make.lower() and "hewlett" not in make.lower():
                continue
            if driver == "hp-xqx" and "hp" not in make.lower() and "hewlett" not in make.lower():
                continue
            if driver == "canon-capt" and "canon" not in make.lower():
                continue
            return driver, "medium"
    low = model.lower()
    if "brother" in make.lower() and ("mfc-7360" in low or "mfc-7470" in low):
        return "generic-brlaser", "high"
    if "canon" in make.lower() and any(k in low for k in ("mg2500", "mg2400", "mg2900", "mg3000", "e470", "e460", "ts3100", "ip2800", "mp230", "ip2700")):
        return "canon-mg2500", "high"
    return "", "none"


def main():
    root = Path(sys.argv[1])
    out = Path(sys.argv[2])
    files = sorted(root.glob("*.xml"))
    rows = []
    for path in files:
        try:
            doc = ET.parse(path).getroot()
        except ET.ParseError:
            continue
        make = txt(doc, "make") or ""
        model = txt(doc, "model") or path.stem
        ieee = txt(doc, "autodetect/usb/ieee1284") or txt(doc, "autodetect/general/ieee1284")
        f = fields(ieee)
        vid = pid = ""
        ident = txt(doc, "autodetect/usb/id")
        if ":" in ident:
            vid, _, pid = ident.partition(":")
        driver, confidence = suggest(make, model, f.get("CMD", ""))
        rows.append({
            "make": make, "model": model, "vid": vid, "pid": pid,
            "mfg": f.get("MFG", ""), "mdl": f.get("MDL", ""), "cmd": f.get("CMD", ""),
            "driver": driver, "confidence": confidence, "file": path.name,
        })
    with out.open("w", newline="", encoding="utf-8") as fh:
        writer = csv.DictWriter(fh, fieldnames=["make", "model", "vid", "pid", "mfg", "mdl", "cmd", "driver", "confidence", "file"])
        writer.writeheader()
        writer.writerows(rows)
    total = len(rows)
    matched = [r for r in rows if r["driver"]]
    with_id = [r for r in matched if r["vid"]]
    by_driver = Counter(r["driver"] for r in matched)
    print(f"files={len(files)} parsed={total} matched={len(matched)} with_vid_pid={len(with_id)}")
    for driver, n in by_driver.most_common():
        print(f"  {driver:22} {n}")
    makers = Counter(r["make"] for r in matched)
    print("top makers:", ", ".join(f"{m}={n}" for m, n in makers.most_common(10)))


if __name__ == "__main__":
    main()
