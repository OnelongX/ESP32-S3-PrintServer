"""Decode LQ-630K output independently and compare physical pin coordinates."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r"""
#include "printer_driver.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>
extern const printer_driver_t epson_lq630k_driver;
static int sink(void *ctx, const uint8_t *data, size_t n) {
    return fwrite(data,1,n,ctx)==n ? 0 : -1;
}
int main(int argc, char **argv) {
    FILE *f=fopen(argv[1],"wb");
    assert(f);
    const printer_driver_t *d=&epson_lq630k_driver;
    printer_io_t io={.ctx=f,.write=sink};
    assert(!d->test_page(d,&io,180,NULL));
    const int resolutions[] = {180,300,600};
    for(int i=0;i<3;i++) {
        int dpi=resolutions[i];
        void *job=d->job_begin(d,&io,dpi,0);
        assert(job);
        for(int bpp=1;bpp<=3;bpp+=2) {
            int w=(2100*dpi+127)/254,h=(2970*dpi+127)/254;
            assert(!d->page_begin(job,w,h,bpp));
            uint8_t row[15000];
            for(int y=0;y<h;y++) {
                int r=y*180/dpi-71;
                int x=r==0?0:r==23?3:r==24?4:r==79?9:r==1979?1439:-1;
                if(x>=0) {
                    memset(row,255,w*bpp);
                    memset(row+bpp*(((24+x)*dpi+179)/180),0,bpp);
                }
                assert(!d->page_line(job,y,x<0?NULL:row));
            }
            assert(!d->page_end(job));
        }
        assert(!d->job_end(job));
    }
    return fclose(f);
}
"""


def decode(data):
    pages = []
    while data:
        assert data.startswith(b'\x1b@\x1b3\x18')
        data = data[5:]
        y = 0
        dots = set()
        while data[0] != 12:
            if data[0] == 10:
                data = data[1:]
                y += 24
                continue
            assert data[:3] == b'\x1b*\x27'
            width = int.from_bytes(data[3:5], 'little')
            assert 0 < width <= 1440
            for i, pins in enumerate(data[5:5+3*width]):
                if pins:
                    for bit in range(8):
                        if pins & (128 >> bit):
                            dots.add((i//3, y + 8*(i%3) + bit))
            assert data[5+3*width] == 13
            data = data[6+3*width:]
        pages.append(dots)
        data = data[1:]
    return pages


class LqRaster(unittest.TestCase):
    def test_pages(self):
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / 'lq.exe'
            out = Path(folder) / 'pages.prn'
            subprocess.run(['gcc', '-std=c11', '-Icomponents/airprint/include',
                            'components/printers/epson_lq630k.c', '-x', 'c', '-', '-o', str(exe)],
                           input=HARNESS, text=True, cwd=ROOT, check=True)
            subprocess.run([str(exe), str(out)], check=True, timeout=15)
            pages = decode(out.read_bytes())
            self.assertEqual(len(pages), 7)
            self.assertEqual(pages[0], {(x,y) for x in range(1440) for y in range(240)
                                        if x in (0,1439) or y in (0,239) or x%240 == y})
            for dots in pages[1:]:
                self.assertEqual(dots, {(0,0),(3,23),(4,24),(9,79),(1439,1979)})


if __name__ == '__main__':
    unittest.main()
