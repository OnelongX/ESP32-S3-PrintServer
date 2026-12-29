// Round trip through pdf.js and the workbench encoder, on loopback only.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { chromium } from 'playwright-core';
import { createServer } from 'vite';

function documentFixture() {
  const stream = commands => '<< /Length '+commands.length+' >>\nstream\n'+commands+'\nendstream';
  const page = id => '<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F1 7 0 R >> >> /Contents '+id+' 0 R >>';
  const objects = [
    '<< /Type /Catalog /Pages 2 0 R >>',
    '<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>',
    page(5),page(6),stream('0 0 595 842 re f'),
    stream('0 0 0 rg 90 5 5 832 re f 1 0 0 rg 115 5 5 832 re f 0 0 0 rg BT /F1 6 Tf 150 780 Td (OnePrint 0123456789) Tj ET'),
    '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>',
    '<< /Title (PRIVATE-METADATA) >>'
  ];
  let body='%PDF-1.4\n';
  const offsets=objects.map((obj,i)=>{
    const offset=body.length;body+=(i+1)+' 0 obj\n'+obj+'\nendobj\n';return offset;
  });
  const xref=body.length;
  body+='xref\n0 9\n0000000000 65535 f \n'+offsets.map(x=>String(x).padStart(10,'0')+' 00000 n \n').join('');
  return body+'trailer\n<< /Size 9 /Root 1 0 R /Info 8 0 R >>\nstartxref\n'+xref+'\n%%EOF\n';
}

const server=await createServer({configFile:false,server:{host:'127.0.0.1',port:0,hmr:false},appType:'custom'});
server.middlewares.use('/fixture',(_req,res)=>{res.setHeader('Content-Type','text/html');res.end('<!doctype html><title>PDF test</title>');});
await server.listen();
let browser;
try {
  browser=await chromium.launch(process.env.BROWSER_EXE?{executablePath:process.env.BROWSER_EXE}:{channel:'chrome'});
  const page=await browser.newPage();
  await page.goto('http://127.0.0.1:'+server.httpServer.address().port+'/fixture');
  if(process.env.PDFTOPPM)await page.exposeFunction('checkRaster',(bytes,dpi)=>{
    const {status,stdout,stderr,error}=spawnSync(process.env.PDFTOPPM,
      ['-singlefile','-r',String(dpi),'-x',String(Math.round(92*dpi/72)),'-W','2','-'],{input:Buffer.from(bytes)});
    assert.ifError(error);
    assert.equal(status,0,stderr.toString());
    const header=stdout.subarray(0,32).toString('ascii').match(/^P6\s+2\s+(\d+)\s+255\s/);
    assert.ok(header,'Expected raw PPM');
    const height=Number(header[1]);
    assert.ok(Math.abs(height-297*dpi/25.4)<2);
    const raster=stdout.subarray(header[0].length);
    assert.equal(raster.length,height*6);
    const margin=Math.ceil(dpi*24/72);
    const gaps=raster.subarray(6*margin,6*(height-margin)).filter(x=>x>40).length;
    console.log('Poppler',dpi,'dpi,',height,'rows, unexpected light channels:',gaps);
    assert.equal(gaps,0);
  });
  const result=await page.evaluate(async raw=>{
    const {openSource}=await import('/src/lib/source.ts');
    const {renderCupsPdf}=await import('/src/lib/cups.ts');
    const original=await openSource(new Blob([raw]),'application/pdf');
    const o={paper:'a4',pages:[1],copies:2,orientation:'portrait',fit:'actual',gray:false,dpi:300};
    const stats=[];
    for(const dpi of [300,600]){
      const pdf=await renderCupsPdf(original,{...o,dpi,gray:dpi===600},()=>{},new AbortController().signal);
      if(window.checkRaster)await window.checkRaster(Array.from(new Uint8Array(await pdf.arrayBuffer())),dpi);
      const content=await pdf.text();
      const copy=await openSource(pdf,'application/pdf');
      const canvas=document.createElement('canvas');
      canvas.width=1191;canvas.height=1684;
      const ctx=canvas.getContext('2d');
      for(const index of [0,1]){
        await copy.draw(canvas,index,0,2,0,0,true);
        const px=ctx.getImageData(0,0,1191,1684).data;
        let gaps=0, ink=0;
        for(let y=40;y<1644;y++){
          if(px[4*(1191*y+185)]>40)gaps++;
        }
        for(let y=90;y<160;y++)for(let x=270;x<500;x++)if(px[4*(1191*y+x)]<170)ink++;
        stats.push({dpi,bytes:pdf.size,pages:copy.pages.length,
          strips:content.split('/Subtype /Image ').length-1,
          leaked:content.includes('PRIVATE-METADATA'),gaps,ink,
          color:[...px.slice(4*(1191*300+235),4*(1191*300+235)+3)],white:px[4*(1191*300+300)]});
      }
      copy.close();
    }
    const ac=new AbortController();
    try{await renderCupsPdf(original,o,()=>ac.abort(),ac.signal);throw Error('abort ignored');}
    catch(e){if(e.name!=='AbortError')throw e;}
    const noisy={pages:[original.pages[0]],async draw(canvas){
      const ctx=canvas.getContext('2d'),pixels=ctx.createImageData(canvas.width,canvas.height);
      let x=328;
      for(let i=0;i<pixels.data.length;i+=4){
        x=(Math.imul(x,1664525)+1013904223)>>>0;
        pixels.data[i]=x>>>24;pixels.data[i+1]=(x>>>16)&255;pixels.data[i+2]=(x>>>8)&255;pixels.data[i+3]=255;
      }
      ctx.putImageData(pixels,0,0);
    }};
    try{
      const large=await renderCupsPdf(noisy,{...o,pages:[0],copies:1},()=>{},new AbortController().signal);
      if(large.size<=2*1024*1024||large.size>30*1024*1024)throw Error('unexpected large PDF size');
      await renderCupsPdf(noisy,{...o,pages:[0,0,0,0,0,0,0,0],copies:1},()=>{},new AbortController().signal);
      throw Error('oversize accepted');
    }catch(e){if(!e.message.includes('30 MiB'))throw e;}
    original.close();
    return stats;
  },documentFixture());
  console.table(result);
  assert.equal(result.length,4);
  for(const row of result){
    assert.equal(row.strips,row.dpi===300?7:14);
    assert.equal(row.pages,2);
    assert.equal(row.leaked,false);
    assert.ok(row.bytes<=2*1024*1024);
    assert.ok(row.ink>40);
    assert.equal(row.white,255);
    assert.equal(row.gaps,0);
    const [r,g,b]=row.color;
    assert.ok(row.dpi===300?r>245&&g<10&&b<10:r===g&&g===b&&r>0&&r<255);
  }
} finally {
  await browser?.close();
  await server.close();
}
