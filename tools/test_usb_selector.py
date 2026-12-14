"""Exercise the production USB interface selector with synthetic descriptors."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
STUB = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
enum { USB_B_DESCRIPTOR_TYPE_INTERFACE=4, USB_B_DESCRIPTOR_TYPE_ENDPOINT=5,
 USB_CLASS_VENDOR=255, USB_CLASS_PRINTER=7, USB_BM_ATTRIBUTES_XFERTYPE_MASK=3,
 USB_BM_ATTRIBUTES_XFER_BULK=2, USB_BM_ATTRIBUTES_XFER_INT=3,
 USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK=128 };
typedef struct {
 int bDescriptorType,wTotalLength,bInterfaceClass,bInterfaceSubClass,
 bInterfaceProtocol,bInterfaceNumber,bAlternateSetting,bmAttributes,bEndpointAddress,wMaxPacketSize;
} usb_standard_desc_t;
typedef usb_standard_desc_t usb_config_desc_t, usb_intf_desc_t, usb_ep_desc_t;
static const usb_standard_desc_t *usb_parse_next_descriptor(
 const usb_standard_desc_t *d,int count,int *i) { return ++*i<count ? d+1 : NULL; }
static struct { int intf,protocol,alt,ep_out,ep_in,p_intr,p_intr_mps; } s_p;
"""
CASES = r"""
#define IF(n,c,p) {4,0,c,1,p,n}
#define EP(a) {.bDescriptorType=5,.bmAttributes=2,.bEndpointAddress=a}
#define PICK(x,capt) find_printer_interface(x,capt,capt)
int main(void) {
 usb_config_desc_t mixed[]={{0,6}, IF(0,255,0),EP(1),IF(1,7,2),EP(2),EP(130)};
 assert(PICK(mixed,true) && s_p.intf==1 && s_p.ep_in==130);
 usb_config_desc_t vendor[]={{0,4}, IF(0,255,0),EP(1),EP(129)};
 assert(!PICK(vendor,false));
 assert(PICK(vendor,true) && s_p.ep_in==129);
 vendor[0].wTotalLength=3;
 assert(!PICK(vendor,true));
 usb_config_desc_t both[]={{0,7}, IF(0,255,0),EP(1),EP(129),IF(1,7,2),EP(2),EP(130)};
 assert(PICK(both,true) && s_p.intf==1);
 usb_config_desc_t raw[]={{0,3},IF(0,7,1),EP(1)};
 assert(PICK(raw,false) && s_p.protocol==1 && !s_p.ep_in);
}
"""


class UsbSelector(unittest.TestCase):
    def test_selection(self):
        source = (ROOT / "src/usb_printer.c").read_text(encoding="utf8")
        selector = source[source.index("static int proto_rank("):
                          source.index("static bool find_ipp_usb_interface(")]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "selector.exe"
            subprocess.run(["gcc", "-std=c11", "-x", "c", "-", "-o", str(exe)],
                           input=STUB + selector + CASES, text=True, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
