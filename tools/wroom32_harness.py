"""Offline ESP32-WROOM-32 (4 MB Flash / 0 PSRAM / no-USB) checks."""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FLASH = 4 * 1024 * 1024
SLOT = 0x1F0000  # 1,984 KiB (2,031,616 B) per dual-OTA slot
PARTITIONS = [
    ("nvs",      1, 0x02, 0x009000, 0x005000),
    ("otadata",  1, 0x00, 0x00E000, 0x002000),
    ("ota_0",    0, 0x10, 0x010000, SLOT),
    ("ota_1",    0, 0x11, 0x200000, SLOT),
    ("phy_init", 1, 0x01, 0x3F0000, 0x001000),
    ("coredump", 1, 0x03, 0x3F1000, 0x00F000),
]
PARTS = {
    0x1000:  "bootloader/bootloader.bin",
    0x8000:  "partition_table/partition-table.bin",
    0xE000:  "ota_data_initial.bin",
    0x10000: "usb_host_probe.bin",
}
REQUIRED_Y = (
    "ESPTOOLPY_FLASHSIZE_4MB",
    "ESPTOOLPY_FLASHMODE_DIO",
    "PARTITION_TABLE_CUSTOM",
    "BOOTLOADER_APP_ROLLBACK_ENABLE",
    "COMPILER_OPTIMIZATION_SIZE",
    "BOOTLOADER_COMPILER_OPTIMIZATION_SIZE",
    "MBEDTLS_COMPILER_OPTIMIZATION_SIZE",
    "MBEDTLS_INTERNAL_MEM_ALLOC",
    "MBEDTLS_DYNAMIC_BUFFER",
    "MBEDTLS_CERTIFICATE_BUNDLE",
    "MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_CMN",
    "MBEDTLS_HARDWARE_AES",
    "MBEDTLS_HARDWARE_SHA",
    "MBEDTLS_HARDWARE_MPI",
)
FORBIDDEN_Y = (
    "SPIRAM",
    "BT_ENABLED",
    "MBEDTLS_EXTERNAL_MEM_ALLOC",
    "MBEDTLS_HARDWARE_GCM",
    "FREERTOS_TASK_CREATE_ALLOW_EXT_MEM",
    "ESPTOOLPY_FLASHSIZE_16MB",
)
PINS = ("STATUS_LED", "PRINT_BUTTON", "PRINT_BUTTON2", "USER_BUTTON", "OLED_SDA", "OLED_SCL")
OUTPUT_PINS = {"STATUS_LED", "OLED_SDA", "OLED_SCL"}
STUB_HEADERS = (
    "src/usb_printer.h",
    "components/airprint/include/usb_ipp_transport.h",
    "src/usbip_server.h",
    "src/printer_fw_store.h",
    "src/printer_fw_policy.h",
    "src/usb_diag.h",
)


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def check_config(text):
    cfg = dict(re.findall(r"^CONFIG_(\w+)=(.*)$", text, re.M))
    require(cfg.get("IDF_TARGET") == '"esp32"', 'CONFIG_IDF_TARGET="esp32" required')
    require(
        cfg.get("PARTITION_TABLE_CUSTOM_FILENAME") == '"partitions_wroom32_4mb.csv"',
        "wrong 4 MB partition table filename",
    )
    for key in REQUIRED_Y:
        require(cfg.get(key) == "y", f"CONFIG_{key}=y required")
    for key in FORBIDDEN_Y:
        require(cfg.get(key) != "y", f"CONFIG_{key}=y forbidden on ESP32-WROOM-32")

    assigned = {}
    for key in PINS:
        pin = int(cfg.get(key + "_GPIO", -2))
        if pin == -1 and key in ("STATUS_LED", "PRINT_BUTTON2", "USER_BUTTON"):
            continue
        require(0 <= pin <= 39, f"{key} GPIO{pin} out of ESP32 GPIO0..39 range")
        require(pin not in range(6, 12), f"{key} GPIO{pin} reserved for internal SPI flash (GPIO6..11)")
        if key in OUTPUT_PINS:
            require(pin not in range(34, 40), f"{key} GPIO{pin} is input-only (GPIO34..39)")
        require(pin not in assigned, f"{key} conflicts with {assigned.get(pin)} on GPIO{pin}")
        assigned[pin] = key


def check_layout_bytes(raw):
    require(len(raw) == 0xC00, "bad binary partition table length")
    for index, expected in enumerate(PARTITIONS):
        magic, typ, sub, addr, size, name, flags = struct.unpack_from("<HBBII16sI", raw, 32 * index)
        require(
            magic == 0x50AA
            and not flags
            and (name.rstrip(b"\0").decode("ascii"), typ, sub, addr, size) == expected,
            f"wrong partition {expected[0]} at index {index}",
        )
    require(PARTITIONS[-1][3] + PARTITIONS[-1][4] <= FLASH, "partition table overflows 4 MB flash")
    end = 32 * len(PARTITIONS)
    require(
        raw[end : end + 2] == b"\xeb\xeb" and raw[end + 32 :] == b"\xff" * (len(raw) - end - 32),
        "unexpected extra partitions or missing ESP-IDF checksum record",
    )
    require(
        raw[end + 16 : end + 32] == hashlib.md5(raw[:end], usedforsecurity=False).digest(),
        "partition table MD5 checksum mismatch",
    )


def find_idf_path():
    env = os.environ.get("IDF_PATH")
    if env and Path(env).is_dir():
        return Path(env)
    sibling = ROOT.parent / "esp-idf"
    if sibling.is_dir():
        return sibling
    return None


def check_partition_csv():
    csv_path = ROOT / "partitions_wroom32_4mb.csv"
    require(csv_path.is_file(), "missing partitions_wroom32_4mb.csv")
    idf = find_idf_path()
    if idf:
        gen = idf / "components/partition_table/gen_esp32part.py"
        if gen.is_file():
            with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tmp:
                bin_path = Path(tmp.name)
            try:
                subprocess.run(
                    [
                        sys.executable,
                        str(gen),
                        "--verify",
                        "--flash-size",
                        "4MB",
                        "--quiet",
                        str(csv_path),
                        str(bin_path),
                    ],
                    check=True,
                )
                check_layout_bytes(bin_path.read_bytes())
                return
            finally:
                bin_path.unlink(missing_ok=True)
    # Fallback CSV parser check when ESP-IDF tree is absent
    rows = []
    for line in csv_path.read_text("utf8").splitlines():
        s = line.split("#", 1)[0].strip()
        if s:
            parts = [p.strip() for p in s.split(",")]
            rows.append((parts[0], int(parts[3], 0), int(parts[4], 0)))
    expected = [(n, off, sz) for (n, _, _, off, sz) in PARTITIONS]
    require(rows == expected, f"CSV partitions {rows} != expected {expected}")


def check_manifests():
    src_yml = (ROOT / "src/idf_component.yml").read_text("utf8")
    pdf_yml = (ROOT / "components/pdf/idf_component.yml").read_text("utf8")
    require(
        re.search(r"espressif/usb:\s*\n(?:.*\n)*?\s*rules:\s*\n\s*-\s*if:\s*\"[^\"]*esp32s3", src_yml)
        and not re.search(r"target\s+in\s*\[[^\]]*\besp32\b(?![a-z0-9])", src_yml),
        "src/idf_component.yml must gate espressif/usb away from esp32",
    )
    require(
        'if: "target != esp32"' in pdf_yml or "target != esp32" in pdf_yml,
        "components/pdf/idf_component.yml must exclude espressif/freetype on esp32",
    )


def extract_decls(header_text):
    clean = re.sub(r"//[^\n]*|/\*.*?\*/", "", header_text, flags=re.S)
    clean = re.sub(r"#ifdef\s+PRINTSERVER_QEMU_\w+\b.*?#endif", "", clean, flags=re.S)
    clean = re.sub(r"#[^\n]*", "", clean)
    clean = re.sub(r"typedef\s+struct\s*\{.*?\}\s*\w+\s*;", "", clean, flags=re.S)
    clean = re.sub(r"typedef\s+enum\s*\{.*?\}\s*\w+\s*;", "", clean, flags=re.S)
    clean = re.sub(r"typedef\s+[^;]+;", "", clean, flags=re.S)
    names = set()
    for m in re.finditer(r"\b([a-z_][a-z0-9_]*)\s*\([^;{}]*\)\s*;", clean, flags=re.I):
        fn = m.group(1)
        if fn not in {"if", "while", "for", "switch", "return"}:
            names.add(fn)
    return names


def find_gcc():
    gcc = shutil.which("gcc")
    if gcc:
        return gcc
    for base in [Path.home(), *ROOT.parents]:
        winget = (
            base
            / "AppData/Local/Microsoft/WinGet/Packages"
            / "BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe"
            / "mingw64/bin/gcc.exe"
        )
        if winget.is_file():
            return str(winget)
    return None


def check_usb_stub():
    stub_path = ROOT / "src/usb_stub.c"
    require(stub_path.is_file(), "missing src/usb_stub.c")
    stub_clean = re.sub(r"//[^\n]*|/\*.*?\*/", "", stub_path.read_text("utf8"), flags=re.S)
    defined = set(re.findall(r"\b([a-z_][a-z0-9_]*)\s*\([^;{}]*\)\s*\{", stub_clean, flags=re.I))

    expected = set()
    for rel in STUB_HEADERS:
        hdr = ROOT / rel
        require(hdr.is_file(), f"missing header {rel}")
        expected |= extract_decls(hdr.read_text("utf8"))

    missing = sorted(expected - defined)
    require(not missing, f"src/usb_stub.c missing stub definitions: {', '.join(missing)}")

    gcc = find_gcc()
    if gcc:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            (tmp_dir / "esp_err.h").write_text(
                "#pragma once\n"
                "typedef int esp_err_t;\n"
                "#define ESP_OK 0\n"
                "#define ESP_FAIL (-1)\n"
                "#define ESP_ERR_NOT_SUPPORTED 0x106\n",
                encoding="utf8",
            )
            (tmp_dir / "freertos").mkdir(exist_ok=True)
            (tmp_dir / "freertos/FreeRTOS.h").write_text(
                "#pragma once\n#include <stdint.h>\ntypedef uint32_t TickType_t;\ntypedef int portMUX_TYPE;\n",
                encoding="utf8",
            )
            if os.name == "nt":
                (tmp_dir / "sys").mkdir(exist_ok=True)
                (tmp_dir / "sys/socket.h").write_text(
                    "#pragma once\ntypedef int socklen_t;\nstruct sockaddr { unsigned short sa_family; };\n",
                    encoding="utf8",
                )
            runner = tmp_dir / "test_stub.c"
            runner.write_text(
                '#include <assert.h>\n'
                '#include <stdio.h>\n'
                '#include <stdlib.h>\n'
                '#include <string.h>\n'
                '#include "usb_printer.h"\n'
                '#include "usbip_server.h"\n'
                '#include "usb_diag.h"\n'
                '#include "printer_target.h"\n'
                'static bool s_net_cfg = false;\n'
                'static printer_driver_t s_drv = { .id = "generic-pcl5e", .make_model = "Generic PCL5e" };\n'
                'bool net_printer_configured(void) { return s_net_cfg; }\n'
                'const printer_driver_t *printer_target_driver(void) { return s_net_cfg ? &s_drv : NULL; }\n'
                'void printer_target_get(printer_target_config_t *out) {\n'
                '    memset(out, 0, sizeof(*out));\n'
                '    out->mode = PRINTER_TARGET_NET;\n'
                '    out->port = 9100;\n'
                '    if (s_net_cfg) strcpy(out->host, "192.168.1.50");\n'
                '    strcpy(out->driver_id, "generic-pcl5e");\n'
                '}\n'
                'void airprint_http_close_after_response(airprint_http_t *h) { (void)h; }\n'
                'void airprint_http_send(airprint_http_t *h, const char *s, const char *ct, const void *b, size_t n) { (void)h;(void)s;(void)ct;(void)b;(void)n; }\n'
                'void airprint_http_send_ex(airprint_http_t *h, const char *s, const char *ct, const char *eh, const void *b, size_t n) { (void)h;(void)s;(void)ct;(void)eh;(void)b;(void)n; }\n'
                'int main(void) {\n'
                '    char ubuf[256];\n'
                '    int un = usbip_status_json(NULL, ubuf, sizeof(ubuf));\n'
                '    assert(un > 0);\n'
                '    printf("USBIP:%s\\n", ubuf);\n'
                '    s_net_cfg = false;\n'
                '    char *d0 = usb_diag_json();\n'
                '    assert(d0 != NULL);\n'
                '    printf("DIAG0:%s\\n", d0);\n'
                '    free(d0);\n'
                '    s_net_cfg = true;\n'
                '    char *d1 = usb_diag_json();\n'
                '    assert(d1 != NULL);\n'
                '    printf("DIAG1:%s\\n", d1);\n'
                '    free(d1);\n'
                '    return 0;\n'
                '}\n',
                encoding="utf8",
            )
            exe = tmp_dir / ("test_stub.exe" if os.name == "nt" else "test_stub")
            subprocess.run(
                [
                    gcc,
                    "-std=gnu11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-DPRINTSERVER_NO_USB=1",
                    f"-I{tmp_dir}",
                    f"-I{ROOT / 'src'}",
                    f"-I{ROOT / 'components/airprint/include'}",
                    f"-I{ROOT / 'components/printers/include'}",
                    f"-I{ROOT / 'components/scanner/include'}",
                    str(runner),
                    str(stub_path),
                    "-o",
                    str(exe),
                ],
                check=True,
            )
            out = subprocess.check_output([str(exe)]).decode("utf8").splitlines()
            vals = dict(line.split(":", 1) for line in out)
            usbip = json.loads(vals["USBIP"])
            require(
                usbip.get("supported") is False
                and usbip.get("state") == "disabled"
                and usbip.get("listening") is False
                and usbip.get("port") == 3240
                and bool(re.fullmatch(r"\d{1,3}-\d{1,3}", str(usbip.get("busid", "")))),
                "usbip_status_json failed parseUsbIpStatus contract",
            )
            diag_keys = {"capacity", "overwritten", "claimed", "vid", "pid", "driver", "events"}
            d0 = json.loads(vals["DIAG0"])
            d1 = json.loads(vals["DIAG1"])
            require(
                set(d0.keys()) == diag_keys and d0["claimed"] is False and d0["vid"] == 0 and d0["driver"] == "",
                "usb_diag_json unconfigured snapshot violated 7-key cloud contract",
            )
            require(
                set(d1.keys()) == diag_keys
                and d1["claimed"] is True
                and d1["vid"] == 0xFFFE
                and d1["pid"] == 9100
                and d1["driver"] == "generic-pcl5e",
                "usb_diag_json configured snapshot violated 7-key cloud contract",
            )


def check_capt_evidence():
    evidence = json.loads((ROOT / "docs/capt-evidence.json").read_text("utf8"))
    files = evidence.get("protected_files") or evidence.get("files") or {}
    for rel, meta in files.items():
        expected_sha = meta["sha256"] if isinstance(meta, dict) else meta
        actual_sha = hashlib.sha256((ROOT / rel).read_bytes()).hexdigest()
        require(actual_sha == expected_sha, f"protected CAPT file modified: {rel}")


def check_sources():
    check_config((ROOT / "sdkconfig.defaults.wroom32").read_text("utf8"))
    check_partition_csv()
    check_manifests()
    check_usb_stub()
    check_capt_evidence()

    top_cmake = (ROOT / "CMakeLists.txt").read_text("utf8")
    require("PRINTSERVER_NO_USB=1" in top_cmake, "CMakeLists.txt missing PRINTSERVER_NO_USB=1")
    air_cmake = (ROOT / "components/airprint/CMakeLists.txt").read_text("utf8")
    require("AIRPRINT_NO_PDF=1" in air_cmake, "airprint/CMakeLists.txt missing AIRPRINT_NO_PDF=1")
    remote_cmake = (ROOT / "components/oneprint_remote/CMakeLists.txt").read_text("utf8")
    require("PB_REMOTE_NO_PSRAM=1" in remote_cmake, "oneprint_remote missing PB_REMOTE_NO_PSRAM=1")

    ota = (ROOT / "src/web_ota.c").read_text("utf8")
    require('"ESPPRINT/WROOM32/1"' in ota and "ESP_CHIP_ID_ESP32" in ota, "web_ota.c missing WROOM32 profile")

    cloud = (ROOT / "src/cloud_control.c").read_text("utf8")
    require('"esp32-wroom-32"' in cloud and "CLOUD_ALLOWS_TARGET()" in cloud, "cloud_control.c missing WROOM32 target routing")

    led = (ROOT / "src/status_led.c").read_text("utf8")
    require("STATUS_LED_SIMPLE_GPIO" in led, "status_led.c missing monochrome GPIO LED driver")

    stub = (ROOT / "src/usb_stub.c").read_text("utf8")
    require(
        '\\"capacity\\":0' in stub and '\\"overwritten\\":0' in stub and '\\"claimed\\":' in stub,
        "usb_stub.c usb_diag_json must emit 7-key diagnostics object",
    )
    require(
        '\\"state\\":\\"disabled\\"' in stub and '\\"busid\\":\\"1-1\\"' in stub,
        "usb_stub.c usbip_status_json must match frontend parseUsbIpStatus contract",
    )

    scan_tgt = (ROOT / "components/scanner/scan_target.c").read_text("utf8")
    require(
        "PRINTSERVER_NO_USB" in scan_tgt and "SCAN_TARGET_NET" in scan_tgt,
        "scan_target.c missing PRINTSERVER_NO_USB network default",
    )

    sign_ps1 = (ROOT / "tools/sign_ota.ps1").read_text("utf8")
    require("ESPPRINT/WROOM32/1" in sign_ps1, "tools/sign_ota.ps1 missing ESPPRINT/WROOM32/1 support")

    pio = (ROOT / "platformio.ini").read_text("utf8")
    require("[env:esp32-wroom-32]" in pio, "platformio.ini missing [env:esp32-wroom-32]")


def check_profile(cache):
    options = dict(re.findall(r"^(\w+):\w+=(.*)$", cache, re.M))
    require(options.get("IDF_TARGET") == "esp32", "wrong CMake target, expected esp32")
    require(options.get("PRINTSERVER_USBIP", "OFF").upper() in ("", "0", "OFF", "FALSE", "NO"), "PRINTSERVER_USBIP must be OFF on esp32")


def check_app_image(app):
    # ESP_CHIP_ID_ESP32 == 0x0000 at bytes 12..14
    require(
        4096 <= len(app) <= SLOT
        and app[0] == 0xE9
        and app[12:14] == b"\x00\x00"
        and app[23] == 1
        and app[288:307] == b"ESPPRINT/WROOM32/1\0",
        f"wrong ESP32-WROOM-32 image header or OTA slot overflow ({len(app)}/{SLOT} B)",
    )
    require(hashlib.sha256(app[:-32]).digest() == app[-32:], "invalid image SHA-256 digest")
    version = app[48:80].rstrip(b"\0").decode("ascii")
    require(re.fullmatch(r"\d+\.\d+\.\d+(?:-[\w.-]+)?", version), "invalid app version")
    return version


def check_build(build, package=None, full=None):
    check_config((build / "sdkconfig").read_text("utf8"))
    check_profile((build / "CMakeCache.txt").read_text("utf8"))
    args = (build / "flash_args").read_text("utf8").split()
    require(
        args[:2] == ["--flash-mode", "dio"] and args[4:6] == ["--flash-size", "4MB"],
        f"unexpected flash parameters: {args[:6]}",
    )
    require(
        len(args) == 6 + len(PARTS) * 2
        and {int(a, 0): f for a, f in zip(args[6::2], args[7::2])} == PARTS,
        "unexpected flash offsets or files",
    )
    blobs = {offset: (build / part).read_bytes() for offset, part in PARTS.items()}
    check_layout_bytes(blobs[0x8000])
    require(0 < len(blobs[0x1000]) <= 0x7000 and blobs[0x1000][0] == 0xE9, "bad ESP32 bootloader at 0x1000")
    require(blobs[0xE000] == b"\xff" * 8192, "initial otadata must be erased")
    app = blobs[0x10000]
    version = check_app_image(app)
    require(f'set(PROJECT_VER "{version}")' in (ROOT / "CMakeLists.txt").read_text("utf8"), "stale app version")
    if package:
        require(package.read_bytes()[140:] == app, f"{package.name} payload differs from build")
        subprocess.run(
            [sys.executable, str(ROOT / "tools/verify_ota.py"), str(package), str(ROOT / "src/ota_public_key.inc")],
            check=True,
        )
    if full:
        expected = bytearray(b"\xff") * FLASH
        for offset, data in blobs.items():
            expected[offset : offset + len(data)] = data
        require(full.read_bytes() == expected, "full 4MB image mismatch")
    print(f"PASS WROOM32 {version}: {len(app)}/{SLOT} bytes ({len(app)*100.0/SLOT:.1f}% slot), SHA256 {hashlib.sha256(app).hexdigest()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path)
    parser.add_argument("--package", type=Path)
    parser.add_argument("--full", type=Path)
    args = parser.parse_args()
    if (args.package or args.full) and not args.build:
        parser.error("--package and --full need --build")
    try:
        check_sources()
        if args.build:
            check_build(args.build, args.package, args.full)
        else:
            print(f"PASS WROOM32 4MB partition table, Kconfig, manifests, usb_stub symbols/compile, and target gates (slot={SLOT // 1024} KiB)")
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(f"FAIL WROOM32: {exc}")
