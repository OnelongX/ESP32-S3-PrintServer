"""Loopback-only tests. Run after building tests/server on Linux."""
from pathlib import Path
import socket, http.client, tempfile, time
import subprocess,struct,hashlib
def page(dpi,variant):
 w,h=2480*dpi//300,3508*dpi//300
 hdr=bytearray(32)
 hdr[0]=8
 struct.pack_into('>III',hdr,12,w,h,dpi)
 data=bytearray(hdr)
 for y in range(0,h,4):
  data.append(3)
  if ((y//4)%22<5 or (y//4)%44==20) and 180<y<h-180:
   data+=bytes([127,255,127,255])
   data+=bytes([129])+bytes((i*7+y//4+variant*61)%256 for i in range(128))
   data+=bytes([127,0,63,255,63,0])*5
  data.append(128)
 return data
def props(out):
 pos=out.index(b'JZJZ')+4
 pos+=struct.unpack_from('>I',out,pos)[0]
 size,kind,n=struct.unpack_from('>III',out,pos)
 pairs=dict(struct.unpack_from('>HxxI',out,pos+20+i*12) for i in range(n))
 return pairs[12],pairs[13],pairs[16]

def send(op,data=b'',path='/ipp/hd',chunk=False,rc=0,extra=b''):
 typ=b'image/urf' if data.startswith(b'UNIR') else b'image/pwg-raster'
 body=struct.pack('>HHIB',512,op,42,1)+extra+b'\x49\x00\x0fdocument-format'+struct.pack('>H',len(typ))+typ+b'\x03'+data
 conn=http.client.HTTPConnection('127.0.0.1',18632,timeout=12)
 payload=(body[i:i+113] for i in range(0,len(body),113)) if chunk else body
 conn.request('POST',path,payload,{'Content-Type':'application/ipp'},encode_chunked=chunk)
 out=conn.getresponse().read()
 conn.close()
 assert struct.unpack('>HHI',out[:8])==(512,rc,42),(op,rc,out[:8])
 return out

def pwg(dpi):
 hdr=bytearray(1796)
 w,h=2480*dpi//300,3508*dpi//300
 for off,val in [(276,dpi),(280,dpi),(372,w),(376,h),(384,8),(388,8),(392,w),(400,18)]:
  struct.pack_into('>I',hdr,off,val)
 return b'RaS2'+hdr+page(dpi,0)[32:]

def check(folder,hd):
 for _ in range(100):
  try:
   with socket.create_connection(('127.0.0.1',18632),.2):break
  except OSError:time.sleep(.03)
 attrs=send(11)
 assert (b'ipp/hd' in attrs)==hd
 assert (b'RS300-600-1200' if hd else b'RS300-600') in attrs
 best=1200 if hd else 600
 assert b'printer-resolution-default\x00\x09'+struct.pack('>IIB',best,best,3) in attrs
 for dpi in (300,600,1200,2400):
  send(4,extra=b'\x32\x00\x12printer-resolution\x00\x09'+struct.pack('>IIB',dpi,dpi,3),rc=0 if dpi<=best else 0x40b)
 job=lambda i:(folder/'tests'/('job-%d.zjs'%i)).read_bytes()
 index=1
 for dpi,golden in [(300,'a032d64ba20ae55a'),(600,'d105d35a0b01a403'),(1200,'0996e89dbb41c1b0')]:
  data=b'UNIRAST\0'+struct.pack('>I',2)+page(dpi,0)+page(dpi,1)
  if not hd and dpi==1200:
   send(2,data,rc=0x411)
   send(2,pwg(dpi),path='/ipp/print',rc=0x411)
   break
  send(2,data,chunk=True)
  first=job(index)
  assert props(first)==((9536,6824,2) if dpi==1200 else (4960,7016,1))
  digest=hashlib.sha256(first+job(index+1)).hexdigest()[:16]
  assert digest==golden,(dpi,digest)
  send(2,pwg(dpi),path='/ipp/print')
  assert job(index+2)==first
  print('HD' if hd else 'standard',dpi,'URF/PWG',props(first),digest)
  index+=3
 send(2,pwg(600)[:-1],rc=0x411)
 send(2,b'UNIRAST\0'+struct.pack('>I',101)+page(300,0),rc=0x411)
 assert not (folder/'tests'/('job-%d.zjs'%index)).exists()
 created=send(5,path='/')
 off=created.index(b'job-id')+8
 send(6,pwg(600),extra=b'\x21\x00\x06job-id\x00\x04'+created[off:off+4])
 assert props(job(index))==(4960,7016,1)

for hd in [True,False]:
 with tempfile.TemporaryDirectory() as tmp:
  folder=Path(tmp)
  (folder/'tests').mkdir()
  proc=subprocess.Popen([Path('tests/server').resolve()],cwd=tmp,env={} if hd else {'TEST_STANDARD':'1'})
  try:check(folder,hd)
  finally:
   proc.terminate()
   proc.wait(timeout=5)
