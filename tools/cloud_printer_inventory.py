#!/usr/bin/env python3
"""Export the distinct printer identities the cloud has seen, for compatibility work.

Reads the control database over SSH (read only) and writes CSV plus a console
summary grouped by print language. Rows whose device selected no driver (empty
or `none`) are the compatibility worklist.

    python tools/cloud_printer_inventory.py --out printers.csv
    python tools/cloud_printer_inventory.py --missing missing.csv
"""
import argparse
import csv
import json
import os
import shlex
import subprocess
import sys

QUERY = r'''
import json, sqlite3
c = sqlite3.connect("file:/srv/oneprint-control/control.sqlite?mode=ro", uri=True)
rows = c.execute("""
  SELECT coalesce(json_extract(report,'$.printer.mfg'),''),
         coalesce(json_extract(report,'$.printer.mdl'),''),
         coalesce(json_extract(report,'$.printer.vid'),0),
         coalesce(json_extract(report,'$.printer.pid'),0),
         coalesce(json_extract(report,'$.printer.cmd'),''),
         coalesce(json_extract(report,'$.printer.driver'),''),
         count(*), max(seen)
  FROM device WHERE report IS NOT NULL
  GROUP BY 1,2,3,4,5,6
  ORDER BY count(*) DESC
""").fetchall()
print(json.dumps(rows))
'''

LANGUAGES = (
    ("SPL2/QPDL", ("SPL",)),
    ("IPP/PWG", ("URF", "PWG")),
    ("PCL XL", ("PCLXL", "PCL6")),
    ("PCL", ("PCL",)),
    ("PostScript", ("POSTSCRIPT", "PS")),
    ("ESC/P", ("ESC/P", "ESCP")),
    ("GDI/ZjStream", ("ZJS", "ZJSTREAM")),
    ("PJL only", ("PJL",)),
)


def language(cmd):
    text = (cmd or "").upper()
    for name, keys in LANGUAGES:
        if any(k in text for k in keys):
            return name
    return "unknown (no CMD)" if not text else text


def missing(driver):
    return not driver or driver.lower() == "none"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    # The source host is not part of this repository: pass --host or export
    # ONEPRINT_SSH_HOST, so a clone never names the production origin.
    parser.add_argument("--host", default=os.environ.get("ONEPRINT_SSH_HOST", ""))
    parser.add_argument("--db", default="/srv/oneprint-control/control.sqlite")
    parser.add_argument("--out", default="printers.csv")
    parser.add_argument("--missing", help="write the no-driver rows to this CSV")
    args = parser.parse_args()
    if not args.host:
        sys.exit("pass --host <ssh-host> or set ONEPRINT_SSH_HOST")
    command = "python3 -c " + shlex.quote(QUERY.replace("/srv/oneprint-control/control.sqlite", args.db))
    result = subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=15", args.host, command],
                            capture_output=True, text=True, timeout=90)
    if result.returncode != 0:
        sys.exit(result.stderr.strip() or "ssh/query failed")
    rows = [(mfg, mdl, vid, pid, cmd, driver, devices, seen)
            for mfg, mdl, vid, pid, cmd, driver, devices, seen in json.loads(result.stdout)]
    with open(args.out, "w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(["mfg", "mdl", "vid", "pid", "cmd", "language", "driver", "devices", "last_seen_ms"])
        for mfg, mdl, vid, pid, cmd, driver, devices, seen in rows:
            writer.writerow([mfg, mdl, f"{vid:04x}", f"{pid:04x}", cmd, language(cmd), driver, devices, seen])
    groups = {}
    for row in rows:
        groups.setdefault(language(row[4]), []).append(row)
    print("%-16s %-3s %s" % ("language", "n", "printers"))
    for name in sorted(groups, key=lambda k: (-len(groups[k]), k)):
        models = "; ".join(f"{r[0]} {r[1]} ({r[2]:04x}:{r[3]:04x}) -> {r[5] or '(no driver)'}"
                           for r in groups[name])
        print("%-16s %-3d %s" % (name, len(groups[name]), models))
    todo = [r for r in rows if missing(r[5])]
    if args.missing:
        with open(args.missing, "w", newline="", encoding="utf-8") as handle:
            writer = csv.writer(handle)
            writer.writerow(["mfg", "mdl", "vid", "pid", "cmd", "language", "devices", "last_seen_ms"])
            for mfg, mdl, vid, pid, cmd, driver, devices, seen in todo:
                writer.writerow([mfg, mdl, f"{vid:04x}", f"{pid:04x}", cmd, language(cmd), devices, seen])
    print("\n%d printer identit%s, %d without a driver%s" % (
        len(rows), "y" if len(rows) == 1 else "ies", len(todo),
        (" -> " + args.missing) if args.missing else ""))
    print("%d printer identities -> %s" % (len(rows), args.out))


if __name__ == "__main__":
    main()
