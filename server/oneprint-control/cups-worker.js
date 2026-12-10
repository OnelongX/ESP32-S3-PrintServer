import {createServer} from 'node:http';
import {mkdtemp, readFile, writeFile, rm, chmod, lstat} from 'node:fs/promises';
import {join, resolve} from 'node:path';
import {tmpdir} from 'node:os';
import {driverSpecs} from './driver-check.js';
import {runCups} from './cups-reference.js';
import {digestBytes, looksLikePrint, readPdf} from './cups-job.js';

if (process.getuid?.() !== 1000) throw Error('Run the isolated worker as container user node (uid 1000)');
const socket = '/run/oneprint-cups/worker.sock';
const stale=await lstat(socket).catch(e=>{if(e.code!=='ENOENT')throw e;});
if(stale){if(!stale.isSocket())throw Error('Not a worker socket');await rm(socket);}
let busy=false;
const serve=createServer({requestTimeout:15000, headersTimeout:5000},async(req,res)=>{
  const deny=status=>{res.writeHead(status,{'Content-Length':0,Connection:'close'});res.end();};
  const id=req.url?.slice(1), spec=Object.hasOwn(driverSpecs,id)?driverSpecs[id]:null;
  if (req.method!=='POST'||!spec) return deny(404);
  if (busy) return deny(503);
  busy=true;
  let dir;
  try {
    const ppd=spec.ppd.startsWith('/')?spec.ppd:join('/usr/local/share/oneprint/ppds',spec.ppd);
    if(digestBytes(await readFile(ppd))!==req.headers['x-ppd-sha256'])return deny(409);
    const pdf=await readPdf(req);
    if(!pdf)return deny(400);
    dir=await mkdtemp(join(tmpdir(),'oneprint-job-'));
    const path=join(dir,'job.pdf');
    await writeFile(path,pdf,{mode:0o600});
    const stop=new AbortController();
    const disconnected=()=>stop.abort();
    res.once('close',disconnected);
    if(res.destroyed) stop.abort();
    const output=await runCups(ppd,path,45000,stop.signal);
    res.off('close',disconnected);
    if(!looksLikePrint(id,output))return deny(422);
    res.writeHead(200,{'Content-Type':'application/octet-stream','Content-Length':output.length});
    res.end(output);
  } catch { if(!res.headersSent && !res.destroyed)deny(502); }
  finally {try{if(dir)await rm(dir,{recursive:true,force:true});}finally{busy=false;}}
});
serve.maxConnections=4;
serve.listen(socket,()=>{chmod(socket,0o600).catch(error=>{console.error(error.message);process.exit(1);});});
