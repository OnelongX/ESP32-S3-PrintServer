#!/usr/bin/env python3
"""Minimal USB/IP client to exercise the virtual HP 1020 server (no Windows)."""
import socket
import struct
import sys

WIRE = 0x0111
REQ_DEVLIST, REQ_IMPORT = 0x8005, 0x8003
URB_SUBMIT, URB_RET = 1, 3


def recvn(s, n):
    b = b""
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c:
            raise ConnectionError("closed")
        b += c
    return b


def main(host, port):
    s = socket.create_connection((host, port), timeout=5)
    s.sendall(struct.pack("!HHI", WIRE, REQ_DEVLIST, 0))
    h = recvn(s, 8)
    ver, cmd, st = struct.unpack("!HHI", h)
    assert ver == WIRE and cmd == 0x0005 and st == 0, (ver, cmd, st)
    n = struct.unpack("!I", recvn(s, 4))[0]
    assert n == 1, n
    dev = recvn(s, 312)
    print("DEVLIST ok, device entry", len(dev), "bytes")

    s.sendall(struct.pack("!HHI", WIRE, REQ_IMPORT, 0) + b"1-1".ljust(32, b"\0"))
    h = recvn(s, 8)
    ver, cmd, st = struct.unpack("!HHI", h)
    assert ver == WIRE and cmd == 0x0003 and st == 0, (ver, cmd, st)
    dev = recvn(s, 312)
    print("IMPORT ok")

    seq = 1

    def control(bm, req, value, index, length, out=b""):
        nonlocal seq
        setup = struct.pack("<BBHHH", bm, req, value, index, length)
        pkt = struct.pack("!IIIII", URB_SUBMIT, seq, 1, 1 if bm & 0x80 else 0, 0)
        pkt += struct.pack("!IIIII", 0, length, 0, 0, 0) + setup + out
        s.sendall(pkt)
        h = recvn(s, 40)
        c, sq, d, dr, ep = struct.unpack("!IIIII", h[:20])
        rc, actual, _, _, _ = struct.unpack("!iiiii", h[20:40])
        data = recvn(s, actual) if actual else b""
        seq += 1
        return rc, actual, data

    rc, actual, data = control(0x80, 6, 0x0100, 0, 18)
    print("device descriptor:", rc, actual, data[:4].hex())
    assert rc == 0 and actual == 18 and data[8:12] == b"\xf0\x03\x17\x2b"
    rc, actual, data = control(0x80, 6, 0x0200, 0, 32)
    print("config descriptor:", rc, actual)
    assert rc == 0 and actual == 32
    rc, actual, data = control(0xA1, 0, 0, 0, 256)
    print("1284 id:", rc, data)
    assert rc == 0 and data.startswith(b"MFG:Hewlett-Packard")
    rc, actual, data = control(0x00, 9, 1, 0, 0)
    print("SET_CONFIGURATION:", rc)
    assert rc == 0
    s.close()
    print("PASS usbip virtual HP 1020: DEVLIST, IMPORT, descriptors, 1284 id")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1",
         int(sys.argv[2]) if len(sys.argv) > 2 else 3240)
