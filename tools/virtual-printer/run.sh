#!/bin/sh
# Virtual HP LaserJet 1020 gadget: cold-boot sihp upload, then a printable state.
# Run on a gadget-capable Linux board (Raspberry Pi Zero/4 in peripheral mode).
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
GADGET=/sys/kernel/config/usb_gadget/hp1020
FFS_DIR=/dev/ffs-hp1020
UDC=$(ls /sys/class/udc 2>/dev/null | head -1)
[ -n "$UDC" ] || { echo "no UDC: enable dwc2 peripheral mode (dtoverlay=dwc2,dr_mode=peripheral)"; exit 1; }
[ -x "$HERE/hp1020-ffs" ] || { echo "build first: cc -O2 -Wall -o hp1020-ffs hp1020-ffs.c"; exit 1; }

teardown() {
    [ -w "$GADGET/UDC" ] && echo "" > "$GADGET/UDC" 2>/dev/null || true
    mountpoint -q "$FFS_DIR" && umount "$FFS_DIR" 2>/dev/null || true
    rm -rf "$GADGET"
}
trap teardown EXIT INT TERM

setup_gadget() {
    modprobe libcomposite
    mkdir -p "$GADGET"
    echo 0x03f0 > "$GADGET/idVendor"
    echo 0x2b17 > "$GADGET/idProduct"
    echo 0x0110 > "$GADGET/bcdUSB"
    echo 0x0100 > "$GADGET/bcdDevice"
    mkdir -p "$GADGET/strings/0x409"
    echo "HP" > "$GADGET/strings/0x409/manufacturer"
    echo "HP LaserJet 1020" > "$GADGET/strings/0x409/product"
    echo "0000000001" > "$GADGET/strings/0x409/serialnumber"
    mkdir -p "$GADGET/configs/c.1"
    echo "HP LaserJet 1020" > "$GADGET/configs/c.1/strings/0x409/configuration" 2>/dev/null || mkdir -p "$GADGET/configs/c.1/strings/0x409"
    mkdir -p "$GADGET/functions/ffs.usb0"
    ln -s "$GADGET/functions/ffs.usb0" "$GADGET/configs/c.1/ffs.usb0"
    mkdir -p "$FFS_DIR"
    mount -t functionfs ffs "$FFS_DIR"
    echo "$UDC" > "$GADGET/UDC"
    sleep 1
}

echo "== cold: IEEE-1284 id without FWVER"
setup_gadget
rm -f /tmp/hp1020-uploaded
rc=0
"$HERE/hp1020-ffs" "$FFS_DIR" cold /tmp/hp1020-cold.bin || rc=$?

if [ "$rc" -eq 10 ] && [ -f /tmp/hp1020-uploaded ]; then
    echo "== sihp payload received: rebinding as a loaded printer"
    teardown
    trap - EXIT INT TERM
    trap teardown EXIT INT TERM
    setup_gadget
    "$HERE/hp1020-ffs" "$FFS_DIR" loaded /tmp/hp1020-print.bin || true
    echo "== capture written: /tmp/hp1020-print.bin"
    echo "   decode with: python3 tools/bjl_decode.py /tmp/hp1020-print.bin"
else
    echo "== no sihp payload (cold capture: /tmp/hp1020-cold.bin)"
fi
