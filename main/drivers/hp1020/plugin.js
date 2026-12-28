// Extract just the model's firmware from the official plugin. No executable
// from the plugin is run; the device verifies the exact length and SHA-256.
async function inflateLimited(data,max){
 if(!globalThis.DecompressionStream)throw Error('请使用新版电脑 Chrome 或 Edge，或直接导入 .fw');
 const r=new Blob([data]).stream().pipeThrough(new DecompressionStream('gzip')).getReader();
 const bytes=new Uint8Array(max);let n=0;
 try{
  for(;;){
   const {value,done}=await r.read();if(done)break;
   if(n+value.length>max)throw Error('文件解压过大');
   bytes.set(value,n);n+=value.length;
  }
 }finally{await r.cancel()}
 return bytes.subarray(0,n);
}
async function extractDriver(file,model){
 if(!model||!model.bytes)throw Error('请先选择需要准备驱动的打印机型号');
 const label=(model.brand||'')+' '+(model.model||''),max=model.bytes;
 if(!file||!file.size||file.size>2097152)throw Error('请选取 '+label+' 的启动固件文件');
 let data=new Uint8Array(await file.arrayBuffer());
 if(data[0]===31&&data[1]===139){
  let done=false;
  try{
   const tar=await inflateLimited(data,4194304);
   const str=(p,n)=>new TextDecoder().decode(tar.subarray(p,p+n)).split('\0')[0].trim();
   for(let i=0;i+512<=tar.length;){
    let name=str(i,100),size=parseInt(str(i+124,12),8);
    if(!name||!Number.isSafeInteger(size)||size<0||i+512+size>tar.length)break;
    if(name===model.file){
     data=await inflateLimited(tar.subarray(i+512,i+512+size),max);done=true;break;
    }
    i+=512+Math.ceil(size/512)*512;
   }
  }catch(e){}
  if(!done){
   try{const raw=await inflateLimited(data,max);if(raw.length===max)data=raw}catch(e){}
  }
 }
 if(data.length!==max)throw Error('文件不匹配，请选择 '+label+' 的启动固件文件');
 return data;
}
