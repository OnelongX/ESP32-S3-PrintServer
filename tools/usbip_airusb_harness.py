#!/usr/bin/env python3
"""Black-box USB/IP attach harness for OnePrint and AirUSB compatibility.

The harness speaks the standard USB/IP wire protocol directly (no usbip-win2,
no external Python packages): DEVLIST, IMPORT, then control IN URBs for the
device/configuration descriptors. Optional bulk probes are off by default;
`--pcl-test` can print one page and requires `--allow-print`. `--proxy`
checks the virtual-printer layout used by OnePrint's printer-only proxy.

Exit codes: 0 all checks passed/discovery, 1 check/transport failure,
2 argparse usage error.
"""
from __future__ import annotations

import argparse
import ipaddress
import json
import socket
import struct
import sys
import time
import urllib.request
from dataclasses import dataclass, asdict

VERSION = 0x0111
PORT = 3240
BUSID = "1-1"
MDNS_GROUP = "224.0.0.251"
MDNS_PORT = 5353
MDNS_SERVICES = ("_usbip._tcp.local", "_oneprint-usbip._tcp.local")
REQ_DEVLIST = 0x8005
REQ_IMPORT = 0x8003
CMD_SUBMIT = 1
CMD_UNLINK = 2
RET_SUBMIT = 3
HEADER = 48
DEVICE_SIZE = 312
INTERFACE_SIZE = 4
MAX_CONTROL = 4096
MAX_DEVICES = 16


class HarnessError(Exception):
    """A protocol or expectation failure."""


def _recvn(sock: socket.socket, size: int, timeout: float) -> bytes:
    sock.settimeout(timeout)
    out = bytearray()
    while len(out) < size:
        chunk = sock.recv(size - len(out))
        if not chunk:
            raise HarnessError(f"connection closed after {len(out)} of {size} bytes")
        out += chunk
    return bytes(out)


def _cstr(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


@dataclass
class Device:
    path: str
    busid: str
    busnum: int
    devnum: int
    speed: int
    vid: int
    pid: int
    release: int
    cls: int
    subclass: int
    protocol: int
    config: int
    configs: int
    interfaces: int


@dataclass
class Interface:
    cls: int
    subclass: int
    protocol: int


@dataclass
class Service:
    instance: str
    service: str
    host: str
    port: int
    address: str
    txt: dict[str, str]


def clean_label(text: str, limit: int = 80) -> str:
    """mDNS labels are untrusted terminal input; strip controls and bidi."""
    out = "".join(c for c in text if c.isprintable() and c not in "\u202a\u202b\u202c\u202d\u202e")
    return out[:limit]


def service_ok(service: Service) -> bool:
    try:
        address = ipaddress.IPv4Address(service.address)
    except ValueError:
        return False
    if address.is_loopback or address.is_multicast or address.is_unspecified:
        return False
    if service.port != PORT or service.service not in MDNS_SERVICES:
        return False
    txt = service.txt
    if "busid" in txt and txt["busid"] != BUSID:
        return False
    if "v" in txt and txt["v"] != "1":
        return False
    return True


def rank_services(services: list[Service]) -> list[Service]:
    return sorted((s for s in services if service_ok(s)),
                  key=lambda s: (s.service != "_usbip._tcp.local", s.service,
                                 s.instance.casefold(), s.address))


def _wire_name(name: str) -> bytes:
    return b"".join(bytes([len(label)]) + label.encode("utf-8")
                    for label in name.rstrip(".").split(".")) + b"\0"


def _read_name(data: bytes, offset: int) -> tuple[str, int]:
    labels = []
    start = offset
    jumped = False
    for _ in range(64):
        if offset >= len(data):
            raise HarnessError("truncated mDNS name")
        length = data[offset]
        if length == 0:
            offset += 1
            break
        if length & 0xC0 == 0xC0:
            if offset + 1 >= len(data):
                raise HarnessError("truncated mDNS pointer")
            pointer = ((length & 0x3F) << 8) | data[offset + 1]
            if not jumped:
                start = offset + 2
            jumped = True
            offset = pointer
            continue
        labels.append(data[offset + 1:offset + 1 + length].decode("utf-8", "replace"))
        offset += 1 + length
    return ".".join(labels), (start if jumped else offset)


def parse_mdns(data: bytes, sender: str) -> list[Service]:
    """Parse PTR/SRV/TXT/A records from one mDNS response."""
    if len(data) < 12:
        raise HarnessError("short mDNS response")
    _, _, qd, an, ns, ar = struct.unpack("!HHHHHH", data[:12])
    off = 12
    for _ in range(qd):
        _, off = _read_name(data, off)
        off += 4
    ptrs: list[tuple[str, str]] = []
    srv: dict[str, tuple[str, int]] = {}
    txt: dict[str, dict[str, str]] = {}
    addresses: dict[str, str] = {}
    for _ in range(an + ns + ar):
        name, off = _read_name(data, off)
        if off + 10 > len(data):
            raise HarnessError("truncated mDNS record")
        kind, _, _, rdlen = struct.unpack("!HHIH", data[off:off + 10])
        off += 10
        if off + rdlen > len(data):
            raise HarnessError("truncated mDNS rdata")
        end = off + rdlen
        if kind == 12:  # PTR
            target, _ = _read_name(data, off)
            ptrs.append((name, target))
        elif kind == 33 and rdlen >= 6:  # SRV
            priority, weight, port = struct.unpack("!HHH", data[off:off + 6])
            target, _ = _read_name(data, off + 6)
            srv[name] = (target, port)
        elif kind == 16:  # TXT
            values = {}
            p = off
            while p < end:
                length = data[p]
                p += 1
                item = data[p:p + length].decode("utf-8", "replace")
                p += length
                key, _, value = item.partition("=")
                values[key] = value
            txt[name] = values
        elif kind == 1 and rdlen == 4:  # A
            addresses[name] = socket.inet_ntoa(data[off:end])
        off = end
    services = []
    for service, instance in ptrs:
        if service not in MDNS_SERVICES:
            continue
        target, port = srv.get(instance, ("", 0))
        address = addresses.get(target) or sender
        if not port or not address:
            continue
        services.append(Service(instance, service, target, port, address, txt.get(instance, {})))
    return services


def discover_mdns(timeout: float = 2.5) -> list[Service]:
    """Find AirUSB `_usbip._tcp` and OnePrint `_oneprint-usbip._tcp` services."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("", MDNS_PORT))
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                    socket.inet_aton(MDNS_GROUP) + socket.inet_aton("0.0.0.0"))
    sock.settimeout(0.3)
    query = struct.pack("!HHHHHH", 0, 0, 1, 0, 0, 0)
    for service in MDNS_SERVICES:
        sock.sendto(query + _wire_name(service) + struct.pack("!HH", 12, 1), (MDNS_GROUP, MDNS_PORT))
    found: dict[tuple[str, str], Service] = {}
    end = time.time() + timeout
    while time.time() < end:
        try:
            data, sender = sock.recvfrom(9000)
        except socket.timeout:
            continue
        try:
            for service in parse_mdns(data, sender[0]):
                found[(service.service, service.instance)] = service
        except HarnessError:
            continue
    sock.close()
    # Prefer the standard AirUSB service when both advertisements exist.
    return rank_services(list(found.values()))


def decode_device(raw: bytes) -> Device:
    if len(raw) != DEVICE_SIZE:
        raise HarnessError(f"device record is {len(raw)} bytes, expected {DEVICE_SIZE}")
    busnum, devnum, speed = struct.unpack("!III", raw[288:300])
    vid, pid, release = struct.unpack("!HHH", raw[300:306])
    return Device(
        path=_cstr(raw[0:256]),
        busid=_cstr(raw[256:288]),
        busnum=busnum,
        devnum=devnum,
        speed=speed,
        vid=vid,
        pid=pid,
        release=release,
        cls=raw[306],
        subclass=raw[307],
        protocol=raw[308],
        config=raw[309],
        configs=raw[310],
        interfaces=raw[311],
    )


def decode_interfaces(raw: bytes, count: int) -> list[Interface]:
    if len(raw) != count * INTERFACE_SIZE:
        raise HarnessError(f"interface block is {len(raw)} bytes, expected {count * INTERFACE_SIZE}")
    return [Interface(raw[i * 4], raw[i * 4 + 1], raw[i * 4 + 2]) for i in range(count)]


def parse_device_descriptor(raw: bytes) -> dict:
    if len(raw) < 18 or raw[0] != 18 or raw[1] != 1:
        raise HarnessError("invalid USB device descriptor")
    return {
        "length": raw[0],
        "type": raw[1],
        "bcdUSB": struct.unpack("<H", raw[2:4])[0],
        "class": raw[4],
        "subclass": raw[5],
        "protocol": raw[6],
        "max_packet0": raw[7],
        "vid": struct.unpack("<H", raw[8:10])[0],
        "pid": struct.unpack("<H", raw[10:12])[0],
        "release": struct.unpack("<H", raw[12:14])[0],
        "manufacturer": raw[14],
        "product": raw[15],
        "serial": raw[16],
        "configurations": raw[17],
    }


def parse_config_descriptor(raw: bytes) -> dict:
    if len(raw) < 9 or raw[0] < 9 or raw[1] != 2:
        raise HarnessError("invalid USB configuration descriptor")
    total = struct.unpack("<H", raw[2:4])[0]
    if total < 9 or total > MAX_CONTROL or len(raw) < total:
        raise HarnessError(f"bad configuration length {total}")
    out = {
        "length": raw[0],
        "total_length": total,
        "interfaces": raw[4],
        "configuration_value": raw[5],
        "attributes": raw[7],
        "max_power": raw[8],
        "interface_records": [],
        "endpoints": [],
    }
    off = raw[0]
    current = None
    while off + 2 <= total:
        length, kind = raw[off], raw[off + 1]
        if length < 2 or off + length > total:
            raise HarnessError("malformed descriptor chain")
        if kind == 4 and length >= 9:  # interface
            current = {
                "index": len(out["interface_records"]),
                "number": raw[off + 2], "alternate": raw[off + 3],
                "endpoints": raw[off + 4], "class": raw[off + 5],
                "subclass": raw[off + 6], "protocol": raw[off + 7],
            }
            out["interface_records"].append(current)
        elif kind == 5 and length >= 7 and current is not None:  # endpoint
            out["endpoints"].append({
                "address": raw[off + 2], "attributes": raw[off + 3],
                "max_packet": struct.unpack("<H", raw[off + 4:off + 6])[0],
                "interval": raw[off + 6],
                "interface": current["index"],
                "interface_class": current["class"],
                "alternate": current["alternate"],
            })
        off += length
    return out


def printer_bulk_endpoints(config: dict) -> tuple[int, int]:
    """Select the alt-0 Printer-Class bulk OUT/IN pair, not any first endpoint."""
    for iface in config["interface_records"]:
        if (iface["class"] == 7 and iface["subclass"] == 1 and
                iface["alternate"] == 0 and iface["protocol"] in (1, 2, 3, 4)):
            eps = [e for e in config["endpoints"] if e["interface"] == iface["index"] and
                   (e["attributes"] & 0x3) == 2]
            out = next((e["address"] for e in eps if not e["address"] & 0x80), None)
            inp = next((e["address"] for e in eps if e["address"] & 0x80), None)
            if out is not None and inp is not None:
                return out, inp
    raise HarnessError("no alt-0 Printer-Class bulk endpoint pair in the configuration descriptor")


def control_setup(request_type: int, request: int, value: int, index: int, length: int) -> bytes:
    return struct.pack("<BBHHH", request_type, request, value, index, length)


def submit_header(seq: int, devid: int, direction: int, ep: int, length: int,
                  setup: bytes) -> bytes:
    if len(setup) != 8:
        raise ValueError("USB/IP setup must be 8 bytes")
    return (struct.pack("!IIIII", CMD_SUBMIT, seq, devid, direction, ep) +
            struct.pack("!Iiiii", 0, length, 0, 0, 0) + setup)


class UsbIpClient:
    def __init__(self, host: str, port: int = PORT, timeout: float = 8.0):
        self.host, self.port, self.timeout = host, port, timeout
        self.sock: socket.socket | None = None
        self.device: Device | None = None
        self.interfaces: list[Interface] = []
        self.seq = 1

    def __enter__(self):
        self.connect()
        return self

    def __exit__(self, *_):
        self.close()

    def connect(self):
        self.sock = socket.create_connection((self.host, self.port), self.timeout)
        self.sock.settimeout(self.timeout)

    def close(self):
        if self.sock:
            try:
                self.sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            self.sock.close()
            self.sock = None

    def _op(self, op: int, payload: bytes = b"") -> tuple[int, int]:
        assert self.sock
        self.sock.sendall(struct.pack("!HHI", VERSION, op, 0) + payload)
        header = _recvn(self.sock, 8, self.timeout)
        version, reply_op, status = struct.unpack("!HHI", header)
        if version != VERSION:
            raise HarnessError(f"unexpected USB/IP version 0x{version:04x}")
        if reply_op != (op & 0x00ff):
            raise HarnessError(f"unexpected reply op 0x{reply_op:04x} for 0x{op:04x}")
        return status, reply_op

    def devlist(self) -> list[Device]:
        status, _ = self._op(REQ_DEVLIST)
        if status:
            raise HarnessError(f"DEVLIST status {status}")
        assert self.sock
        count = struct.unpack("!I", _recvn(self.sock, 4, self.timeout))[0]
        if count > MAX_DEVICES:
            raise HarnessError(f"DEVLIST count {count} exceeds {MAX_DEVICES}")
        devices = []
        for _ in range(count):
            dev = decode_device(_recvn(self.sock, DEVICE_SIZE, self.timeout))
            _recvn(self.sock, dev.interfaces * INTERFACE_SIZE, self.timeout)
            devices.append(dev)
        # DEVLIST is a one-shot connection; IMPORT needs a fresh TCP session.
        self.close()
        return devices

    def import_device(self) -> tuple[Device, list[Interface]]:
        if not self.sock:
            self.connect()
        status, _ = self._op(REQ_IMPORT, BUSID.encode().ljust(32, b"\0"))
        if status:
            raise HarnessError(f"IMPORT status {status}")
        assert self.sock
        dev = decode_device(_recvn(self.sock, DEVICE_SIZE, self.timeout))
        interfaces = decode_interfaces(
            _recvn(self.sock, dev.interfaces * INTERFACE_SIZE, self.timeout), dev.interfaces)
        self.device, self.interfaces = dev, interfaces
        return dev, interfaces

    def _submit(self, direction: int, ep: int, length: int, setup: bytes,
                payload: bytes = b"", timeout: float | None = None) -> bytes:
        if not self.device:
            raise HarnessError("not imported")
        assert self.sock
        old_timeout = self.sock.gettimeout()
        if timeout is not None:
            self.sock.settimeout(timeout)
        try:
            header = submit_header(self.seq, (self.device.busnum << 16) | self.device.devnum,
                                   direction, ep, length, setup)
            self.sock.sendall(header + payload)
            reply = _recvn(self.sock, HEADER, timeout or self.timeout)
            cmd, seq = struct.unpack("!II", reply[0:8])
            status, actual = struct.unpack("!ii", reply[20:28])
            if cmd != RET_SUBMIT or seq != self.seq:
                raise HarnessError(f"bad URB reply cmd={cmd} seq={seq}")
            self.seq += 1
            if status:
                raise HarnessError(f"URB ep 0x{ep:02x} status {status}")
            if actual < 0 or actual > length:
                raise HarnessError(f"URB ep 0x{ep:02x} actual {actual} > {length}")
            return _recvn(self.sock, actual, timeout or self.timeout) if direction else b""
        finally:
            if timeout is not None and self.sock:
                self.sock.settimeout(old_timeout)

    def control_in(self, request_type: int, request: int, value: int, index: int,
                   length: int) -> bytes:
        setup = control_setup(request_type, request, value, index, length)
        return self._submit(1, 0, length, setup)

    def bulk_out(self, ep: int, data: bytes) -> int:
        # USB/IP carries the direction separately; the ep field is the low
        # endpoint number, not the 0x8x bus address.
        self._submit(0, ep & 0x0F, len(data), b"\0" * 8, data)
        return len(data)

    def bulk_in(self, ep: int, length: int, timeout: float | None = None) -> bytes:
        return self._submit(1, ep & 0x0F, length, b"\0" * 8, timeout=timeout)

    def pjl_probe(self, ep_out: int, ep_in: int) -> dict:
        """Send a harmless PJL INFO ID request and read the printer's reply."""
        request = b"\x1b%-12345X@PJL INFO ID\r\n\x1b%-12345X"
        self.bulk_out(ep_out, request)
        response = b""
        timed_out = False
        for _ in range(3):
            try:
                response = self.bulk_in(ep_in, 512, timeout=1.0)
            except socket.timeout:
                timed_out = True
                break
            if response:
                break
            time.sleep(0.2)
        text = response.decode("ascii", "replace").replace("\x00", "")
        return {"request_bytes": len(request), "response_bytes": len(response),
                "responded": bool(response), "timed_out": timed_out,
                "prefix": clean_label(text, 80)}

    def pcl_test(self, ep_out: int, drain_s: float = 8.0) -> dict:
        """Send one small PCL page; this intentionally prints a test page."""
        pcl = (
            b"\x1b%-12345X@PJL JOB NAME=\"OnePrint USB/IP harness\"\r\n"
            b"@PJL ENTER LANGUAGE=PCL\r\n"
            b"\x1bE\x1b&l0O\x1b&l0E\x1b(s0p10h12v0s0b3T"
            b"OnePrint USB/IP bulk test\r\n"
            b"\x0c"
            b"\x1bE"
            b"\x1b%-12345X@PJL EOJ\r\n\x1b%-12345X"
        )
        self.bulk_out(ep_out, pcl)
        # Keep the USB/IP session alive while the printer drains the page.
        # Closing immediately after the OUT URB tears the virtual USB port down
        # while the engine is still printing and can make the device disappear.
        if drain_s:
            time.sleep(drain_s)
        return {"sent_bytes": len(pcl), "sent": True, "drain_wait_s": drain_s}

    def get_descriptor(self, kind: int, index: int, length: int) -> bytes:
        return self.control_in(0x80, 6, (kind << 8) | index, 0, length)

    def get_configuration(self) -> int:
        return self.control_in(0x80, 8, 0, 0, 1)[0]

    def get_status(self) -> int:
        return struct.unpack("<H", self.control_in(0x80, 0, 0, 0, 2))[0]


def check_http_recovery(host: str, timeout: float) -> dict:
    url = f"http://{host}/api/state"
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=min(4.0, timeout)) as response:
                state = json.load(response)
            usbip = state.get("usbip", {})
            printer = state.get("printer", {})
            scan = state.get("scan", {})
            if usbip.get("state") == "ready" and printer.get("connected") is True:
                return {"usbip": usbip, "printer": printer, "scan": scan}
            last = {"usbip": usbip.get("state"), "printer": printer.get("connected")}
        except (OSError, ValueError) as exc:
            last = str(exc)
        time.sleep(0.5)
    raise HarnessError(f"device did not recover after detach: {last}")


def _run_cycle(host: str, port: int, timeout: float, expect_vid: int | None,
               expect_pid: int | None, pjl_probe: bool, pcl_test: bool,
               pcl_drain_s: float, proxy: bool = False) -> dict:
    result: dict = {"host": host, "port": port}
    with UsbIpClient(host, port, timeout) as client:
        devices = client.devlist()
        result["devlist"] = [asdict(d) for d in devices]
        if not devices:
            raise HarnessError("DEVLIST returned no devices")
        if not any(d.busid == BUSID for d in devices):
            raise HarnessError(f"DEVLIST has no {BUSID}: {[d.busid for d in devices]}")
        dev, interfaces = client.import_device()
        result["import"] = asdict(dev)
        result["interfaces"] = [asdict(i) for i in interfaces]
        if expect_vid is not None and dev.vid != expect_vid:
            raise HarnessError(f"VID 0x{dev.vid:04x} != expected 0x{expect_vid:04x}")
        if expect_pid is not None and dev.pid != expect_pid:
            raise HarnessError(f"PID 0x{dev.pid:04x} != expected 0x{expect_pid:04x}")

        device_desc = parse_device_descriptor(client.get_descriptor(1, 0, 18))
        result["device_descriptor"] = device_desc
        if device_desc["vid"] != dev.vid or device_desc["pid"] != dev.pid:
            raise HarnessError(
                f"device descriptor {device_desc['vid']:04x}:{device_desc['pid']:04x} "
                f"differs from imported {dev.vid:04x}:{dev.pid:04x}")

        first = client.get_descriptor(2, 0, 9)
        total = struct.unpack("<H", first[2:4])[0]
        config_desc = parse_config_descriptor(client.get_descriptor(2, 0, min(total, MAX_CONTROL)))
        result["config_descriptor"] = config_desc
        result["configuration"] = client.get_configuration()
        result["status"] = client.get_status()
        if proxy:
            if dev.interfaces != 0:
                raise HarnessError(f"proxy IMPORT bNumInterfaces {dev.interfaces} != 0")
            if interfaces:
                raise HarnessError(f"proxy IMPORT returned {len(interfaces)} class records")
            records = config_desc["interface_records"]
            if config_desc["interfaces"] != 1 or len(records) != 1:
                raise HarnessError(
                    f"proxy config has {config_desc['interfaces']} interfaces, expected printer only")
            if records[0]["class"] != 7:
                raise HarnessError("proxy config interface 0 is not printer class 7")
            result["proxy"] = {"import_interfaces": 0,
                               "config_interfaces": 1}
        if pjl_probe or pcl_test:
            out_ep, in_ep = printer_bulk_endpoints(config_desc)
            if pjl_probe:
                result["pjl"] = client.pjl_probe(out_ep, in_ep)
            if pcl_test:
                result["pcl"] = client.pcl_test(out_ep, pcl_drain_s)
    return result


def run(host: str, port: int, timeout: float, expect_vid: int | None,
        expect_pid: int | None, recovery_wait: float, http: bool,
        pjl_probe: bool = False, pcl_test: bool = False, repeat: int = 1,
        pcl_drain_s: float = 8.0, proxy: bool = False) -> dict:
    if not 1 <= repeat <= 5:
        raise HarnessError("repeat must be between 1 and 5")
    if pcl_test and proxy:
        raise HarnessError("proxy mode does not forward PCL/PJL to the physical device")
    if pcl_test and repeat > 1:
        raise HarnessError("pcl_test prints once per cycle; use repeat=1")
    cycles = []
    for number in range(repeat):
        cycles.append(_run_cycle(host, port, timeout, expect_vid, expect_pid,
                                 pjl_probe, pcl_test, pcl_drain_s, proxy))
        if number + 1 < repeat:
            time.sleep(0.5)
    result = dict(cycles[0])
    result["cycles"] = cycles
    if http:
        result["recovery"] = check_http_recovery(host, recovery_wait)
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="USB/IP attach harness for OnePrint/AirUSB")
    parser.add_argument("--host", help="bridge IPv4 address or hostname; omitted = mDNS discovery")
    parser.add_argument("--port", type=int, default=PORT)
    parser.add_argument("--timeout", type=float, default=8.0)
    parser.add_argument("--expect-vid", type=lambda s: int(s, 16), help="expected VID, hex")
    parser.add_argument("--expect-pid", type=lambda s: int(s, 16), help="expected PID, hex")
    parser.add_argument("--no-http", action="store_true", help="skip local recovery check")
    parser.add_argument("--pjl-probe", action="store_true",
                        help="send a harmless PJL INFO ID bulk request/response")
    parser.add_argument("--proxy", action="store_true",
                        help="assert OnePrint's virtual-printer proxy layout (printer-only)")
    parser.add_argument("--pcl-test", action="store_true",
                        help="experimental: print one small PCL page; requires --allow-print")
    parser.add_argument("--allow-print", action="store_true",
                        help="confirm the experimental PCL page may consume paper")
    parser.add_argument("--pcl-drain", type=float, default=8.0,
                        help="seconds to keep the session open after the PCL page (default 8)")
    parser.add_argument("--repeat", type=int, default=1, help="attach/detach cycles, 1..5")
    parser.add_argument("--discover", action="store_true", help="only list mDNS USB/IP services")
    parser.add_argument("--discover-timeout", type=float, default=2.5)
    parser.add_argument("--recovery-wait", type=float, default=35.0)
    parser.add_argument("--json", action="store_true", help="print machine-readable result")
    args = parser.parse_args(argv)
    if args.pcl_test and not args.allow_print:
        parser.error("--pcl-test consumes paper; add --allow-print to confirm")
    if args.pcl_test and args.repeat > 1:
        parser.error("--pcl-test prints once; do not combine it with --repeat > 1")
    if args.pcl_test and (not args.host or args.expect_vid is None or args.expect_pid is None):
        parser.error("--pcl-test requires --host and explicit --expect-vid/--expect-pid")
    try:
        if args.discover:
            services = discover_mdns(args.discover_timeout)
            if args.json:
                print(json.dumps([asdict(s) for s in services], indent=2))
            else:
                for service in services:
                    print(f"{service.service}  {clean_label(service.instance)}  "
                          f"{service.address}:{service.port}  "
                          f"{clean_label(str(service.txt), 160)}")
            return 0
        if not args.host:
            services = discover_mdns(args.discover_timeout)
            if not services:
                raise HarnessError("no _usbip/_oneprint-usbip mDNS service found")
            chosen = services[0]
            args.host, args.port = chosen.address, chosen.port
            if not args.json:
                print(f"discovered {chosen.service} {clean_label(chosen.instance)} "
                      f"at {chosen.address}:{chosen.port}")
        result = run(args.host, args.port, args.timeout, args.expect_vid, args.expect_pid,
                     args.recovery_wait, not args.no_http, args.pjl_probe, args.pcl_test,
                     args.repeat, args.pcl_drain, args.proxy)
        result["ok"] = True
        if args.json:
            print(json.dumps(result, indent=2, ensure_ascii=False))
        else:
            dev = result["import"]
            cfg = result["config_descriptor"]
            print(f"PASS  {args.host}:{args.port}  busid={dev['busid']}  "
                  f"{dev['vid']:04x}:{dev['pid']:04x}  interfaces={len(result['interfaces'])}")
            print(f"      config {cfg['configuration_value']}, "
                  f"{cfg['interfaces']} interface(s), {len(cfg['endpoints'])} endpoint(s)")
            if "proxy" in result:
                print("      proxy layout: printer-only, no physical handoff")
            if "pjl" in result:
                pjl = result["pjl"]
                print(f"      PJL bulk: request {pjl['request_bytes']} B, "
                      f"response {pjl['response_bytes']} B, responded={pjl['responded']}")
            if "pcl" in result:
                print(f"      PCL test page: {result['pcl']['sent_bytes']} B sent through USB/IP")
            if len(result.get("cycles", [])) > 1:
                print(f"      attach/detach cycles: {len(result['cycles'])}")
            if "recovery" in result:
                print(f"      recovered: usbip={result['recovery']['usbip'].get('state')} "
                      f"printer={'connected' if result['recovery']['printer'].get('connected') else 'absent'}")
        return 0
    except (HarnessError, OSError, struct.error, ValueError) as exc:
        if args.json:
            print(json.dumps({"ok": False, "error": str(exc)}, ensure_ascii=False))
        else:
            print(f"FAIL  {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())


