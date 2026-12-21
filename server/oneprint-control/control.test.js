import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, generateKeyPairSync, sign, verify } from 'node:crypto';
import { mkdtemp, mkdir, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { catalogBlob, control, validReport } from './server.js';
const hash = x => createHash('sha256').update(x).digest('hex');
const admin='a'.repeat(64), device='b'.repeat(64), other='c'.repeat(64);
const pair=generateKeyPairSync('ec',{namedCurve:'prime256v1'});
const sig=b=>sign('sha256',b,{key:pair.privateKey,dsaEncoding:'ieee-p1363'});
const report=()=>({version:'0.3.36',uptime:12,heap:70000,rssi:-54,otaValid:true,allowOta:true,allowProfile:true,printer:{vid:0x04e8,pid:0x3297,mfg:'Samsung',mdl:'ML-191x Series',cmd:'SPL',driver:'generic-spl2',identity:hash('04e8:3297\nSamsung\nML-191x Series\nSPL')},print:'aborted',scan:'idle',diagnostics:{capacity:32,overwritten:0,claimed:true,vid:0x04e8,pid:0x3297,driver:'generic-spl2',events:[{s:12,kind:'raw_result',a:4,b:0,label:''}]},result:null});
function image(){const img=Buffer.alloc(4096);img[0]=0xe9;img[23]=1;img.writeUInt16LE(9,12);img.writeUInt32LE(0xabcd5432,32);img.write('0.3.37',48);img.write('usb_host_probe',80);img.write('ESPPRINT/N16R8/1\0',288);Buffer.from(hash(img.subarray(0,-32)),'hex').copy(img,img.length-32);const head=Buffer.alloc(76);head.write('ESPSIGN1');img.copy(head,8,48,80);head.writeUInt32LE(img.length,40);img.copy(head,44,img.length-32);return Buffer.concat([head,sig(head),img]);}
function profile(){const b=Buffer.alloc(44);b.write('OPP1');b.writeUInt32LE(1,4);b.writeUInt32LE(1,8);Buffer.from(report().printer.identity,'hex').copy(b,12);return Buffer.concat([b,sig(b)]).toString('hex');}
test('schema prohibits unapproved metadata fields and oversize rings',()=>{const r=report();assert.ok(validReport(r));assert.ok(validReport({...r,catalog:3}));assert.equal(validReport({...r,catalog:-1}),false);assert.equal(validReport({...r,catalog:'3'}),false);assert.equal(validReport({...r,documents:'secret'}),false);assert.equal(validReport({...r,printer:{...r.printer,serial:'123'}}),false);assert.equal(validReport({...r,diagnostics:{...r.diagnostics,events:Array(33).fill(r.diagnostics.events[0])}}),false);assert.equal(validReport({...r,version:['0.3.36']}),false);});
test('enrollment, separation, approvals, per-device OTA, confirmation, signed profile, revocation',async()=>{const dir=await mkdtemp(join(tmpdir(),'oneprint-control-'));let time=1800000000000;const app=control({allowLegacyAdmin:true,dbPath:join(dir,'db'),adminHash:hash(admin),dataDir:dir,otaKey:async()=>pair.publicKey,profileKey:async()=>pair.publicKey,now:()=>time});await new Promise(r=>app.listen(0,'127.0.0.1',r));const url=`http://127.0.0.1:${app.address().port}/api/v1/control/`;const call=(p,t,b)=>fetch(url+p,{headers:{Authorization:`Bearer ${t}`,...(b?{'Content-Type':'application/json'}:{})},method:b?'POST':'GET',body:b?JSON.stringify(b):undefined});const action=b=>call('admin/action',admin,b);const poll=(t=device,r=report())=>{time+=30000;return call('poll',t,r)};try{assert.equal((await poll()).status,404);assert.equal((await action({action:'enroll',id:'desk',enrollment:hash(device)})).status,200);assert.equal((await action({action:'enroll',id:'other',enrollment:hash(other)})).status,200);assert.equal((await call('admin/devices',device)).status,403);assert.equal(await (await poll()).text(),'none');assert.equal(await (await poll(other)).text(),'none');const pkg=image(),digest=hash(pkg);await mkdir(join(dir,'ota','esp32s3-n16r8'),{recursive:true});await writeFile(join(dir,'ota','esp32s3-n16r8',digest+'.espota'),pkg);assert.equal((await action({action:'ota',id:'desk',sha256:digest})).status,200);assert.equal(await (await poll(other)).text(),'none');assert.equal(await (await poll(device,{...report(),allowOta:false})).text(),'none');const command=await(await poll()).text();assert.match(command,/^ota /);const id=command.split(' ')[1];assert.equal(await(await poll(device,{...report(),otaValid:true,version:'0.3.37',result:{id,state:'installed'}})).text(),'none');let view=await(await call('admin/devices',admin)).json();assert.equal(view.tasks[0].state,'installed');assert.equal((await action({action:'profile',id:'desk',wire:'0'.repeat(216)})).status,400);assert.equal((await action({action:'profile',id:'desk',wire:profile()})).status,200);assert.equal(await(await poll(other)).text(),'none');const cmd=await(await poll()).text();assert.match(cmd,/^profile /);assert.equal(await(await poll(device,{...report(),result:{id:cmd.split(' ')[1],state:'applied'}})).text(),'none');assert.equal((await action({action:'revoke',id:'desk'})).status,200);assert.equal((await poll()).status,404);view=await(await call('admin/devices',admin)).json();assert.equal(view.devices.find(d=>d.id==='desk').report,null);assert.equal(view.devices.find(d=>d.id==='desk').online,false);assert.ok(!JSON.stringify(view).includes(hash(device)));}finally{await new Promise(r=>app.close(r));await rm(dir,{recursive:true,force:true});}});

test('task receipts survive restart and reconcile late results only for dispatched tasks',async()=>{
  const dir=await mkdtemp(join(tmpdir(),'oneprint-control-'));
  let time=1800000000000,app,url;
  const start=async()=>{app=control({allowLegacyAdmin:true,dbPath:join(dir,'db'),adminHash:hash(admin),dataDir:dir,otaKey:async()=>pair.publicKey,profileKey:async()=>pair.publicKey,now:()=>time});await new Promise(r=>app.listen(0,'127.0.0.1',r));url=`http://127.0.0.1:${app.address().port}/api/v1/control/`;};
  const stop=async()=>{if(app){await new Promise(r=>app.close(r));app=null;}};
  const call=(p,t,b)=>fetch(url+p,{headers:{Authorization:`Bearer ${t}`,...(b?{'Content-Type':'application/json'}:{})},method:b?'POST':'GET',body:b?JSON.stringify(b):undefined});
  const action=b=>call('admin/action',admin,b);
  const poll=async(t=device,r=report())=>{time+=30000;const res=await call('poll',t,r);assert.equal(res.status,200);return res.text();};
  const view=async()=>{const res=await call('admin/devices',admin);assert.equal(res.status,200);return res.json();};
  const task=async id=>(await view()).tasks.find(t=>t.id===id);
  const pkg=image(),sha256=hash(pkg);
  try{
    await mkdir(join(dir,'ota','esp32s3-n16r8'),{recursive:true});await writeFile(join(dir,'ota','esp32s3-n16r8',sha256+'.espota'),pkg);
    await start();
    for(const [id,t] of [['desk',device],['other',other]]){assert.equal((await action({action:'enroll',id,enrollment:hash(t)})).status,200);await poll(t);}
    const create=async()=>{assert.equal((await action({action:'ota',id:'desk',sha256})).status,200);return (await view()).tasks[0].id;};
    const id=await create();
    const installed={...report(),version:'0.3.37',result:{id,state:'installed'}};
    assert.equal(await poll(other,installed),'none');assert.equal((await task(id)).state,'queued');
    assert.equal(await poll(device,{...installed,allowOta:false}),'none');assert.equal((await task(id)).state,'queued');
    const command=await poll();assert.equal(command,`ota ${id} ${sha256} ${pkg.length} 0.3.37`);
    assert.equal(await poll(),command);assert.equal((await task(id)).state,'dispatched');
    assert.equal((await action({action:'cancel',id:'desk',task:id})).status,409);
    await stop();await start();assert.equal(await poll(),command);
    assert.equal(await poll(device,{...installed,otaValid:false}),'none');assert.equal((await task(id)).state,'dispatched');
    assert.equal(await poll(device,{...report(),result:{id,state:'rebooting'}}),'none');assert.equal((await task(id)).state,'rebooting');
    assert.equal(await poll(),'none');
    time+=3600001;assert.equal((await task(id)).state,'unconfirmed');
    assert.equal(await poll(device,installed),'none');assert.equal((await task(id)).state,'installed');
    await poll(device,installed);await poll(device,{...installed,result:{id,state:'failed'}});
    assert.equal((await task(id)).state,'installed');assert.equal((await view()).audit.filter(a=>a.task===id&&a.action==='installed').length,1);
    await poll();const expired=await create();time+=3600001;
    assert.equal(await poll(device,{...report(),result:{id:expired,state:'failed'}}),'none');assert.equal((await task(expired)).state,'expired');
    const canceled=await create();assert.equal((await action({action:'cancel',id:'desk',task:expired})).status,409);assert.equal((await action({action:'cancel',id:'desk',task:canceled})).status,200);
    assert.equal(await poll(device,{...report(),result:{id:canceled,state:'failed'}}),'none');assert.equal((await task(canceled)).state,'canceled');
    const rollback=await create();assert.match(await poll(),/^ota /);time+=3600001;
    assert.equal(await poll(device,{...report(),result:{id:rollback,state:'rolled_back'}}),'none');assert.equal((await task(rollback)).state,'rolled_back');
  }finally{await stop();await rm(dir,{recursive:true,force:true});}
});

test('replacing a device enrollment invalidates only that device credentials and old tasks',async()=>{
  const app=control({allowLegacyAdmin:true,dbPath:':memory:',adminHash:hash(admin),profileKey:async()=>pair.publicKey});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const url=`http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const call=(p,t,b)=>fetch(url+p,{headers:{Authorization:`Bearer ${t}`,...(b?{'Content-Type':'application/json'}:{})},method:b?'POST':'GET',body:b?JSON.stringify(b):undefined});
  const action=b=>call('admin/action',admin,b);
  const replacement='e'.repeat(64);
  const replace={action:'replace_enrollment',id:'desk',enrollment:hash(replacement)};
  try{
    assert.equal((await action(replace)).status,409);
    for(const [id,secret] of [['desk',device],['other',other]]){
      assert.equal((await action({action:'enroll',id,enrollment:hash(secret)})).status,200);
      assert.equal((await call('poll',secret,report())).status,200);
      assert.equal((await action({action:'profile',id,wire:profile()})).status,200);
    }
    assert.equal((await call('admin/action',device,replace)).status,403);
    assert.equal((await action({...replace,enrollment:hash(other)})).status,409);
    assert.equal((await action({...replace,action:'enroll'})).status,409);
    assert.equal((await action(replace)).status,200);
    assert.equal((await call('poll',device,report())).status,404);
    const before=await (await call('admin/devices',admin)).json();
    assert.equal(before.devices.find(d=>d.id==='desk').report,null);
    assert.equal(before.devices.find(d=>d.id==='desk').online,false);
    assert.equal(before.tasks.find(t=>t.device==='desk').state,'canceled');
    assert.equal(before.tasks.find(t=>t.device==='other').state,'queued');
    assert.equal(await (await call('poll',replacement,report())).text(),'none');
    assert.equal(before.audit.filter(a=>a.action==='replace_enrollment').length,1);
    assert.ok(!JSON.stringify(before).includes(hash(replacement)));
  } finally {await new Promise(r=>app.close(r));}
});


test('automatic registration is private, unconditional, idempotent and revocable',async()=>{
  let time=1800000000000;
  const app=control({allowLegacyAdmin:true,dbPath:':memory:',adminHash:hash(admin),now:()=>time});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const base=`http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const call=(p,t,b)=>fetch(base+p,{method:b===undefined?'GET':'POST',headers:{...(t?{Authorization:`Bearer ${t}`}:{ }),...(b===undefined?{}:{'Content-Type':'application/json'})},body:b===undefined?undefined:JSON.stringify(b)});
  const register=(t=device,b={})=>call('register',t,b);
  const view=async()=>await (await call('admin/devices',admin)).json();
  const action=(payload,t=admin)=>call('admin/action',t,payload);
  try{
    assert.equal((await call('register',null,{})).status,401);
    assert.equal((await register(admin)).status,403);
    assert.equal((await register(device,{serial:'test'})).status,400);
    // Unconditional: the device is enrolled by its first registration.
    assert.equal((await register()).status,200);
    // The repeat call is idempotent: enrolled, or rate-limited while the first is fresh.
    assert.ok([200,429].includes((await register()).status));
    const enrolled=await view();
    assert.equal(enrolled.pending.length,0);
    assert.equal(enrolled.devices.length,0);
    const id='op-'+hash('OnePrint registration v1:'+hash(device)).slice(0,24);
    assert.equal(id,'op-'+hash('OnePrint registration v1:'+hash(device)).slice(0,24));
    assert.ok(!JSON.stringify(enrolled).includes(hash(device)));
    // A poll without a real USB printer identity stays out of the inventory.
    const blank=report();
    blank.printer.vid=blank.printer.pid=0;
    time+=30000;
    assert.equal((await call('poll',device,blank)).status,200);
    assert.equal((await view()).devices.length,0);
    assert.ok(!JSON.stringify(await view()).includes(hash(device)));
    // No approval step: polling works immediately.
    time+=30000;
    assert.equal((await call('poll',device,report())).status,200);
    assert.equal((await view()).devices[0].id,id);
    // The CUPS probe answers 200 with "unavailable" for an enrolled device that
    // has no reviewed conversion route; 404 would mean an unknown device.
    const cups=await call('cups',device);
    assert.equal(cups.status,200);
    assert.equal(await cups.text(),'unavailable');
    assert.equal((await call('admin/devices',device)).status,403);
    assert.ok((await view()).devices[0].report);
    // Revocation still wins.
    assert.equal((await action({action:'revoke',id})).status,200);
    assert.equal((await register()).status,410);
    assert.equal((await call('poll',device,report())).status,404);
    assert.equal((await view()).devices.length,1);
    // Another device enrolls itself too.
    assert.equal((await register(other)).status,200);
    const otherId='op-'+hash('OnePrint registration v1:'+hash(other)).slice(0,24);
    assert.ok(!(await view()).devices.some(d=>d.id===otherId));
    assert.equal((await view()).pending.length,0);
    // The pending approval action no longer has a registration to act on.
    const missing=await action({action:'approve_registration',id:'op-'+'0'.repeat(24)});
    assert.equal(missing.status,409);
  }finally{await new Promise(r=>app.close(r));}
});
test('anonymous registration is rate limited across all clients',async()=>{
  let time=1800000000000;
  const app=control({allowLegacyAdmin:true,dbPath:':memory:',adminHash:hash(admin),now:()=>time,registrationsPerMin:3,maxDevices:100});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const base=`http://127.0.0.1:${app.address().port}/api/v1/control/register`;
  const register=t=>fetch(base,{method:'POST',headers:{Authorization:`Bearer ${t}`,'Content-Type':'application/json'},body:'{}'});
  try{
    for(let i=0;i<3;i++)assert.equal((await register(hash('rate'+i))).status,200);
    assert.equal((await register(hash('rate-over'))).status,429);
    // The window is global and rolls over after a minute.
    time+=60000;
    assert.equal((await register(hash('rate-next'))).status,200);
  }finally{await new Promise(r=>app.close(r));}
});
test('anonymous registration stops at the device ceiling',async()=>{
  let time=1800000000000;
  const app=control({allowLegacyAdmin:true,dbPath:':memory:',adminHash:hash(admin),now:()=>time,maxDevices:2,registrationsPerMin:100});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const base=`http://127.0.0.1:${app.address().port}/api/v1/control/register`;
  const register=t=>fetch(base,{method:'POST',headers:{Authorization:`Bearer ${t}`,'Content-Type':'application/json'},body:'{}'});
  try{
    const first=hash('ceiling-0');
    assert.equal((await register(first)).status,200);
    assert.equal((await register(hash('ceiling-1'))).status,200);
    assert.equal((await register(hash('ceiling-2'))).status,503);
    // A device that already holds a credential is still served.
    assert.equal((await register(first)).status,200);
  }finally{await new Promise(r=>app.close(r));}
});
test('a published catalog is signed, downloadable once per version, and diagnostics round-trip',async()=>{
  const dir=await mkdtemp(join(tmpdir(),'oneprint-control-'));
  let time=1800000000000;
  const app=control({allowLegacyAdmin:true,dbPath:join(dir,'db'),adminHash:hash(admin),dataDir:dir,profileKey:async()=>pair.publicKey,now:()=>time});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const base=`http://127.0.0.1:${app.address().port}`;
  const call=(p,t,b)=>fetch(base+'/api/v1/control/'+p,{headers:{Authorization:`Bearer ${t}`,...(b?{'Content-Type':'application/json'}:{})},method:b?'POST':'GET',body:b?JSON.stringify(b):undefined});
  const action=b=>call('admin/action',admin,b);
  const poll=async(r=report())=>{time+=30000;const res=await call('poll',device,r);assert.equal(res.status,200);return res.text();};
  try{
    assert.equal((await action({action:'enroll',id:'desk',enrollment:hash(device)})).status,200);
    assert.equal(await poll(),'none');

    const payload=catalogBlob(2,[
      {vid:0x04a9,pid:0x176d,driver:'canon-mg2500',mdl:'MG2500 series'},
      {vid:0,pid:0,driver:'generic-ps',mfg:'Acme',mdl:'Laser 9'},
    ]);
    const signed=Buffer.concat([payload,sig(payload)]);
    assert.equal((await action({action:'publish_catalog',id:'catalog',wire:signed.toString('hex')})).status,200);
    assert.equal((await action({action:'publish_catalog',id:'catalog',wire:'00'})).status,400);
    assert.equal((await action({action:'publish_catalog',id:'catalog',wire:Buffer.concat([payload,sig(Buffer.from('x'))]).toString('hex')})).status,400);

    const command=await poll();
    assert.match(command,/^catalog 2 [a-f0-9]{64} \d+$/);
    const [,version,sha,size]=command.split(' ');
    const res=await fetch(`${base}/catalog/v1/printer/${sha}.bin`);
    assert.equal(res.status,200);
    const blob=Buffer.from(await res.arrayBuffer());
    assert.equal(blob.length,Number(size));
    assert.equal(blob.subarray(0,4).toString(),'OPC1');
    assert.equal(blob.readUInt32LE(4),2);
    assert.equal(blob.readUInt32LE(12),blob.length-64);
    assert.ok(verify('sha256',blob.subarray(0,blob.length-64),{key:pair.publicKey,dsaEncoding:'ieee-p1363'},blob.subarray(blob.length-64)));
    assert.equal((await fetch(`${base}/catalog/v1/printer/${'0'.repeat(64)}.bin`)).status,404);

    assert.equal(await poll({...report(),catalog:2}),'none');
    // A device ahead of the server is never asked to downgrade.
    assert.equal(await poll({...report(),catalog:5}),'none');
    assert.equal(await poll(),`catalog 2 ${sha} ${size}`);
    // Same version + same bytes is idempotent; different bytes or a lower
    // version is rejected, so a version identifies exactly one catalog.
    assert.equal((await action({action:'publish_catalog',id:'catalog',wire:signed.toString('hex')})).status,200);
    const other=catalogBlob(2,[{vid:0x04a9,pid:0x9999,driver:'generic-ps'}]);
    assert.equal((await action({action:'publish_catalog',id:'catalog',wire:Buffer.concat([other,sig(other)]).toString('hex')})).status,409);
    const older=catalogBlob(1,[{vid:0x04a9,pid:0x176d,driver:'canon-mg2500'}]);
    assert.equal((await action({action:'publish_catalog',id:'catalog',wire:Buffer.concat([older,sig(older)]).toString('hex')})).status,409);

    assert.equal((await action({action:'diagnostics',id:'desk'})).status,200);
    assert.equal((await action({action:'diagnostics',id:'desk'})).status,409);
    const diag=await poll({...report(),catalog:2});
    assert.match(diag,/^diag [0-9a-f-]{36}$/);
    const id=diag.split(' ')[1];
    const upload=await call('diagnostics',device,{id,version:'0.3.155',log:'boot ok'});
    assert.equal(upload.status,200);
    assert.equal((await call('diagnostics',device,{id:'0'.repeat(36),log:'x'})).status,400);
    assert.equal((await call('diagnostics',device,{id,log:'again'})).status,409);
    assert.equal(await poll({...report(),catalog:2}),'none');
    const view=await (await call('admin/devices',admin)).json();
    assert.equal(view.tasks.find(t=>t.id===id).state,'completed');
    assert.equal(view.devices[0].diagnostic.id,id);
    const stored=await (await call('admin/diagnostic?id='+id,admin)).json();
    assert.equal(stored.id,id);
    assert.match(stored.body,/boot ok/);
    const lite={...report(),version:'3.4.3-r6830-lite-20261214.8.15',print:'held',allowProfile:false};
    assert.equal(await poll(lite),'none');
    assert.equal((await action({action:'diagnostics',id:'desk'})).status,200);
    const cmd=await poll(lite);
    assert.match(cmd,/^diag /);
    const fixture=JSON.parse(await (await import('node:fs/promises')).readFile(new URL('./r6830-sample.json',import.meta.url),'utf8'));
    fixture.id=cmd.slice(5);
    const timeout={s:1,usb:1,source:'RAW',bytes:0,result:13};
    const detailed={...timeout,result:0,seq:7,path:2,rx:2048,waitMs:150,response:2,bytes:2048};
    for(const job of [{...timeout,source:'IPP'},{...timeout,result:14},
        {...timeout,seq:1},{...detailed,path:3},{...detailed,response:5},
        {...detailed,waitMs:-1},{...detailed,rx:1.5},{...detailed,document:'forbidden'}])
      assert.equal((await call('diagnostics',device,{...fixture,jobs:[job]})).status,400);
    fixture.jobs=[timeout,detailed,{...detailed,source:'IPP',seq:8,path:1,response:1},...fixture.jobs.slice(0,9)];
    assert.equal((await call('diagnostics',device,{...fixture,document:'forbidden'})).status,400);
    assert.equal((await call('diagnostics',device,fixture)).status,200);
    const saved=await (await call('admin/diagnostic?id='+fixture.id,admin)).json();
    assert.deepEqual(JSON.parse(saved.body),fixture);
  }finally{await new Promise(r=>app.close(r));await rm(dir,{recursive:true,force:true});}
});
test('a mistakenly revoked device can be restored without re-enrollment',async()=>{
  let time=1800000000000;
  const app=control({allowLegacyAdmin:true,dbPath:':memory:',adminHash:hash(admin),profileKey:async()=>pair.publicKey,now:()=>time});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const base=`http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const call=(p,t,b)=>fetch(base+p,{headers:{Authorization:`Bearer ${t}`,...(b?{'Content-Type':'application/json'}:{})},method:b?'POST':'GET',body:b?JSON.stringify(b):undefined});
  const poll=async()=>{time+=30000;return call('poll',device,report());};
  try{
    assert.equal((await call('admin/action',admin,{action:'enroll',id:'desk',enrollment:hash(device)})).status,200);
    assert.equal((await poll()).status,200);
    assert.equal((await call('admin/action',admin,{action:'revoke',id:'desk'})).status,200);
    assert.equal((await poll()).status,404);
    assert.equal((await call('admin/action',admin,{action:'unrevoke',id:'desk'})).status,200);
    assert.equal((await poll()).status,200);
    assert.equal((await call('admin/action',admin,{action:'unrevoke',id:'desk'})).status,404);
  }finally{await new Promise(r=>app.close(r));}
});
test('the admin composes an OPC1 body that the offline signer can publish',async()=>{
  const {createSign}=await import('node:crypto');
  const app=control({allowLegacyAdmin:true,dbPath:':memory:',adminHash:hash(admin),profileKey:async()=>pair.publicKey});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const base=`http://127.0.0.1:${app.address().port}/api/v1/control/`;
  const call=(p,t,b)=>fetch(base+p,{headers:{Authorization:`Bearer ${t}`,...(b?{'Content-Type':'application/json'}:{})},method:b?'POST':'GET',body:b?JSON.stringify(b):undefined});
  try{
    assert.equal((await call('admin/action',admin,{action:'enroll',id:'desk',enrollment:hash(device)})).status,200);
    const r=await call('admin/action',admin,{action:'compose_catalog',id:'catalog',version:7,entries:[
      {vid:'04a9',pid:'176d',id:'canon-mg2500',mfg:'',mdl:'MG2500 series',cmd:''},
      {vid:'04e8',pid:'3297',id:'samsung-ml191x-252x',mfg:'Samsung',mdl:'',cmd:'SPL'}]});
    assert.equal(r.status,200);
    const {payload,count,bytes}=await r.json();
    assert.equal(count,2);
    const body=Buffer.from(payload,'hex');
    assert.equal(bytes,body.length);
    assert.equal(body.subarray(0,4).toString(),'OPC1');
    assert.equal(body.readUInt32LE(4),7);
    assert.equal(body.readUInt32LE(8),2);
    assert.equal(body.readUInt32LE(12),body.length);
    const signed=Buffer.concat([body,sig(body)]);
    const pub=await call('admin/action',admin,{action:'publish_catalog',id:'catalog',wire:signed.toString('hex')});
    assert.equal(pub.status,200);
  }finally{await new Promise(r=>app.close(r));}
});

test('LAN sharing follows approved device without adding a printer',async()=>{
  const dir=await mkdtemp(join(tmpdir(),'op-lan-'));
  let time=1800000000000;
  const app=control({allowLegacyAdmin:true,dbPath:join(dir,'db'),adminHash:hash(admin),dataDir:dir,now:()=>time});
  await new Promise(r=>app.listen(0,'127.0.0.1',r));
  const call=(path,key,b,ip)=>fetch('http://127.0.0.1:'+app.address().port+'/api/v1/control/'+path,{
    headers:{Authorization:'Bearer '+key,'Content-Type':'application/json',...(ip?{'X-OnePrint-LAN':ip}:{})},
    method:b?'POST':'GET',body:b?JSON.stringify(b):undefined});
  try{
    assert.equal((await call('admin/action',admin,{action:'enroll',id:'desk',enrollment:hash(device)})).status,200);
    const r=report();r.printer.vid=r.printer.pid=0;
    for(const ip of ['192.168.2.31','10.0.0.4',null,'8.8.8.8','192.168.1.999']){
      time+=30000;
      assert.equal((await call('poll',device,r,ip)).status,200);
      const d=(await (await call('admin/devices',admin)).json()).devices[0];
      assert.equal(d.report,null);
      assert.equal(d.lanIp,['192.168.2.31','10.0.0.4'].includes(ip)?ip:null);
    }
  }finally{await new Promise(r=>app.close(r));await rm(dir,{recursive:true,force:true});}
});

test('R6830 print path telemetry keeps job and transfer details separate',()=>{
  const r=report();
  r.version='3.4.3-r6830-lite-20261216.8.20';
  r.diagnostics.capacity=3;
  r.diagnostics.events=[
    {s:12,kind:'driver',a:1,b:3,label:'loaded'},
    {s:11,kind:'raw_result',a:9,b:0,label:'raw-usb1'},
    {s:11,kind:'transfer',a:4096,b:180000,label:'raw-usb1'}
  ];
  assert.ok(validReport(r));
  r.diagnostics.events[2].document='not allowed';
  assert.equal(validReport(r),false);
});
