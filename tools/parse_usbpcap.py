#!/usr/bin/env python3
"""Summarise an USBPcap capture (link type 249) for the Brother scanner.

Usage: parse_usbpcap.py CAPTURE [--setup] [--bulk] [--json] [--limit N]
Reads the USBPcap pcap directly; no Wireshark/tshark needed.
"""
import json
import struct
import sys

PCAP_MAGIC = 0xa1b2c3d4
USBPcap_LINKTYPE = 249
TRANSFER = {0: "iso", 1: "interrupt", 2: "control", 3: "bulk"}


def packets(path):
    raw = open(path, "rb").read()
    if len(raw) < 24:
        raise SystemExit("file too small")
    magic_le = struct.unpack_from("<I", raw, 0)[0]
    if magic_le == PCAP_MAGIC:
        endian, link_off = "<", 20
    elif struct.unpack_from(">I", raw, 0)[0] == PCAP_MAGIC:
        endian, link_off = ">", 20
    else:
        raise SystemExit("not a classic pcap file (magic %08x)" % magic_le)
    link = struct.unpack_from(endian + "I", raw, link_off)[0]
    if link != USBPcap_LINKTYPE:
        raise SystemExit("link type %d, expected USBPcap %d" % (link, USBPcap_LINKTYPE))
    off = 24
    while off + 16 <= len(raw):
        _ts, _us, incl, _orig = struct.unpack_from(endian + "IIII", raw, off)
        off += 16
        pkt = raw[off:off + incl]
        off += incl
        if len(pkt) >= 27:
            yield pkt


def usb(pkt):
    hdrlen = struct.unpack_from("<H", pkt, 0)[0]
    irp = struct.unpack_from("<Q", pkt, 2)[0]
    status = struct.unpack_from("<I", pkt, 10)[0]
    function = struct.unpack_from("<H", pkt, 14)[0]
    info = pkt[16]
    bus = struct.unpack_from("<H", pkt, 17)[0]
    device = struct.unpack_from("<H", pkt, 19)[0]
    endpoint = pkt[21]
    transfer = pkt[22]
    length = struct.unpack_from("<I", pkt, 23)[0]
    payload = pkt[hdrlen:hdrlen + length] if length else b""
    return dict(irp=irp, status=status, function=function, info=info, bus=bus,
                device=device, endpoint=endpoint, transfer=transfer,
                length=length, payload=payload)


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    path = sys.argv[1]
    show_setup = "--setup" in sys.argv
    show_bulk = "--bulk" in sys.argv
    as_json = "--json" in sys.argv
    limit = 0
    if "--limit" in sys.argv:
        limit = int(sys.argv[sys.argv.index("--limit") + 1])

    controls = []
    bulk = {}
    transfers = {}
    endpoints = {}
    total_packets = 0
    for pkt in packets(path):
        u = usb(pkt)
        total_packets += 1
        transfers[TRANSFER.get(u["transfer"], str(u["transfer"]))] = \
            transfers.get(TRANSFER.get(u["transfer"], str(u["transfer"])), 0) + 1
        endpoints[u["endpoint"]] = endpoints.get(u["endpoint"], 0) + 1
        if u["transfer"] == 2 and len(u["payload"]) >= 8:
            bm, req, val, idx, wlen = struct.unpack_from("<BBHHH", u["payload"], 0)
            data = u["payload"][8:]
            controls.append(dict(bm=bm, req=req, value=val, index=idx,
                                 wlength=wlen, data=data, status=u["status"],
                                 info=u["info"]))
        elif u["transfer"] == 3:
            key = "0x%02x" % u["endpoint"]
            b = bulk.setdefault(key, dict(packets=0, bytes=0, first=0, last=0,
                                          chunks=[]))
            b["packets"] += 1
            b["bytes"] += len(u["payload"])
            if not b["first"]:
                b["first"] = len(u["payload"])
            b["last"] = len(u["payload"])
            if len(b["chunks"]) < 4000:
                b["chunks"].append(len(u["payload"]))

    summary = dict(packets=total_packets, transfers=transfers,
                   endpoints={"0x%02x" % k: v for k, v in sorted(endpoints.items())},
                   controls=len(controls),
                   control_requests={},
                   bulk={k: dict(packets=v["packets"], bytes=v["bytes"],
                                 first=v["first"], last=v["last"]) for k, v in bulk.items()})
    for c in controls:
        key = "%02x/%02x" % (c["bm"], c["req"])
        e = summary["control_requests"].setdefault(key, dict(count=0, values=[], data=[]))
        e["count"] += 1
        if c["value"] not in e["values"]:
            e["values"].append(c["value"])
        if c["data"] and len(e["data"]) < 4:
            e["data"].append(c["data"][:16].hex(" "))

    if as_json:
        print(json.dumps(summary, indent=2))
        return
    print("packets: %d" % total_packets)
    print("transfers: %s" % transfers)
    print("endpoints: %s" % summary["endpoints"])
    print("controls: %d" % len(controls))
    for k, v in sorted(summary["control_requests"].items()):
        print("  ctl %s count=%d values=%s data=%s" %
              (k, v["count"], [hex(x) for x in v["values"]], v["data"]))
    for k, v in sorted(summary["bulk"].items()):
        print("  bulk %s packets=%d bytes=%d first=%d last=%d" %
              (k, v["packets"], v["bytes"], v["first"], v["last"]))

    if show_setup:
        print("\n-- controls --")
        for i, c in enumerate(controls):
            if limit and i >= limit:
                break
            print("%3d %02x/%02x v=%04x i=%04x len=%d status=%d data=%s" %
                  (i, c["bm"], c["req"], c["value"], c["index"], c["wlength"],
                   c["status"], c["data"][:32].hex(" ")))
    if show_bulk:
        print("\n-- bulk --")
        for k, v in sorted(bulk.items()):
            print("%s packets=%d bytes=%d first=%d last=%d" %
                  (k, v["packets"], v["bytes"], v["first"], v["last"]))
            print("  chunks:", v["chunks"][:40])


if __name__ == "__main__":
    main()
