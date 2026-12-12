#!/usr/bin/env python3
"""Virtual Canon LBP3000 (CAPT) as a USB/IP server.

Same USB/IP transport as usbip_hp1020.py, with the CAPT command/reply state
machine ported from src/qemu_capt_peer.h. Commands are [cmd u16 LE][total u16
LE][payload]; replies are returned in six-byte chunks (as the QEMU peer models).

    python tools/virtual-printer/usbip_lbp3000.py --port 3240 --capture lbp3000.bin

This validates the USB transport + driver command flow and captures raster
blocks; it is not a physical CAPT ASIC or paper acceptance.
"""
from __future__ import annotations

import argparse
import socket
import struct
import sys

WIRE = 0x0111
REQ_DEVLIST, REQ_IMPORT = 0x8005, 0x8003
REP_DEVLIST, REP_IMPORT = 0x0005, 0x0003
URB_SUBMIT, URB_RET = 0x00000001, 0x00000003
DIR_OUT, DIR_IN = 0, 1
VID, PID = 0x04A9, 0x266A
BUSID = "1-1"
PATH = "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-1"

DEVICE = struct.pack("!256s32sIIIHHHBBBBBB", PATH.encode(), BUSID.encode(),
                     1, 1, 2, VID, PID, 0x0100, 0, 0, 0, 1, 1, 1)
DEV_DESC = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0110, 0, 0, 0, 64,
                       VID, PID, 0x0100, 1, 2, 3, 1)
CONFIG = struct.pack(
    "<BBHBBBBB" "BBBBBBBBB" "BBBBBBB" "BBBBBBB",
    9, 2, 32, 1, 1, 0, 0x80, 50,
    9, 4, 0, 0, 2, 0xFF, 0, 0, 0,
    7, 5, 0x01, 2, 64, 0, 0,
    7, 5, 0x82, 2, 64, 0, 0,
)


def utf16_string(text: str) -> bytes:
    raw = text.encode("utf-16-le")
    return struct.pack("<BB", len(raw) + 2, 3) + raw


def put16(buf: bytearray, at: int, value: int) -> None:
    buf[at] = value & 0xFF
    buf[at + 1] = (value >> 8) & 0xFF


class Device:
    """CAPT peer state machine (from src/qemu_capt_peer.h)."""

    def __init__(self, capture: str) -> None:
        self.capture = capture
        self.seen = 0
        self.total = 0
        self.cmd = 0
        self.payload = b""
        self.reply = b""
        self.reply_pos = 0
        self.reply_len = 0
        self.decoded = 7
        self.printed = 7
        self.setups = 0
        self.fired = 0
        self.ended = 0
        self.errors = 0
        self.uninit = True
        self.page_open = False
        self.raster_seen = False
        self.pkt = bytearray()

    def control(self, setup: bytes) -> bytes | None:
        bm, req = setup[0], setup[1]
        value, _index, length = struct.unpack_from("<HHH", setup, 2)
        kind = value >> 8
        if bm == 0x80 and req == 6:
            if kind == 1:
                return DEV_DESC
            if kind == 2:
                return CONFIG
            if kind == 3:
                return utf16_string({0: "", 1: "Canon", 2: "LBP3000",
                                     3: "0000000001"}.get(value & 0xFF, ""))
        if bm in (0x00, 0x02) and req in (9, 1, 3, 11):
            return b""
        if bm == 0xA1 and req == 0:
            raw = b"MFG:Canon;MDL:LBP3000;CMD:CAPT;CLS:PRINTER;"
            return struct.pack("!H", len(raw) + 2) + raw
        return None

    def bulk_out(self, data: bytes) -> int:
        for byte in data:
            self.pkt.append(byte)
            self.seen += 1
            if self.seen == 4:
                self.cmd = self.pkt[0] | (self.pkt[1] << 8)
                self.total = self.pkt[2] | (self.pkt[3] << 8)
                if self.total < 4 or self.total > 16384:
                    self.errors += 1
                    self.seen = self.total = 0
                    self.pkt.clear()
            if self.total and self.seen == self.total:
                self.payload = bytes(self.pkt[:self.total])
                if self.packet() < 0:
                    self.errors += 1
                if self.cmd == 0xC0A0 and self.total > 4:
                    with open(self.capture, "ab") as f:
                        f.write(self.payload[4:])
                self.seen = self.total = 0
                self.pkt.clear()
        return 0

    def packet(self) -> int:
        n = 6
        if self.reply_pos != self.reply_len or self.ended:
            return -1
        cmd = self.cmd
        if cmd == 0xA1A1:
            n = 14
        elif cmd == 0xA2A0:
            n = 8
        elif cmd == 0xE0A0:
            pass
        elif cmd == 0xA0A8:
            n = 42
        elif cmd in (0xA3A2, 0xE0A3, 0xE0A2, 0xE0A4, 0xE1A1):
            pass
        elif cmd == 0xE0A5:
            self.uninit = False
        elif cmd == 0xE0A6:
            if self.total != 6 or self.setups:
                return -1
            self.setups += 1
        elif cmd == 0xD0A9:
            if self.setups != 1 or self.uninit or self.page_open or self.decoded != self.printed:
                return -1
            self.page_open = True
            self.raster_seen = False
            return 0
        elif cmd == 0xC0A0:
            if not self.page_open or self.total <= 4:
                return -1
            self.raster_seen = True
            return 0
        elif cmd == 0xC0A4:
            if not self.page_open or not self.raster_seen or self.total != 4:
                return -1
            self.page_open = False
            self.decoded += 1
            return 0
        elif cmd == 0xE0A7:
            if self.total != 6 or self.decoded == self.printed or \
                    (self.payload[4] | (self.payload[5] << 8)) != self.decoded:
                return -1
            self.printed = self.decoded
            self.fired += 1
        elif cmd == 0xE0A9:
            if not self.fired or self.printed != self.decoded or self.total != 6 or \
                    self.payload[4] != 0x34 or self.payload[5] != 0x12:
                return -1
            self.ended += 1
        else:
            return -1
        reply = bytearray(42)
        put16(reply, 0, cmd)
        put16(reply, 2, n)
        if cmd == 0xA2A0 and n >= 8:
            put16(reply, 6, 0x1234)
        if cmd in (0xE0A0, 0xA0A8):
            put16(reply, 4, 0x30 if self.uninit else 0)
        if cmd == 0xA0A8 and n == 42:
            put16(reply, 18, self.decoded)
            put16(reply, 22, self.printed)
            put16(reply, 24, self.printed)
            put16(reply, 38, self.decoded)
        self.reply = bytes(reply[:n])
        self.reply_pos = 0
        self.reply_len = n
        return n

    def bulk_in(self, length: int) -> bytes:
        n = self.reply_len - self.reply_pos
        if self.reply_pos < 6 and n > 6 - self.reply_pos:
            n = 6 - self.reply_pos
        n = min(n, length)
        if n <= 0:
            return b""
        data = self.reply[self.reply_pos:self.reply_pos + n]
        self.reply_pos += n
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
    parser.add_argument("--capture", default="/tmp/lbp3000-raster.bin")
    args = parser.parse_args()
    device = Device(args.capture)
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", args.port))
    srv.listen(4)
    print(f"usbip LBP3000 (CAPT) server on :{args.port} (busid {BUSID})", flush=True)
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
                        recvn(conn, 32)
                        conn.sendall(struct.pack("!HHI", WIRE, REP_IMPORT, 0) + DEVICE)
                    else:
                        break
                    continue
                urb_cmd, seq = struct.unpack("!II", head)
                devid, direction, ep = struct.unpack("!III", recvn(conn, 12))
                flags, length, start, packets, interval = struct.unpack("!IIIII", recvn(conn, 20))
                setup = recvn(conn, 8)
                print(f"URB seq={seq} dir={direction} ep={ep:#04x} len={length}", flush=True)
                if direction == DIR_OUT:
                    data = recvn(conn, length) if length else b""
                    rc = device.bulk_out(data) if ep & 0x0F else 0
                    reply_data = b""
                else:
                    rc = 0
                    if ep & 0x0F == 0:
                        reply = device.control(bytearray(setup))
                        reply_data = b"" if reply is None else reply[:length]
                        if reply is None:
                            rc = -32
                    else:
                        reply_data = device.bulk_in(length) if length else b""
                out = struct.pack("!IIIII", URB_RET, seq, devid, direction, ep)
                out += struct.pack("!iiiii", rc, len(reply_data), 0, 0, 0) + reply_data
                conn.sendall(out)
        except Exception as exc:  # keep serving after a bad URB
            print(f"connection error: {exc!r}", flush=True)
        finally:
            conn.close()
            print(f"client gone; decoded={device.decoded} printed={device.printed} "
                  f"fired={device.fired} ended={device.ended} errors={device.errors}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
