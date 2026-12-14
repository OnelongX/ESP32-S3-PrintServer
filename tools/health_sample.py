"""Read-only LAN sampling of memory, settings and OTA availability across cloud polls."""
import argparse
import http.client
import json
import time
from collections import Counter


def sample(host, seconds):
    errors = Counter()
    samples = []
    links = Counter()
    start = time.monotonic()
    paths = ['/api/settings/health', '/update/status', '/api/settings/cloud', '/api/settings/network']
    while time.monotonic() - start < seconds:
        for path in paths:
            conn = http.client.HTTPConnection(host, timeout=4)
            try:
                conn.request('GET', path, headers={'Connection': 'close'})
                r = conn.getresponse()
                body = r.read(8192)
                if r.status != 200:
                    errors[f'{path} {r.status}'] += 1
                    continue
                if path == '/update/status':
                    if len(body.splitlines()) != 4:
                        errors['invalid status'] += 1
                    continue
                obj = json.loads(body)
                if path.endswith('/health'):
                    ram = obj['internal']
                    samples.append((obj['uptime'], ram['free'], ram['largest'],
                                    ram['minimum'], obj['otaFailures']))
                elif path.endswith('/cloud'):
                    links[obj['cloudLink']] += 1
            except (OSError, http.client.HTTPException, ValueError, KeyError) as e:
                errors[f'{path} {type(e).__name__} {getattr(e, "errno", None)}'] += 1
            finally:
                conn.close()
        time.sleep(1)
    print(json.dumps(dict(samples=len(samples), errors=errors, links=links,
                          lowest=min(samples, key=lambda row: row[1], default=None),
                          last=samples[-1:])))
    return bool(errors or not samples)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('host')
    parser.add_argument('--seconds', type=int, default=75)
    args = parser.parse_args()
    raise SystemExit(sample(args.host, args.seconds))
