"""Offline N16R8 checks. Never contacts a board, signs, or changes a release."""
import argparse
import hashlib
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FLASH = 16 * 1024 * 1024
SLOT = 4 * 1024 * 1024
# ESP-IDF binary partition table: label, type, subtype, offset, length.
PARTITIONS = [
    ("nvs",       1, 0x02, 0x009000, 0x6000),
    ("otadata",   1, 0x00, 0x00F000, 0x2000),
    ("phy_init",  1, 0x01, 0x011000, 0x1000),
    ("ota_0",     0, 0x10, 0x020000, SLOT),
    ("ota_1",     0, 0x11, 0x420000, SLOT),
    ("coredump",  1, 0x03, 0x820000, 0x20000),
    ("prn_fw",    1, 0x80, 0x840000, 0x80000),
]
PARTS = {0: 'bootloader/bootloader.bin', 0x8000: 'partition_table/partition-table.bin',
         0xF000: 'ota_data_initial.bin', 0x20000: 'usb_host_probe.bin'}
REQUIRED = ('ESPTOOLPY_FLASHSIZE_16MB', 'PARTITION_TABLE_CUSTOM', 'BOOTLOADER_APP_ROLLBACK_ENABLE',
            'SPIRAM', 'SPIRAM_MODE_OCT', 'SPIRAM_SPEED_80M', 'SPIRAM_USE_MALLOC',
            'SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY', 'MBEDTLS_EXTERNAL_MEM_ALLOC',
            'SPIRAM_TRY_ALLOCATE_WIFI_LWIP')
PINS = ('STATUS_LED', 'PRINT_BUTTON', 'PRINT_BUTTON2', 'USER_BUTTON', 'OLED_SDA', 'OLED_SCL')


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def config(text, defaults=False):
    cfg = dict(re.findall(r'^CONFIG_(\w+)=(.*)$', text, re.M))
    for key in REQUIRED:
        require(cfg.get(key) == 'y', f'CONFIG_{key}=y required')
    require(cfg.get('PARTITION_TABLE_CUSTOM_FILENAME') == '"partitions.csv"', 'wrong partition source')
    require(int(cfg.get('SPIRAM_MALLOC_ALWAYSINTERNAL', 0)) >= 8192, 'internal allocation threshold below 8192')
    if defaults:
        return
    require(cfg.get('IDF_TARGET') == '"esp32s3"', 'expected esp32s3')
    require(cfg.get('FREERTOS_TASK_CREATE_ALLOW_EXT_MEM') == 'y', 'FreeRTOS external stacks disabled')
    assigned = {}
    for key in PINS:
        pin = int(cfg.get(key + '_GPIO', -2))
        if pin == -1 and key in ('PRINT_BUTTON2', 'USER_BUTTON'):
            continue
        require(pin in range(49) and pin not in (19, 20, *range(22, 38)),
                f'{key} GPIO{pin} unavailable (native USB, flash, octal PSRAM or invalid pin)')
        require(pin not in assigned, f'{key} conflicts with {assigned.get(pin)} on GPIO{pin}')
        assigned[pin] = key


def function(source, name):
    """Extract one top-level C definition, not calls, forward declarations or adjacent functions."""
    m = re.search(r'(?ms)^(?:static )?[\w *]+\b' + re.escape(name) + r'\([^;{}]*\)\s*\{.*?^\}', source)
    require(m, f'missing definition of {name}')
    return m[0]


def source_rules():
    config((ROOT / 'sdkconfig.defaults').read_text('utf8'), defaults=True)
    air = (ROOT / 'components/airprint/airprint.c').read_text('utf8')
    rp = (ROOT / 'src/remote_print.inc').read_text('utf8')
    require(re.search(r'^#define RP_PDF_STACK_SIZE \(64 \* 1024\)', rp, re.M),
            'remote PDF needs a separate 64 KiB PSRAM stack')
    for entry in ('remote_print', 'p2p_execute_job'):
        body = function(rp, entry)
        require('rp_open_pdf(' in body and 'rp_run_pdf(' in body and
                not re.search(r'\b(pdf_open|pdf_render_page|rp_render_pdf_doc)\(', body),
                f'{entry}: never parse or render PDF on the internal cloud stack')
    esp = (ROOT / 'src/airprint_esp.c').read_text('utf8')
    ota = (ROOT / 'src/web_ota.c').read_text('utf8')
    scan = (ROOT / 'components/scanner/scan_service.c').read_text('utf8')
    require(re.search(r'\bcreate_scan_worker\(\s*\)', function(scan, 'start_scan')), 'scan startup bypasses worker')
    for src, name, cap, stack in (
        (air, 'listen_thread', 'SPIRAM', 'CONN_STACK_SIZE'),
        (air, 'start_pdf_worker', 'SPIRAM', 'PDF_STACK_SIZE'),
        (rp, 'rp_run_pdf', 'SPIRAM', 'RP_PDF_STACK_SIZE'),
        (esp, 'web_http', 'INTERNAL', '12*1024'),
        (ota, 'web_ota_http', 'INTERNAL', '8*1024'),
    ):
        body = re.sub(r'//[^\n]*|/\*.*?\*/', '', function(src, name), flags=re.S)
        body = re.sub(r'#ifdef PRINTSERVER_QEMU_SELFTEST\b.*?#endif', '', body, flags=re.S)
        body = re.sub(r'\s+', '', body)
        require(re.findall(r'stack_alloc_caps=([^;]+);', body) == [f'MALLOC_CAP_{cap}|MALLOC_CAP_8BIT'],
                f'{name}: stack must use {cap}')
        require(0 <= body.find('esp_pthread_set_cfg(') < body.find('pthread_create(')
                and f'pthread_attr_setstacksize(&attr,{stack})' in body, f'{name}: check stack policy before pthread_create')
    require('http_touches_flash(path)' in function(esp, 'web_http'), 'flash dispatch bypassed')
    cloud = (ROOT / 'src/cloud_control.c').read_text('utf8')
    calls = re.findall(r'xTaskCreate\w*\(\s*worker\s*,\s*"cloud"[^;]*?\)', cloud)
    require(calls and all('MALLOC_CAP_INTERNAL' in c and 'CLOUD_WORKER_STACK' in c for c in calls),
            'every cloud worker must use an internal stack')
    pfw = (ROOT / 'src/printer_fw_store.c').read_text('utf8')
    pfw_stack = re.search(r'^#define\s+PFW_SUPERVISOR_STACK\s+\((\d+)\s*\*\s*1024\)', pfw, re.M)
    require(pfw_stack and 16 <= int(pfw_stack[1]) <= 20,
            'PFW_SUPERVISOR_STACK must be 16..20 KiB (mbedTLS + prn_fw flash writes)')
    pfw_calls = re.findall(r'xTaskCreate\w*\(\s*fw_supervisor\s*,\s*"fw_supervisor"[^;]*?\)', pfw)
    require(pfw_calls and all('MALLOC_CAP_INTERNAL' in c and 'PFW_SUPERVISOR_STACK' in c for c in pfw_calls),
            'fw_supervisor must use an internal stack of PFW_SUPERVISOR_STACK')
    remote_pal = (ROOT / 'components/oneprint_remote/src/pb_remote_esp32.c').read_text('utf8')
    for key in ('ESP_WSS_TASK_STACK', 'ESP_JOB_TASK_STACK'):
        m = re.search(r'^#define\s+' + key + r'\s+(\d+)u?\b', remote_pal, re.M)
        require(m and int(m[1]) >= 16384, f'{key} below 16384 bytes (mbedTLS handshake requires >= 16 KiB)')
    rec = (ROOT / 'src/recovery.c').read_text('utf8')
    identity = (ROOT / 'src/cloud_identity.h').read_text('utf8')
    recover_body = function(rec, 'recovery_clear_settings')
    cloud_clear = function(rec, 'clear_cloud_runtime')
    require('clear_cloud_runtime();' in recover_body and
            not re.search(r'nvs_open\(NS_CLOUD.*?nvs_erase_all\s*\(', recover_body, re.S),
            'recoverable reset must not erase cloud identity NVS wholesale')
    require('"sign_p256"' not in cloud_clear and '"sign_bound"' not in cloud_clear,
            'cloud runtime reset must preserve signing key and registration marker')
    require('"opd_dev"' in cloud_clear and '"drvpack"' in cloud_clear,
            'cloud runtime reset must clear OPD1 driver overrides')
    require('OnePrint signing identity v1:' in identity and 'identity_owner' in identity,
            'cloud signing key must be owned by the eFuse MAC')
    require('!has_bearer(&config)' not in identity.split('static bool open_signer', 1)[1].split('static bool registration_body', 1)[0],
            'cloud signer must not require bearer presence to reopen the hardware key')
    require('legacy_owner' in identity and 'preserving the private key bytes' in identity,
            'legacy cloud keys need in-place owner migration')
    require('clear_sign_bound();' in function(cloud, 'cloud_settings'),
            'credential rotation must clear sign_bound so re-registration sends Bearer')
    rec_calls = re.findall(r'xTaskCreate\w*\([^;]+', rec)
    require(len(rec_calls) >= 2 and all('MALLOC_CAP_INTERNAL' in c for c in rec_calls),
            'every recovery/factory-reset task must use an internal stack')
    fr_call = re.search(r'xTaskCreateWithCaps\(\s*factory_reset_task\s*,\s*"[^"]+"\s*,\s*(\d+)', rec)
    require(fr_call and int(fr_call[1]) >= 8192,
            'factory_reset_task stack must be >= 8192 bytes (NVS + partition erase)')
    for src, key, minimum in ((air, 'PDF_STACK_SIZE', 64), (esp, 'PSRAM_RESERVE', 768)):
        value = re.search(r'^#define\s+' + key + r'\s+\((\d+)\s*\*\s*1024\)', src, re.M)
        require(value and int(value[1]) >= minimum, f'{key} below {minimum} KiB or missing')


def layout(raw):
    require(len(raw) == 0xC00, 'bad partition table length')
    for index, expected in enumerate(PARTITIONS):
        magic, typ, sub, addr, size, name, flags = struct.unpack_from('<HBBII16sI', raw, 32 * index)
        require(magic == 0x50AA and not flags and
                (name.rstrip(b'\0').decode('ascii'), typ, sub, addr, size) == expected,
                f'wrong partition {expected[0]} at index {index}')
    end = 32 * len(PARTITIONS)
    require(raw[end:end+2] == b'\xeb\xeb' and raw[end+32:] == b'\xff' * (len(raw)-end-32),
            'unexpected extra partitions or missing ESP-IDF checksum record')
    require(raw[end+16:end+32] == hashlib.md5(raw[:end], usedforsecurity=False).digest(),
            'partition table checksum mismatch')


def profile(cache, variant):
    options = dict(re.findall(r'^(\w+):\w+=(.*)$', cache, re.M))
    require(options.get('IDF_TARGET') == 'esp32s3', 'wrong CMake target')
    require(options.get('PRINTSERVER_USBIP') == ('ON' if variant == 'usbip' else 'OFF'),
            f'wrong build variant, expected {variant}')
    for k, v in options.items():
        if k.startswith('PRINTSERVER_QEMU') or k in ('PRINTSERVER_USBIP_IMPORT', 'PRINTSERVER_HEAP_DIAG',
                                                     'PRINTSERVER_PTHREAD_DIAG', 'PRINTSERVER_EMBED_HP1020_FW'):
            require(v.upper() in ('', '0', 'OFF', 'FALSE', 'NO'), f'{k} enabled in a hardware release build')


def app_version(app):
    require(4096 <= len(app) <= SLOT and app[0] == 0xE9 and app[12:14] == b'\x09\x00'
            and app[23] == 1 and app[288:305] == b'ESPPRINT/N16R8/1\0', 'wrong hardware image or OTA slot overflow')
    require(hashlib.sha256(app[:-32]).digest() == app[-32:], 'invalid image digest')
    version = app[48:80].rstrip(b'\0').decode('ascii')
    require(re.fullmatch(r'\d+\.\d+\.\d+(?:-[\w.-]+)?', version), 'invalid app version')
    return version


def check_build(build, variant, package=None, full=None):
    config((build / 'sdkconfig').read_text('utf8'))
    profile((build / 'CMakeCache.txt').read_text('utf8'), variant)
    args = (build / 'flash_args').read_text('utf8').split()
    require(args[:6] == '--flash-mode dio --flash-freq 80m --flash-size 16MB'.split(), 'unexpected flash parameters')
    require(len(args) == 6 + len(PARTS)*2 and
            {int(a, 0): f for a, f in zip(args[6::2], args[7::2])} == PARTS, 'unexpected flash offsets or files')
    blobs = {offset: (build / part).read_bytes() for offset, part in PARTS.items()}
    layout(blobs[0x8000])
    require(0 < len(blobs[0]) <= 0x8000 and blobs[0][0] == 0xE9, 'bad bootloader')
    require(blobs[0xf000] == b'\xff' * 8192, 'OTA metadata must be erased')
    app = blobs[0x20000]
    version = app_version(app)
    require(f'set(PROJECT_VER "{version}")' in (ROOT / 'CMakeLists.txt').read_text('utf8'), 'stale app version')
    if package:
        require(package.read_bytes()[140:] == app, f'{package.name} payload differs from {variant} build')
        import subprocess
        anchors = [ROOT / 'src/ota_public_key.inc']
        next_anchor = ROOT / 'src/ota_next_public_key.inc'
        if next_anchor.exists():
            anchors.append(next_anchor)
        subprocess.run([sys.executable, ROOT / 'tools/verify_ota.py', package, *anchors], check=True)
    if full:
        require(variant == 'normal', 'the public full image must use the normal build')
        expected = bytearray(b'\xff') * FLASH
        for offset, data in blobs.items():
            expected[offset:offset+len(data)] = data
        require(full.read_bytes() == expected, 'full image has wrong length, content, offsets or non-erased gaps')
    print(f'PASS N16R8 {variant} {version}: {len(app)}/{SLOT} bytes, app SHA256 {hashlib.sha256(app).hexdigest()}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path)
    parser.add_argument('--variant', choices=('normal', 'usbip'), default='normal')
    parser.add_argument('--package', type=Path)
    parser.add_argument('--full', type=Path)
    args = parser.parse_args()
    if (args.package or args.full) and not args.build:
        parser.error('--package and --full need --build')
    try:
        source_rules()
        if args.build:
            check_build(args.build, args.variant, args.package, args.full)
        else:
            print('PASS N16R8 defaults and worker placement')
    except (OSError, ValueError) as exc:
        sys.exit(f'FAIL N16R8: {exc}')
