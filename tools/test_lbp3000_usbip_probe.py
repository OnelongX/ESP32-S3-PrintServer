#!/usr/bin/env python3
"""Synthetic TCP client; no Windows USB/IP driver, firmware, or hardware needed."""
import concurrent.futures
import socket
import struct
import unittest

from lbp3000_usbip_probe import serve


def recv(sock, n):
    data = bytearray()
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        if not chunk:
            raise EOFError("short probe response")
        data += chunk
    return bytes(data)


class TcpProbeTest(unittest.TestCase):
    def setUp(self):
        listener = socket.socket()
        self.addCleanup(listener.close)
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        self.address = listener.getsockname()
        self.worker = concurrent.futures.ThreadPoolExecutor(1)
        self.addCleanup(self.worker.shutdown)
        self.task = self.worker.submit(serve, listener, 2)
        self.addCleanup(self.task.result, 3)
        self.seq = 0

    def connect(self):
        sock = socket.create_connection(self.address, timeout=1)
        self.addCleanup(sock.close)
        return sock

    def attach(self, busid=b"1-1"):
        self.sock = self.connect()
        self.sock.sendall(bytes.fromhex("0111800300000000") + busid.ljust(32, b"\0"))
        header = recv(self.sock, 8)
        if busid != b"1-1":
            self.assertEqual(header, bytes.fromhex("0111000300000001"))
            return
        self.assertEqual(header, bytes.fromhex("0111000300000000"))
        device = recv(self.sock, 312)
        self.assertEqual(device[300:304], bytes.fromhex("04a9266a"))
        self.dev = (int.from_bytes(device[288:292], "big") << 16) | int.from_bytes(device[292:296], "big")

    def submit(self, ep=0, direction=0, size=0, flags=0, setup=bytes(8), data=b""):
        self.seq += 1
        frame = struct.pack(">10I8s", 1, self.seq, self.dev, direction, ep, flags, size,
                            0, 0xffffffff, 0, setup) + data
        # Deliberately split the wire frame inside multiple header fields.
        self.sock.sendall(frame[:3])
        self.sock.sendall(frame[3:31])
        self.sock.sendall(frame[31:])
        return self.seq

    def result(self, seq, status=0, actual=0, payload=b"", command=3):
        header = struct.unpack(">5Ii4I8s", recv(self.sock, 48))
        self.assertEqual(header, (command, seq, 0, 0, 0, status, actual, 0,
                                  0xffffffff if command == 3 else 0, 0, bytes(8)))
        if payload:
            self.assertEqual(actual, len(payload))
            self.assertEqual(recv(self.sock, actual), payload)

    def ctl(self, kind, request, value, size, *, index=0, reply=b"", status=0, flags=0):
        setup = struct.pack("<BBHHH", kind, request, value, index, size)
        seq = self.submit(direction=kind >> 7, size=size, setup=setup, flags=flags)
        self.result(seq, status, len(reply), reply)

    def set_config(self):
        self.ctl(0, 9, 1, 0)

    def test_list_and_unknown_busid(self):
        s = self.connect()
        s.sendall(bytes.fromhex("0111800500000000"))
        self.assertEqual(recv(s, 12), bytes.fromhex("011100050000000000000001"))
        device = recv(s, 312)
        self.assertEqual(device[256:288], b"1-1".ljust(32, b"\0"))
        self.assertEqual(device[298:], bytes.fromhex("000204a9266a0100000000010101"))
        self.assertEqual(recv(s, 4), bytes((7, 1, 2, 0)))
        self.assertEqual(s.recv(1), b"")
        self.attach(b"1-9")

    def test_enumeration_and_probe(self):
        self.attach()
        self.ctl(0x80, 6, 0x100, 18, reply=bytes.fromhex("1201100100000040a9046a26000101020001"))
        self.ctl(0x80, 6, 0x200, 9, reply=bytes.fromhex("09022000010100c000"))
        self.ctl(0x80, 6, 0x200, 32, reply=bytes.fromhex(
            "09022000010100c0000904000002070102000705010240000007058102400000"))
        self.ctl(0x80, 6, 0x302, 255, index=0x409, reply=b"\x10\x03" + "LBP3000".encode("utf-16-le"))
        self.ctl(0x80, 8, 0, 1, reply=b"\0")
        self.set_config()
        self.ctl(0x80, 8, 0, 1, reply=b"\1")
        self.ctl(0x81, 10, 0, 1, reply=b"\0")
        body = b"MFG:Canon;MDL:LBP3000;CMD:CAPT;CLS:PRINTER;"
        ieee = struct.pack(">H", len(body) + 2) + body
        self.ctl(0xA1, 0, 0, 1024, reply=ieee)
        self.ctl(0xA1, 0, 0, 2, reply=ieee[:2])
        self.ctl(0xA1, 1, 0, 1, reply=b"\x18")
        self.ctl(0x80, 6, 0x3EE, 255, status=-32)
        self.ctl(0x80, 6, 0x100, 64, reply=bytes.fromhex("1201100100000040a9046a26000101020001"),
                 status=-121, flags=1)
        first = self.submit(1, 1, 64)
        self.result(self.submit(1, 0, 1, data=b"\xa1"), actual=1)
        self.result(self.submit(1, 0, 3, data=b"\xa1\x04\x00"), actual=3)
        self.result(first, actual=6, payload=bytes.fromhex("a1a13800000b"))
        self.result(self.submit(1, 1, 64), actual=50, payload=bytes.fromhex(
            "302a 0101 f0ff 4000 0400 4000 0100 4803 0000 6f08 0000 e40d 0000 0000 0000"
            " fa02 0000 f604 0000 283c 3232 5802 5802 1503 0200"))
        self.result(self.submit(1, 0, 4, data=b"\xa0\xa1\x04\x00"), actual=4)
        self.result(self.submit(1, 1, 64), actual=len(ieee), payload=ieee)
        self.result(self.submit(1, 0, 4, data=b"\xa7\xa2\x04\x00"), status=-32)
        self.assertEqual(self.sock.recv(1), b"")

    def test_idle_status_then_stops_before_job_reservation(self):
        self.attach()
        self.set_config()
        for packet, after_six in (
                ("a0e0 0c00 0100", bytes.fromhex("0000 0f00 0000")),
                ("a8a0 3800 0100", bytes.fromhex("0000 0f00 0000 0000 8000") + bytes(40)),
                ("a1a0 1600 0010", bytes.fromhex("d000 0002 b009 b30d 9600 fd01 0000 0000")),
                ("a8a0 3800 0100", bytes.fromhex("0000 0f00 0000 0000 8000") + bytes(40))):
            header = bytes.fromhex(packet)
            self.result(self.submit(1, 0, 4, data=header[:2] + b"\x04\x00"), actual=4)
            self.result(self.submit(1, 1, 64), actual=6, payload=header)
            self.result(self.submit(1, 1, 64), actual=len(after_six), payload=after_six)
        pending = self.submit(1, 1, 64)
        with self.assertLogs("lbp3000-probe", "INFO") as logs:
            reservation = bytes.fromhex("a0a2 0c00") + bytes(8)
            self.result(self.submit(1, 0, len(reservation), data=reservation), status=-32)
            self.result(pending, status=-32)
            self.assertEqual(self.sock.recv(1), b"")
        self.assertTrue(any("cmd=a2a0" in line and "reason=reserve-unit" in line for line in logs.output))

    def test_unlink_pending_read_and_reset(self):
        self.attach()
        self.result(self.submit(1, 1, 64), status=-19)
        self.set_config()
        pending = self.submit(1, 1, 64)
        self.seq += 1
        self.sock.sendall(struct.pack(">6I24x", 2, self.seq, self.dev, 0, 0, pending))
        self.result(self.seq, status=-104, command=4)
        self.result(self.submit(1, 0, 4, data=b"\xa1\xa1\x04\x00"), actual=4)
        self.ctl(0x21, 2, 0, 0)
        pending = self.submit(1, 1, 64)
        seq = self.submit(setup=bytes.fromhex("2102000000000000"))
        self.result(pending, status=-32)
        self.result(seq)

    def test_usbip_win2_port_reset_preserves_configuration(self):
        self.attach()
        self.set_config()
        # usbip-win2 forwards a hub-class PORT_RESET to endpoint zero. It
        # is distinct from Printer Class SOFT_RESET (bRequest = 2).
        pending = self.submit(1, 1, 64)
        self.result(self.submit(1, 0, 2, data=b"\xa1\xa1"), actual=2)
        reset = self.submit(setup=bytes.fromhex("2303040003000000"))
        self.result(pending, status=-104)
        self.result(reset)
        self.ctl(0x80, 8, 0, 1, reply=b"\1")
        self.result(self.submit(1, 0, 4, data=b"\xa1\xa1\x04\x00"), actual=4)
        self.result(self.submit(1, 1, 64), actual=6, payload=bytes.fromhex("a1a13800000b"))
        # Also discard a queued response after only its first part was read.
        self.ctl(0x23, 3, 4, 0, index=1)
        self.ctl(0x23, 3, 5, 0, index=1, status=-32)
        self.result(self.submit(1, 0, 4, data=b"\xa0\xe0\x04\x00"), actual=4)
        self.result(self.submit(1, 1, 64), actual=6, payload=bytes.fromhex("a0e00c000100"))

    def test_bad_length_closes_session_and_allows_reattach(self):
        self.attach()
        self.submit(1, 1, 65537)
        self.assertEqual(self.sock.recv(1), b"")
        self.attach()
        self.result(self.submit(direction=1, size=8, setup=bytes.fromhex("8006000100001200")), status=-22)
        self.set_config()
        self.result(self.submit(1, 0, 4, data=b"\xa1\xa1\x03\x00"), status=-32)
        self.assertEqual(self.sock.recv(1), b"")


if __name__ == "__main__":
    unittest.main()
