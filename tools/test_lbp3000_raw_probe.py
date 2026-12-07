#!/usr/bin/env python3
import queue
import socket
import struct
import threading
import time
import unittest

from lbp3000_raw_probe import IDENT_REQUEST, MAX_HEADERS, Prefix, observe, serve


class RawProbeTest(unittest.TestCase):
    def conversation(self, mode, send, *, idle=1, cap=1024):
        result = queue.Queue()
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.listen(1)
            with socket.create_connection(listener.getsockname(), timeout=2) as client:
                peer, _ = listener.accept()
                with peer:
                    def receive():
                        try:
                            with peer:
                                r = observe(peer, deadline=time.monotonic() + 3, idle=idle,
                                            mode=mode, cap=cap)
                            result.put(r)
                        except Exception as exc:
                            result.put(exc)
                    worker = threading.Thread(target=receive, daemon=True)
                    worker.start()
                    try:
                        send(client)
                    finally:
                        client.close()
                        worker.join(timeout=4)
        r = result.get_nowait()
        if isinstance(r, Exception):
            raise r
        return r

    def test_silent_ident_waits_then_times_out(self):
        def send(client):
            for byte in IDENT_REQUEST:
                client.sendall(bytes([byte]))
            self.assertEqual(client.recv(64), b'')
        r = self.conversation('observe', send, idle=0.2)
        self.assertEqual((r['end'], r['rx_bytes'], r['reply_bytes_sent'], r['prefix']),
                         ('idle-timeout', 4, 0, 'capt-prefix'))
        self.assertEqual(r['capt_headers'], [{'opcode': 'a1a1', 'length': 4}])

    def test_ident_response_then_follow_on_request(self):
        def send(client):
            client.sendall(IDENT_REQUEST[:2])
            client.sendall(IDENT_REQUEST[2:])
            response = bytearray()
            while len(response) < 56:
                chunk = client.recv(56 - len(response))
                self.assertTrue(chunk)
                response.extend(chunk)
            self.assertEqual(response[:8], bytes.fromhex('a1a13800000b302a'))
            client.sendall(bytes.fromhex('a8a00400'))
            client.shutdown(socket.SHUT_WR)
            self.assertEqual(client.recv(64), b'')
        r = self.conversation('ident', send)
        self.assertEqual((r['end'], r['rx_bytes'], r['reply_bytes_sent'], r['rx_bytes_read_after_reply']),
                         ('peer-eof', 8, 56, 4))
        self.assertEqual([h['opcode'] for h in r['capt_headers']], ['a1a1', 'a0a8'])

    def test_non_capt_payload_not_retained_or_scanned_for_ident(self):
        marker = b'private synthetic data'
        def send(client):
            client.sendall(marker + IDENT_REQUEST)
            client.shutdown(socket.SHUT_WR)
            self.assertEqual(client.recv(64), b'')
        r = self.conversation('ident', send)
        self.assertEqual((r['rx_bytes'], r['reply_bytes_sent'], r['prefix'], r['capt_headers']),
                         (len(marker) + 4, 0, 'unrecognized-prefix', []))
        self.assertNotIn(marker.decode(), repr(r))

    def test_empty_connection_and_byte_limit(self):
        def eof(client):
            client.shutdown(socket.SHUT_WR)
        r = self.conversation('ident', eof)
        self.assertEqual((r['rx_bytes'], r['prefix'], r['first_byte_ms']), (0, 'no-data', None))
        r = self.conversation('observe', lambda c: c.sendall(b'x' * 9), cap=8)
        self.assertEqual((r['end'], r['rx_bytes']), ('byte-limit', 8))

    def test_packet_boundary_and_header_limit(self):
        p = Prefix()
        # Embedded IDENT-like bytes are raster payload, not a second header.
        sample = struct.pack('<HH', 0xc0a0, 8) + IDENT_REQUEST
        for b in sample + b'\xa8\xa0':
            p.feed(bytes([b]))
        self.assertEqual(p.terminal_state(10), 'incomplete-capt-prefix')
        p.feed(b'\x04\x00' + IDENT_REQUEST * MAX_HEADERS)
        self.assertEqual(p.result, 'header-limit')
        self.assertEqual(len(p.headers), MAX_HEADERS)
        self.assertEqual(p.headers[:2], [{'opcode': 'c0a0', 'length': 8}, {'opcode': 'a0a8', 'length': 4}])
        self.assertFalse(p.buf)

    def test_loopback_listener_stops_even_without_data(self):
        events = queue.Queue()
        worker = threading.Thread(target=serve, args=(0, 0.6, 10, 'observe', events.put), daemon=True)
        worker.start()
        ready = events.get(timeout=2)
        self.assertEqual((ready['event'], ready['address']), ('listen', '127.0.0.1'))
        with socket.create_connection(('127.0.0.1', ready['port']), timeout=2) as client:
            self.assertEqual(client.recv(1), b'')
        self.assertEqual(events.get(timeout=2)['end'], 'deadline')
        self.assertEqual(events.get(timeout=2), {'event': 'stopped', 'connections': 1})
        worker.join(timeout=2)
        self.assertFalse(worker.is_alive())


if __name__ == '__main__':
    unittest.main()
