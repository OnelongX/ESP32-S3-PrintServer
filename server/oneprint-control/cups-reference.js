// One-shot, isolated CUPS reference generator. Never an upload endpoint, CUPS
// queue, or printer backend. Run as a non-root user with no network access.
import {spawn} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtemp,readFile,writeFile,rm,stat} from 'node:fs/promises';
import {join,resolve} from 'node:path';
import {tmpdir} from 'node:os';
import {fileURLToPath} from 'node:url';
import {driverSpecs,revision} from './driver-check.js';
const max = 4*1024*1024;
const hash = b=>createHash('sha256').update(b).digest('hex');

// Non-private job: the same color bands / grayscale bars used by the in-firmware
// test page. The CUPS RIP can antialias at edges and change compression.
export function fixedPdf(id) {
  const boxes = id==='canon-g3010-ivec' ? [
    ['.902 .137 .137',96,326,100.8,204], ['.137 .902 .137',196.8,326,100.8,204],
    ['.137 .137 .902',297.6,326,100.8,204], ['.137 .137 .137',398.4,326,100.8,204],
  ] : [[0,148.74,552.28,297.48,9], ...Array.from({length:18},(_,n)=>[14*n/255,148.74+n*16.8,281,Math.min(16.8,297.48-n*16.8),271.28])];
  const stream = boxes.map(([ink,x,y,w,h])=>`${ink} ${typeof ink==='number'?'g':'rg'} ${x} ${y} ${w} ${h} re f\n`).join('');
  const objs = ['<< /Type /Catalog /Pages 2 0 R >>','<< /Type /Pages /Count 1 /Kids [3 0 R] >>',
    '<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << >> /Contents 4 0 R >>',
    `<< /Length ${stream.length} >>\nstream\n${stream}endstream`];
  let pdf='%PDF-1.4\n';
  const offsets=objs.map((obj,i)=>{const pos=pdf.length;pdf+=`${i+1} 0 obj\n${obj}\nendobj\n`;return pos;});
  return pdf+`xref\n0 5\n0000000000 65535 f \n${offsets.map(o=>`${String(o).padStart(10,'0')} 00000 n \n`).join('')}`+
    `trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n${pdf.length}\n%%EOF\n`;
}

function decodePwg(b,w,h) {
  let pos=1800, y=0, color=false, mark=false, white=false;
  const ink=(r,g,b)=>{color ||= r!==g || g!==b;mark ||= r<230 || g<230 || b<230;white ||= r===255 && g===255 && b===255;};
  while(y<h && pos<b.length) {
    y+=1+b[pos++];
    if(y>h) throw Error('PWG row count');
    for(let x=0;x<w;) {
      if(pos>=b.length) throw Error('short PWG packet');
      const code=b[pos++];
      if(code===128) { white=true;break; }
      const count=code<128?code+1:257-code, pixels=code<128?1:count;
      if(pos+pixels*3>b.length || x+count>w) throw Error('bad PWG packet');
      for(let i=0;i<pixels;i++,pos+=3) ink(b[pos],b[pos+1],b[pos+2]);
      x+=count;
    }
  }
  if(y!==h || pos!==b.length || !color || !mark || !white) throw Error('PWG fixture ink or row count');
}
function decodePclms(pdf) {
  // Read only image objects, anchored to PDF object boundaries. A malformed
  // image must not count as supported just because a job ticket is present.
  const image = /(?:^|\n)\d+ 0 obj\n(<<[^]{0,700}?>>)\r?\nstream\r?\n/g;
  let strips=0, white=false, dark=false, match;
  while((match=image.exec(pdf))) {
    const h=match[1];
    if(!/\/Subtype\s+\/Image\b/.test(h))continue;
    const int=k=>Number(new RegExp(`/${k} (\\d+)\\b`).exec(h)?.[1]);
    const width=int('Width'), height=int('Height'), length=int('Length');
    if(width!==4958 || !(height>0 && height<=64) || !(length>0 && length<330000) ||
       !h.includes('/DeviceGray') || !h.includes('/RunLengthDecode')) throw Error('PCLmS strip dictionary');
    const end=image.lastIndex+length;
    if(!/^\r?\n?endstream\b/.test(pdf.slice(end,end+16)))throw Error('PCLmS strip length');
    let pixels=0, terminated=false;
    for(let pos=image.lastIndex;pos<end;) {
      const code=pdf.charCodeAt(pos++);
      if(code===128) { terminated=pos===end;break; }
      const count=code<128?code+1:257-code;
      const stored=code<128?count:1;
      if(pos+stored>end || (pixels+=count)>width*height)throw Error('PCLmS strip RLE');
      for(let i=0;i<stored;i++,pos++){const v=pdf.charCodeAt(pos);white ||= v===255;dark ||= v<100;}
    }
    if(!terminated || pixels!==width*height)throw Error('PCLmS strip pixels');
    image.lastIndex=end;
    strips++;
  }
  if(strips<2||!white||!dark)throw Error('PCLmS fixture ink missing');
}

export function inspect(id,b) {
  if(!Buffer.isBuffer(b) || b.length>max) throw Error('reference too large');
  if(id==='canon-g3010-ivec') {
    const kws=['StartJob','SetJobConfiguration','SetConfiguration','VendorCmd','SendData'];
    let at=0;
    const xml=kws.map(op=>{
      const end=b.indexOf('</cmd>',at);
      if(end<at || end-at>2048 || b.toString('ascii',at,at+5)!=='<?xml') throw Error('IVEC XML boundary');
      const text=b.toString('ascii',at,end+6);at=end+6;
      if(!text.includes(`<ivec:operation>${op}</ivec:operation>`)) throw Error('IVEC operation order');
      return text;
    });
    const fields=['papersize>iso_a4_210x297mm','papertype>stationery','printcolormode>color','borderlessprint>OFF','duplexprint>OFF'];
    if(!fields.every(k=>xml[2].includes(`<ivec:${k}</ivec:`)) || !xml[3].includes('<vcn:nextpage>OFF</vcn:nextpage>') ||
       !xml[4].includes('<ivec:format>PWGRaster</ivec:format>')) throw Error('IVEC options');
    const n=Number(/<ivec:datasize>(\d{1,8})<\/ivec:datasize>/.exec(xml[4])?.[1]);
    if(!Number.isSafeInteger(n)|| n<1801 || at+n>=b.length || b.toString('ascii',at,at+4)!=='RaS2') throw Error('IVEC length');
    if(![[276,600],[280,600],[372,4800],[376,6826],[384,8],[388,24],[392,14400],[400,19],[420,3]].every(([o,v])=>b.readUInt32BE(at+4+o)===v)) throw Error('Canon geometry');
    const end=b.toString('ascii',at+n);
    if(!/^<\?xml[^]*<ivec:operation>EndJob<\/ivec:operation>[^]*<\/cmd>$/.test(end) || end.length>2048) throw Error('IVEC end');
    decodePwg(b.subarray(at,at+n),4800,6826);
  } else if(id==='brother-mfc7470d') {
    const head=b.subarray(0,2048).toString('latin1');
    const tail=b.subarray(-4096).toString('latin1');
    if(!head.startsWith('\x1b%-12345X@PJL') || !head.includes('ENTER LANGUAGE = POSTSCRIPT') ||
       !head.includes('%!PS-Adobe-3.0') || !head.includes('%%LanguageLevel: 2')) throw Error('not BR-Script3 output');
    if(!tail.includes('%%EOF') || !tail.includes('\x1b%-12345X')) throw Error('BR-Script3 end marker missing');
  } else if(id==='hp-laserjet-m125-m126') {
    const pdf=b.toString('latin1');
    if(!pdf.startsWith('%PDF-1.7\n%PCLm 1.0') || !pdf.includes('%  PCLmS-Job-Ticket') || !pdf.includes('/RunLengthDecode') || !pdf.includes('/DeviceGray')) throw Error('not 600 dpi monochrome PCLmS');
    for(const field of ['printer-resolution: 600','strip-height: 64','print-color-mode: monochrome','pclm-compression-method: RLE','media-size-name: iso_a4_210x297mm']) if(!pdf.includes(field)) throw Error('PCLmS options');
    const xref=/startxref\s+(\d+)\s+%%EOF\s*$/.exec(pdf);
    if(!xref||!pdf.startsWith('xref',Number(xref[1]))) throw Error('bad PDF trailer');
    decodePclms(pdf);
  } else throw Error('unknown printer');
  return driverSpecs[id].signature;
}

export function runCups(ppd,pdf,timeout=45000,signal) {
  return new Promise((ok,no)=>{
    if(signal?.aborted) return no(Error('conversion canceled'));
    const child=spawn('/usr/sbin/cupsfilter',['-e','-p',ppd,'-m','printer/foo','-i','application/pdf','-o','PageSize=A4',pdf],{
      detached:true,stdio:['ignore','pipe','ignore'],env:{PATH:'/usr/sbin:/usr/bin:/bin',LANG:'C',HOME:'/tmp',TMPDIR:'/tmp'},
    });
    const chunks=[];let n=0;
    const stop=()=>{if(child.pid)try{process.kill(-child.pid,'SIGKILL');}catch{}};
    const abort=()=>stop();
    signal?.addEventListener('abort',abort,{once:true});
    let expired=false;
    const timer=setTimeout(()=>{expired=true;stop();},timeout);
    const cleanup=()=>{clearTimeout(timer);signal?.removeEventListener('abort',abort);};
    child.on('error',e=>{cleanup();no(e);});
    child.stdout.on('data',b=>{n+=b.length;if(n<=max) chunks.push(b);else stop();});
    child.on('close',code=>{cleanup();if(!expired&&!signal?.aborted&&code===0&&n<=max)ok(Buffer.concat(chunks,n));else no(Error('CUPS conversion failed'));});
  });
}

export async function generate(dir,runner=runCups) {
  const drivers={};
  const temp=await mkdtemp(join(tmpdir(),'oneprint-cups-'));
  try {
    for(const [id,spec] of Object.entries(driverSpecs)) {
      const ppd=resolve(dir,spec.ppd), pdf=join(temp,`${id}.pdf`);
      try {
        if((await stat(ppd)).size>1024*1024) throw Error('PPD too large');
        const ppdSha256=hash(await readFile(ppd));
        await writeFile(pdf,fixedPdf(id),{mode:0o600});
        const b=await runner(ppd,pdf);
        drivers[id]={signature:inspect(id,b),ppdSha256,outputSha256:hash(b)};
      } catch(e) { console.error(`${id}: ${e.message}`); }
    }
    return {revision,drivers};
  } finally { await rm(temp,{recursive:true,force:true}); }
}

if(process.argv[1]&&resolve(process.argv[1])===fileURLToPath(import.meta.url)) {
  if(process.argv.length!==3) throw Error('Usage: node cups-reference.js /trusted/ppds');
  if(process.getuid?.()===0) throw Error('Run as an unprivileged user');
  const data=await generate(process.argv[2]);
  if(!Object.keys(data.drivers).length) process.exitCode=1;
  else process.stdout.write(JSON.stringify(data,null,2)+'\n');
}
