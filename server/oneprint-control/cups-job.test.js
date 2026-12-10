import test from 'node:test';
import assert from 'node:assert/strict';
import {createServer} from 'node:http';
import {DatabaseSync} from 'node:sqlite';
import {generateKeyPairSync, randomUUID, sign} from 'node:crypto';
import {mkdtemp, readFile, rm} from 'node:fs/promises';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {control} from './server.js';
import {identityFor, driverSpecs} from './driver-check.js';
import {cupsRoute, digestBytes, looksLikePrint, CupsFailure, conversionFailure, workerClient} from './cups-job.js';
import {fixedPdf} from './cups-reference.js';

const driver = 'canon-g3010-ivec';
const fake = Buffer.from('<?xml version="1.0"?><cmd><ivec:operation>StartJob</ivec:operation>RaS2<ivec:operation>EndJob</ivec:operation></cmd>');
const ref = {signature:driverSpecs[driver].signature, ppdSha256:'f'.repeat(64),outputSha256:'0'.repeat(64)};
const refs = {[driver]:ref};
const boot='0'.repeat(32);
const report = (updates={}) => {
  const printer={vid:0x04a9,pid:0x183b,mfg:'Canon',mdl:'G3010 series',cmd:'',driver:'',...updates};
  printer.identity=identityFor(printer);
  return {cupsFallback:true,version:'0.3.43',uptime:12,heap:70000,rssi:-30,otaValid:true,allowOta:false,allowProfile:true,
    boot,usbGeneration:3,printer,print:'idle',scan:'idle',diagnostics:{capacity:32,overwritten:0,claimed:true,vid:printer.vid,pid:printer.pid,driver:printer.driver,events:[]},result:null};
};

test('CUPS selection only for a reviewed, locally unmatched and consistent identity',()=>{
  assert.deepEqual(cupsRoute(report(),refs),{id:driver,ppd:ref.ppdSha256,local:'',worker:'canon'});
  for(const change of [{mfg:''},{mfg:'Other'},{mdl:''},{mdl:'G2010'},{cmd:'PCL'},{driver},{pid:0xffff}])
    assert.equal(cupsRoute(report(change),refs),null,JSON.stringify(change));
  assert.equal(cupsRoute(report(),{}),null);
  const r=report();r.diagnostics.vid=1;
  assert.equal(cupsRoute(r,refs),null);
  assert.equal(looksLikePrint(driver,Buffer.from(fixedPdf(driver))),false);
  assert.equal(looksLikePrint(driver,fake),true); // minimal transport fixture, not real printer data
});

test('reviewed generic mismatch needs firmware capability, exact commands and an independent reference',()=>{
  const wrong = {cmd:'IVEC',driver:'generic-pcl5e'};
  const capable = (changes={}) => ({...report({...wrong,...changes}),cupsMismatch:true});
  assert.equal(cupsRoute(report(wrong),refs),null);
  assert.deepEqual(cupsRoute(capable(),refs),{id:driver,ppd:ref.ppdSha256,local:wrong.driver,worker:'canon'});
  for(const change of [{cmd:''},{cmd:'IVEC,PCL'},{cmd:'IVEC,'},{cmd:'PCL'},{driver},{driver:'generic-ipp-pwg'},
    {driver:'canon-capt-lbp3000'},{mfg:'Other'},{mdl:'G2010'},{pid:1}]) assert.equal(cupsRoute(capable(change),refs),null);
  const split=capable();split.diagnostics.driver='generic-pclxl';
  assert.equal(cupsRoute(split,refs),null);
  assert.equal(cupsRoute(capable(),{}),null);
  const hp = {vid:0x03f0,pid:0x222a,mfg:'HP',mdl:'LaserJet Pro MFP M126a',cmd:'PCLmS',driver:'generic-pclm'};
  const hpId='hp-laserjet-m125-m126';
  const hpRefs={[hpId]:{...ref,signature:driverSpecs[hpId].signature}};
  assert.equal(cupsRoute(capable(hp),hpRefs)?.id,hpId);
  assert.equal(cupsRoute(capable({...hp,cmd:'PCLmS,PCLXL'}),hpRefs),null);
});

test('enrolled fallback: bounded PDF, conversion, receipt, paper review and signed local promotion', async()=>{
  const dir=await mkdtemp(join(tmpdir(),'oneprint-cups-test-'));
  const key=generateKeyPairSync('ec',{namedCurve:'prime256v1'});
  const admin='a'.repeat(64), device='b'.repeat(64), other='c'.repeat(64);
  let clock=1800000000000, calls=0, during, result=fake;
  const app=control({allowLegacyAdmin:true,dbPath:join(dir,'test.db'),dataDir:dir,adminHash:digestBytes(admin),now:()=>clock,
    references:()=>refs,profileKey:()=>key.publicKey,convert:async (route,pdf)=>{
      calls++; assert.equal(route.id,driver);assert.equal(pdf.toString(),fixedPdf(driver));
      if(during) await during();
      return result;
    }});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const base=`http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const call=(path,t,method='GET',body,headers={})=>fetch(base+path,{method,body,headers:{Authorization:`Bearer ${t}`,...headers}});
  const json=(path,t,r)=>call(path,t,'POST',JSON.stringify(r),{'Content-Type':'application/json'});
  const action=(message)=>json('admin/action',admin,{id:'desk',...message});
  const adaptation=async()=> (await (await call('admin/devices',admin)).json()).devices.find(d=>d.id==='desk').adaptation;
  const list=async()=>await (await call('admin/cups',admin)).json();
  const poll=async (r=report(),t=device,cap)=>{clock+=3500;return await (await call('poll',t,'POST',JSON.stringify(r),
    {'Content-Type':'application/json',...(cap?{'X-OnePrint-CUPS-Capability':cap}:{})})).text();};
  const r=report();
  const headers={'Content-Type':'application/pdf','X-Printer-Identity':r.printer.identity,'X-Device-Boot':boot,'X-USB-Generation':'3'};
  const convert=(opts={})=>call('cups',opts.token||device,'POST',opts.pdf??fixedPdf(driver),{...headers,...opts.headers});
  const wire=Buffer.alloc(44);wire.write('OPP1');wire.writeUInt32LE(5,4);wire.writeUInt32LE(2,8);Buffer.from(r.printer.identity,'hex').copy(wire,12);
  const signed={action:'approve_cups_profile',id:r.printer.identity,wire:Buffer.concat([wire,sign('sha256',wire,{key:key.privateKey,dsaEncoding:'ieee-p1363'})]).toString('hex')};
  try {
    assert.equal((await convert()).status,404);
    assert.equal((await action({action:'enroll',enrollment:digestBytes(device)})).status,200);
    assert.equal((await action({action:'enroll',id:'other',enrollment:digestBytes(other)})).status,200);
    assert.equal(await poll({...r,cupsFallback:false}),'none');assert.equal((await convert()).status,409);
    assert.equal((await adaptation()).fallback,'consent_required');
    assert.equal(await poll({...r,boot:undefined}),'none');
    assert.equal((await adaptation()).fallback,'update_required');
    assert.equal(await poll(),'cups-ready');
    assert.equal((await adaptation()).fallback,'eligible');
    assert.equal((await action(signed)).status,409);
    assert.equal(await poll(report({cmd:'PCL'})),'none');assert.equal((await convert()).status,409);
    assert.equal((await adaptation()).fallback,'no_reviewed_route');
    assert.equal((await adaptation()).level,'conflict');
    assert.equal(await poll(),'cups-ready');
    assert.equal((await convert({headers:{'X-USB-Generation':'4'}})).status,409);
    assert.equal((await convert({headers:{'X-Device-Boot':'e'.repeat(32)}})).status,409);
    assert.equal((await convert({pdf:'not a valid PDF'})).status,400);
    assert.equal((await convert({pdf:'%PDF-'+ 'x'.repeat(2*1024*1024)})).status,400);
    assert.equal(calls,0);
    assert.equal((await list()).jobs.filter(j=>j.failure==='invalid_pdf').length,2);
    assert.equal((await list()).jobs.every(j=>j.state==='conversion_failed'),true);
    clock+=1;
    const response=await convert();assert.equal(response.status,200);
    assert.deepEqual(Buffer.from(await response.arrayBuffer()),fake);
    assert.equal(response.headers.get('x-output-sha256'),digestBytes(fake));
    const job=response.headers.get('x-job-id');
    assert.equal((await list()).jobs[0].state,'converted');
    assert.equal((await list()).jobs[0].failure,null);
    assert.equal((await action({action:'confirm_cups_print',job,verdict:'passed'})).status,409);
    assert.equal((await json('cups/receipt',other,{id:job,sent:true})).status,409);
    assert.equal((await json('cups/receipt',device,{id:job,sent:true})).status,200);
    assert.equal((await list()).jobs[0].state,'usb_sent');
    assert.equal((await action({action:'confirm_cups_print',job,verdict:'passed'})).status,200);
    const records=await list();assert.equal(records.jobs[0].state,'paper_verified');assert.equal(records.candidates.find(c=>c.identity===r.printer.identity).conversions,1);
    assert.ok(!JSON.stringify(records).includes('%PDF'));
    assert.equal((await action({...signed,wire:signed.wire.slice(0,-2)+(signed.wire.endsWith('00')?'ff':'00')})).status,400);
    assert.equal((await action(signed)).status,200);
    assert.equal((await action(signed)).status,409);
    assert.equal(await poll({...r,allowProfile:false}),'cups-ready');
    const task=await poll();assert.match(task,/^profile /);assert.ok(task.endsWith(signed.wire));
    assert.equal((await list()).profiles[0].revision,5);
    assert.equal((await action({action:'withdraw_cups_profile',id:r.printer.identity})).status,200);
    assert.equal(await poll(),'cups-ready');
    assert.equal((await action(signed)).status,409);
    const restore=Buffer.from(wire);restore.writeUInt32LE(6,4);restore.writeUInt32LE(0,8);
    const restoreHex=Buffer.concat([restore,sign('sha256',restore,{key:key.privateKey,dsaEncoding:'ieee-p1363'})]).toString('hex');
    await poll(report({driver}));
    assert.equal((await action({action:'profile',wire:restoreHex})).status,200);
    const restoreTask=await poll(report({driver}));assert.ok(restoreTask.endsWith(restoreHex));
    assert.equal(await poll({...r,result:{id:restoreTask.split(' ')[1],state:'applied'}}),'cups-ready');
    await poll(report({driver})); assert.equal((await convert()).status,409);
    await poll({...r,allowProfile:false});
    during=()=>{throw new Error('synthetic private exception text');};
    assert.equal((await convert()).status,502);
    assert.ok((await list()).jobs.some(j=>j.failure==='worker_failed'));
    assert.ok(!JSON.stringify(await list()).includes('synthetic private exception text'));
    during=()=>{throw new CupsFailure('worker_timeout');};
    assert.equal((await convert()).status,502);
    assert.ok((await list()).jobs.some(j=>j.failure==='worker_timeout'));
    during=null;result=Buffer.from('invalid transport output');
    assert.equal((await convert()).status,502);
    assert.ok((await list()).jobs.some(j=>j.failure==='output_invalid'));
    result=fake;
    during=()=>poll({...r,allowProfile:false,usbGeneration:4});
    assert.equal((await convert()).status,502);
    assert.ok((await list()).jobs.some(j=>j.state==='conversion_failed'&&j.failure==='connection_changed'));
    const wrong=report({cmd:'IVEC',driver:'generic-pcl5e'});
    const request={headers:{'X-Printer-Identity':wrong.printer.identity,'X-Local-Driver':wrong.printer.driver}};
    const capable=r=>poll({...r,allowProfile:false},device,'mismatch-v1');
    during=null;
    assert.equal(await poll(wrong),'none');
    assert.equal((await convert(request)).status,409);
    assert.equal(await capable({...wrong,cupsFallback:false}),'none');
    assert.equal((await convert(request)).status,409);
    assert.equal(await capable(wrong),'cups-ready-mismatch');
    assert.equal((await adaptation()).fallback,'eligible_mismatch');
    assert.equal((await adaptation()).level,'conflict');
    assert.equal((await convert({headers:{'X-Printer-Identity':wrong.printer.identity}})).status,409);
    assert.equal((await convert({headers:{...request.headers,'X-Local-Driver':'none'}})).status,409);
    during=()=>capable(report({cmd:'IVEC',driver:'generic-pclxl'}));
    assert.equal((await convert(request)).status,502); // Same attach generation, different selected driver.
    assert.equal(await capable(wrong),'cups-ready-mismatch');
    during=null;
    const rescued=await convert(request);assert.equal(rescued.status,200);
    assert.deepEqual(Buffer.from(await rescued.arrayBuffer()),fake);
    assert.equal((await json('cups/receipt',device,{id:rescued.headers.get('x-job-id'),sent:true})).status,200);
    assert.equal((await action({action:'confirm_cups_print',job:rescued.headers.get('x-job-id'),verdict:'passed'})).status,200);
    assert.equal((await list()).candidates.find(c=>c.identity===wrong.printer.identity).physical,'passed');
    assert.equal((await action({action:'revoke'})).status,200);
    assert.equal((await convert()).status,404);
    assert.equal((await list()).jobs.length,0);
    const db=new DatabaseSync(join(dir,'test.db'));try{assert.equal(db.prepare('SELECT count(*) AS n FROM cups_job_failure').get().n,0);}finally{db.close();}
  } finally {
    await new Promise(r=>app.close(r));
    await rm(dir,{recursive:true,force:true});
  }
});

test('previously generated real CUPS outputs satisfy the production envelope guard', {skip:!process.env.ONEPRINT_CUPS_FIXTURES}, async()=>{
  for(const [id,file] of [[driver,'g3810-A4.prn'],['hp-laserjet-m125-m126','hp-reference.prn']]){
    const b=await readFile(join(process.env.ONEPRINT_CUPS_FIXTURES,file));
    assert.ok(looksLikePrint(id,b),id);

  }
});


test('worker client translates fixed HTTP outcomes without exposing exception detail',async()=>{
  const dir=await mkdtemp(join(tmpdir(),'oneprint-worker-client-'));
  const socket=process.platform==='win32'?'\\\\.\\pipe\\oneprint-'+randomUUID():join(dir,'worker.sock');
  let status=200, truncated=false;
  const worker=createServer((req,res)=>{req.resume();req.on('end',()=>{
    const bytes=status===200?fake:Buffer.from('synthetic worker detail');
    res.writeHead(status,{'Content-Length':bytes.length+Number(truncated)});res.end(bytes);
  });});
  try {
    await new Promise((resolve,reject)=>{worker.once('error',reject);worker.listen(socket,resolve);});
    const client=workerClient(socket), route={id:driver,ppd:ref.ppdSha256};
    for(const [http,reason] of [[400,'invalid_pdf'],[404,'worker_rejected'],[409,'reference_mismatch'],[422,'output_invalid'],[503,'worker_busy'],[504,'worker_timeout'],[502,'worker_failed']]){
      status=http;
      await assert.rejects(client(route,Buffer.from(fixedPdf(driver))),e=>conversionFailure(e)===reason&&!e.message.includes('synthetic'));
    }
    status=200;assert.deepEqual(await client(route,Buffer.from(fixedPdf(driver))),fake);
    truncated=true;
    await assert.rejects(client(route,Buffer.from(fixedPdf(driver))),e=>conversionFailure(e)==='output_invalid');
    assert.equal(conversionFailure(new CupsFailure('not_a_known_code')),'worker_failed');
    assert.equal(conversionFailure({code:'worker_timeout'}),'worker_failed');
    await new Promise(r=>worker.close(r));
    await assert.rejects(client(route,Buffer.from(fixedPdf(driver))),e=>conversionFailure(e)==='worker_unavailable');
  } finally {if(worker.listening)await new Promise(r=>worker.close(r));await rm(dir,{recursive:true,force:true});}
});


test('old job history survives upgrade and unfinished conversion gets a restart reason',async()=>{
  const dir=await mkdtemp(join(tmpdir(),'oneprint-cups-migration-'));
  const dbPath=join(dir,'test.db'), admin='a'.repeat(64), at=1800000000000;
  let app;
  try {
    const old=new DatabaseSync(dbPath);
    try {
      old.exec('CREATE TABLE cups_job(id TEXT PRIMARY KEY, device TEXT NOT NULL, identity TEXT NOT NULL, driver TEXT NOT NULL, state TEXT NOT NULL, at INTEGER NOT NULL)');
      const add=old.prepare('INSERT INTO cups_job VALUES(?,?,?,?,?,?)');
      add.run('interrupted','desk',report().printer.identity,driver,'converting',at);
      add.run('old-failure','desk',report().printer.identity,driver,'conversion_failed',at);
      add.run('old-success','desk',report().printer.identity,driver,'paper_verified',at);
    } finally {old.close();}
    for(let i=0;i<2;i++){
      app=control({dbPath,adminHash:digestBytes(admin),allowLegacyAdmin:true,now:()=>at});
      await new Promise(r=>app.listen(0,'127.0.0.1',r));
      const res=await fetch(`http://127.0.0.1:${app.address().port}/api/v1/control/admin/cups`,{headers:{Authorization:'Bearer '+admin}});
      assert.equal(res.status,200);
      const {jobs}=await res.json();
      assert.deepEqual(jobs.map(({id,state,failure})=>[id,state,failure]),[
        ['interrupted','conversion_failed','server_interrupted'],['old-failure','conversion_failed',null],['old-success','paper_verified',null],
      ]);
      await new Promise(r=>app.close(r));app=null;
    }
  } finally {if(app?.listening)await new Promise(r=>app.close(r));await rm(dir,{recursive:true,force:true});}
});
