"""Wired install, ESP32-S3 N16R8 only. Run from the unpacked release."""
import argparse, gzip, hashlib, io, os, pathlib, struct, subprocess, sys, tarfile, tempfile, time, re, urllib.request

BASE=pathlib.Path(__file__).resolve().parent.parent
DRIVER_URL='https://www.openprinting.org/download/printdriver/auxfiles/HP/plugins/hp_laserjet_1020.plugin'
DRIVER_SHA='9a6d03c858d9cf64ba86fdbe6cf0beec1297d2e45e606162b19f3857efae4ff4'
DRIVER_BYTES=128999
HP_LICENSE='https://developers.hp.com/hp-linux-imaging-and-printing/binary_plugin.html'

def fetch_driver():
    print('可选：写入 HP LaserJet 1020 启动文件（仅 HP 1020 系列需要，可在设备网页一键获取替代）。')
    print('启动文件来自 HP 驱动插件，由本机从 OpenPrinting 官方镜像下载，需遵守 HP 插件许可：')
    print('  '+HP_LICENSE)
    print('下载地址：'+DRIVER_URL)
    try:
        answer=input('输入 AGREE 确认下载并写入 0x410000 启动文件区，直接回车跳过 > ').strip()
    except EOFError:
        return None
    if answer!='AGREE':
        print('已跳过启动文件写入。可在网页「首次使用 HP 1020」中一键获取或手动导入。')
        return None
    print('正在下载官方插件…')
    try:
        with urllib.request.urlopen(DRIVER_URL,timeout=30) as r:
            raw=r.read()
    except Exception as e:
        raise SystemExit('下载失败：%s。可稍后在设备网页点「一键获取启动文件并启用」。'%e)
    tar=gzip.decompress(raw)
    fw=None
    with tarfile.open(fileobj=io.BytesIO(tar)) as tf:
        for m in tf.getmembers():
            if m.name.endswith('hp_laserjet_1020.fw.gz'):
                fw=gzip.decompress(tf.extractfile(m).read())
                break
    if fw is None or len(fw)!=DRIVER_BYTES or hashlib.sha256(fw).hexdigest()!=DRIVER_SHA:
        raise SystemExit('插件内容校验失败，未写入启动文件。')
    print('启动文件校验通过。')
    return fw
def check_layout(data):
    found=[]
    for magic,t,s,addr,size,name,flags in struct.iter_unpack('<HBBII16sI',data[0x8000:0x8c00]):
        if magic!=0x50aa:break
        found.append((name.rstrip(b'\0'),addr,size,t,s))
    prev=[(b'factory',0x10000,0x3f0000,0,0),(b'nvs',0x500000,0x6000,1,2),(b'phy_init',0x506000,0x1000,1,1)]
    v22=prev[:1]+[(b'hpdata',0x410000,0x20000,1,0x40)]+prev[1:]
    if data[0x10050:0x1005c].split(b'\0')[0]!=b'OnePrintHP' or found not in (prev,v22):
        raise SystemExit('分区或工程不匹配。仅迁移本项目 V2.1 / V2.2 的标准布局。')
def verify():
    expected={}
    for line in (BASE/'SHA256SUMS').read_text().splitlines():
        sha,name=line.split('  ',1)
        expected[name]=sha
    for name in files.values():
        if hashlib.sha256((BASE/name).read_bytes()).hexdigest()!=expected.get(name):
            raise SystemExit('文件校验失败，请重新下载 '+name)
def run(*args,log=False):
    cmd=[sys.executable,'-m','esptool','--chip','esp32s3','--port',opts.port,'--baud',str(opts.baud),*args]
    if log:return subprocess.check_output(cmd,text=True)
    subprocess.run(cmd,check=True)
if __name__=='__main__':
    parser=argparse.ArgumentParser(description='OnePrintHP USB 安装。需要 esptool 4.14.0。')
    parser.add_argument('--port',required=True)
    parser.add_argument('--baud',type=int,default=460800)
    parser.add_argument('--mode',choices=['new','migrate'],required=True)
    parser.add_argument('--driver',choices=['hp1020'],help='同时下载官方插件并写入 HP 1020 启动文件区')
    opts=parser.parse_args()
    files={'0x0':'images/bootloader.bin','0x8000':'images/partition-table.bin','0x10000':'images/app.bin'}
    if (BASE/'images/ota_data_initial.bin').exists():files['0x507000']='images/ota_data_initial.bin'
    verify()
    info=run('flash_id',log=True)
    if 'ESP32-S3' not in info or not re.search(r'Detected flash size:\s*16MB',info,re.I):
        raise SystemExit('请确认 ESP32-S3、16MB Flash 和 8MB 八线 PSRAM。未写入。')
    print('请先确认使用 N16R8 且未启用 Flash 加密、Secure Boot。')
    if opts.mode=='new':
        print('新装模式将清空整块开发板，原程序、Wi-Fi 和数据都会丢失。')
        if input('仅限可清空的新板，输入 ERASE 确认 > ')!='ERASE':raise SystemExit(1)
    else:
        backup=pathlib.Path.cwd()/time.strftime('private-backup-%Y%m%d-%H%M%S.bin')
        if backup.exists():raise SystemExit('备份文件已存在')
        os.umask(0o077)
        run('read_flash','0x0','0x1000000',str(backup))
        if backup.stat().st_size!=16777216:raise SystemExit('备份不完整，未写入')
        print('备份可能含有密码，请勿分享。',backup)
        check_layout(backup.read_bytes())
        if input('已检查分区。输入 INSTALL 更换固件并保留配网区域 > ')!='INSTALL':raise SystemExit(1)
    pairs=[value for addr,name in files.items() for value in (addr,str(BASE/name))]
    driver_file=None
    if opts.driver=='hp1020':
        try:
            fw=fetch_driver()
        except (SystemExit, OSError, ValueError, EOFError, tarfile.TarError) as exc:
            print('尚未擦除或写入。',exc)
            if input('输入 SKIP 仅安装基础固件，直接回车取消 > ').strip()!='SKIP':
                raise SystemExit('已取消，开发板内容未改动。')
            fw=None
        if fw:
            fd,tmp=tempfile.mkstemp(suffix='.fw',prefix='hp1020-')
            try:
                with os.fdopen(fd,'wb') as out:
                    if out.write(fw)!=len(fw):raise OSError('启动文件暂存不完整')
                if pathlib.Path(tmp).read_bytes()!=fw:raise OSError('启动文件暂存校验失败')
            except BaseException:
                os.unlink(tmp)
                raise
            driver_file=tmp
            pairs+=['0x410000',tmp]
    try:
        if opts.mode=='new':run('erase_flash')
        run('write_flash','--flash_mode','dio','--flash_freq','80m','--flash_size','16MB',*pairs)
    finally:
        if driver_file:
            try: os.unlink(driver_file)
            except OSError: pass
    print('写入完成。打开 tools/setup.html 通过 USB 串口配网，或连接开放热点 OnePrintHP-Setup。'+('已写入 HP 1020 启动文件。' if driver_file else ''))
