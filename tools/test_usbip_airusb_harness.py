"""Offline regression tests for the USB/IP attach harness.

The fake server implements only the subset the harness uses: DEVLIST, IMPORT,
and control-IN URBs. It never touches a real USB device or a printer.
"""
import socket
import struct
import sys
import threading
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import usbip_airusb_harness as harness

VERSION = 0x0111
BUSID = b"1-1".ljust(32, b"\0")
DEVICE_SIZE = 312
INTERFACE_SIZE = 4


def make_device(interfaces=3):
    out = bytearray(DEVICE_SIZE)
    out[0:4] = b"1-1\0"
    out[256:288] = BUSID
    struct.pack_into("!III", out, 288, 1, 2, 2)
    struct.pack_into("!HHH", out, 300, 0x04F9, 0x0271, 0x0100)
    out[306:312] = bytes([0, 0, 0, 1, 1, interfaces])
    return bytes(out)


def make_config(printer_first=True):
    body = bytearray()
    body += struct.pack("<BBHBBBBB", 9, 2, 0, 3, 1, 0, 0xC0, 0x32)
    if printer_first:
        records = [(0, 7, 1, 2, 0x01, 0x82), (1, 0xFF, 0xFF, 0xFF, 0x03, 0x84),
                   (2, 0xFF, 0xFF, 0xFF, 0x05, 0x86)]
    else:
        # Canon MG2500 order: scanner/vendor interface first, printer second.
        records = [(0, 0xFF, 0x00, 0xFF, 0x07, 0x88),
                   (1, 7, 1, 2, 0x01, 0x82),
                   (2, 0xFF, 0xFF, 0xFF, 0x03, 0x84)]
    for number, cls, sub, proto, out_ep, in_ep in records:
        body += struct.pack("<BBBBBBBBB", 9, 4, number, 0, 2, cls, sub, proto, 0)
        body += struct.pack("<BBBBHB", 7, 5, out_ep, 2, 64, 0)
        body += struct.pack("<BBBBHB", 7, 5, in_ep, 2, 64, 0)
    total = len(body)
    struct.pack_into("<H", body, 2, total)
    return bytes(body)


DEVICE_DESC = bytes([18, 1, 0x00, 0x02, 0, 0, 0, 64, 0xF9, 0x04, 0x71, 0x02,
                     0x00, 0x01, 1, 2, 3, 1])
CONFIG_DESC = make_config()


def make_proxy_config():
    body = bytearray()
    body += struct.pack("<BBHBBBBB", 9, 2, 0, 1, 1, 0, 0xC0, 0x32)
    body += struct.pack("<BBBBBBBBB", 9, 4, 0, 0, 2, 7, 1, 2, 0)
    body += struct.pack("<BBBBHB", 7, 5, 0x01, 2, 64, 0)
    body += struct.pack("<BBBBHB", 7, 5, 0x82, 2, 64, 0)
    struct.pack_into("<H", body, 2, len(body))
    return bytes(body)


CONFIG_DESC_PROXY = make_proxy_config()


def frame(header):
    return header


class FakeServer:
    def __init__(self, import_status=0, pjl_reply=True, proxy=False):
        self.import_status = import_status
        self.pjl_reply = pjl_reply
        self.proxy = proxy
        self.submits = []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(4)
        self.port = self.sock.getsockname()[1]
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.closed = False

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_):
        self.closed = True
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=2)

    def _run(self):
        while not self.closed:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            with conn:
                self._handle(conn)

    def _handle(self, conn):
        conn.settimeout(2)
        try:
            header = self._read(conn, 8)
        except (OSError, harness.HarnessError):
            return
        version, op, _ = struct.unpack("!HHI", header)
        if version != VERSION:
            return
        if op == 0x8005:
            classes = b"" if self.proxy else b"\x07\x01\x02\x00" * 3
            conn.sendall(struct.pack("!HHI", VERSION, 0x0005, 0) + struct.pack("!I", 1) +
                         make_device(0 if self.proxy else 3) + classes)
            return
        if op != 0x8003:
            return
        self._read(conn, 32)
        conn.sendall(struct.pack("!HHI", VERSION, 0x0003, self.import_status))
        if self.import_status:
            return
        classes = b"" if self.proxy else b"\x07\x01\x02\x00" * 3
        conn.sendall(make_device(0 if self.proxy else 3) + classes)
        while True:
            try:
                urb = self._read(conn, 48)
            except (OSError, harness.HarnessError):
                return
            command, seq = struct.unpack("!II", urb[:8])
            if command != 1:
                return
            direction = struct.unpack("!I", urb[12:16])[0]
            ep = struct.unpack("!I", urb[16:20])[0] & 0xFF
            length = struct.unpack("!i", urb[24:28])[0]
            self.submits.append({"direction": direction, "ep": ep, "length": length,
                                 "devid": struct.unpack("!I", urb[8:12])[0],
                                 "setup": urb[40:48], "raw": urb})
            if ep:
                if direction == 0:
                    self._read(conn, length)
                    data = b""
                    actual = length
                else:
                    data = b"@PJL INFO ID\r\nBrother MFC-7470D\r\n"[:length]
                    actual = len(data)
                if direction and not self.pjl_reply:
                    continue
                reply = struct.pack("!IIIII", 3, seq, 0x10002, direction, ep)
                reply += struct.pack("!iiiii", 0, actual, 0, 0, 0) + b"\0" * 8
                conn.sendall(reply + data)
                continue
            setup = urb[40:48]
            request_type, request, value, index, length = struct.unpack("<BBHHH", setup)
            if request == 6:
                data = DEVICE_DESC if value >> 8 == 1 else (CONFIG_DESC_PROXY if self.proxy else CONFIG_DESC)
                data = data[:min(length, len(data))]
                status = 0
            elif request == 8:
                data, status = b"\x01", 0
            elif request == 0:
                data, status = b"\0\0", 0
            else:
                data, status = b"", 1
            reply = struct.pack("!IIIII", 3, seq, 0x10002, 1, 0)
            reply += struct.pack("!iiiii", status, len(data), 0, 0, 0) + b"\0" * 8
            conn.sendall(reply + data)

    @staticmethod
    def _read(conn, size):
        out = b""
        while len(out) < size:
            chunk = conn.recv(size - len(out))
            if not chunk:
                raise harness.HarnessError("closed")
            out += chunk
        return out


def dns_name(name):
    return b"".join(bytes([len(part)]) + part.encode() for part in name.rstrip(".").split(".")) + b"\0"


def dns_record(name, kind, rdata):
    return (dns_name(name) + struct.pack("!HHIH", kind, 1, 120, len(rdata)) + rdata)


def mdns_response(service="_usbip._tcp.local", instance="OnePrint._usbip._tcp.local"):
    ptr = dns_record(service, 12, dns_name(instance))
    srv = dns_record(instance, 33, struct.pack("!HHH", 0, 0, 3240) + dns_name("oneprint.local"))
    txt = dns_record(instance, 16, b"\x0emodel=OnePrint")
    addr = dns_record("oneprint.local", 1, socket.inet_aton("192.168.3.151"))
    records = ptr + srv + txt + addr
    return struct.pack("!HHHHHH", 0, 0x8400, 0, 4, 0, 0) + records


class HarnessTests(unittest.TestCase):
    def test_mdns_parse_airusb(self):
        services = harness.parse_mdns(mdns_response(), "192.168.3.151")
        self.assertEqual(len(services), 1)
        self.assertEqual(services[0].service, "_usbip._tcp.local")
        self.assertEqual(services[0].port, 3240)
        self.assertEqual(services[0].address, "192.168.3.151")
        self.assertEqual(services[0].txt.get("model"), "OnePrint")

    def test_mdns_parse_oneprint_and_preference(self):
        services = (harness.parse_mdns(
                        mdns_response("_oneprint-usbip._tcp.local",
                                      "OnePrint._oneprint-usbip._tcp.local"),
                        "192.168.3.151") +
                    harness.parse_mdns(mdns_response(), "192.168.3.151"))
        ranked = harness.rank_services(services)
        self.assertEqual([s.service for s in ranked],
                         ["_usbip._tcp.local", "_oneprint-usbip._tcp.local"])
        self.assertTrue(all(s.address == "192.168.3.151" for s in ranked))

    def test_mdns_rejects_other_service(self):
        services = harness.parse_mdns(
            mdns_response("_ipp._tcp.local", "Printer._ipp._tcp.local"), "192.168.3.151")
        self.assertEqual(services, [])

    def test_repeat_attach_cycles(self):
        with FakeServer() as server:
            result = harness.run("127.0.0.1", server.port, timeout=2.0,
                                 expect_vid=None, expect_pid=None,
                                 recovery_wait=0, http=False, repeat=2)
        self.assertEqual(len(result["cycles"]), 2)
        self.assertEqual(result["cycles"][1]["import"]["busid"], "1-1")

    def test_device_decode(self):
        dev = harness.decode_device(make_device())
        self.assertEqual((dev.busid, dev.busnum, dev.devnum), ("1-1", 1, 2))
        self.assertEqual((dev.vid, dev.pid, dev.interfaces), (0x04F9, 0x0271, 3))

    def test_descriptor_parse(self):
        dev = harness.parse_device_descriptor(DEVICE_DESC)
        self.assertEqual((dev["vid"], dev["pid"]), (0x04F9, 0x0271))
        cfg = harness.parse_config_descriptor(CONFIG_DESC)
        self.assertEqual(cfg["interfaces"], 3)
        self.assertEqual(len(cfg["endpoints"]), 6)

    def test_printer_endpoints_ignore_scanner_first(self):
        cfg = harness.parse_config_descriptor(make_config(printer_first=False))
        self.assertEqual(harness.printer_bulk_endpoints(cfg), (0x01, 0x82))
        cfg = harness.parse_config_descriptor(make_config(printer_first=True))
        self.assertEqual(harness.printer_bulk_endpoints(cfg), (0x01, 0x82))

    def test_control_setup(self):
        self.assertEqual(harness.control_setup(0x80, 6, 0x0100, 0, 18),
                         bytes([0x80, 6, 0, 1, 0, 0, 0x12, 0]))

    def test_end_to_end_against_fake_server(self):
        with FakeServer() as server:
            result = harness.run("127.0.0.1", server.port, timeout=2.0,
                                 expect_vid=0x04F9, expect_pid=0x0271,
                                 recovery_wait=0, http=False)
        self.assertEqual(result["import"]["busid"], "1-1")
        self.assertEqual(result["device_descriptor"]["vid"], 0x04F9)
        self.assertEqual(result["config_descriptor"]["interfaces"], 3)
        self.assertEqual(result["configuration"], 1)

    def test_proxy_layout(self):
        with FakeServer(proxy=True) as server:
            result = harness.run("127.0.0.1", server.port, timeout=2.0,
                                 expect_vid=0x04F9, expect_pid=0x0271,
                                 recovery_wait=0, http=False, proxy=True)
        self.assertEqual(result["import"]["interfaces"], 0)
        self.assertEqual(result["interfaces"], [])
        self.assertEqual(result["config_descriptor"]["interfaces"], 1)
        self.assertEqual(result["config_descriptor"]["interface_records"][0]["class"], 7)
        self.assertEqual(result["proxy"]["config_interfaces"], 1)

    def test_pjl_bulk_probe(self):
        with FakeServer() as server:
            result = harness.run("127.0.0.1", server.port, timeout=2.0,
                                 expect_vid=None, expect_pid=None,
                                 recovery_wait=0, http=False, pjl_probe=True)
        self.assertTrue(result["pjl"]["responded"])
        self.assertFalse(result["pjl"]["timed_out"])
        self.assertIn("PJL INFO ID", result["pjl"]["prefix"])
        bulk = [s for s in server.submits if s["ep"]]
        self.assertEqual([(s["direction"], s["ep"]) for s in bulk], [(0, 1), (1, 2)])
        self.assertEqual(bulk[0]["length"], 32)
        self.assertEqual(bulk[1]["length"], 512)

    def test_pjl_timeout_is_reported(self):
        with FakeServer(pjl_reply=False) as server:
            result = harness.run("127.0.0.1", server.port, timeout=2.0,
                                 expect_vid=None, expect_pid=None,
                                 recovery_wait=0, http=False, pjl_probe=True)
        self.assertTrue(result["pjl"]["timed_out"])
        self.assertFalse(result["pjl"]["responded"])

    def test_pcl_bulk_page(self):
        with FakeServer() as server:
            result = harness.run("127.0.0.1", server.port, timeout=2.0,
                                 expect_vid=None, expect_pid=None,
                                 recovery_wait=0, http=False, pcl_test=True,
                                 pcl_drain_s=0)
        self.assertTrue(result["pcl"]["sent"])
        self.assertGreater(result["pcl"]["sent_bytes"], 50)
        bulk = [s for s in server.submits if s["ep"]]
        self.assertEqual(bulk[-1]["direction"], 0)
        self.assertEqual(bulk[-1]["ep"], 1)

    def test_pcl_repeat_is_rejected(self):
        with self.assertRaises(harness.HarnessError):
            harness.run("127.0.0.1", 1, timeout=1.0, expect_vid=None, expect_pid=None,
                        recovery_wait=0, http=False, pcl_test=True, repeat=2)

    def test_import_error(self):
        with FakeServer(import_status=1) as server:
            with self.assertRaises(harness.HarnessError):
                harness.run("127.0.0.1", server.port, timeout=2.0,
                            expect_vid=None, expect_pid=None, recovery_wait=0, http=False)


if __name__ == "__main__":
    unittest.main()


