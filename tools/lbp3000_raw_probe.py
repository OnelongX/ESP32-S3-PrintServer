#!/usr/bin/env python3
"""Observe an isolated Windows RAW queue without a printer or a payload dump."""
import argparse
import json
import socket
import struct
import time

from lbp3000_usbip_probe import IDENT_REPLY

HOST = '127.0.0.1'
MAX_BYTES = 32 * 1024 * 1024
MAX_HEADERS = 8
# Only recognize CAPT at the start of the stream, then at declared boundaries.
QUERY = {0xa1a0, 0xa1a1, 0xe0a0, 0xa0a8, 0xa0a1}
CONTROL = {0xa2a0, 0xa3a2, 0xe0a2, 0xe0a3, 0xe0a4, 0xe0a5, 0xe0a6,
           0xe0a7, 0xe0a9, 0xe1a1, 0xe1a2, 0xd0a9, 0xc0a0, 0xc0a4}
IDENT_REQUEST = b'\xa1\xa1\x04\0'


class Prefix:
    def __init__(self):
        self.buf = bytearray()
        self.skip = 0
        self.headers = []
        self.result = 'reading-prefix'

    def feed(self, data):
        """Keep at most one header; don't scan or retain page payloads."""
        pos = 0
        while pos < len(data) and self.result == 'reading-prefix':
            if self.skip:
                n = min(self.skip, len(data) - pos)
                self.skip -= n
                pos += n
                continue
            n = min(4 - len(self.buf), len(data) - pos)
            self.buf.extend(data[pos:pos + n])
            pos += n
            if len(self.buf) != 4:
                break
            cmd, size = struct.unpack('<HH', self.buf)
            self.buf.clear()
            valid = (cmd in QUERY and size == 4) or (cmd in CONTROL and 4 <= size <= 16384)
            if not valid:
                self.result = 'unknown-after-capt-prefix' if self.headers else 'unrecognized-prefix'
                break
            self.headers.append({'opcode': f'{cmd:04x}', 'length': size})
            self.skip = size - 4
            if len(self.headers) == MAX_HEADERS:
                self.result = 'header-limit'

    def terminal_state(self, count):
        if not count:
            return 'no-data'
        if self.result != 'reading-prefix':
            return self.result
        if not self.headers:
            return 'short-prefix'
        return 'incomplete-capt-prefix' if self.buf or self.skip else 'capt-prefix'


def observe(client, *, deadline, idle, mode, cap=MAX_BYTES):
    prefix = Prefix()
    rx = tx = 0
    after_reply = 0
    started = time.monotonic()
    first_ms = None
    while rx < cap:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            end = 'deadline'
            break
        client.settimeout(min(idle, remaining))
        try:
            data = client.recv(min(16384, cap - rx))
        except TimeoutError:
            end = 'deadline' if remaining <= idle else 'idle-timeout'
            break
        except OSError:
            end = 'read-error'
            break
        if not data:
            end = 'peer-eof'
            break
        if first_ms is None:
            first_ms = round((time.monotonic() - started) * 1000)
        if tx:
            after_reply += len(data)
        rx += len(data)
        prefix.feed(data)
        # In A/B mode, reply only if the *entire* stream received so far is one
        # IDENT query. Never acknowledge a batch or a job. No timing inference
        # from TCP chunks, which can merge writes or contain queued bytes.
        if mode == 'ident' and not tx and rx == len(IDENT_REQUEST) and prefix.headers == [
                {'opcode': 'a1a1', 'length': 4}]:
            try:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    end = 'deadline'
                    break
                client.settimeout(min(idle, remaining))
                client.sendall(IDENT_REPLY)
                tx = len(IDENT_REPLY)
            except OSError:
                end = 'reply-error'
                break
    else:
        end = 'byte-limit'
    return {'event': 'connection', 'mode': mode, 'end': end, 'rx_bytes': rx,
            'reply_bytes_sent': tx, 'rx_bytes_read_after_reply': after_reply,
            'first_byte_ms': first_ms, 'duration_ms': round((time.monotonic() - started) * 1000),
            'prefix': prefix.terminal_state(rx), 'capt_headers': prefix.headers}


def serve(port, seconds, idle, mode, emit):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        if hasattr(socket, 'SO_EXCLUSIVEADDRUSE'):
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        listener.bind((HOST, port))
        listener.listen(4)
        deadline = time.monotonic() + seconds
        emit({'event': 'listen', 'address': HOST, 'port': listener.getsockname()[1], 'mode': mode})
        index = 0
        while (remaining := deadline - time.monotonic()) > 0:
            listener.settimeout(remaining)
            try:
                client, _ = listener.accept()
            except TimeoutError:
                break
            with client:
                index += 1
                emit({'connection': index, **observe(client, deadline=deadline, idle=idle, mode=mode)})
        emit({'event': 'stopped', 'connections': index})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=int, default=9100)
    parser.add_argument('--seconds', type=int, default=120, help='total observation window (1-600 s)')
    parser.add_argument('--idle', type=float, default=15, help='per-connection idle timeout (0.1-60 s)')
    parser.add_argument('--mode', choices=('observe', 'ident'), default='observe',
                        help='silent by default; ident sends at most one reference IDENT response')
    args = parser.parse_args()
    if not 1 <= args.port <= 65535 or not 1 <= args.seconds <= 600 or not 0.1 <= args.idle <= 60:
        parser.error('port or timeout outside the allowed range')
    try:
        serve(args.port, args.seconds, args.idle, args.mode, lambda event: print(json.dumps(event), flush=True))
    except OSError as exc:
        parser.exit(1, f'Cannot run loopback probe: {exc}\n')
    except KeyboardInterrupt:
        return


if __name__ == '__main__':
    main()
