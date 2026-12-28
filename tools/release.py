"""Build release artifacts from an existing clean ESP-IDF build."""
from pathlib import Path
from shutil import copy2,copytree
import re,hashlib,subprocess,sys,argparse,os,gzip
from zipfile import ZipFile
root=Path(__file__).resolve().parents[1]
p=argparse.ArgumentParser()
p.add_argument('--out',type=Path,required=True)
p.add_argument('--key',type=Path)
p.add_argument('--source-list',type=Path,help='Reviewed NUL-separated relative file names (default: Git index)')
a=p.parse_args()
ver=re.search(r'set\(PROJECT_VER "([0-9.]+)"\)',(root/'CMakeLists.txt').read_text()).group(1)
name='OnePrintHP-v'+ver
dst=a.out.resolve()/name
if any(path.exists() for path in (dst,dst.with_suffix(dst.suffix+'.zip'),dst.parent/(name+'-source.zip'))):
    raise SystemExit('Refusing to mix artifacts. Use an empty output directory.')
raw=a.source_list.read_bytes() if a.source_list else subprocess.check_output(['git','ls-files','-z'],cwd=root)
sources=sorted(os.fsdecode(f) for f in raw.split(b'\0') if f)
for item in sources:
    path=root/item
    if (path.is_symlink() or not path.is_file() or root not in path.resolve().parents or
        path.resolve().relative_to(root).as_posix()!=item or
        (path.suffix in ('.key','.pem','.fw','.plugin','.bin','.ota','.espota','.zip') and item!='main/release.pem') or
        (a.key and path.resolve()==a.key.resolve())):
        raise SystemExit('Unexpected source file: '+item)
required={'main/driver_fetch.c','main/ota_verify.h','main/ota_online.c','main/portal.h','main/qr.min.js',
          'main/release.pem','main/tinf/tinf.h','main/drivers/known.h','licenses/qrcode-generator.txt',
          'main/index.html','main/ota_public_key.inc','web/src/App.svelte','web/package-lock.json','web/LICENSE-OnePrint','main/compat/idf6/mbedtls/sha256.h','tools/install.py','tests/regressions.py','CMakeLists.txt','sdkconfig','dependencies.lock'}
required.update('main/'+f for f in re.findall(r'"([^"]+\.c)"',(root/'main/CMakeLists.txt').read_text()))
if not required.issubset(sources):raise SystemExit(f'Missing source files: {required.difference(sources)}')
dst.mkdir(exist_ok=False,parents=True)
for f in ('images','tools','licenses','compatibility'): (dst/f).mkdir(exist_ok=True)
b=root/'build'
if (b/'OnePrintHP.bin').read_bytes()[48:80].split(b'\0')[0].decode()!=ver:raise ValueError("Build version mismatch")
app=(b/'OnePrintHP.bin').read_bytes()
subprocess.run([sys.executable,'package.py'],cwd=root,check=True)
web=(root/'main/web.gz').read_bytes()
if web not in app or ('V'+ver+' ·').encode() not in gzip.decompress(web):
    raise SystemExit('Embedded page mismatch. Rebuild before packaging.')
pairs={'0x0':('bootloader/bootloader.bin','bootloader.bin'),'0x8000':('partition_table/partition-table.bin','partition-table.bin'),'0x10000':('OnePrintHP.bin','app.bin')}
if (root/'sign.py').is_file():
    if not a.key:raise SystemExit('Specify --key outside the source tree')
    pairs['0x507000']=('ota_data_initial.bin','ota_data_initial.bin')
    subprocess.run([sys.executable,str(root/'sign.py'),str(a.key),str(b/'OnePrintHP.bin'),str(dst/(name+'.espota'))],check=True)
args=[]
for addr,(src,tgt) in pairs.items():
    copy2(b/src,dst/'images'/tgt)
    args += [addr,str(b/src)]
subprocess.run([sys.executable,'-m','esptool','--chip','esp32s3','merge_bin','-o',str(dst/(name+'-factory.bin')),'--flash_mode','dio','--flash_freq','80m','--flash_size','16MB',*args],check=True)
for path in ['LICENSE','NOTICE.md','web/LICENSE-OnePrint','main/compat/idf6/mbedtls/sha256.h','tools/install.py','tools/setup.html','compatibility/README.md','compatibility/printers.json','SECURITY.md','CHANGELOG.md']:
    (dst/path).parent.mkdir(parents=True,exist_ok=True)
    copy2(root/path,dst/path)
copytree(root/'licenses',dst/'licenses',dirs_exist_ok=True)
files=sorted(x for x in dst.rglob('*') if x.is_file() and x.name!='SHA256SUMS')
(dst/'SHA256SUMS').write_text(''.join(hashlib.sha256(x.read_bytes()).hexdigest()+'  '+x.relative_to(dst).as_posix()+'\n' for x in files))
with ZipFile(dst.parent/(name+'.zip'),'w',compression=8) as z:
    for x in files+[dst/'SHA256SUMS']:z.write(x,x.relative_to(dst.parent).as_posix())
with ZipFile(dst.parent/(name+'-source.zip'),'w',compression=8) as z:
    for item in sources:z.write(root/item,name+'/'+item)
def check(condition,message):
    if not condition:raise SystemExit(message)
with ZipFile(dst.parent/(name+'.zip')) as z:
    for f in files+[dst/'SHA256SUMS']:
        check(z.read(f.relative_to(dst.parent).as_posix())==f.read_bytes(),'ZIP differs: '+f.name)
    check(z.read(name+'/images/app.bin')==app,'Application mismatch')
    check(z.read(name+'/'+name+'.espota')[140:]==app,'OTA mismatch')
    merged=z.read(name+'/'+name+'-factory.bin')
    for addr,(_,tgt) in pairs.items():
        data=(dst/'images'/tgt).read_bytes()
        start=int(addr,16)
        check(merged[start:start+len(data)]==data,'Factory mismatch: '+tgt)
with ZipFile(dst.parent/(name+'-source.zip')) as z:
    for item in sources:check(z.read(name+'/'+item)==(root/item).read_bytes(),'Source mismatch: '+item)
print(dst)
print('Checked OTA, merged image, installation ZIP and',len(sources),'source files')
