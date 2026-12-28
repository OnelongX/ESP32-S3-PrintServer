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
enum { BROTHER_SCAN_INTERFACE=1 };
static struct { int intf,protocol,alt,ep_out,ep_in,p_intr,p_intr_mps;
 int scan_intf,scan_ep_in,scan_ep_out,scan_ep_intr,scan_mps,scan_intr_mps; } s_p;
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


VENDOR_CASES = r"""
#define IFV(n,c,p,a) {4,0,c,1,p,n,a}
#define EPV(a) {.bDescriptorType=5,.bmAttributes=2,.bEndpointAddress=a}
int main(void) {
 uint8_t i=9,a=9,o=9,n=9;
 usb_config_desc_t v[]={{0,6}, IFV(0,255,0,0),EPV(1),EPV(130),IFV(1,7,1,0),EPV(2)};
 assert(find_vendor_ipp_interface(v,false,&i,&a,&o,&n) && i==0 && a==0 && o==1 && n==130);
 usb_config_desc_t one[]={{0,3}, IFV(0,255,0,0),EPV(1)};
 assert(!find_vendor_ipp_interface(one,false,&i,&a,&o,&n));
 usb_config_desc_t alt[]={{0,4}, IFV(0,255,0,1),EPV(1),EPV(129)};
 assert(!find_vendor_ipp_interface(alt,false,&i,&a,&o,&n));
 usb_config_desc_t std[]={{0,4}, IFV(0,7,4,0),EPV(1),EPV(129)};
 assert(!find_vendor_ipp_interface(std,false,&i,&a,&o,&n));
 // Reordered DeskJet descriptors. A scanner pair must never take the IPP job.
 #define HPIF(num,sub,proto) {4,0,255,sub,proto,num,0}
 #define HPEP(addr) {.bDescriptorType=5,.bmAttributes=2,.bEndpointAddress=addr,.wMaxPacketSize=64}
 usb_config_desc_t hp[]={{0,10},HPIF(2,4,1),HPEP(4),HPEP(0x85),
                         HPIF(0,0xcc,0),HPEP(1),HPEP(0x82),HPIF(3,4,1),HPEP(10),HPEP(0x8b)};
 assert(find_vendor_ipp_interface(hp,true,&i,&a,&o,&n) && i==0 && o==1 && n==0x82);
 s_p.intf=i;
 assert(find_scanner_interface(hp,false,true) && s_p.scan_intf==2 && s_p.scan_ep_in==0x85);
 hp[1].bInterfaceProtocol=2;
 assert(find_scanner_interface(hp,false,true) && s_p.scan_intf==3);
 hp[0].wTotalLength=7;
 assert(!find_scanner_interface(hp,false,true));
 hp[4].bInterfaceSubClass=4;
 assert(!find_vendor_ipp_interface(hp,true,&i,&a,&o,&n));
}
"""


class UsbSelector(unittest.TestCase):
    def test_standard_ipp_requires_both_bulk_endpoints_on_one_interface(self):
        source = (ROOT / "src/usb_printer.c").read_text(encoding="utf8")
        selector = source[source.index("static bool find_ipp_usb_interface("):
                          source.index("static bool find_vendor_ipp_interface(")]
        cases = r"""
#define IFACE(n,c,p) {4,0,c,1,p,n,0}
#define BULK(ep) {5,0,0,0,0,0,0,2,ep,64}
int main(void) {
 uint8_t i,a,o,n;
 // G3030 field endpoints, synthetic 7/1/4 descriptor and legacy raw interface.
 usb_config_desc_t cfg[]={{0,7},IFACE(0,7,2),BULK(1),BULK(129),IFACE(2,7,4),BULK(12),BULK(141)};
 assert(find_ipp_usb_interface(cfg,&i,&a,&o,&n));
 assert(i==2 && a==0 && o==12 && n==141);
 cfg[4].bInterfaceProtocol=2;
 assert(!find_ipp_usb_interface(cfg,&i,&a,&o,&n));
 cfg[4].bInterfaceProtocol=4;
 cfg[6].bmAttributes=3;
 assert(!find_ipp_usb_interface(cfg,&i,&a,&o,&n));
 usb_config_desc_t split[]={{0,5},IFACE(1,7,4),BULK(12),IFACE(2,7,4),BULK(141)};
 assert(!find_ipp_usb_interface(split,&i,&a,&o,&n));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "standard.exe"
            subprocess.run(["gcc", "-std=c11", "-x", "c", "-", "-o", str(exe)],
                           input=STUB + selector + cases, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    def test_selection(self):
        source = (ROOT / "src/usb_printer.c").read_text(encoding="utf8")
        selector = source[source.index("static int proto_rank("):
                          source.index("static bool find_ipp_usb_interface(")]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "selector.exe"
            subprocess.run(["gcc", "-std=c11", "-x", "c", "-", "-o", str(exe)],
                           input=STUB + selector + CASES, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    def test_vendor_selection(self):
        source = (ROOT / "src/usb_printer.c").read_text(encoding="utf8")
        selector = source[source.index("static bool find_vendor_ipp_interface("):
                          source.index("static void log_interfaces(")]
        selector += source[source.index("static bool find_scanner_interface("):
                           source.index("static esp_err_t read_printer_id(")]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "vendor.exe"
            subprocess.run(["gcc", "-std=c11", "-x", "c", "-", "-o", str(exe)],
                           input=STUB + selector + VENDOR_CASES, text=True, check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
