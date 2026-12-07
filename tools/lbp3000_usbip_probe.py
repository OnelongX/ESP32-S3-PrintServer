#!/usr/bin/env python3
"""Loopback-only USB/IP enumeration and startup probe for Canon LBP3000.

Synthetic descriptors/replies, not a faithful printer. No real USB access, job
storage, or printing. Stop at the first unsupported CAPT command and log it.
"""
import argparse
import logging
import socket
import struct
import time

HOST, PORT = "127.0.0.1", 3240
VERSION, LIST, IMPORT = 0x0111, 0x8005, 0x8003
SUBMIT, UNLINK, RET_SUBMIT, RET_UNLINK = 1, 2, 3, 4
ENODEV, EINVAL, EPIPE, EREMOTEIO, ECONNRESET = -19, -22, -32, -121, -104
MAX_URB, MAX_CAPT, MAX_PENDING = 65536, 16384, 8
BUSID, DEVID = b"1-1".ljust(32, b"\0"), 0x10006
VID, PID, DEVICE_RELEASE = 0x04A9, 0x266A, 0x0100
PRINTER_INTERFACE = bytes((7, 1, 2, 0))
DEVICE = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0110, 0, 0, 0, 64,
                     VID, PID, DEVICE_RELEASE, 1, 2, 0, 1)
CONFIG = bytes((9, 2, 32, 0, 1, 1, 0, 0xC0, 0, 9, 4, 0, 0, 2, 7, 1, 2, 0,
                7, 5, 1, 2, 64, 0, 0, 7, 5, 0x81, 2, 64, 0, 0))
# Candidate string based on the INF model, not an observed device ID. Do not
# assume it hashes to the INF hardware ID until Windows actually enumerates it.
IEEE_TEXT = b"MFG:Canon;MDL:LBP3000;CMD:CAPT;CLS:PRINTER;"
IEEE_ID = struct.pack(">H", len(IEEE_TEXT) + 2) + IEEE_TEXT
# LBP3000 (b) A1A1 response, contributed by ValdikSS. CC0 database:
# mounaiban/studycapt@422fa8423c3595e5f67f600387eece03497a0494 docs/a1a1.py.
IDENT_REPLY = bytes.fromhex(
    "a1a1 3800 000b 302a 0101 f0ff 4000 0400 4000 0100 4803 0000 6f08 0000"
    " e40d 0000 0000 0000 fa02 0000 f604 0000 283c 3232 5802 5802 1503 0200"
)
# Status shapes based on ValdikSS's primary CAPT notes, but the contents model
# a synthetic idle printer (zero counters, no job reserved, A4). The probe is
# deliberately read-only at the CAPT layer; there is no print state machine.
BASIC = bytes.fromhex("01 00 00 00 0f 00 00 00")
XSTATUS = BASIC + bytes.fromhex("00 00 80 00") + bytes(40)
INPUT_STATUS = bytes.fromhex("00 10 d0 00 00 02 b0 09 b3 0d 96 00 fd 01 00 00 00 00")
STARTUP_PAYLOADS = {0xE0A0: BASIC, 0xA0A8: XSTATUS, 0xA0A1: INPUT_STATUS}
STOP_COMMANDS = {0xA2A0: "reserve-unit", 0xA3A2: "start-0", 0xE1A1: "set-job-info",
                 0xD0A9: "page-parameters", 0xC0A0: "raster"}
DEVICE_INFO = struct.pack(">256s32sIIIHHH6B", b"/sys/devices/platform/lbp3000-probe/usb1/1-1",
                          BUSID, 1, 6, 2, VID, PID, DEVICE_RELEASE, 0, 0, 0, 1, 1, 1)
OP = struct.Struct(">HHI")
URB = struct.Struct(">6I4i8s")
RET = struct.Struct(">5IiIiiI8x")
LOG = logging.getLogger("lbp3000-probe")


def usb_string(text):
    value = text.encode("utf-16-le")
    return bytes((len(value) + 2, 3)) + value


def recv_exact(sock, size, deadline):
    buf = bytearray()
    while len(buf) < size:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("frame/connection deadline")
        sock.settimeout(min(remaining, 30))
        chunk = sock.recv(size - len(buf))
        if not chunk:
            if not buf:
                raise EOFError
            raise ValueError("truncated USB/IP frame")
        buf.extend(chunk)
    return bytes(buf)


class Probe:
    def __init__(self, sock, deadline):
        self.sock, self.deadline = sock, deadline
        self.configuration = 0
        self.capt = bytearray()
        self.response = b""
        self.first_part = 0
        self.pending = {}

    def recv(self, size):
        return recv_exact(self.sock, size, self.deadline)

    def send(self, data):
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("connection deadline")
        self.sock.settimeout(min(remaining, 3))
        self.sock.sendall(data)

    def reply(self, seq, status=0, data=b"", actual=None, *, unlink=False):
        if actual is None:
            actual = len(data)
        LOG.debug("ret seq=%d status=%d actual=%d%s", seq, status, actual,
                  " unlink" if unlink else "")
        self.send(RET.pack(RET_UNLINK if unlink else RET_SUBMIT, seq, 0, 0, 0,
                           status, actual, 0, 0 if unlink else -1, 0) + data)

    def control(self, setup):
        kind, request, value, index, count = struct.unpack("<BBHHH", setup)
        LOG.info("control bm=%02x req=%02x value=%04x index=%04x len=%d",
                 kind, request, value, index, count)
        desc = {0x100: DEVICE, 0x200: CONFIG, 0x300: b"\x04\x03\x09\x04",
                0x301: usb_string("Canon"), 0x302: usb_string("LBP3000")}
        if kind == 0x80 and request == 6 and value in desc:
            response = desc[value]
        elif (kind, request, value, index) == (0x80, 8, 0, 0):
            response = bytes((self.configuration,))
        elif kind == 0 and request == 9 and value in (0, 1) and not (index or count):
            self.configuration = value
            self.reset_capt()
            return 0, b""
        elif (kind, request, value, index) == (0x81, 10, 0, 0) and self.configuration:
            response = b"\0"
        elif (kind, request, value, index, count) == (1, 11, 0, 0, 0) and self.configuration:
            return 0, b""
        elif request == 0 and value == 0 and (kind, index) in (
                (0x80, 0), (0x81, 0), (0x82, 0), (0x82, 1), (0x82, 0x81)):
            response = b"\x01\0" if kind == 0x80 else b"\0\0"
        elif kind == 2 and request == 1 and not (value or count) and index in (1, 0x81):
            return 0, b""
        elif (kind, request, value, index) == (0xA1, 0, 0, 0):  # GET_DEVICE_ID
            response = IEEE_ID
        elif (kind, request, value, index) == (0xA1, 1, 0, 0):  # GET_PORT_STATUS
            response = b"\x18"  # selected / no error / paper present (synthetic)
        elif (kind, request, value, count) == (0x23, 3, 4, 0) and index:
            # usbip-win2 forwards hub SET_FEATURE(PORT_RESET) on EP0, as
            # accepted by Linux usbip stub_rx. The guest port number is not
            # our bus ID. Clear only this virtual device's in-flight traffic.
            LOG.info("virtual USB/IP port reset (guest port %d)", index)
            self.reset_capt(ECONNRESET)
            return 0, b""
        elif kind in (0x21, 0x23) and (request, value, index, count) == (2, 0, 0, 0):  # SOFT_RESET
            self.reset_capt()
            return 0, b""
        else:
            LOG.info("unsupported control: STALL")
            return EPIPE, b""
        return 0, response[:count]

    def reset_capt(self, pending_status=EPIPE):
        self.capt.clear()
        self.response = b""
        self.first_part = 0
        for seq in self.pending:
            self.reply(seq, pending_status)
        self.pending.clear()

    def feed_capt(self, data):
        """Recognize just the initial probes, including split OUT headers."""
        if len(self.capt) + len(data) > MAX_CAPT:
            LOG.warning("CAPT input limit reached; stopping exchange")
            return EPIPE
        self.capt.extend(data)
        if len(self.capt) < 4:
            return 0
        cmd, size = struct.unpack_from("<HH", self.capt)
        if size < 4 or size > MAX_CAPT:
            LOG.warning("invalid CAPT header: cmd=%04x declared=%d", cmd, size)
            return EPIPE
        if (size != 4 or len(self.capt) != 4 or self.response or
                (cmd not in (0xA1A0, 0xA1A1) and cmd not in STARTUP_PAYLOADS)):
            LOG.info("CAPT stop cmd=%04x declared=%d received=%d reason=%s", cmd, size, len(self.capt),
                     STOP_COMMANDS.get(cmd, "unsupported-or-out-of-order"))
            return EPIPE
        self.capt.clear()
        if cmd == 0xA1A0:
            self.response = IEEE_ID
        elif cmd == 0xA1A1:
            self.response = IDENT_REPLY
        else:
            payload = STARTUP_PAYLOADS[cmd]
            self.response = struct.pack("<HH", cmd, 4 + len(payload)) + payload
        self.first_part = 0 if cmd == 0xA1A0 else 6
        LOG.info("CAPT cmd=%04x: queued %d %s reply bytes", cmd, len(self.response),
                 "reference" if cmd == 0xA1A1 else "synthetic")
        return 0

    def progress_in(self):
        while self.response and self.pending:
            seq = next(iter(self.pending))
            flags, size = self.pending.pop(seq)
            # One short USB transfer for each part of a framed reply.
            part = self.first_part or len(self.response)
            n = min(part, size)
            status = EREMOTEIO if flags & 1 and n < size else 0
            data, self.response = self.response[:n], self.response[n:]
            self.first_part = max(0, self.first_part - n)
            self.reply(seq, status, data)

    def exchange(self):
        version, op, status = OP.unpack(self.recv(OP.size))
        if version != VERSION or status or op not in (LIST, IMPORT):
            raise ValueError("unsupported USB/IP operation")
        if op == LIST:
            self.send(OP.pack(VERSION, op & 0x7fff, 0) + struct.pack(">I", 1)
                      + DEVICE_INFO + PRINTER_INTERFACE)
            return
        if self.recv(32) != BUSID:
            self.send(OP.pack(VERSION, op & 0x7fff, 1))
            return
        self.send(OP.pack(VERSION, op & 0x7fff, 0) + DEVICE_INFO)
        LOG.info("imported synthetic 04a9:266a")
        while True:
            cmd, seq, dev, direction, ep, flags, size, _, packets, _, setup = URB.unpack(self.recv(URB.size))
            if dev != DEVID or direction not in (0, 1) or ep > 15 or seq in self.pending:
                raise ValueError("invalid USB/IP URB address or sequence")
            if cmd == UNLINK and direction == 0 and ep == 0:
                self.reply(seq, ECONNRESET if self.pending.pop(flags, None) is not None else 0, unlink=True)
                continue
            if cmd != SUBMIT or not 0 <= size <= MAX_URB or packets not in (-1, 0):
                raise ValueError("unsupported or oversized USB/IP URB")
            data = b"" if direction else self.recv(size)
            if ep == 0:
                if size != int.from_bytes(setup[6:8], "little") or (size and direction != setup[0] >> 7):
                    self.reply(seq, EINVAL)
                    continue
                result, response = self.control(setup)
                if direction and flags & 1 and not result and len(response) < size:
                    result = EREMOTEIO
                self.reply(seq, result, response)
            elif not self.configuration:
                self.reply(seq, ENODEV)
            elif ep != 1:
                self.reply(seq, EPIPE)
            elif not direction:
                LOG.info("bulk OUT seq=%d len=%d", seq, size)
                result = self.feed_capt(data) if size else 0
                self.reply(seq, result, actual=0 if result else size)
                if result:
                    self.reset_capt()
                    return  # Do not acknowledge a job that was not processed.
            elif size and len(self.pending) < MAX_PENDING:
                LOG.info("bulk IN seq=%d len=%d", seq, size)
                self.pending[seq] = (flags, size)
            else:
                self.reply(seq, EPIPE if size else 0)
            self.progress_in()


def serve(listener, seconds):
    deadline = time.monotonic() + seconds
    while (remaining := deadline - time.monotonic()) > 0:
        listener.settimeout(remaining)
        try:
            client, _ = listener.accept()
        except TimeoutError:
            return
        with client:
            try:
                Probe(client, deadline).exchange()
            except EOFError:
                LOG.info("client disconnected")
            except (OSError, ValueError) as exc:
                LOG.warning("connection ended: %s", exc)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=int, default=180, choices=range(1, 1801), metavar="1..1800")
    parser.add_argument("--verbose", action="store_true", help="log USB/IP response metadata")
    args = parser.parse_args()
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(message)s")
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        else:
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind((HOST, PORT))
        listener.listen(1)
        LOG.info("synthetic LBP3000 USB/IP probe at %s:%d for %ds (no printing)", HOST, PORT, args.seconds)
        try:
            serve(listener, args.seconds)
        except KeyboardInterrupt:
            return


if __name__ == "__main__":
    main()
