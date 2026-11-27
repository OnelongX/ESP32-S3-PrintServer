"""Optional external regression: replay the publicly released DCP-1510 color fixtures only.
Usage: python tools/replay_brother_reference.py PATH_TO_brother_scan_host
No USB, no private device data, no images written to disk. Geometry is synthetic.
"""
import re
import struct
import subprocess
import sys
from urllib.request import urlopen

ROOT = ('https://raw.githubusercontent.com/dmikushin/brscan/'
        '8e0cd8f003f70e4437ca74d387fe358492157ae4/tests/data/')
for dpi, size, width, rows in [(200,11410881,1648,2290),(300,25695933,2480,3436)]:
    with urlopen(ROOT+f'dcp1510_a4_color_{dpi}dpi.bin', timeout=30) as r:
        data = r.read(size+1)
    assert len(data)==size
    stream=bytearray(); pos=0
    while pos<len(data):
        n,=struct.unpack_from('<i',data,pos);pos+=4
        if n>0:
            assert n<=len(data)-pos
            stream.extend(data[pos:pos+n]);pos+=n
    # These pinned fixtures include 62 pre-raster bytes; no header hunting.
    assert stream[62:65]==b'\x44\x07\x00'
    # Replay reported maxima, not the known output row count as the bed height.
    geom=re.search(rb'(\d+),(\d+),2,(\d+),(\d+),(\d+),(\d+),\x00$',stream[:62]);assert geom
    xdpi,ydpi,_,max_w,mm,max_h=map(int,geom.groups());assert xdpi==ydpi==dpi and max_h==rows+1
    subprocess.run([sys.argv[1],'--replay',*map(str,(width,rows,dpi,max_w,max_h,mm))],input=stream[62:],check=True)
