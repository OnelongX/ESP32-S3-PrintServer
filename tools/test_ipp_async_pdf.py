"""Exercise buffered IPP jobs against a loopback host. No printer or phone needed."""
from contextlib import contextmanager
from http.client import HTTPConnection
import os
import socket
import struct
import subprocess
import time

from test_print_diagnostics import ROOT, field, state


def page():
    content = b"0 g 50 650 100 50 re f\n"
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /Resources << >> /MediaBox [0 0 595 841] /Contents 4 0 R >>",
        b"<< /Length %d >>\nstream\n" % len(content) + content + b"endstream",
    ]
    pdf = b"%PDF-1.4\n"
    offsets = []
    for i, obj in enumerate(objects, 1):
        offsets.append(len(pdf))
        pdf += b"%d 0 obj\n" % i + obj + b"\nendobj\n"
    pos = len(pdf)
    pdf += b"xref\n0 5\n0000000000 65535 f \n"
    pdf += b"".join(b"%010d 00000 n \n" % x for x in offsets)
    return pdf + b"trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % pos


def attributes(data):
    attrs = {}
    i = 8
    while i < len(data):
        tag = data[i]
        i += 1
        if tag == 3:
            break
        if tag < 16:
            continue
        n = int.from_bytes(data[i:i+2], "big")
        i += 2
        if n:
            key = data[i:i+n].decode()
        i += n
        n = int.from_bytes(data[i:i+2], "big")
        i += 2
        value = data[i:i+n]
        i += n
        attrs[key] = int.from_bytes(value, "big") if tag in (33, 35) else value
    return attrs


def ipp(port, op, job=None, doc=b"", *, expect=0, chunked=False, fmt=b"application/pdf"):
    body = (struct.pack("!BBHIB", 2, 0, op, 42, 1) +
            field(71, b"attributes-charset", b"utf-8") +
            field(72, b"attributes-natural-language", b"en"))
    if isinstance(job, bytes):
        body += field(69, b"job-uri", job)
    else:
        body += field(69, b"printer-uri", b"ipp://127.0.0.1/ipp/print")
        if job:
            body += field(33, b"job-id", struct.pack("!i", job))
    if op in (2, 5, 6):
        body += field(73, b"document-format", fmt)
    if op == 6:
        body += field(34, b"last-document", b"\1")
    body += b"\3" + doc
    c = HTTPConnection("127.0.0.1", port, timeout=8)
    try:
        payload = iter([body[:150], body[150:]]) if chunked else body
        c.request("POST", "/ipp/print", payload, {"Content-Type": "application/ipp"}, encode_chunked=chunked)
        response = c.getresponse()
        data = response.read()
        assert response.status == 200 and int.from_bytes(data[2:4], "big") == expect, (op, data[:300])
        return attributes(data)
    finally:
        c.close()


@contextmanager
def server(**env):
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = os.environ | {"PRINTER_DRIVER": "brother-mfc7470d", "AIRPRINT_HOST_PDF": "1"} | env
    with open(ROOT / "host/out/ipp-async.log", "ab") as log:
        proc = subprocess.Popen([str(ROOT / "host/airprint_host"), str(port)], cwd=ROOT / "host",
                                env=env, stdout=log, stderr=log)
        try:
            for _ in range(100):
                try:
                    state(port)
                    break
                except OSError:
                    time.sleep(.05)
            else:
                raise AssertionError("host server did not start")
            yield port
        finally:
            proc.terminate()
            proc.wait(timeout=5)


def wait(port, job, target):
    for _ in range(300):
        attrs = ipp(port, 9, job)
        if attrs["job-state"] == target:
            return attrs
        assert attrs["job-state"] < 7, attrs
        time.sleep(.03)
    raise AssertionError(attrs)


def main():
    pdf = page()
    with server(AIRPRINT_HOST_OPEN_DELAY_MS="1500") as port:
        start = time.monotonic()
        a = ipp(port, 2, doc=pdf, chunked=True)
        assert time.monotonic() - start < 1 and a["job-state"] == 3, a
        assert a["job-state-reasons"] == b"job-queued", a
        b = ipp(port, 2, doc=pdf)
        assert b["job-state"] == 3 and ipp(port, 11)["queued-job-count"] == 2
        ipp(port, 2, doc=pdf, expect=0x0507)
        ipp(port, 8, b["job-id"])
        wait(port, b["job-id"], 7)
        ipp(port, 2, doc=pdf.ljust(3 * 1024 * 1024), expect=0x0507)
        c = ipp(port, 5)
        sent = ipp(port, 6, c["job-id"], pdf)
        assert sent["job-state"] == 3
        ipp(port, 6, c["job-id"], pdf, expect=0x0404)
        done = wait(port, a["job-uri"], 9)
        assert done["job-impressions-completed"] == done["job-impressions"] == 1
        assert b"not confirmed" in done["job-state-message"]
        assert ipp(port, 9, c["job-id"])["job-state"] == 3
        wait(port, c["job-id"], 9)
        assert ipp(port, 11)["queued-job-count"] == 0
        print("PASS PDF early reply, disconnect, FIFO, capacity, queued cancellation, Send-Document")
    with server(AIRPRINT_HOST_SLOW_US="30000") as port:
        job = ipp(port, 2, doc=pdf, fmt=b"application/octet-stream")["job-id"]
        wait(port, job, 5)
        for _ in range(120):
            current = ipp(port, 9, job)
            if b"Processing page" in current["job-state-message"]:
                break
            time.sleep(.01)
        else:
            raise AssertionError(current)
        ipp(port, 8, job)
        assert wait(port, job, 7)["job-state-reasons"] == b"job-canceled-by-user"
        print("PASS PDF sniff, processing progress and cancellation")
    with server() as port:
        bad = ipp(port, 2, doc=b"not a pdf")
        assert wait(port, bad["job-id"], 8)["job-state-message"] == b"pdf-open"
        wait(port, ipp(port, 2, doc=pdf)["job-id"], 9)
    with server(AIRPRINT_HOST_FW_TIMEOUT="1") as port:
        fail = ipp(port, 2, doc=pdf)
        assert wait(port, fail["job-id"], 8)["job-state-message"] == b"firmware-init-timeout"
    with server(AIRPRINT_HOST_FAIL_AFTER_BYTES="1") as port:
        fail = ipp(port, 2, doc=pdf)
        assert wait(port, fail["job-id"], 8)["job-state-message"] == b"printer-write-error"
    print("PASS PDF parse failure, recovery, firmware timeout and backend write failure")


if __name__ == "__main__":
    main()
