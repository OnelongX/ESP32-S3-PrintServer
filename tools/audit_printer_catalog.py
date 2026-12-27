#!/usr/bin/env python3
"""Audit local Foomatic printer XML against the host matcher; never install drivers.

No networking, XML entity resolver, shell, or top-level make/model inference is
used. A match means automatic selection of an existing encoder, NOT verified
hardware compatibility. No VID/PID is invented from a model name.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]


def identity(root):
    """Use one transport's declared identity, preferring USB over general."""
    for transport in ("usb", "general"):
        node = root.find(f"autodetect/{transport}")
        if node is None:
            continue
        raw = (node.findtext("ieee1284") or "").strip()
        if raw:
            return raw
        fields = []
        for tag, key in (("manufacturer", "MFG"), ("model", "MDL"), ("commandset", "CMD")):
            value = (node.findtext(tag) or "").strip()
            if value:
                # XML metadata must not introduce extra IEEE1284 fields.
                if ";" in value or "\x00" in value:
                    raise ValueError(f"invalid {transport}/{tag} field separator")
                fields.append(f"{key}:{value};")
        if fields:
            return "".join(fields)
    return None


def audit(directory, matcher):
    directory, matcher = Path(directory).resolve(), Path(matcher).resolve()
    if os.name == "nt" and not matcher.is_file() and matcher.suffix.lower() != ".exe":
        candidate = matcher.with_suffix(matcher.suffix + ".exe") if matcher.suffix else matcher.with_name(matcher.name + ".exe")
        if candidate.is_file():
            matcher = candidate
    if not directory.is_dir():
        raise ValueError("catalog directory does not exist")
    sources = sorted(directory.rglob("*.xml"))
    if not sources:
        raise ValueError("catalog contains no XML files")
    # Windows does not expose the POSIX execute bit for PE files.  Requiring
    # X_OK there rejects a freshly built bjl_host.exe even though
    # subprocess.CreateProcess can execute it.  Keep the permission check on
    # POSIX, where it catches a non-executable matcher fixture.
    executable = matcher.is_file() and (
        os.name == "nt" or os.access(matcher, os.X_OK)
    )
    if not executable:
        raise ValueError("matcher does not exist or is not executable")
    summary = dict(total=len(sources), matched=0, unmatched=0, missing_identity=0, error=0)
    records = []
    for source in sources:
        record = dict(source=source.relative_to(directory).as_posix(), sha256=None,
                      device_id=None, matched_driver=None, upstream_driver=None)
        try:
            content = source.read_bytes()
            record["sha256"] = hashlib.sha256(content).hexdigest()
            root = ET.fromstring(content)
            if root.tag != "printer":
                raise ValueError("not a Foomatic printer XML root")
            record["upstream_driver"] = (root.findtext("driver") or "").strip() or None
            device_id = record["device_id"] = identity(root)
            if device_id is None:
                summary["missing_identity"] += 1
            else:
                result = subprocess.run([str(matcher), "match", "0", "0", device_id],
                                        capture_output=True, text=True, encoding="utf-8",
                                        timeout=15, check=False)
                if result.returncode:
                    raise ValueError(f"matcher exited {result.returncode}")
                output = result.stdout.strip()
                if not re.fullmatch(r"[a-z0-9]+(?:-[a-z0-9]+)*", output):
                    raise ValueError("invalid matcher output")
                if output == "none":
                    summary["unmatched"] += 1
                else:
                    record["matched_driver"] = output
                    summary["matched"] += 1
        except (OSError, ValueError, LookupError, ET.ParseError, subprocess.TimeoutExpired) as error:
            record["error"] = str(error)
            summary["error"] += 1
        records.append(record)
    return dict(summary=summary, records=records)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="local directory of Foomatic printer XML files")
    parser.add_argument("--matcher", type=Path, default=ROOT / "host/bjl_host")
    args = parser.parse_args()
    try:
        report = audit(args.directory, args.matcher)
    except ValueError as error:
        parser.error(str(error))
    print(json.dumps(report, ensure_ascii=True, indent=2))
    return 1 if report["summary"]["error"] else 0


if __name__ == "__main__":
    sys.exit(main())
