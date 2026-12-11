#!/bin/sh
# Virtual Canon LBP3000 (CAPT) gadget — skeleton.
# Presents 04a9:266a with a vendor-specific interface; the daemon implements the
# QEMU fixture's command/reply state machine and captures raster blocks.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
GADGET=/sys/kernel/config/usb_gadget/lbp3000
FFS_DIR=/dev/ffs-lbp3000
UDC=$(ls /sys/class/udc 2>/dev/null | head -1)
[ -n "$UDC" ] || { echo "no UDC: enable peripheral mode"; exit 1; }
[ -x "$HERE/capt-ffs" ] || { echo "build first: cc -O2 -Wall -o capt-ffs capt-ffs.c"; exit 1; }

teardown() {
    [ -w "$GADGET/UDC" ] && echo "" > "$GADGET/UDC" 2>/dev/null || true
    mountpoint -q "$FFS_DIR" && umount "$FFS_DIR" 2>/dev/null || true
    rm -rf "$GADGET"
}
trap teardown EXIT INT TERM

modprobe libcomposite
mkdir -p "$GADGET"
echo 0x04a9 > "$GADGET/idVendor"
echo 0x266a > "$GADGET/idProduct"
echo 0x0110 > "$GADGET/bcdUSB"
mkdir -p "$GADGET/strings/0x409" "$GADGET/configs/c.1/strings/0x409"
echo "Canon" > "$GADGET/strings/0x409/manufacturer"
echo "LBP3000" > "$GADGET/strings/0x409/product"
echo "0000000001" > "$GADGET/strings/0x409/serialnumber"
echo "CAPT" > "$GADGET/configs/c.1/strings/0x409/configuration"
mkdir -p "$GADGET/functions/ffs.usb0"
ln -s "$GADGET/functions/ffs.usb0" "$GADGET/configs/c.1/ffs.usb0"
mkdir -p "$FFS_DIR"
mount -t functionfs ffs "$FFS_DIR"
echo "$UDC" > "$GADGET/UDC"
sleep 1

echo "== CAPT peer running; capture: /tmp/lbp3000-raster.bin"
"$HERE/capt-ffs" "$FFS_DIR" /tmp/lbp3000-raster.bin
echo "== decode: python3 tools/lbp3000_raster_verify.py /tmp/lbp3000-raster.bin"
