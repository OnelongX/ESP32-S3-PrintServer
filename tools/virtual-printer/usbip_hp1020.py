#!/usr/bin/env python3
"""Virtual HP LaserJet 1020 as a USB/IP server (the PC side of the import plan).

The ESP32 will eventually act as a USB/IP *client* (import). This server lets us
build and test the virtual device today with the Windows usbip client:

    python tools/virtual-printer/usbip_hp1020.py            # listens on 3240
    usbip.exe attach -r 127.0.0.1 -b 1-1                    # Windows side

Protocol: USB/IP 1.1.1 (version 0x0111), network byte order for the USB/IP
headers; USB setup packets stay little-endian. The device is a printer-class
03f0:2b17 with a cold-boot 1284 id (no FWVER:); after a 126151-byte sihp
payload arrives the id gains FWVER: and the connection is dropped (the client
detaches; re-attach = the "re-enumeration").
"""
from __future__ import annotations

import argparse
import hashlib
import socket
import struct
import sys

WIRE = 0x0111
REQ_DEVLIST, REQ_IMPORT = 0x8005, 0x8003
REP_DEVLIST, REP_IMPORT = 0x0005, 0x0003
URB_SUBMIT, URB_RET = 0x00000001, 0x00000003
DIR_OUT, DIR_IN = 0, 1
VID, PID = 0x03F0, 0x2B17
BUSID = "1-1"
PATH = "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-1"
SIHP_LEN = 126151
SIHP_SHA = "c14fdf0af84d1df40545eef7c7d4e2e07dd58fe933e14cc7c29697209e87cd01"
COLD_ID = ("MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ZJS,ACL;"
           "DES:HP LaserJet 1020;CLS:PRINTER;")
LOADED_ID = COLD_ID + "FWVER:20051014;"

DEVICE = struct.pack("!256s32sIIIHHHBBBBBB", PATH.encode(), BUSID.encode(),
                     1, 1, 2, VID, PID, 0x0100, 0, 0, 0, 1, 1, 1)
DEV_DESC = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0110, 0, 0, 0, 64,
                       VID, PID, 0x0100, 1, 2, 3, 1)
CONFIG = struct.pack(
    "<BBHBBBBB" "BBBBBBBBB" "BBBBBBB" "BBBBBBB",
    9, 2, 32, 1, 1, 0, 0x80, 50,
    9, 4, 0, 0, 2, 7, 1, 2, 0,
    7, 5, 0x01, 2, 64, 0, 0,
    7, 5, 0x82, 2, 64, 0, 0,
)


def utf16_string(text: str) -> bytes:
    raw = text.encode("utf-16-le")
    return struct.pack("<BB", len(raw) + 2, 3) + raw


class Device:
    def __init__(self, capture: str) -> None:
        self.capture = capture
        self.out = bytearray()
        self.pending_in = b""
        self.loaded = False

    def control(self, setup: bytes) -> bytes | None:
        bm, req = setup[0], setup[1]
        value, _index, length = struct.unpack_from("<HHH", setup, 2)
        kind = value >> 8
        if bm == 0x80 and req == 6:  # GET_DESCRIPTOR
            if kind == 1:
                return DEV_DESC
            if kind == 2:
                return CONFIG
            if kind == 3:
                idx = value & 0xFF
                return utf16_string({0: "", 1: "HP", 2: "HP LaserJet 1020",
                                     3: "0000000001"}.get(idx, ""))
        if bm in (0x00, 0x02) and req in (9, 1, 3, 11):
            return b""
        if bm == 0xA1 and req == 0:  # printer GET_DEVICE_ID
            raw = (LOADED_ID if self.loaded else COLD_ID).encode()[: max(0, length - 2)]
            return struct.pack("!H", len(raw) + 2) + raw
        return None

    def bulk_out(self, data: bytes) -> int:
        self.out += data
        with open(self.capture, "ab") as f:
            f.write(data)
        # HP GDI job handshake: the driver waits for a 1284.4 reply containing
        # the start/end job keyword. Queue it for the next bulk IN read.
        if b"@PJL JOB" in data:
            self.pending_in += b"\x00\x00\x00\x1b\x01@EJL 1284.4\nStartJob\n"
        if b"@PJL EOJ" in data:
            self.pending_in += b"\x00\x00\x00\x1b\x01@EJL 1284.4\nEndJob\n"
        if not self.loaded and len(self.out) >= SIHP_LEN:
            payload = bytes(self.out[:SIHP_LEN])
            if hashlib.sha256(payload).hexdigest() == SIHP_SHA:
                self.loaded = True
                print("sihp payload verified; re-enumerate (disconnect)", flush=True)
                return -1
        return 0

    def bulk_in(self, length: int) -> bytes:
        if not self.pending_in:
            return b""  # zero-length packet: the driver's wait loop just retries
        data = self.pending_in[:length]
        self.pending_in = self.pending_in[length:]
        return data


def recvn(sock: socket.socket, n: int) -> bytes:
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("closed")
        buf += chunk
    return buf


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=3240)
    parser.add_argument("--capture", default="/tmp/hp1020-capture.bin")
    args = parser.parse_args()
    device = Device(args.capture)
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", args.port))
    srv.listen(4)
    print(f"usbip HP 1020 server on :{args.port} (busid {BUSID}, cold)", flush=True)
    while True:
        conn, peer = srv.accept()
        conn.settimeout(30)
        print(f"client {peer}", flush=True)
        try:
            while True:
                head = recvn(conn, 8)
                version, command = struct.unpack("!HH", head[:4])
                if version == WIRE:
                    if command == REQ_DEVLIST:
                        conn.sendall(struct.pack("!HHI", WIRE, REP_DEVLIST, 0) +
                                     struct.pack("!I", 1) + DEVICE)
                    elif command == REQ_IMPORT:
                        busid = recvn(conn, 32)
                        conn.sendall(struct.pack("!HHI", WIRE, REP_IMPORT, 0) + DEVICE)
                    else:
                        break
                    continue
                urb_cmd, seq = struct.unpack("!II", head)
                devid, direction, ep = struct.unpack("!III", recvn(conn, 12))
                flags, length, start, packets, interval = struct.unpack("!IIIII", recvn(conn, 20))
                setup = recvn(conn, 8)
                print(f"URB cmd={urb_cmd} seq={seq} dir={direction} ep={ep:#04x} len={length}",
                      flush=True)
                if direction == DIR_OUT:
                    data = recvn(conn, length) if length else b""
                    rc = device.bulk_out(data) if ep & 0x0F else 0
                    reply_data = b""  # never echo the OUT payload: the host does
                else:                 # not consume it and the next reply desyncs
                    data, rc = b"", 0
                    if ep & 0x0F == 0:
                        reply = device.control(bytearray(setup))
                        if reply is None:
                            rc = -32
                        else:
                            data = reply[:length] if length else reply
                    else:
                        data = device.bulk_in(length) if length else b""
                    reply_data = data
                if rc == -1:
                    break
                out = struct.pack("!IIIII", URB_RET, seq, devid, direction, ep)
                out += struct.pack("!iiiii", rc, len(reply_data), 0, 0, 0) + reply_data
                conn.sendall(out)
        except (ConnectionError, struct.error, socket.timeout):
            pass
        finally:
            conn.close()
            print("client gone; loaded" if device.loaded else "client gone; cold", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
