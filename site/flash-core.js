import {boot,partitions,key,nextKey} from './assets/n16r8.js';
const origin='https://oneprint.cloud',target='esp32s3-n16r8';
const max=4194444;
const hex=bytes=>Array.from(bytes,x=>x.toString(16).padStart(2,'0')).join('');
const bytes=s=>Uint8Array.from(atob(s),c=>c.charCodeAt(0));
const sha=async b=>hex(new Uint8Array(await crypto.subtle.digest('SHA-256',b)));
const format=/^\d{1,5}\.\d{1,5}\.\d{1,5}(?:-[A-Za-z0-9.-]+)?$/;
function requireValid(test,reason='固件格式不正确，请选择 OnePrint N16R8 标准签名包。'){
  if(!test)throw new Error(reason);
}
export function lanHost(value){
  const h=value.trim().toLowerCase();
  if(/^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.local$/.test(h))return h;
  const parts=h.split('.');
  if(parts.length!==4||parts.some(p=>!/^(0|[1-9]\d{0,2})$/.test(p)||Number(p)>255))return '';
  const [a,b]=parts.map(Number);
  return a===10||a===192&&b===168||a===172&&b>=16&&b<=31?h:'';
}
export async function verifyPackage(pkg,release){
  requireValid(pkg instanceof Uint8Array&&pkg.length>=4236&&pkg.length<=max);
  const view=new DataView(pkg.buffer,pkg.byteOffset,pkg.byteLength);
  const text=(start,n)=>new TextDecoder().decode(pkg.subarray(start,start+n));
  const version=text(8,32).replace(/\0+$/,'');
  const parts=version.split('-')[0].split('.').map(Number);
  requireValid(text(0,8)==='ESPSIGN1'&&format.test(version)&&version.length<32&&
    parts.some(v=>v>0)&&parts.every(v=>v<=65535)&&
    view.getUint32(40,true)===pkg.length-140&&pkg[140]===233&&view.getUint16(152,true)===9&&
    pkg[163]===1&&view.getUint32(172,true)===0xabcd5432&&text(188,32)===text(8,32)&&
    text(220,32)==='usb_host_probe'.padEnd(32,'\0')&&text(428,17)==='ESPPRINT/N16R8/1\0');
  if(release)requireValid(release.version===version&&release.size===pkg.length&&release.sha256===await sha(pkg),'文件与稳定版清单不一致，已停止。');
  let sigOk=false;
  for(const rawKey of [key,nextKey]){
    if(!(rawKey instanceof Uint8Array)||rawKey.length!==65)continue;
    const publicKey=await crypto.subtle.importKey('raw',rawKey,{name:'ECDSA',namedCurve:'P-256'},false,['verify']);
    if(await crypto.subtle.verify({name:'ECDSA',hash:'SHA-256'},publicKey,pkg.subarray(76,140),pkg.subarray(0,76))){sigOk=true;break;}
  }
  requireValid(sigOk,'固件签名不正确。');
  const digest=await sha(pkg.subarray(140,-32));
  requireValid(digest===hex(pkg.subarray(-32))&&digest===hex(pkg.subarray(44,76)),'固件内容不完整，请重新下载。');
  return {pkg,version};
}
async function get(url,limit){
  const res=await fetch(url,{credentials:'omit',cache:'no-store',redirect:'error',referrerPolicy:'no-referrer',signal:AbortSignal.timeout(60000)});
  requireValid(res.ok&&res.body,'无法获取官方固件，请检查网络或选择本地签名包。');
  const reader=res.body.getReader(),buf=new Uint8Array(limit);
  let offset=0;
  try{
    for(;;){
      const {done,value}=await reader.read();
      if(done)break;
      requireValid(offset+value.length<=limit,'固件超出大小限制。');
      buf.set(value,offset);offset+=value.length;
    }
  }finally{await reader.cancel().catch(()=>{});}
  return buf.subarray(0,offset);
}
export async function getStableRelease(){
  const index=JSON.parse(new TextDecoder().decode(await get(origin+'/api/v1/ota/'+target+'/stable.json',1024)));
  const r=index.release;
  requireValid(index.schema===1&&index.target===target&&index.channel==='stable'&&r&&
    format.test(r.version)&&r.version.length<32&&
    /^[a-f0-9]{64}$/.test(r.sha256)&&Number.isSafeInteger(r.size)&&r.size>=4236&&r.size<=max&&
    r.url===origin+'/ota/v1/'+target+'/'+r.sha256+'.espota','稳定版清单无效或尚未发布。');
  return r;
}
export async function getPackage(file){
  if(file){
    requireValid(/\.espota$/i.test(file.name),'请选择 .espota 签名包。应用 .bin 和全量 full.bin 不能直接在这里刷入。');
    requireValid(file.size<=max&&file.size>=4236);
    return verifyPackage(new Uint8Array(await file.arrayBuffer()));
  }
  const r=await getStableRelease();
  return verifyPackage(await get(r.url,r.size),r);
}
export async function program(port,verified,progress,log=()=>{}){
  const {Transport,ESPLoader}=await import('./assets/esptool.js');
  const transport=new Transport(port);
  // Query ROM security state before loading the stub. Baud changes may reset
  // the chip and invoke runStub again, so repeat the check after a reconnect.
  class StandardLoader extends ESPLoader{
    async runStub(){
      requireValid(this.chip.CHIP_NAME==='ESP32-S3','芯片不是 ESP32-S3，未写入。');
      const {parsedFlags,flashCryptCnt}=await this.getSecurityInfo();
      requireValid(!parsedFlags.SECURE_DOWNLOAD_ENABLE&&!parsedFlags.SECURE_BOOT_EN&&flashCryptCnt===0,
        '该开发板有安全启动或闪存保护配置，请使用原设备升级方式，未写入。');
      return super.runStub();
    }
  }
  // Bound partial lines from esptool and avoid putting device identifiers in exported logs.
  let partial='';
  const terminal={
    clean(){partial='';},
    write(s){partial=(partial+String(s)).slice(-512);},
    writeLine(s){
      const line=(partial+String(s)).replace(/(?:[0-9a-f]{2}:){5}[0-9a-f]{2}/gi,'[MAC]');
      partial='';
      log(line);
    }
  };
  const loader=new StandardLoader({transport,baudrate:460800,romBaudrate:115200,terminal});
  try{
    await loader.main();
    requireValid(loader.chip.CHIP_NAME==='ESP32-S3','芯片不是 ESP32-S3，未写入。');
    requireValid(await loader.detectFlashSize()==='16MB','未检测到 16 MB 闪存，未写入。');
    requireValid(await loader.chip.getPsramCap(loader)===1,'未检测到 8 MB 内置 PSRAM，未写入。');
    log('已确认 ESP32-S3 · 16 MB Flash · 8 MB PSRAM','ok');
    const labels=['应用','引导程序','分区表','OTA 启动选择'];
    let current=-1;
    const fileArray=[
      {address:0x20000,data:verified.pkg.slice(140)},
      {address:0,data:bytes(boot)},
      {address:0x8000,data:bytes(partitions)},
      {address:0xf000,data:new Uint8Array(8192).fill(255)}
    ];
    const size=fileArray.reduce((n,f)=>n+f.data.length,0);
    await loader.writeFlash({fileArray,flashSize:'keep',flashFreq:'keep',flashMode:'keep',eraseAll:false,compress:true,
      reportProgress:(i,w,n)=>{
        if(i!==current){
          current=i;
          log('写入'+labels[i]+' · 0x'+fileArray[i].address.toString(16).padStart(5,'0'));
        }
        const prior=fileArray.slice(0,i).reduce((s,f)=>s+f.data.length,0);
        progress(Math.min(99,Math.floor(100*(prior+fileArray[i].data.length*w/n)/size)));
      }});
    log('写入结束，正在重启设备…');
    await loader.after('hard_reset');
    progress(100);
  }finally{await transport.disconnect().catch(()=>{});}
}
