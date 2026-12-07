"""Pack the standalone OTA UI and hash its exact inline blocks for CSP."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
UI = ROOT / 'src/ota_ui'


def read(path):
    # Normalize newlines as HTML parsers do, before calculating CSP hashes.
    return path.read_text(encoding='utf-8')


def csp_hash(text):
    digest = hashlib.sha256(text.encode('utf-8')).digest()
    return "'sha256-" + base64.b64encode(digest).decode('ascii') + "'"


def write_if_changed(path, data):
    if not path.is_file() or path.read_bytes() != data:
        path.write_bytes(data)


def generate(out):
    template = read(UI / 'ota.html')
    style = read(ROOT / 'web/src/app.css') + '\n' + read(UI / 'ota.css')
    script = read(UI / 'ota.js')
    for marker, tag, text in (('@OTA_STYLE@', 'style', style), ('@OTA_SCRIPT@', 'script', script)):
        if template.count(marker) != 1 or re.search(r'</' + tag, text, re.I):
            raise ValueError(f'invalid OTA {tag} block')
        template = template.replace(marker, text)
    csp = (f"default-src 'none'; style-src {csp_hash(style)}; script-src {csp_hash(script)}; "
           "img-src data:; connect-src 'self' https://oneprint.cloud; "
           "frame-ancestors 'none'; form-action 'none'; base-uri 'none'")
    out.mkdir(parents=True, exist_ok=True)
    write_if_changed(out / 'ota_page.html', template.encode('utf-8'))
    write_if_changed(out / 'ota_page_csp.h', f'#define OTA_PAGE_CSP {json.dumps(csp)}\n'.encode('ascii'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('out', type=Path)
    generate(parser.parse_args().out)
